#include "quesail/agent_review.hpp"
#include "agent_sample.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/query_safety.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <QDateTime>
#include <QFileInfo>
#include <QJsonDocument>
#include <QUuid>
#include <algorithm>

namespace quesail {
namespace {
namespace sc = sql::compiler;
constexpr auto reviewStore = "agent-sql-review-v2";
constexpr int queueLimit = 24;
constexpr int queueBytes = 4 * 1024 * 1024;
constexpr qint64 lifetime = 60 * 60 * 1000;

AgentToolResult failure(const QString &code, const QString &message) {
    return {{}, code, message};
}

bool expires(const QJsonObject &row) {
    return (row.value("state") == "pending" || row.value("state") == "approved") &&
           QDateTime::currentMSecsSinceEpoch() - qint64(row.value("created").toDouble()) > lifetime;
}

QString syntaxError(const sql::compiler::SourceBuffer &buffer, const sql::compiler::Diagnostic &diagnostic) {
    const std::string_view source = buffer.text();
    const auto offset = std::min(diagnostic.range.begin, source.size());
    const auto position = buffer.position(offset);
    const auto lineStart = offset - (position.byteColumn - 1);
    const auto lineEnd = std::min(source.find_first_of("\r\n", offset), source.size());
    const auto column = QString::fromUtf8(source.data() + lineStart, qsizetype(offset - lineStart)).size();
    const auto line = QString::fromUtf8(source.data() + lineStart, qsizetype(lineEnd - lineStart));
    auto start = qMax<qsizetype>(0, column - 80);
    if (start < line.size() && line.at(start).isLowSurrogate())
        --start;
    auto nearby = line.mid(start, 160);
    if (!nearby.isEmpty() && nearby.at(nearby.size() - 1).isHighSurrogate())
        nearby.chop(1);
    auto detail = QStringLiteral("语法校验未通过 · %1（语句内第 %2 行，第 %3 列）")
        .arg(QString::fromStdString(diagnostic.message)).arg(position.line).arg(column + 1);
    if (!nearby.trimmed().isEmpty())
        detail += QStringLiteral("\n附近 SQL\n") + nearby;
    return detail;
}

bool usesHighGoSynonymSyntax(std::string_view source) {
    QStringList head;
    for (const auto &token : sql::lex(source, sql::Dialect::PostgreSQL).tokens) {
        if (token.kind == sql::TokenKind::Comment)
            continue;
        if (token.kind != sql::TokenKind::Word || head.size() == 7)
            break;
        head.append(QString::fromLatin1(source.data() + token.begin, qsizetype(token.end - token.begin)).toUpper());
    }
    if (head.value(0) != "CREATE" && head.value(0) != "DROP")
        return false;
    int index = head.value(1) == "OR" && head.value(2) == "REPLACE" ? 3 : 1;
    if (head.value(index) == "EDITIONABLE" || head.value(index) == "NONEDITIONABLE")
        ++index;
    return head.value(index) == "SYNONYM";
}

QString routineDefinitionError(const sc::LanguageOptions &options, sc::NameResolutionContext names,
                               const QString &expected, std::string_view source, AgentPermission permission,
                               sc::ScriptContext *declarations) {
    if (permission != AgentPermission::FullAccess)
        return QStringLiteral("创建函数、存储过程等对象需要当前范围的「完全访问」授权。");
    const auto dialect = names.dialect;
    const auto routine = sc::compileRoutine(dialect, std::string(source), options, declarations, std::move(names));
    if (!routine.ok())
        return routine.diagnostics.empty() ? QStringLiteral("过程定义语法校验未通过。") :
            syntaxError(sc::SourceBuffer(std::string(source)), routine.diagnostics.front());
    const auto &ast = routine.ast;
    if (ast.name.empty() || ast.anonymousBlock || ast.action == sc::RoutineDefinitionAction::Alter || ast.definer ||
        (dialect == sc::Dialect::PostgreSQL && ast.securityDefiner))
        return QStringLiteral("此过程定义的执行方式无法限定在当前授权范围。请在查询页核对后运行。");
    const auto scoped = [&expected](const std::vector<std::string> &name) {
        return name.size() < 2 || (name.size() == 2 && QString::fromStdString(name.front()) == expected);
    };
    const auto scopeError = QStringLiteral("对象超出当前授权范围（%1）。").arg(expected);
    if (!scoped(ast.name))
        return scopeError;
    if ((dialect == sc::Dialect::PostgreSQL || dialect == sc::Dialect::Oracle) && ast.name.size() != 2)
        return QStringLiteral("请使用当前模式限定对象名（%1）。").arg(expected);
    if ((ast.mySqlTrigger && !scoped(ast.mySqlTrigger->header.target)) ||
        (ast.damengTrigger && !scoped(ast.damengTrigger->relation)))
        return scopeError;
    for (const auto &node : routine.model.nodes) {
        if (node.syntax.kind == sc::ProceduralKind::ExecuteDynamic || node.syntax.edbAutonomousPragma ||
            node.syntax.oracleDynamicSql || node.syntax.firebirdDynamicSql)
            return QStringLiteral("过程定义中的动态 SQL 或自治事务无法核对授权范围。请在查询页核对后运行。");
        for (const auto &query : node.code) {
            // The Oracle compiler lowers scalar expressions to SELECT ... FROM SYS.DUAL.
            const auto scopedTable = [&](const auto &table) {
                return scoped(table.name) || (dialect == sc::Dialect::Oracle &&
                    query.kind == sc::StatementKind::Select && table.name.size() == 2 &&
                    table.name[0] == "SYS" && table.name[1] == "DUAL");
            };
            if ((query.target && !scoped(query.target->name)) || !scoped(query.routine) ||
                !std::all_of(query.tables.begin(), query.tables.end(), scopedTable) ||
                std::any_of(query.deleteTargets.begin(), query.deleteTargets.end(),
                                 [&scoped](const auto &name) { return !scoped(name); }))
                return scopeError;
            if (query.kind == sc::StatementKind::PostgresSearchPath || query.kind == sc::StatementKind::UseSchema ||
                query.kind == sc::StatementKind::Role || query.kind == sc::StatementKind::PostgresRole ||
                query.kind == sc::StatementKind::OracleSession || query.kind == sc::StatementKind::PostgresRuntimeSetting)
                return scopeError;
            if (query.ddl) {
                const auto &ddl = *query.ddl;
                if (ddl.object == sc::ObjectKind::Database || ddl.object == sc::ObjectKind::Schema ||
                    ddl.object == sc::ObjectKind::LoadableFunction || !scoped(ddl.name) ||
                    !scoped(ddl.indexedTable) || !scoped(ddl.likeTable) || !std::all_of(ddl.names.begin(), ddl.names.end(), scoped))
                    return scopeError;
            }
        }
    }
    if (declarations)
        if (const auto error = declarations->observe(routine))
            return syntaxError(sc::SourceBuffer(std::string(source)), *error);
    return {};
}

QString proposedStatementError(const ConnectionProfile &profile, const QString &database, const QString &schema,
                              std::string_view source, AgentPermission permission, sc::ScriptContext *declarations,
                              std::unique_ptr<sc::Compilation> &parsed) {
    const auto driver = profile.driver;
    const auto versions = compilerServerVersions(profile);
    auto dialect = compilerProfileFor(driver, versions);
    if (!dialect)
        return QStringLiteral("当前 SQL 方言不支持在 AI 对话中执行。");
    if (agentUsesPostgresSql(driver)) {
        const auto tokens = sql::lex(source, sql::Dialect::PostgreSQL).tokens;
        const auto first = std::find_if(tokens.cbegin(), tokens.cend(), [](const auto &token) {
            return token.kind != sql::TokenKind::Comment;
        });
        if (first != tokens.cend() && first->kind == sql::TokenKind::Word &&
            QString::fromLatin1(source.data() + first->begin, int(first->end - first->begin))
                .compare(QStringLiteral("DO"), Qt::CaseInsensitive) == 0)
            return QStringLiteral("DO 匿名块可在运行时生成 SQL，AI 无法逐条核对目标范围。请打开 SQL 草稿，在查询页确认后运行。");
    }
    const auto expected = agentUsesPostgresSql(driver) ? (schema.isEmpty() ? QString("public") : schema) :
                          driver == DatabaseKind::SQLite ? QString("main") : database;
    const auto scopeError = QStringLiteral("对象超出当前授权范围（%1）。").arg(expected);
    if (driver == DatabaseKind::HighGo && !agentPostgresUserSchema(driver, expected))
        return scopeError;
    if (driver == DatabaseKind::HighGo && usesHighGoSynonymSyntax(source)) {
        dialect = sql::compiler::DialectProfile{sql::compiler::Dialect::Oracle};
        declarations = nullptr;
    }
    sql::compiler::LanguageOptions options;
    options.extension = dialect->extension;
    options.setServerVersions(versions);
    sc::NameResolutionContext names{database.toStdString(), schema.toStdString(), dialect->dialect};
    if (declarations) {
        names.schema = expected.toStdString();
        names = declarations->namesAtStatement(std::move(names));
    }
    const auto script = scriptDialect(driver);
    if (driver != DatabaseKind::SQLite && sql::isCompoundDefinition(source, script) &&
        !sql::isCreateTrigger(source, script) && !sql::isPackageSpecification(source, sql::Dialect::Oracle))
        return routineDefinitionError(options, std::move(names), expected, source, permission, declarations);

    parsed = sc::compile(dialect->dialect, std::string(source), options, declarations, std::move(names));
    if (!parsed->syntaxValid || parsed->statements.size() != 1) {
        if (parsed->diagnostics.empty())
            return QStringLiteral("语法校验未通过。");
        return syntaxError(parsed->source, parsed->diagnostics.front());
    }
    const auto &statement = parsed->statements.front();
    auto type = QString::fromLatin1(sql::compiler::statementKindName(statement.kind)).toUpper();
    if (statement.ddl)
        type += ' ' + QString::fromLatin1(sql::compiler::objectKindName(statement.ddl->object)).toUpper();
    type.replace('_', ' ');
    const auto unsupported = QStringLiteral("此语句类型暂不支持在 AI 对话中执行（%1）。").arg(type);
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
    using Object = sql::compiler::ObjectKind;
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
        return scopeError;
    for (std::size_t id = 1; id <= parsed->ast.queryCount(); ++id)
        if (!checkTables(parsed->ast.query(sql::compiler::QueryId(id))))
            return scopeError;
    if (permission == AgentPermission::DataWrite) {
        const auto writeError = QStringLiteral("「数据读写」仅允许受支持的插入和带有效筛选的更新或删除。");
        if (!statement.target)
            return writeError;
        if (statement.kind == Kind::Insert)
            return {};
        if ((statement.kind != Kind::Update && statement.kind != Kind::Delete) || !statement.where)
            return writeError;
        const auto findings = inspectQuerySafety(driver, QString::fromUtf8(source.data(), qsizetype(source.size())), {});
        const bool safe = !findings.isEmpty() && std::all_of(findings.cbegin(), findings.cend(), [](const auto &finding) {
            return !finding.syntaxError && finding.risk == QueryRisk::None;
        });
        return safe ? QString{} : writeError;
    }
    if (statement.trigger && permission == AgentPermission::FullAccess) {
        const auto &trigger = *statement.trigger;
        if (trigger.temporary || trigger.definer)
            return unsupported;
        return qualified(trigger.name) && qualified(trigger.target) &&
               (!trigger.postgres || (qualified(trigger.postgres->function) &&
                                       qualified(trigger.postgres->referencedTable))) ? QString{} : scopeError;
    }
    if (statement.package) {
        const auto &package = *statement.package;
        if (package.auth == sql::compiler::PackageAuth::Definer)
            return unsupported;
        return package.name.size() == 2 && qualified(package.name) ? QString{} : scopeError;
    }
    if (statement.oracleSynonym) {
        const auto &synonym = *statement.oracleSynonym;
        using Action = sql::compiler::OracleSynonymAction;
        if (synonym.publicSynonym || !synonym.databaseLink.empty() ||
            (synonym.action != Action::Create && synonym.action != Action::Drop))
            return unsupported;
        return synonym.name.size() == 2 && qualified(synonym.name) && qualified(synonym.target) ? QString{} : scopeError;
    }
    if (statement.rowPolicy) {
        const auto action = statement.rowPolicy->action;
        return (action == sql::compiler::RowPolicyAction::Create || action == sql::compiler::RowPolicyAction::Drop) &&
            statement.target ? QString{} : unsupported;
    }
    if (statement.postgresStatistics) {
        const auto &statistics = *statement.postgresStatistics;
        using Action = sql::compiler::PostgresStatisticsAction;
        if (statistics.action != Action::Create && statistics.action != Action::Drop)
            return unsupported;
        return !statistics.names.empty() && std::all_of(statistics.names.begin(), statistics.names.end(), qualified)
            ? QString{} : scopeError;
    }
    const auto scopedPostgresDdl = [&](const sql::compiler::QualifiedName &name) -> QString {
        if (!agentUsesPostgresSql(driver) || permission != AgentPermission::FullAccess)
            return unsupported;
        if (!agentPostgresUserSchema(driver, expected) || !qualified(name))
            return scopeError;
        if (name.size() != 2)
            return QStringLiteral("请使用当前模式限定对象名（%1）。").arg(expected);
        return {};
    };
    switch (statement.kind) {
    case Kind::Insert:
    case Kind::Update:
    case Kind::Delete:
    case Kind::Merge:
        return statement.target ? QString{} : unsupported;
    case Kind::Comment:
        if (!statement.ddl)
            return unsupported;
        switch (statement.ddl->object) {
        case Object::Table:
        case Object::Column:
        case Object::View:
        case Object::MaterializedView:
        case Object::Index:
        case Object::Sequence:
            return scopedPostgresDdl(statement.ddl->name);
        default:
            return unsupported;
        }
    case Kind::Create:
    case Kind::Alter:
    case Kind::Drop:
    case Kind::Truncate:
    case Kind::Rename: {
        if (!statement.ddl)
            return unsupported;
        const auto &ddl = *statement.ddl;
        const bool createOrDrop = statement.kind == Kind::Create || statement.kind == Kind::Drop;
        if (ddl.object == Object::MaterializedView && agentUsesPostgresSql(driver) && statement.kind == Kind::Create)
            return scopedPostgresDdl(ddl.name);
        if (ddl.object == Object::Sequence && agentUsesPostgresSql(driver) && statement.kind != Kind::Drop) {
            if ((statement.kind != Kind::Create && statement.kind != Kind::Alter) || ddl.temporary || ddl.unlogged)
                return unsupported;
            if (statement.kind == Kind::Alter) {
                if (ddl.sequenceOptions.empty())
                    return unsupported;
                if (const auto error = scopedPostgresDdl(ddl.name); !error.isEmpty())
                    return error;
            } else if (!qualified(ddl.name)) {
                return scopeError;
            }
            using Expr = sql::compiler::ExprKind;
            for (const auto &[option, value] : ddl.sequenceOptions) {
                if (!value)
                    continue;
                const auto &expression = parsed->ast.expression(value);
                const bool signedNumber = expression.kind == Expr::Unary &&
                    (expression.value == "+" || expression.value == "-") && expression.operands.size() == 1 &&
                    parsed->ast.expression(expression.operands.front()).kind == Expr::Number;
                if (expression.kind != Expr::Number && !signedNumber)
                    return QStringLiteral("序列选项必须使用数字常量。");
            }
            return {};
        }
        if (ddl.object == Object::Schema && createOrDrop && agentUsesPostgresSql(driver)) {
            if (ddl.postgresNamespace && (ddl.postgresNamespace->owner || !ddl.postgresNamespace->elements.empty()))
                return unsupported;
            const auto current = [&parsed, &dialect, &expected](const auto &name) {
                return name.size() == 1 && QString::fromStdString(sql::compiler::canonicalIdentifier(dialect->dialect,
                    parsed->ast.identifier(name.front().identifier), name.front().quoted)) == expected;
            };
            return agentPostgresUserSchema(driver, expected) && current(ddl.name) &&
                std::all_of(ddl.names.begin(), ddl.names.end(), current) ? QString{} : scopeError;
        }
        const bool scopedObject = ddl.object == Object::Sequence || ddl.object == Object::MaterializedView ||
            ddl.object == Object::Function || ddl.object == Object::Procedure || ddl.object == Object::Routine ||
            ddl.object == Object::Macro || ddl.object == Object::Type;
        if (ddl.object != Object::Table && ddl.object != Object::View && ddl.object != Object::Index &&
            !(createOrDrop && scopedObject))
            return unsupported;
        if (!qualified(ddl.name) || !qualified(ddl.indexedTable) || !qualified(ddl.likeTable))
            return scopeError;
        for (const auto &name : ddl.names)
            if (!qualified(name))
                return scopeError;
        for (const auto &pair : ddl.renames)
            if (!qualified(pair.first) || !qualified(pair.second))
                return scopeError;
        for (const auto &constraint : ddl.constraints)
            if (!qualified(constraint.referencedTable))
                return scopeError;
        for (const auto &column : ddl.definitions)
            for (const auto &constraint : column.constraints)
                if (!qualified(constraint.referencedTable))
                    return scopeError;
        return {};
    }
    default:
        return unsupported;
    }
}

struct ScriptCheck {
    int statements = 0;
    QString error;
};

ScriptCheck proposedScript(const QString &workspace, const QJsonObject &policy, const ConnectionProfile &profile,
                           const QString &database, const QString &schema, const QString &text,
                           const AiAssistantPreferences &preferences) {
    const auto permission = agentReviewPermission(policy, profile, database);
    if (permission == AgentPermission::Disabled || agentIsProtectedConnection(profile, workspace))
        return {0, QStringLiteral("当前连接或数据库缺少执行授权。")};
    if (schema.size() > 256 ||
        (profile.driver == DatabaseKind::SQLite && !agentSqlSchemaMatches(profile.driver, {}, schema)))
        return {0, QStringLiteral("当前模式不在支持的授权范围内。")};
    if (text.contains(QChar::Null))
        return {0, QStringLiteral("SQL 脚本包含无效字符。")};
    const auto scriptBytes = std::size_t(preferences.sqlByteLimit);
    const auto source = text.toUtf8().toStdString();
    if (source.size() > scriptBytes)
        return {0, QStringLiteral("SQL 脚本超过 %1 字节上限。").arg(preferences.sqlByteLimit)};
    const auto dialect = scriptDialect(profile.driver);
    try {
        const auto spans = sql::splitStatements(source, dialect, {scriptBytes, std::size_t(agentReviewStatementLimit(permission, preferences.sqlStatementLimit))});
        if (spans.empty())
            return {0, QStringLiteral("脚本中没有可执行的 SQL 语句。")};
        std::optional<sc::ScriptContext> declarations;
        if (agentUsesPostgresSql(profile.driver))
            declarations.emplace(sc::Dialect::PostgreSQL, nullptr, sc::NameResolutionContext{
                database.toStdString(), (schema.isEmpty() ? QStringLiteral("public") : schema).toStdString(),
                sc::Dialect::PostgreSQL});
        int number = 0;
        for (const auto &span : spans) {
            ++number;
            std::unique_ptr<sc::Compilation> parsed;
            auto error = proposedStatementError(profile, database, schema,
                sql::statementSource(source, span, dialect), permission, declarations ? &*declarations : nullptr, parsed);
            if (error.isEmpty() && declarations && parsed && parsed->dialect == sc::Dialect::PostgreSQL && parsed->ok())
                for (const auto root : parsed->model.roots)
                    if (const auto diagnostic = declarations->observe(parsed->model, root)) {
                        error = syntaxError(parsed->source, *diagnostic);
                        break;
                    }
            if (!error.isEmpty())
                return {0, QStringLiteral("第 %1 条 SQL · %2").arg(number).arg(error)};
        }
        return {number, {}};
    } catch (const std::exception &error) {
        return {0, QString::fromUtf8(error.what())};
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

QJsonObject proposalTool(const QString &workspace) {
    const auto preferences = loadAiAssistantPreferences(workspace);
    return definition("quesail_propose_sql", QStringLiteral(
        "Submit one SQL approval request in Quesail. Data Write accepts bounded DML. Full Access also accepts "
        "supported CREATE and DROP statements for scoped tables, views, materialized views, indexes, sequences, "
        "triggers, functions, procedures and other recognized dialect objects. Qualify routine and package names "
        "with the selected schema. "
        "On PostgreSQL and HighGo, Full Access also permits schema-qualified "
        "COMMENT ON for tables, columns, views, materialized views, indexes and sequences, CREATE MATERIALIZED VIEW, "
        "and ALTER SEQUENCE with supported constant options in the selected user schema. "
        "Each request accepts up to %1 statements and %2 UTF-8 bytes. "
        "Legacy review grants accept one statement. The user sees the full script before executing it.")
        .arg(preferences.sqlStatementLimit).arg(preferences.sqlByteLimit),
        {{"connection", text("Authorized connection ID", 256)}, {"database", text("Authorized database", 256)},
         {"schema", text("Selected schema", 256)}, {"sql", text("Exact SQL for human review", preferences.sqlByteLimit)},
         {"reason", text("Why this change is requested", 1024)}}, {"connection", "sql"}, false);
}
}

QJsonArray agentReviewTools(const QString &workspace) {
    return {
        proposalTool(workspace),
        definition("quesail_review_status", "Read the status of an earlier SQL review request.",
            {{"id", text("Review ID", 64)}}, {"id"}, true)
    };
}

bool isAgentReviewTool(const QString &name) {
    return name == "quesail_propose_sql" || name == "quesail_review_status";
}

QJsonObject scopedAgentReviewTool(const QString &workspace) {
    auto tool = proposalTool(workspace);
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
    const auto check = proposedScript(workspace, policy, *profile, database, schema, sql,
                                      loadAiAssistantPreferences(workspace));
    if (!check.statements)
        return failure("INVALID_SQL", check.error);
    const auto review = QUuid::createUuid().toString(QUuid::Id128);
    const QJsonObject record{{"id", review}, {"connection", id}, {"identity", agentProfileIdentity(*profile)},
        {"name", profile->name}, {"database", database}, {"schema", schema},
        {"sql", sql}, {"statements", check.statements}, {"reason", arguments.value("reason").toString().left(1024)}, {"state", "pending"},
        {"created", double(QDateTime::currentMSecsSinceEpoch())}};
    bool appended = false;
    mutateWorkspaceSecret(workspace, reviewStore, [&](const QByteArray &old) {
        auto rows = QJsonDocument::fromJson(old).array();
        rows.append(record);
        QByteArray next;
        while (true) {
            next = QJsonDocument(rows).toJson(QJsonDocument::Compact);
            if (rows.size() <= queueLimit && next.size() <= queueBytes)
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
    }, queueBytes);
    if (!appended)
        return failure("REVIEW_QUEUE_FULL", "Resolve pending SQL reviews in Quesail before submitting another.");
    return {QJsonObject{{"id", review}, {"state", "pending"}, {"statements", check.statements}}, {}, {}};
}

QJsonObject authorizeAgentReview(const QString &workspace, const QString &id, const QString &expectedSql, bool approve) {
    if (approve && loadAgentPreferences(workspace).disabledTools.contains("quesail_propose_sql"))
        return {};
    const auto profiles = ProfileStore(workspace).load();
    const auto policy = loadAgentPolicy(workspace);
    // Read the limits before starting the write transaction for the encrypted queue.
    const auto preferences = approve ? loadAiAssistantPreferences(workspace) : AiAssistantPreferences{};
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
                                    record.value("schema").toString(), expectedSql, preferences).statements)
                    return old;
            }
            record.insert("state", approve ? "approved" : "rejected");
            rows.replace(index, record);
            authorized = record;
            return QJsonDocument(rows).toJson(QJsonDocument::Compact);
        }
        return old;
    }, queueBytes);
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
    if (!proposedScript(workspace, policy, profile, database, schema, sql,
                        loadAiAssistantPreferences(workspace)).statements)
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
    return agentDirectSqlError(workspace, sql, profile, database, schema).isEmpty();
}

QString agentDirectSqlError(const QString &workspace, const QString &sql, const ConnectionProfile &profile,
                            const QString &database, const QString &schema) {
    const auto policy = loadAgentPolicy(workspace);
    const auto permission = agentReviewPermission(policy, profile, database);
    if (permission != AgentPermission::DataWrite && permission != AgentPermission::FullAccess)
        return QStringLiteral("当前库缺少「数据读写」或「完全访问」授权。");
    return proposedScript(workspace, policy, profile, database, schema, sql,
                          loadAiAssistantPreferences(workspace)).error;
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
    }, queueBytes);
}
}
