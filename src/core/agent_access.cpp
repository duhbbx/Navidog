#include "quesail/agent_access.hpp"
#include "agent_sample.hpp"
#include "quesail/brand_compatibility.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database.hpp"
#include "quesail/local_store.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/profile_store.hpp"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLockFile>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <algorithm>
#include <cmath>
#include <condition_variable>
#include <mutex>
#include <stdexcept>
#include <thread>

static void initAgentResource() { Q_INIT_RESOURCE(quesail_agent); }

namespace quesail {
namespace {
constexpr auto policyKey = "agent-access-v1";
constexpr int maxMetadataRows = 100;
constexpr int maxQueryRows = 200;
constexpr int maxScope = 256;

AgentToolResult failure(const QString &code, const QString &message) {
    return {{}, code, message};
}

QString profileIdentity(const ConnectionProfile &profile) {
    QString scope = profile.database;
    if (profile.driver == DatabaseKind::SQLite)
        scope = QFileInfo(scope).canonicalFilePath();
    QJsonArray parts{metadataIdentity(profile), profile.database, scope,
                     profile.jdbcConnectionUrl, profile.jdbcDriverJar,
                     QJsonArray::fromStringList(profile.ssh.jumpIds),
                     profile.credentialContainer, profile.credentialVariable};
    return QString::fromLatin1(QCryptographicHash::hash(
        QJsonDocument(parts).toJson(QJsonDocument::Compact), QCryptographicHash::Sha256).toHex());
}

class Deadline {
public:
    explicit Deadline(const Cancellation &external)
        : token(external ? external : std::make_shared<std::atomic_bool>(false)), worker_([this] {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!finished_.wait_for(lock, std::chrono::seconds(10), [this] { return done_; }))
            token->store(true);
    }) {}
    ~Deadline() {
        {
            std::lock_guard<std::mutex> lock(mutex_);
            done_ = true;
        }
        finished_.notify_one();
        worker_.join();
    }
    const Cancellation token;

private:
    std::mutex mutex_;
    std::condition_variable finished_;
    bool done_ = false;
    std::thread worker_;
};

bool isRelation(const QString &kind) {
    return kind == "table" || kind == "view" || kind == "materializedView" ||
           kind == "materialized_view" || kind == "foreignTable";
}

bool validText(const QJsonValue &value, int limit, bool optional = false) {
    return (optional && value.isUndefined()) ||
        (value.isString() && value.toString().size() <= limit &&
         (optional || !value.toString().trimmed().isEmpty()) &&
         !value.toString().contains(QChar::Null));
}

bool validLimit(const QJsonValue &value, int cap) {
    return value.isUndefined() ||
           (value.isDouble() && value.toInt(-1) >= 1 && value.toInt(-1) <= cap &&
            value.toInt() == value.toDouble());
}

QJsonValue cellValue(const QVariant &value) {
    if (!value.isValid() || value.isNull())
        return QJsonValue::Null;
    if (value.userType() == QMetaType::QByteArray)
        return QJsonObject{{"base64", QString::fromLatin1(value.toByteArray().toBase64())}};
    if (value.userType() == QMetaType::LongLong || value.userType() == QMetaType::ULongLong)
        return value.toString();  // Lossless across JSON clients, including JavaScript.
    if (value.userType() == QMetaType::Double && !std::isfinite(value.toDouble()))
        return value.toString();
    return QJsonValue::fromVariant(value);
}

bool isProtectedSqliteFile(const ConnectionProfile &profile, const QString &workspace) {
    if (profile.driver != DatabaseKind::SQLite)
        return false;
    const QFileInfo file(profile.database);
    if (!file.isFile() || !file.isAbsolute() || file.canonicalFilePath().isEmpty())
        return true;
    const auto canonical = file.canonicalFilePath();
    return canonical == QFileInfo(workspace).canonicalFilePath() ||
           (file.canonicalPath() == QFileInfo(workspace).canonicalPath() &&
            canonical == QFileInfo(file.dir().filePath(previousProductName().toLower() + ".sqlite")).canonicalFilePath());
}

QJsonObject textProperty(const QString &description, int maximum) {
    return {{"type", "string"}, {"description", description}, {"maxLength", maximum}};
}

QJsonObject integerProperty(int maximum, int fallback) {
    return {{"type", "integer"}, {"minimum", 1}, {"maximum", maximum}, {"default", fallback}};
}

QJsonObject toolDefinition(const QString &name, const QString &description,
                           const QJsonObject &properties, const QJsonArray &required) {
    return {{"name", name}, {"description", description},
            {"annotations", QJsonObject{{"readOnlyHint", true}, {"openWorldHint", true}}},
            {"inputSchema", QJsonObject{{"type", "object"}, {"properties", properties},
                                       {"required", required}, {"additionalProperties", false}}}};
}

QString databaseError(const std::exception &error) {
    const auto message = QString::fromUtf8(error.what());
    if (message.contains(QStringLiteral("凭据")) || message.contains(QStringLiteral("钥匙串")))
        return QStringLiteral("无法打开已保存的连接凭据。请在 Quesail 中测试连接并重新保存凭据。");
    return QStringLiteral("无法访问数据库。请在 Quesail 中测试连接，并检查驱动、数据库权限与初始数据库配置。");
}
}

