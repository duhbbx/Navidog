#include "quesail/agent_review.hpp"
#include "agent_sample.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/secret_store.hpp"
#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <QUuid>
#include <algorithm>

namespace quesail {
namespace {
constexpr auto reviewStore = "agent-sql-review-v2";
constexpr int queueLimit = 24;
constexpr int scriptBytes = 12000;
constexpr qint64 lifetime = 60 * 60 * 1000;

AgentToolResult failure(const QString &code, const QString &message) {
    return {{}, code, message};
}

bool expires(const QJsonObject &row) {
    return (row.value("state") == "pending" || row.value("state") == "approved") &&
           QDateTime::currentMSecsSinceEpoch() - qint64(row.value("created").toDouble()) > lifetime;
}

bool proposedStatement(DatabaseKind driver, const QString &database, const QString &schema,
                       std::string_view source, AgentPermission permission) {
    const auto dialect = compilerProfileFor(driver);
    if (!dialect)
        return false;
    const auto parsed = sql::compiler::compile(dialect->dialect, std::string(source));
    if (!parsed->syntaxValid || parsed->statements.size() != 1)
        return false;
    const auto expected = agentUsesPostgresSql(driver) ? (schema.isEmpty() ? QString("public") : schema) :
                          driver == DatabaseKind::SQLite ? QString("main") : database;
    if (driver == DatabaseKind::HighGo && !agentPostgresUserSchema(driver, expected))
        return false;
    const auto qualified = [&](const sql::compiler::QualifiedName &name) {
        if (name.size() > 2)
            return false;
        if (name.size() < 2)
            return true;
        const auto &part = name.front();
        return QString::fromStdString(sql::compiler::canonicalIdentifier(dialect->dialect,
                   parsed->ast.identifier(part.identifier), part.quoted)) == expected;
    };
    using Kind = sql::compiler::StatementKind;
    const auto &statement = parsed->statements.front();
    const auto checkTables = [&](const sql::compiler::Statement &query) {
        for (const auto &source : query.tables)
            if (!qualified(source.name))
                return false;
        for (const auto &target : query.deleteTargets)
            if (!qualified(target))
                return false;
        return !query.target || qualified(query.target->name);
    };
    if (!checkTables(statement))
        return false;
    for (std::size_t id = 1; id <= parsed->ast.queryCount(); ++id)
        if (!checkTables(parsed->ast.query(sql::compiler::QueryId(id))))
            return false;
    if (permission == AgentPermission::DataWrite) {
        if (!statement.target)
            return false;
        if (statement.kind == Kind::Insert)
            return true;
        if ((statement.kind != Kind::Update && statement.kind != Kind::Delete) || !statement.where)
            return false;
        const auto findings = inspectQuerySafety(driver, QString::fromUtf8(source.data(), qsizetype(source.size())), {});
        return !findings.isEmpty() && std::all_of(findings.cbegin(), findings.cend(), [](const auto &finding) {
            return !finding.syntaxError && finding.risk == QueryRisk::None;
        });
    }
    if (statement.trigger && permission == AgentPermission::FullAccess) {
        const auto &trigger = *statement.trigger;
        return !trigger.temporary && !trigger.definer && qualified(trigger.name) && qualified(trigger.target) &&
               (!trigger.postgres || (qualified(trigger.postgres->function) &&
                                       qualified(trigger.postgres->referencedTable)));
    }
    switch (statement.kind) {
    case Kind::Insert:
    case Kind::Update:
    case Kind::Delete:
    case Kind::Merge:
        return statement.target.has_value();
    case Kind::Create:
    case Kind::Alter:
    case Kind::Drop:
    case Kind::Truncate:
    case Kind::Rename: {
        using Object = sql::compiler::ObjectKind;
        if (!statement.ddl)
            return false;
        const auto &ddl = *statement.ddl;
        if ((ddl.object != Object::Table && ddl.object != Object::View && ddl.object != Object::Index) ||
            !qualified(ddl.name) || !qualified(ddl.indexedTable) || !qualified(ddl.likeTable))
            return false;
        for (const auto &name : ddl.names)
            if (!qualified(name))
                return false;
        for (const auto &pair : ddl.renames)
            if (!qualified(pair.first) || !qualified(pair.second))
                return false;
        for (const auto &constraint : ddl.constraints)
            if (!qualified(constraint.referencedTable))
                return false;
        return true;
    }
    default:
        return false;
    }
}

int proposedScript(const QString &workspace, const QJsonObject &policy, const ConnectionProfile &profile,
                   const QString &database, const QString &schema, const QString &text) {
    const auto permission = agentReviewPermission(policy, profile, database);
    if (permission == AgentPermission::Disabled || agentIsProtectedConnection(profile, workspace) ||
        text.contains(QChar::Null) || schema.size() > 256 ||
        (profile.driver == DatabaseKind::SQLite && !agentSqlSchemaMatches(profile.driver, {}, schema)))
        return 0;
    const auto source = text.toUtf8().toStdString();
    if (source.empty() || source.size() > scriptBytes)
        return 0;
    const auto dialect = scriptDialect(profile.driver);
    try {
        const auto spans = sql::splitStatements(source, dialect, {scriptBytes, size_t(agentReviewStatementLimit(permission))});
        for (const auto &span : spans)
            if (!proposedStatement(profile.driver, database, schema, sql::statementSource(source, span, dialect), permission))
                return 0;
        return int(spans.size());
    } catch (const std::exception &) {
        return 0;
    }
}

QJsonObject definition(const QString &name, const QString &description, const QJsonObject &properties,
                       const QJsonArray &required, bool readOnly) {
    return {{"name", name}, {"description", description},
            {"inputSchema", QJsonObject{{"type", "object"}, {"properties", properties}, {"required", required},
                                        {"additionalProperties", false}}},
            {"annotations", QJsonObject{{"readOnlyHint", readOnly}}}};
}

QJsonObject text(const QString &description, int limit) {
    return {{"type", "string"}, {"description", description}, {"maxLength", limit}};
}

QJsonObject proposalTool() {
    return definition("quesail_propose_sql", "Submit one SQL approval request in Quesail. Data Write accepts bounded DML. Full Access also accepts supported DDL, including triggers. Batch up to 12 statements in one request. The user sees the full script before executing it.",
        {{"connection", text("Authorized connection ID", 256)}, {"database", text("Authorized database", 256)},
         {"schema", text("Selected schema", 256)}, {"sql", text("Exact SQL for human review", 12000)},
         {"reason", text("Why this change is requested", 1024)}}, {"connection", "sql"}, false);
}
}

QJsonArray agentReviewTools() {
    return {
        proposalTool(),
        definition("quesail_review_status", "Read the status of an earlier SQL review request.",
            {{"id", text("Review ID", 64)}}, {"id"}, true)
    };
}

bool isAgentReviewTool(const QString &name) {
    return name == "quesail_propose_sql" || name == "quesail_review_status";
}

QJsonObject scopedAgentReviewTool() {
    auto tool = proposalTool();
    auto schema = tool.value("inputSchema").toObject();
    auto properties = schema.value("properties").toObject();
    for (const QString field : {"connection", "database", "schema"})
        properties.remove(field);
    schema.insert("properties", properties);
    schema.insert("required", QJsonArray{"sql"});
    tool.insert("inputSchema", schema);
    return tool;
}

AgentToolResult submitScopedAgentReview(const QString &workspace, const AgentScope &scope, QJsonObject arguments) {
    if (scope.connection.isEmpty() || arguments.contains("connection") || arguments.contains("database") || arguments.contains("schema"))
        return failure("SCOPE_DENIED", "The review must use the conversation's database scope.");
    arguments.insert("connection", scope.connection);
    if (!scope.database.isEmpty())
        arguments.insert("database", scope.database);
    if (!scope.schema.isEmpty())
        arguments.insert("schema", scope.schema);
    return runAgentReviewTool(workspace, "quesail_propose_sql", arguments);
}

QJsonArray agentReviews(const QString &workspace) {
    if (!QFileInfo(workspace).isFile())
        return {};
    auto rows = QJsonDocument::fromJson(readWorkspaceSecret(workspace, reviewStore)).array();
    for (int i = 0; i < rows.size(); ++i) {
        auto row = rows.at(i).toObject();
        if (expires(row)) {
            row.insert("state", "expired");
            rows.replace(i, row);
        }
    }
    return rows;
}

AgentToolResult runAgentReviewTool(const QString &workspace, const QString &name, const QJsonObject &arguments) {
    if (!QFileInfo(workspace).isFile())
        return failure("WORKSPACE_UNAVAILABLE", "Open Quesail first to create the workspace.");
    if (loadAgentPreferences(workspace).disabledTools.contains(name))
        return failure("TOOL_DISABLED", "The workspace disabled SQL review tools.");
    const auto validFields = name == "quesail_review_status" ? QStringList{"id"} :
        QStringList{"connection", "database", "schema", "sql", "reason"};
    for (auto it = arguments.constBegin(); it != arguments.constEnd(); ++it)
        if (!validFields.contains(it.key()) || !it.value().isString() || it.value().toString().contains(QChar::Null))
            return failure("INVALID_ARGUMENTS", "Invalid SQL review arguments.");
    if (name == "quesail_review_status") {
        for (const auto &entry : agentReviews(workspace)) {
            const auto row = entry.toObject();
            if (row.value("id") == arguments.value("id"))
                return {QJsonObject{{"id", row.value("id")}, {"state", row.value("state")}}, {}, {}};
        }
        return failure("REVIEW_NOT_FOUND", "This review request no longer exists.");
    }
    const auto id = arguments.value("connection").toString();
    const auto policy = loadAgentPolicy(workspace);
    const auto profiles = ProfileStore(workspace).load();
    const auto profile = std::find_if(profiles.cbegin(), profiles.cend(), [&id](const auto &p) { return p.id == id; });
    if (profile == profiles.cend() || !agentWriteReviewAllowed(policy, *profile) || agentIsProtectedConnection(*profile, workspace))
        return failure("ACCESS_DENIED", "This connection does not accept SQL review requests.");
    const auto database = arguments.value("database").toString(profile->database);
    if (agentReviewPermission(policy, *profile, database) == AgentPermission::Disabled)
        return failure("DATABASE_OUT_OF_SCOPE", "This database scope does not accept SQL review requests.");
    const auto sql = arguments.value("sql").toString();
    const auto schema = arguments.value("schema").toString();
    const auto count = proposedScript(workspace, policy, *profile, database, schema, sql);
    if (!count)
        return failure("INVALID_SQL", "The script has unsupported SQL, exceeds 12 statements, crosses the authorized scope, or requires a higher permission. Legacy review grants allow one statement.");
    const auto review = QUuid::createUuid().toString(QUuid::Id128);
    const QJsonObject record{{"id", review}, {"connection", id}, {"identity", agentProfileIdentity(*profile)},
        {"name", profile->name}, {"database", database}, {"schema", schema},
        {"sql", sql}, {"statements", count}, {"reason", arguments.value("reason").toString().left(1024)}, {"state", "pending"},
        {"created", double(QDateTime::currentMSecsSinceEpoch())}};
    bool appended = false;
    mutateWorkspaceSecret(workspace, reviewStore, [&](const QByteArray &old) {
        auto rows = QJsonDocument::fromJson(old).array();
        rows.append(record);
        QByteArray next;
        while (true) {
            next = QJsonDocument(rows).toJson(QJsonDocument::Compact);
            if (rows.size() <= queueLimit && next.size() <= 54000)
                break;
            int removable = -1;
            for (int index = 0; index < rows.size() - 1; ++index) {
                const auto item = rows.at(index).toObject();
                if (expires(item) || (item.value("state") != "pending" && item.value("state") != "approved")) {
                    removable = index;
                    break;
                }
            }
            if (removable < 0)
                return old;
            rows.removeAt(removable);
        }
        appended = true;
        return next;
    });
    if (!appended)
        return failure("REVIEW_QUEUE_FULL", "Resolve pending SQL reviews in Quesail before submitting another.");
    return {QJsonObject{{"id", review}, {"state", "pending"}, {"statements", count}}, {}, {}};
}

QJsonObject authorizeAgentReview(const QString &workspace, const QString &id, const QString &expectedSql, bool approve) {
    if (approve && loadAgentPreferences(workspace).disabledTools.contains("quesail_propose_sql"))
        return {};
    const auto profiles = ProfileStore(workspace).load();
    const auto policy = loadAgentPolicy(workspace);
    QJsonObject authorized;
    mutateWorkspaceSecret(workspace, reviewStore, [&](const QByteArray &old) {
        auto rows = QJsonDocument::fromJson(old).array();
        for (int index = 0; index < rows.size(); ++index) {
            auto record = rows.at(index).toObject();
            if (record.value("id") != id || record.value("sql") != expectedSql ||
                record.value("state") != "pending" || expires(record))
                continue;
            if (approve) {
                const auto connection = record.value("connection").toString();
                const auto profile = std::find_if(profiles.cbegin(), profiles.cend(),
                    [&connection](const auto &p) { return p.id == connection; });
                if (profile == profiles.cend() || agentProfileIdentity(*profile) != record.value("identity").toString() ||
                    !proposedScript(workspace, policy, *profile, record.value("database").toString(),
                                    record.value("schema").toString(), expectedSql))
                    return old;
            }
            record.insert("state", approve ? "approved" : "rejected");
            rows.replace(index, record);
            authorized = record;
            return QJsonDocument(rows).toJson(QJsonDocument::Compact);
        }
        return old;
    });
    return authorized;
}

bool agentSqlSchemaMatches(DatabaseKind driver, const QString &expected, const QString &actual) {
    if (driver != DatabaseKind::SQLite)
        return expected == actual;
    const auto mainSchema = [](const QString &schema) {
        return schema.isEmpty() || schema.compare("main", Qt::CaseInsensitive) == 0;
    };
    return mainSchema(expected) && mainSchema(actual);
}

bool canExecuteAgentReview(const QString &workspace, const QString &id, const QString &sql,
                           const ConnectionProfile &profile, const QString &database, const QString &schema) {
    if (loadAgentPreferences(workspace).disabledTools.contains("quesail_propose_sql"))
        return false;
    const auto policy = loadAgentPolicy(workspace);
    if (!proposedScript(workspace, policy, profile, database, schema, sql))
        return false;
    for (const auto &entry : agentReviews(workspace)) {
        const auto row = entry.toObject();
        if (row.value("id") == id && row.value("state") == "approved" &&
            row.value("connection") == profile.id && row.value("identity") == agentProfileIdentity(profile) &&
            row.value("sql") == sql && row.value("database") == database &&
            agentSqlSchemaMatches(profile.driver, row.value("schema").toString(), schema))
            return true;
    }
    return false;
}

bool canExecuteAgentDirectSql(const QString &workspace, const QString &sql, const ConnectionProfile &profile,
                              const QString &database, const QString &schema) {
    const auto policy = loadAgentPolicy(workspace);
    const auto permission = agentReviewPermission(policy, profile, database);
    return (permission == AgentPermission::DataWrite || permission == AgentPermission::FullAccess) &&
        proposedScript(workspace, policy, profile, database, schema, sql) > 0;
}

void updateAgentReviewResult(const QString &workspace, const QString &id, const QString &state) {
    if (!QStringList{"executed", "transaction_open", "failed", "cancelled", "edited"}.contains(state))
        return;
    mutateWorkspaceSecret(workspace, reviewStore, [&](const QByteArray &old) {
        auto rows = QJsonDocument::fromJson(old).array();
        for (int i = 0; i < rows.size(); ++i) {
            auto row = rows.at(i).toObject();
            if (row.value("id") == id && row.value("state") == "approved") {
                row.insert("state", state);
                rows.replace(i, row);
                return QJsonDocument(rows).toJson(QJsonDocument::Compact);
            }
        }
        return old;
    });
}
}