bool agentSupportsSchema(const ConnectionProfile &p) {
    if (p.http.enabled || p.ssh.enabled)
        return false;
    return (p.driver == DatabaseKind::SQLite && !p.ssh.enabled) ||
           isMySqlFamily(p.driver) || usesUpstreamPostgres(p.driver) ||
           isDistributedPostgres(p.driver) || usesOracleSql(p.driver) ||
           p.driver == DatabaseKind::SQLServer || p.driver == DatabaseKind::Dameng;
}

bool agentSupportsQuery(const ConnectionProfile &p) {
    return agentSupportsSample(p.driver) && agentSupportsSchema(p);
}

QString agentPermissionKey(AgentPermission permission) {
    switch (permission) {
    case AgentPermission::Schema: return "schema";
    case AgentPermission::ReadOnly: return "read-only";
    default: return "disabled";
    }
}

AgentPermission agentPermission(const QJsonObject &policy, const ConnectionProfile &profile) {
    const auto grant = policy.value(profile.id).toObject();
    if (grant.value("identity").toString() != profileIdentity(profile) || !agentSupportsSchema(profile))
        return AgentPermission::Disabled;
    const auto access = grant.value("permission").toString();
    if (access == "schema")
        return AgentPermission::Schema;
    if (access == "read-only" && agentSupportsQuery(profile))
        return AgentPermission::ReadOnly;
    return AgentPermission::Disabled;
}

void setAgentPermission(QJsonObject &policy, const ConnectionProfile &profile, AgentPermission permission) {
    if (permission == AgentPermission::Disabled || !agentSupportsSchema(profile) ||
        (permission == AgentPermission::ReadOnly && !agentSupportsQuery(profile))) {
        policy.remove(profile.id);
        return;
    }
    policy.insert(profile.id, QJsonObject{{"permission", agentPermissionKey(permission)},
                                         {"identity", profileIdentity(profile)}});
}

QJsonObject loadAgentPolicy(const QString &workspace) {
    if (!QFileInfo(workspace).isFile())
        return {};
    const auto bytes = LocalStore(workspace).document(policyKey);
    if (!bytes)
        return {};
    const auto document = QJsonDocument::fromJson(*bytes);
    if (!document.isObject())
        throw std::runtime_error("AI access configuration is invalid. Save the connection permissions again in Quesail.");
    return document.object();
}

void saveAgentPolicy(const QString &workspace, const QJsonObject &policy) {
    LocalStore(workspace).putDocument(policyKey, QJsonDocument(policy).toJson(QJsonDocument::Compact));
}

QString defaultWorkspaceDirectory() {
    const auto current = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    const auto harbor = QDir(QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation))
                            .filePath("Harbor/HarborDB");
    // QStandardPaths uses these names on Windows and Linux as well as macOS.
    const auto appName = QCoreApplication::applicationName();
    const auto organization = QCoreApplication::organizationName();
    QCoreApplication::setApplicationName(previousProductName());
    QCoreApplication::setOrganizationName(previousProductName());
    const auto previous = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    QCoreApplication::setOrganizationName(organization);
    QCoreApplication::setApplicationName(appName);
    if (hasLocalWorkspace(current))
        return current;
    if (hasLocalWorkspace(harbor))
        return harbor;
    return hasLocalWorkspace(previous) ? previous : current;
}

QString agentExecutable() {
#ifdef Q_OS_WIN
    const auto name = QStringLiteral("quesail-cli.exe");
#else
    const auto name = QStringLiteral("quesail-cli");
#endif
    const QDir app(QCoreApplication::applicationDirPath());
    QStringList candidates{app.filePath(name), app.filePath(QStringLiteral("../../../") + name)};
#ifdef Q_OS_LINUX
    if (QFileInfo(app.filePath("../Quesail")).isExecutable())
        candidates.prepend(app.filePath(QStringLiteral("../") + name));
#endif
    for (const auto &candidate : std::as_const(candidates)) {
        const QFileInfo info(candidate);
        if (info.isFile() && info.isExecutable())
            return QDir::cleanPath(info.absoluteFilePath());
    }
    return {};
}

QJsonObject agentClientConfig(const QString &executable, const QString &directory) {
    return {{"mcpServers", QJsonObject{{"quesail", QJsonObject{
        {"command", executable}, {"args", QJsonArray{"--data-dir", QDir::cleanPath(directory), "mcp"}}}}}}};
}

QString agentCodexConfig(const QString &executable, const QString &directory) {
    const auto quoted = QJsonDocument(QJsonArray{executable}).toJson(QJsonDocument::Compact);
    const auto args = QJsonDocument(QJsonArray{"--data-dir", QDir::cleanPath(directory), "mcp"})
                          .toJson(QJsonDocument::Compact);
    return QStringLiteral("[mcp_servers.quesail]\ncommand = %1\nargs = %2\n")
        .arg(QString::fromUtf8(quoted.mid(1, quoted.size() - 2)), QString::fromUtf8(args));
}

QString installAgentSkill(const QString &directory) {
    const QDir root(directory);
    const auto skillDirectory = root.filePath("quesail");
    const auto target = QDir(skillDirectory).filePath("SKILL.md");
    initAgentResource();
    QFile source(":/quesail/agent/SKILL.md");
    if (!source.open(QIODevice::ReadOnly))
        throw std::runtime_error("Bundled Quesail Skill could not be opened.");
    const auto content = source.readAll();
    if (QFileInfo(skillDirectory).isSymLink() || QFileInfo(target).isSymLink() ||
        !QDir().mkpath(skillDirectory))
        throw std::runtime_error("The Quesail Skill directory is unavailable or is a symbolic link.");
    QLockFile lock(QDir(skillDirectory).filePath(".install.lock"));
    if (!lock.tryLock(1500))
        throw std::runtime_error("Another Quesail Skill installation is in progress.");
    QFile existing(target);
    if (existing.exists()) {
        if (existing.open(QIODevice::ReadOnly) && existing.size() == content.size() && existing.readAll() == content)
            return target;
        throw std::runtime_error("The installed Quesail Skill has different content. Move it aside before installing.");
    }
    QSaveFile output(target);
    if (!output.open(QIODevice::WriteOnly) || output.write(content) != content.size() || !output.commit())
        throw std::runtime_error("Could not save the Quesail Skill.");
    return target;
}

QJsonObject AgentToolResult::json() const {
    return *this ? data : QJsonObject{{"error", QJsonObject{{"code", code}, {"message", message}}}};
}

QJsonArray agentToolDefinitions() {
    const auto profile = textProperty("Connection ID returned by quesail_connections", maxScope);
    const auto schema = textProperty("Optional schema filter within the authorized database", maxScope);
    return {
        toolDefinition("quesail_connections", "List connections explicitly shared with local AI tools.", {}, {}),
        toolDefinition("quesail_objects", "List tables and views in the authorized database or connection scope.",
            {{"connection", profile}, {"schema", schema}, {"filter", textProperty("Optional name substring", maxScope)},
             {"limit", integerProperty(maxMetadataRows, 50)}},
            {"connection"}),
        toolDefinition("quesail_describe", "Read columns, comments and known primary keys for an exact table or view.",
            {{"connection", profile}, {"schema", schema},
             {"object", textProperty("Exact table or view name returned by quesail_objects", maxScope)}},
            {"connection", "object"}),
        toolDefinition("quesail_query", "Run one SQLite SELECT or read-only WITH on a connection shared for queries. Results may contain private data.",
            {{"connection", profile}, {"sql", textProperty("Single SQLite SELECT or read-only WITH", 16000)},
             {"limit", integerProperty(maxQueryRows, 50)}}, {"connection", "sql"}),
        toolDefinition("quesail_sample", "Sample selected columns from one ordinary SQLite, PostgreSQL, MySQL or MariaDB table. A read-only grant is required.",
            {{"connection", profile}, {"schema", schema},
             {"object", textProperty("Exact table name returned by quesail_objects", maxScope)},
             {"columns", QJsonObject{{"type", "array"}, {"items", textProperty("Exact column name", maxScope)},
                {"minItems", 1}, {"maxItems", 32}, {"uniqueItems", true}}},
             {"limit", integerProperty(100, 20)}}, {"connection", "object", "columns"})
    };
}

QJsonObject agentMetadataObject(const MetadataObject &object, bool includeColumns) {
    QJsonObject out{{"schema", object.schema}, {"name", object.name}, {"kind", object.kind}};
    if (!object.comments.isEmpty())
        out.insert("comment", object.comments.left(512));
    if (includeColumns) {
        QJsonArray columns;
        for (const auto &column : object.columns) {
            if (column.hidden)
                continue;
            if (columns.size() == 150) {
                out.insert("columnsTruncated", true);
                break;
            }
            QJsonObject entry{{"name", column.name}, {"type", column.type.left(256)}};
            if (!column.comments.isEmpty())
                entry.insert("comment", column.comments.left(512));
            columns.append(entry);
        }
        out.insert("columns", columns);
        out.insert("knownPrimaryKey", QJsonArray::fromStringList(object.primaryKey));
    }
    return out;
}

QJsonObject agentResultData(const QueryResult &result) {
    QJsonArray rows;
    for (const auto &row : result.rows) {
        QJsonArray cells;
        for (const auto &cell : row)
            cells.append(cellValue(cell));
        rows.append(cells);
    }
    return {{"columns", QJsonArray::fromStringList(result.columns)},
            {"rows", rows}, {"truncated", result.truncated}, {"cellTruncated", result.cellTruncated}};
}

AgentToolResult runAgentTool(const QString &workspace, const QString &name, const QJsonObject &args,
                             const Cancellation &cancellation) {
    if (cancellation && cancellation->load())
        return failure("CANCELLED", "The client cancelled the tool request.");
    const bool list = name == "quesail_connections";
    const bool describe = name == "quesail_describe";
    const bool query = name == "quesail_query";
    const bool sample = name == "quesail_sample";
    const bool objects = name == "quesail_objects";
    if (!list && !describe && !query && !sample && !objects)
        return failure("UNKNOWN_TOOL", "Unknown Quesail tool.");
    QStringList allowed;
    if (!list)
        allowed << "connection" << (query ? "sql" : "schema") << (describe ? "object" : "limit");
    if (objects)
        allowed << "filter";
    if (sample)
        allowed << "object" << "columns";
    for (auto it = args.begin(); it != args.end(); ++it)
        if (!allowed.contains(it.key()))
            return failure("INVALID_ARGUMENTS", "The tool received an unrecognized argument.");
    if ((!list && !validText(args.value("connection"), maxScope)) ||
        !validText(args.value("schema"), maxScope, true) ||
        ((describe || sample) && !validText(args.value("object"), maxScope)) ||
        !validText(args.value("filter"), maxScope, true) ||
        (query && !validText(args.value("sql"), 16000)) ||
        !validLimit(args.value("limit"), query ? maxQueryRows : maxMetadataRows))
        return failure("INVALID_ARGUMENTS", "Check required arguments and the tool's input limits.");

    if (sample) {
        const auto columns = args.value("columns").toArray();
        QSet<QString> seen;
        if (columns.isEmpty() || columns.size() > 32)
            return failure("INVALID_COLUMNS", "Choose one to 32 named columns.");
        for (const auto &column : columns) {
            if (!validText(column, maxScope) || seen.contains(column.toString()))
                return failure("INVALID_COLUMNS", "Column names must be distinct and non-empty.");
            seen.insert(column.toString());
        }
    }

    QJsonObject policy;
    QVector<ConnectionProfile> profiles;
    try {
        policy = loadAgentPolicy(workspace);
        if (!policy.isEmpty())
            profiles = ProfileStore(workspace).load();
    } catch (const std::exception &) {
        return failure("POLICY_UNAVAILABLE", "Open Quesail and check this workspace's local AI access configuration.");
    }
    if (list) {
        QJsonArray connections;
        for (const auto &profile : profiles) {
            const auto permission = agentPermission(policy, profile);
            if (permission != AgentPermission::Disabled && !isProtectedSqliteFile(profile, workspace))
                connections.append(QJsonObject{{"id", profile.id}, {"name", profile.name},
                    {"driver", databaseKindKey(profile.driver)}, {"permission", agentPermissionKey(permission)},
                    {"reads", permission != AgentPermission::ReadOnly ? QString("schema") :
                        profile.driver == DatabaseKind::SQLite ? QString("sqlite-query-and-sample") : QString("table-sample")}});
        }
        return {QJsonObject{{"connections", connections}}, {}, {}};
    }

    const auto id = args.value("connection").toString();
    const auto selected = std::find_if(profiles.cbegin(), profiles.cend(), [&](const auto &p) { return p.id == id; });
    if (selected == profiles.cend() || agentPermission(policy, *selected) == AgentPermission::Disabled ||
        isProtectedSqliteFile(*selected, workspace))
        return failure("ACCESS_DENIED", "Share this connection in Quesail under AI Assistant → Local tools.");
    if ((query || sample) && agentPermission(policy, *selected) != AgentPermission::ReadOnly)
        return failure("QUERY_NOT_ALLOWED", "This connection is shared for schema inspection only.");
    if (query && selected->driver != DatabaseKind::SQLite)
        return failure("QUERY_UNSUPPORTED", "Raw SQL is available for SQLite. Use quesail_sample to read selected columns of this database.");
    if (selected->driver != DatabaseKind::SQLite &&
        (selected->credentialSource == CredentialSource::Prompt ||
         selected->credentialSource == CredentialSource::SystemStore ||
         selected->credentialSource == CredentialSource::LocalDocker ||
         (selected->credentialSource == CredentialSource::LocalEncrypted && !selected->savePassword)))
        return failure("CREDENTIALS_REQUIRED", "This connection uses a session-only password. Save encrypted credentials or configure passwordless authentication in Quesail.");

    auto profile = *selected;
    profile.advanced.initialSql.clear();
    profile.advanced.connectTimeout = std::clamp(profile.advanced.connectTimeout, 1, 5);
    profile.advanced.readTimeout = 10;
    profile.advanced.writeTimeout = 10;
    if (sample)
        profile.readOnly = true;
    if (profile.driver == DatabaseKind::SQLite) {
        profile.readOnly = true;
        profile.database = QFileInfo(profile.database).canonicalFilePath();
    } else if ((isMySqlFamily(profile.driver) || usesUpstreamPostgres(profile.driver) ||
                isDistributedPostgres(profile.driver) || profile.driver == DatabaseKind::SQLServer) &&
               profile.database.isEmpty()) {
        return failure("DATABASE_REQUIRED", "Set the initial database for this connection in Quesail, then share it again.");
    }

    Deadline deadline(cancellation);
    if (query) {
        try {
            auto db = connectDatabase(profile);
            const auto result = db->executeAgentRead(args.value("sql").toString(),
                {args.value("limit").toInt(50), 128 * 1024, 4096}, deadline.token);
            if (result.cancelled || deadline.token->load())
                return failure("TIMEOUT", "The read-only query exceeded its time limit.");
            if (!result.error.isEmpty())
                return failure("QUERY_FAILED", result.error.left(600));
            return {agentResultData(result), {}, {}};
        } catch (const std::exception &error) {
            if (deadline.token->load())
                return failure("TIMEOUT", "The read-only query exceeded its time limit.");
            return failure("QUERY_FAILED", QString::fromUtf8(error.what()).left(600));
        }
    }

    try {
        auto db = connectDatabase(profile);
        if (sample)
            return sampleAgentTable(*db, profile, args, deadline.token);
        const auto schema = args.value("schema").toString();
        const auto filter = args.value("filter").toString();
        const auto snapshot = collectMetadata(*db, profile, schema, deadline.token);
        if (deadline.token->load())
            return failure("TIMEOUT", "Schema inspection exceeded its time limit.");
        const auto limit = args.value("limit").toInt(50);
        const auto objectName = args.value("object").toString();
        const MetadataObject *match = nullptr;
        QJsonArray objects;
        bool truncated = false;
        for (const auto &object : snapshot.objects) {
            if (!isRelation(object.kind) || (!schema.isEmpty() && object.schema != schema) ||
                (!filter.isEmpty() && !object.name.contains(filter, Qt::CaseInsensitive)))
                continue;
            if (describe) {
                if (object.name != objectName)
                    continue;
                if (match)
                    return failure("AMBIGUOUS_OBJECT", "More than one schema has this name. Specify the schema returned by quesail_objects.");
                match = &object;
            } else if (objects.size() < limit) {
                objects.append(agentMetadataObject(object, false));
            } else {
                truncated = true;
                break;
            }
        }
        if (describe) {
            if (!match)
                return failure("OBJECT_NOT_FOUND", "Use quesail_objects to obtain the exact schema and table or view name.");
            auto object = agentMetadataObject(*match, true);
            object.insert("columnsComplete", snapshot.columnsComplete);
            return {object, {}, {}};
        }
        return {QJsonObject{{"objects", objects}, {"truncated", truncated || !snapshot.tablesComplete}}, {}, {}};
    } catch (const std::exception &error) {
        if (deadline.token->load())
            return failure("TIMEOUT", "Database inspection exceeded its time limit.");
        return failure("DATABASE_ERROR", databaseError(error));
    }
}
}
