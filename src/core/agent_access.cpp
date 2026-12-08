#include "quesail/agent_access.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/ai_profiles.hpp"
#include "quesail/database_sql.hpp"
#include "agent_sample.hpp"
#include "agent_documents.hpp"
#include "quesail/brand_compatibility.hpp"
#include "quesail/catalog.hpp"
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
constexpr auto defaultGrantKey = "$default";
constexpr auto defaultDatabaseScopeKey = "$allDatabases";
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
    Deadline(const Cancellation &external, int seconds)
        : token(external ? external : std::make_shared<std::atomic_bool>(false)), worker_([this, seconds] {
        std::unique_lock<std::mutex> lock(mutex_);
        if (!finished_.wait_for(lock, std::chrono::seconds(seconds), [this] { return done_; }))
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

AgentReadSession::AgentReadSession() = default;
AgentReadSession::~AgentReadSession() = default;

QJsonArray agentSessionTools() {
    return {
        toolDefinition("quesail_open_session", "Open a pinned read-only database snapshot. Use its session ID on queries and close it when finished.",
            {{"connection", textProperty("Authorized connection ID", maxScope)},
             {"database", textProperty("Exact authorized database name", maxScope)},
             {"schema", textProperty("Optional schema binding", maxScope)}}, {"connection"}),
        toolDefinition("quesail_close_session", "Release a read-only database snapshot.",
            {{"session", textProperty("Read-only session ID", maxScope)}}, {"session"})
    };
}

bool agentSupportsSchema(const ConnectionProfile &p) {
    if (p.http.enabled || (p.ssh.enabled && p.driver == DatabaseKind::SQLite))
        return false;
    return p.driver == DatabaseKind::SQLite ||
           isMySqlFamily(p.driver) || usesUpstreamPostgres(p.driver) || agentUsesPostgresSql(p.driver) ||
           isDistributedPostgres(p.driver) || usesOracleSql(p.driver) ||
           p.driver == DatabaseKind::SQLServer || p.driver == DatabaseKind::Dameng ||
           p.driver == DatabaseKind::Db2 || p.driver == DatabaseKind::Kingbase ||
           p.driver == DatabaseKind::GaussDb || p.driver == DatabaseKind::UxDb ||
           p.driver == DatabaseKind::DuckDb ||
           p.driver == DatabaseKind::Firebird || isRedisFamily(p.driver) || isMongoFamily(p.driver);
}

bool agentSupportsQuery(const ConnectionProfile &p) {
    return (agentSupportsSample(p.driver) || isRedisFamily(p.driver) || isMongoFamily(p.driver)) && agentSupportsSchema(p);
}

bool agentSupportsSchemaCatalog(const ConnectionProfile &profile) {
    return agentUsesPostgresSql(profile.driver) && agentSupportsSchema(profile);
}

bool agentSupportsWriteReview(const ConnectionProfile &profile) {
    return agentSupportsSample(profile.driver) && agentSupportsSchema(profile) && !profile.readOnly &&
           profile.ssh.environment != SshEnvironment::Production;
}

bool agentSupportsDataWrite(const ConnectionProfile &profile) {
    return agentSupportsSchema(profile) && !profile.readOnly && profile.ssh.environment != SshEnvironment::Production &&
        (agentSupportsSample(profile.driver) || isRedisFamily(profile.driver) || isMongoFamily(profile.driver));
}

bool agentIsProtectedConnection(const ConnectionProfile &profile, const QString &workspace) {
    return isProtectedSqliteFile(profile, workspace);
}

QString agentPermissionKey(AgentPermission permission) {
    switch (permission) {
    case AgentPermission::Inherit: return "inherit";
    case AgentPermission::Schema: return "schema";
    case AgentPermission::ReadOnly: return "read-only";
    case AgentPermission::DataWrite: return "data-write";
    case AgentPermission::FullAccess: return "full-access";
    default: return "disabled";
    }
}

static AgentPermission permissionFromKey(const QString &key) {
    for (const auto mode : {AgentPermission::Schema, AgentPermission::ReadOnly, AgentPermission::DataWrite, AgentPermission::FullAccess})
        if (agentPermissionKey(mode) == key)
            return mode;
    return AgentPermission::Disabled;
}

bool agentAllowsRead(AgentPermission permission) {
    return permission >= AgentPermission::ReadOnly;
}

AgentPermission agentDefaultPermission(const QJsonObject &policy) {
    return permissionFromKey(policy.value(defaultGrantKey).toString());
}

void setAgentDefaultPermission(QJsonObject &policy, AgentPermission permission) {
    policy.insert(defaultGrantKey, agentPermissionKey(permission));
}

bool agentDefaultAllDatabases(const QJsonObject &policy) {
    return policy.value(defaultDatabaseScopeKey).toBool();
}

void setAgentDefaultAllDatabases(QJsonObject &policy, bool enabled) {
    policy.insert(defaultDatabaseScopeKey, enabled);
}

AgentPermission agentConnectionPermission(const QJsonObject &policy, const ConnectionProfile &profile) {
    if (!policy.contains(profile.id))
        return AgentPermission::Inherit;
    const auto grant = policy.value(profile.id).toObject();
    if (grant.value("identity").toString() != profileIdentity(profile))
        return AgentPermission::Disabled;
    return grant.value("permission") == "inherit" ? AgentPermission::Inherit :
           permissionFromKey(grant.value("permission").toString());
}

AgentConnectionAccess agentConnectionAccess(const QJsonObject &policy, const ConnectionProfile &profile) {
    const auto selected = agentConnectionPermission(policy, profile);
    const auto requested = selected == AgentPermission::Inherit ? agentDefaultPermission(policy) : selected;
    if (!agentSupportsSchema(profile))
        return {selected, requested, AgentPermission::Disabled, AgentAccessLimit::Unsupported};
    if (!agentSupportsQuery(profile))
        return {selected, requested, std::min(requested, AgentPermission::Schema), AgentAccessLimit::SchemaOnly};
    if (!agentSupportsDataWrite(profile)) {
        const auto limit = profile.readOnly ? AgentAccessLimit::ReadOnlyConnection :
            profile.ssh.environment == SshEnvironment::Production ? AgentAccessLimit::Production :
            AgentAccessLimit::ReadOnlyDriver;
        return {selected, requested, std::min(requested, AgentPermission::ReadOnly), limit};
    }
    return {selected, requested, requested, AgentAccessLimit::None};
}

AgentPermission agentPermission(const QJsonObject &policy, const ConnectionProfile &profile) {
    return agentConnectionAccess(policy, profile).effective;
}

QString agentProfileIdentity(const ConnectionProfile &profile) { return profileIdentity(profile); }

bool agentSupportsRemoteSql(DatabaseKind driver) {
    return driver != DatabaseKind::SQLite && agentSupportsSample(driver);
}

bool agentRemoteSqlAllowed(const QJsonObject &policy, const ConnectionProfile &profile) {
    const auto grant = policy.value(profile.id).toObject();
    return agentSupportsRemoteSql(profile.driver) &&
           agentAllowsRead(agentPermission(policy, profile)) &&
           (agentConnectionPermission(policy, profile) == AgentPermission::Inherit ||
            agentPermission(policy, profile) > AgentPermission::ReadOnly || grant.value("remoteSql").toBool());
}

void setAgentRemoteSql(QJsonObject &policy, const ConnectionProfile &profile, bool enabled) {
    if (!agentSupportsRemoteSql(profile.driver) ||
        !agentAllowsRead(agentPermission(policy, profile)))
        return;
    auto grant = policy.value(profile.id).toObject();
    grant.insert("remoteSql", enabled);
    policy.insert(profile.id, grant);
}

bool agentWriteReviewAllowed(const QJsonObject &policy, const ConnectionProfile &profile) {
    const auto permission = agentPermission(policy, profile);
    return agentSupportsWriteReview(profile) && agentAllowsRead(permission) &&
           (permission > AgentPermission::ReadOnly ||
            (agentConnectionPermission(policy, profile) == AgentPermission::ReadOnly &&
             policy.value(profile.id).toObject().value("writeReview").toBool()));
}

AgentPermission agentReviewPermission(const QJsonObject &policy, const ConnectionProfile &profile, const QString &database) {
    if (!agentWriteReviewAllowed(policy, profile))
        return AgentPermission::Disabled;
    const auto permission = agentDatabasePermission(policy, profile, database);
    if (permission == AgentPermission::ReadOnly && agentPermission(policy, profile) > AgentPermission::ReadOnly)
        return AgentPermission::Disabled;
    return agentAllowsRead(permission) ? permission : AgentPermission::Disabled;
}

void setAgentWriteReview(QJsonObject &policy, const ConnectionProfile &profile, bool enabled) {
    if (!agentSupportsSample(profile.driver) || agentPermission(policy, profile) != AgentPermission::ReadOnly)
        return;
    auto grant = policy.value(profile.id).toObject();
    grant.insert("writeReview", enabled && agentSupportsWriteReview(profile));
    policy.insert(profile.id, grant);
}

bool agentSupportsDatabaseScopes(DatabaseKind kind) {
    return isMySqlFamily(kind) || usesUpstreamPostgres(kind) || agentUsesPostgresSql(kind) || isDistributedPostgres(kind) ||
           kind == DatabaseKind::SQLServer || isRedisFamily(kind);
}

QJsonObject agentDatabaseScopes(const QJsonObject &policy, const ConnectionProfile &profile) {
    if (!agentSupportsDatabaseScopes(profile.driver))
        return {};
    const auto grant = policy.value(profile.id).toObject();
    if (!grant.contains("databases") || grant.value("identity").toString() != profileIdentity(profile))
        return {};
    return grant.value("databases").toObject();
}

bool agentAllowsAllDatabases(const QJsonObject &policy, const ConnectionProfile &profile) {
    return agentDefaultAllDatabases(policy) && agentSupportsDatabaseScopes(profile.driver) &&
        !(profile.driver == DatabaseKind::Redis && profile.redis.mode == RedisMode::Cluster) &&
        agentDatabaseScopes(policy, profile).isEmpty();
}

AgentPermission agentDatabasePermission(const QJsonObject &policy, const ConnectionProfile &profile, const QString &database) {
    const auto grant = agentPermission(policy, profile);
    if (grant == AgentPermission::Disabled)
        return grant;
    const auto target = isRedisFamily(profile.driver) && database.isEmpty() ? QStringLiteral("0") : database;
    const auto initial = isRedisFamily(profile.driver) && profile.database.isEmpty() ? QStringLiteral("0") : profile.database;
    const auto configured = agentDatabaseScopes(policy, profile);
    if (configured.isEmpty()) {
        if (target == initial)
            return grant;
        if (!agentAllowsAllDatabases(policy, profile) || !validText(target, maxScope))
            return AgentPermission::Disabled;
        if (isRedisFamily(profile.driver)) {
            bool numeric = false;
            const int index = target.toInt(&numeric);
            if (!numeric || index < 0 || QString::number(index) != target)
                return AgentPermission::Disabled;
        }
        return grant;
    }
    const auto limit = configured.value(target).toString();
    return limit == "inherit" ? grant : std::min(grant, permissionFromKey(limit));
}

void setAgentPermission(QJsonObject &policy, const ConnectionProfile &profile, AgentPermission permission) {
    auto grant = policy.value(profile.id).toObject();
    const auto identity = profileIdentity(profile);
    if (grant.value("identity").toString() != identity || permission == AgentPermission::Disabled)
        grant = {};
    grant.insert("permission", agentPermissionKey(permission));
    grant.insert("identity", identity);
    policy.insert(profile.id, grant);
}

void setAgentDatabaseScopes(QJsonObject &policy, const ConnectionProfile &profile, const QJsonObject &databases) {
    if (!agentSupportsDatabaseScopes(profile.driver) || agentPermission(policy, profile) == AgentPermission::Disabled)
        return;
    auto grant = policy.value(profile.id).toObject();
    QJsonObject validated;
    for (auto it = databases.begin(); it != databases.end() && validated.size() < 64; ++it) {
        if (isRedisFamily(profile.driver)) {
            bool numeric = false;
            const auto index = it.key().toInt(&numeric);
            if (!numeric || index < 0 || QString::number(index) != it.key() ||
                (index != 0 && profile.driver == DatabaseKind::Redis && profile.redis.mode == RedisMode::Cluster))
                continue;
        }
        if (validText(it.key(), maxScope) && (it.value() == "inherit" || permissionFromKey(it.value().toString()) != AgentPermission::Disabled))
            validated.insert(it.key(), it.value());
    }
    if (validated.isEmpty()) {
        if (!grant.contains("databases"))
            return;
        grant.remove("databases");
    } else {
        grant.insert("databases", validated);
        grant.insert("identity", profileIdentity(profile));
        grant.insert("permission", agentPermissionKey(agentConnectionPermission(policy, profile)));
    }
    policy.insert(profile.id, grant);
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

namespace {
QByteArray bundledAgentSkill() {
    initAgentResource();
    QFile builtIn(":/quesail/agent/SKILL.md");
    if (!builtIn.open(QIODevice::ReadOnly))
        throw std::runtime_error("Bundled Quesail Skill could not be opened.");
    return builtIn.readAll();
}

QByteArray skillHash(const QByteArray &bytes) {
    return QCryptographicHash::hash(bytes, QCryptographicHash::Sha256).toHex();
}

QByteArray installedHash(const QString &path) {
    QFile file(path);
    if (QFileInfo(path).isSymLink() || !file.open(QIODevice::ReadOnly) || file.size() > 128 * 1024)
        return {};
    return skillHash(file.readAll());
}

bool managedAgentSkill(const QString &directory, const QByteArray &hash) {
    // The first Quesail release installed the original Skill without a manifest.
    if (hash == "78356328768776662a2818ceed240bbbde735af3082eb27fa077524f5af5dfab")
        return true;
    const auto path = QDir(directory).filePath(".quesail-skill.sha256");
    QFile manifest(path);
    return !hash.isEmpty() && !QFileInfo(path).isSymLink() && manifest.open(QIODevice::ReadOnly) &&
           manifest.size() <= 80 && manifest.readAll().trimmed() == hash;
}

void saveSkillFile(const QString &path, const QByteArray &content) {
    QSaveFile output(path);
    if (QFileInfo(path).isSymLink() || !output.open(QIODevice::WriteOnly) ||
        output.write(content) != content.size() || !output.commit())
        throw std::runtime_error("Could not save the Quesail Skill.");
}
}

QJsonObject agentSkillStatus(const QString &directory) {
    const auto skillDirectory = QDir(directory).filePath("quesail");
    const auto path = QDir(skillDirectory).filePath("SKILL.md");
    const auto current = installedHash(path);
    const auto version = skillHash(bundledAgentSkill());
    const bool installed = !current.isEmpty() && !QFileInfo(skillDirectory).isSymLink();
    return {{"path", path}, {"installed", installed}, {"current", installed && current == version},
            {"managed", installed && (current == version || managedAgentSkill(skillDirectory, current))}};
}

QString installAgentSkill(const QString &directory) {
    const QDir root(directory);
    const auto skillDirectory = root.filePath("quesail");
    const auto target = QDir(skillDirectory).filePath("SKILL.md");
    const auto content = bundledAgentSkill();
    if (QFileInfo(skillDirectory).isSymLink() || QFileInfo(target).isSymLink() ||
        !QDir().mkpath(skillDirectory))
        throw std::runtime_error("The Quesail Skill directory is unavailable or is a symbolic link.");
    QLockFile lock(QDir(skillDirectory).filePath(".install.lock"));
    if (!lock.tryLock(1500))
        throw std::runtime_error("Another Quesail Skill installation is in progress.");
    const auto current = installedHash(target);
    const auto hash = skillHash(content);
    if (QFileInfo::exists(target) && current != hash && !managedAgentSkill(skillDirectory, current))
        throw std::runtime_error("The installed Quesail Skill has local changes. Move it aside before upgrading.");
    if (current != hash)
        saveSkillFile(target, content);
    saveSkillFile(QDir(skillDirectory).filePath(".quesail-skill.sha256"), hash + '\n');
    return target;
}

QJsonObject AgentToolResult::json() const {
    return *this ? data : QJsonObject{{"error", QJsonObject{{"code", code}, {"message", message}}}};
}

QJsonArray agentToolDefinitions() {
    const auto profile = textProperty("Connection ID returned by quesail_connections", maxScope);
    const auto schema = textProperty("Optional schema filter within the authorized database", maxScope);
    const auto database = textProperty("Exact authorized database name. When databaseScope is all, use a database available to the saved connection.", maxScope);
    auto select = agentSelectProperties();
    select.insert("connection", profile);
    select.insert("schema", schema);
    select.insert("database", database);
    select.insert("object", textProperty("Exact base table name returned by quesail_objects", maxScope));
    select.insert("limit", integerProperty(100, 20));
    QJsonArray tools{
        toolDefinition("quesail_connections", "List connections shared with Quesail AI tools and their database scopes. A databaseScope of all includes databases beyond the returned default database.", {}, {}),
        toolDefinition("quesail_schemas", "Inspect PostgreSQL or HighGo schema names and database context via the read-only system catalog. Returns original spelling, including empty schemas. With a schema scope, only case-insensitive matches for that name are listed and currentSchema requires an exact match. Otherwise currentSchema is the connection's default user schema.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"filter", textProperty("Optional literal schema name substring, case-insensitive", maxScope)},
             {"limit", integerProperty(maxMetadataRows, 50)}}, {"connection"}),
        toolDefinition("quesail_objects", "List objects from the authorized schema's metadata. Defaults to tables and views. Use kind to filter to a catalog type such as function or procedure.",
            {{"connection", profile}, {"database", database}, {"schema", schema}, {"filter", textProperty("Optional name substring", maxScope)},
             {"kind", textProperty("Optional exact catalog object kind", 64)},
             {"limit", integerProperty(maxMetadataRows, 50)}},
            {"connection"}),
        toolDefinition("quesail_context", "Get a compact schema context with columns for up to 12 matching tables or views in one database.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"filter", textProperty("Optional object name substring", maxScope)}, {"limit", integerProperty(12, 12)}},
            {"connection"}),
        toolDefinition("quesail_describe", "Read columns, comments and known primary keys for an exact table or view.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"object", textProperty("Exact table or view name returned by quesail_objects", maxScope)}},
            {"connection", "object"}),
        toolDefinition("quesail_table_objects", "List a table's indexes, triggers or constraints using Quesail's database catalog.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"object", textProperty("Exact table or view name returned by quesail_objects", maxScope)},
             {"kind", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"indexes", "triggers", "primaryKeys", "foreignKeys", "uniqueKeys", "checks"}}}},
             {"limit", integerProperty(maxMetadataRows, 50)}}, {"connection", "object", "kind"}),
        toolDefinition("quesail_query", "Run one SQLite SELECT or read-only WITH, or a restricted server SELECT when enabled. Use quesail_schemas for PostgreSQL or HighGo schema names and database context.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"sql", textProperty("One approved read-only SELECT statement", 16000)},
             {"limit", integerProperty(maxQueryRows, 50)}}, {"connection", "sql"}),
        toolDefinition("quesail_sample", "Sample selected columns from one ordinary SQLite, PostgreSQL, HighGo, MySQL, MariaDB or OceanBase MySQL table. A read-only grant is required.",
            {{"connection", profile}, {"database", database}, {"schema", schema},
             {"object", textProperty("Exact table name returned by quesail_objects", maxScope)},
             {"columns", QJsonObject{{"type", "array"}, {"items", textProperty("Exact column name", maxScope)},
                {"minItems", 1}, {"maxItems", 32}, {"uniqueItems", true}}},
             {"limit", integerProperty(100, 20)}}, {"connection", "object", "columns"}),
        toolDefinition("quesail_select", "Filter, sort, group by date, and compute count, sum, average, min or max within one authorized base table. Provide columns or metrics. Dates and filter values are bound parameters.",
            select, {"connection", "object"})
    };
    for (const auto &entry : agentDocumentTools())
        tools.append(entry);
    return tools;
}

QJsonArray scopedAgentToolDefinitions(const AgentScope &scope) {
    QJsonArray definitions;
    if (scope.connection.isEmpty())
        return definitions;
    for (const auto &entry : agentToolDefinitions()) {
        auto definition = entry.toObject();
        if (isAgentDocumentWriteTool(definition.value("name").toString()))
            continue;
        if (definition.value("name") == "quesail_connections") {
            definition.insert("description", "Confirm the database and schema already bound to this conversation. Returns only the current shared connection and its effective permission. Use this before proposing changes.");
            definitions.append(definition);
            continue;
        }
        auto input = definition.value("inputSchema").toObject();
        auto properties = input.value("properties").toObject();
        properties.remove("connection");
        properties.remove("database");
        if (!scope.schema.isEmpty())
            properties.remove("schema");
        input.insert("properties", properties);
        QJsonArray required;
        for (const auto &key : input.value("required").toArray())
            if (key != "connection")
                required.append(key);
        input.insert("required", required);
        definition.insert("inputSchema", input);
        definitions.append(definition);
    }
    return definitions;
}

AgentToolResult runScopedAgentTool(const QString &workspace, const AgentScope &scope, const QString &name,
                                   QJsonObject arguments, const Cancellation &cancellation, AgentReadSession *session, const ConnectionProfile *runtime) {
    if (scope.connection.isEmpty() || isAgentDocumentWriteTool(name))
        return failure("SCOPE_DENIED", "This tool is unavailable in the scoped read session.");
    if (name == "quesail_connections")
        return runAgentTool(workspace, name, arguments, cancellation, nullptr, runtime, &scope);
    if ((arguments.contains("connection") && arguments.value("connection").toString() != scope.connection) ||
        (arguments.contains("database") && arguments.value("database").toString() != scope.database) ||
        (arguments.contains("schema") && !scope.schema.isEmpty() && arguments.value("schema").toString() != scope.schema))
        return failure("SCOPE_DENIED", "The request does not match the conversation's bound database scope.");
    // A query without a schema argument runs against the saved connection scope.
    // The structured select tools qualify their source by the bound schema.
    arguments.insert("connection", scope.connection);
    if (!scope.schema.isEmpty() && !isAgentDocumentTool(name))
        arguments.insert("schema", scope.schema);
    if (!scope.database.isEmpty())
        arguments.insert("database", scope.database);
    return runAgentTool(workspace, name, arguments, cancellation, session, runtime);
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
                             const Cancellation &cancellation, AgentReadSession *session, const ConnectionProfile *runtime,
                             const AgentScope *discoveryScope) {
    if (cancellation && cancellation->load())
        return failure("CANCELLED", "The client cancelled the tool request.");
    AgentPreferences preferences;
    try {
        preferences = loadAgentPreferences(workspace);
        if (preferences.disabledTools.contains(name))
            return failure("TOOL_DISABLED", "This tool is disabled in the workspace MCP permissions.");
    } catch (const std::exception &) {
        return failure("POLICY_UNAVAILABLE", "Quesail could not read the workspace tool policy.");
    }
    if (isAgentDocumentTool(name)) {
        if (session)
            return failure("SESSION_UNSUPPORTED", "This document tool requires an independent connection.");
        Deadline deadline(cancellation, preferences.queryTimeoutSeconds);
        return runAgentDocumentTool(workspace, name, args, deadline.token, runtime, preferences.queryTimeoutSeconds);
    }
    const bool list = name == "quesail_connections";
    const bool schemas = name == "quesail_schemas";
    const bool describe = name == "quesail_describe";
    const bool tableObjects = name == "quesail_table_objects";
    const bool query = name == "quesail_query";
    const bool opening = name == "quesail_open_session" && session && !session->handle;
    const bool structuredSelect = name == "quesail_select";
    const bool sample = name == "quesail_sample" || structuredSelect;
    const bool context = name == "quesail_context";
    const bool objects = name == "quesail_objects" || context;
    if (!list && !schemas && !describe && !tableObjects && !query && !sample && !objects && !opening)
        return failure("UNKNOWN_TOOL", "Unknown Quesail tool.");
    QStringList allowed;
    if (!list)
        allowed << "connection" << "database" << "schema" << (describe ? "object" : "limit");
    if (query)
        allowed << "sql";
    if (objects || schemas)
        allowed << "filter";
    if (name == "quesail_objects")
        allowed << "kind";
    if (tableObjects)
        allowed << "object" << "kind";
    if (sample)
        allowed << "object" << "columns";
    if (structuredSelect)
        allowed << "metrics" << "groupBy" << "where" << "orderBy";
    for (auto it = args.begin(); it != args.end(); ++it)
        if (!allowed.contains(it.key()))
            return failure("INVALID_ARGUMENTS", "The tool received an unrecognized argument.");
    if ((!list && !validText(args.value("connection"), maxScope)) ||
        !validText(args.value("schema"), maxScope, true) ||
        !validText(args.value("database"), 4096, true) ||
        ((describe || tableObjects || sample) && !validText(args.value("object"), maxScope)) ||
        !validText(args.value("kind"), 64, !tableObjects) ||
        !validText(args.value("filter"), maxScope, true) ||
        (query && !validText(args.value("sql"), 16000)) ||
        !validLimit(args.value("limit"), context ? 12 : query ? maxQueryRows : maxMetadataRows))
        return failure("INVALID_ARGUMENTS", "Check required arguments and the tool's input limits.");

    if (sample && !structuredSelect) {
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
            if (discoveryScope && discoveryScope->connection != profile.id)
                continue;
            const auto permission = agentPermission(policy, profile);
            if (permission == AgentPermission::Disabled || isProtectedSqliteFile(profile, workspace))
                continue;
            QJsonArray scopes;
            const auto configured = agentDatabaseScopes(policy, profile);
            const auto allDatabases = agentAllowsAllDatabases(policy, profile);
            auto initialDatabase = profile.database;
            if (isRedisFamily(profile.driver) && initialDatabase.isEmpty()) initialDatabase = "0";
            const auto activeDatabase = discoveryScope && !discoveryScope->database.isEmpty() ? discoveryScope->database : initialDatabase;
            auto currentPermission = permission;
            if (discoveryScope) {
                currentPermission = agentDatabasePermission(policy, profile, activeDatabase);
                if (currentPermission == AgentPermission::Disabled)
                    return failure("DATABASE_OUT_OF_SCOPE", "The active database is outside the shared connection scope.");
            } else if (!configured.isEmpty()) {
                for (auto it = configured.begin(); it != configured.end(); ++it) {
                    const auto effective = agentDatabasePermission(policy, profile, it.key());
                    scopes.append(QJsonObject{{"database", it.key()}, {"permission", agentPermissionKey(effective)}});
                }
            } else if (!initialDatabase.isEmpty() && !isFileDatabase(profile.driver)) {
                scopes.append(QJsonObject{{"database", initialDatabase}, {"permission", agentPermissionKey(permission)}});
            }
            QString reads = "schema";
            if (agentAllowsRead(currentPermission)) {
                if (isRedisFamily(profile.driver)) reads = "redis-keys";
                else if (isMongoFamily(profile.driver)) reads = "mongo-documents";
                else if (profile.driver == DatabaseKind::SQLite) reads = "sqlite-query-and-sample";
                else if (agentRemoteSqlAllowed(policy, profile)) reads = "server-query-and-sample";
                else reads = "table-select";
            }
            const auto displayDatabase = isFileDatabase(profile.driver) ? QFileInfo(activeDatabase).fileName() : activeDatabase;
            if (discoveryScope && !displayDatabase.isEmpty())
                scopes.append(QJsonObject{{"database", displayDatabase}, {"permission", agentPermissionKey(currentPermission)}});
            QJsonObject connection{{"id", profile.id}, {"name", profile.name},
                {"driver", databaseKindKey(profile.driver)}, {"permission", agentPermissionKey(currentPermission)},
                {"databases", scopes}, {"reads", reads}};
            if (!discoveryScope)
                connection.insert("databaseScope", allDatabases ? "all" : configured.isEmpty() ? "initial" : "selected");
            if (discoveryScope) {
                connection.insert("database", displayDatabase);
                connection.insert("schema", discoveryScope->schema);
                const auto review = agentReviewPermission(policy, profile, activeDatabase);
                connection.insert("writeReview", review != AgentPermission::Disabled);
                const auto execution = loadAiAssistantPreferences(workspace);
                connection.insert("maxReviewStatements", agentReviewStatementLimit(review, execution.sqlStatementLimit));
                if (review != AgentPermission::Disabled)
                    connection.insert("maxReviewBytes", execution.sqlByteLimit);
                if (review != AgentPermission::Disabled)
                    connection.insert("reviewPermission", agentPermissionKey(review));
            }
            connections.append(connection);
        }
        if (discoveryScope && connections.isEmpty())
            return failure("ACCESS_DENIED", "The current connection is not shared with AI tools.");
        return {QJsonObject{{"connections", connections}}, {}, {}};
    }

    const auto id = args.value("connection").toString();
    const auto selected = std::find_if(profiles.cbegin(), profiles.cend(), [&](const auto &p) { return p.id == id; });
    if (selected == profiles.cend() || agentPermission(policy, *selected) == AgentPermission::Disabled ||
        isProtectedSqliteFile(*selected, workspace))
        return failure("ACCESS_DENIED", "Share this connection in Quesail under AI Assistant → Local tools.");
    const auto requestedDatabase = args.value("database").toString();
    auto resolvedDatabase = requestedDatabase.isEmpty() ? selected->database : requestedDatabase;
    const auto configuredDatabases = agentDatabaseScopes(policy, *selected);
    if (requestedDatabase.isEmpty() && !configuredDatabases.contains(resolvedDatabase) && configuredDatabases.size() == 1)
        resolvedDatabase = configuredDatabases.keys().front();
    const auto permission = agentDatabasePermission(policy, *selected, resolvedDatabase);
    if (permission == AgentPermission::Disabled)
        return failure("DATABASE_OUT_OF_SCOPE", "Specify a database allowed by this connection's MCP scope.");
    if (schemas && (!agentSupportsSchemaCatalog(*selected) || session))
        return failure("CATALOG_UNSUPPORTED", "Schema catalog inspection requires a PostgreSQL or HighGo connection and runs outside pinned sessions.");
    if ((query || sample || opening || session) && !agentAllowsRead(permission))
        return failure("QUERY_NOT_ALLOWED", "This database scope is shared for schema inspection only.");
    if (opening && !agentSupportsSample(selected->driver))
        return failure("SESSION_UNSUPPORTED", "Read-only sessions are available on SQLite, PostgreSQL, HighGo, MySQL, MariaDB and OceanBase MySQL.");
    const auto requestedSchema = args.value("schema").toString();
    if (session && session->handle &&
        (session->connection != id || session->identity != profileIdentity(*selected) ||
         session->database != resolvedDatabase || (!session->schema.isEmpty() && !query && requestedSchema != session->schema)))
        return failure("SESSION_SCOPE_CHANGED", "The read-only session's original connection, database or schema changed.");
    if (query && selected->driver != DatabaseKind::SQLite && !agentRemoteSqlAllowed(policy, *selected))
        return failure("QUERY_UNSUPPORTED", "Enable restricted remote SELECT in the connection grant, or use quesail_select.");
    if (query && selected->driver == DatabaseKind::SQLite && !requestedSchema.isEmpty() && requestedSchema != "main")
        return failure("SCOPE_DENIED", "SQLite read-only tools only allow the main database.");
    const bool runtimeReady = runtime && runtime->id == selected->id &&
        agentProfileIdentity(*runtime) == agentProfileIdentity(*selected);
    if (selected->ssh.enabled && !selected->ssh.jumpIds.isEmpty() && !runtimeReady)
        return failure("SSH_RUNTIME_REQUIRED", "Open the jump-host connection in Quesail's desktop Agent first.");
    if (selected->driver != DatabaseKind::SQLite && selected->driver != DatabaseKind::DuckDb && !runtimeReady &&
        (selected->credentialSource == CredentialSource::Prompt ||
         selected->credentialSource == CredentialSource::SystemStore ||
         selected->credentialSource == CredentialSource::LocalDocker ||
         (selected->credentialSource == CredentialSource::LocalEncrypted && !selected->savePassword)))
        return failure("CREDENTIALS_REQUIRED", "This connection uses a session-only password. Save encrypted credentials or configure passwordless authentication in Quesail.");

    auto profile = runtimeReady ? *runtime : *selected;
    if (agentSupportsDatabaseScopes(profile.driver))
        profile.database = resolvedDatabase;
    profile.advanced.initialSql.clear();
    profile.advanced.connectTimeout = std::clamp(profile.advanced.connectTimeout, 1, std::min(5, preferences.queryTimeoutSeconds));
    profile.advanced.readTimeout = preferences.queryTimeoutSeconds;
    profile.advanced.writeTimeout = preferences.queryTimeoutSeconds;
    if (sample || opening || query || schemas || profile.driver == DatabaseKind::DuckDb)
        profile.readOnly = true;
    if (profile.driver == DatabaseKind::SQLite) {
        profile.readOnly = true;
        profile.database = QFileInfo(profile.database).canonicalFilePath();
    } else if ((isMySqlFamily(profile.driver) || usesUpstreamPostgres(profile.driver) || agentUsesPostgresSql(profile.driver) ||
                isDistributedPostgres(profile.driver) || profile.driver == DatabaseKind::SQLServer) &&
               profile.database.isEmpty()) {
        return failure("DATABASE_REQUIRED", "Set the initial database for this connection in Quesail, then share it again.");
    }

    Deadline deadline(cancellation, preferences.queryTimeoutSeconds);
    if (opening) {
        try {
            auto db = connectDatabase(profile);
            const bool postgres = agentUsesPostgresSql(profile.driver);
            const bool sqlite = profile.driver == DatabaseKind::SQLite;
            if (profile.driver == DatabaseKind::OceanBase) {
                const auto isolation = db->execute("SET TRANSACTION ISOLATION LEVEL REPEATABLE READ", {}, deadline.token);
                if (isolation.cancelled || !isolation.error.isEmpty())
                    return failure("READ_ONLY_REQUIRED", "Could not set repeatable-read isolation for the OceanBase snapshot.");
            }
            const auto begin = db->execute(postgres ? "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY" :
                sqlite ? "BEGIN" : "START TRANSACTION WITH CONSISTENT SNAPSHOT, READ ONLY", {}, deadline.token);
            if (begin.cancelled || !begin.error.isEmpty())
                return failure("READ_ONLY_REQUIRED", "Could not open a read-only snapshot.");
            if (postgres) {
                const auto scope = db->execute("SET LOCAL search_path = pg_catalog", {}, deadline.token);
                if (scope.cancelled || !scope.error.isEmpty())
                    return failure("READ_ONLY_REQUIRED", "Could not restrict the PostgreSQL snapshot's search path.");
            }
            if (postgres || sqlite) {
                const auto prime = db->execute(postgres ? "SELECT 1 FROM pg_catalog.pg_class LIMIT 1" :
                    "SELECT 1 FROM main.sqlite_schema LIMIT 1", {1, 4096, 128}, deadline.token);
                if (!prime.error.isEmpty() || prime.cancelled)
                    return failure("READ_ONLY_REQUIRED", "Could not read the initial database snapshot.");
            }
            if (deadline.token->load())
                return failure("TIMEOUT", "Opening the read-only snapshot exceeded its time limit.");
            session->connection = id;
            session->identity = profileIdentity(*selected);
            session->database = resolvedDatabase;
            session->schema = requestedSchema;
            session->handle = std::move(db);
            return {QJsonObject{{"state", "read-only snapshot"}}, {}, {}};
        } catch (const std::exception &error) {
            return failure("DATABASE_ERROR", databaseError(error));
        }
    }

    const auto pin = session && session->handle;
    if (query) {
        try {
            const auto sqlText = args.value("sql").toString();
            QStringList statements{sqlText};
            if (preferences.queryStatementLimit > 1) {
                const auto dialect = scriptDialect(profile.driver);
                const auto bytes = sqlText.toUtf8();
                const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
                const auto spans = sql::splitStatements(source, dialect,
                    {64 * 1024, std::size_t(preferences.queryStatementLimit)});
                if (spans.size() > 1) {
                    statements.clear();
                    for (const auto &span : spans) {
                        const auto part = sql::statementSource(source, span, dialect);
                        statements.append(QString::fromUtf8(part.data(), int(part.size())));
                    }
                }
            }
            auto owned = pin ? nullptr : connectDatabase(profile);
            auto *db = pin ? session->handle.get() : owned.get();
            const auto limit = args.value("limit").toInt(50);
            const auto execute = [&](const QString &statement, bool transactionOpen) -> AgentToolResult {
                if (profile.driver != DatabaseKind::SQLite)
                    return queryAgentServer(*db, profile, requestedSchema, statement, limit, deadline.token, transactionOpen);
                const auto result = db->executeAgentRead(statement, {limit, 128 * 1024, 4096}, deadline.token);
                if (result.cancelled || deadline.token->load())
                    return failure("TIMEOUT", "The read-only query exceeded its time limit.");
                if (!result.error.isEmpty())
                    return failure("QUERY_FAILED", result.error.left(600));
                return {agentResultData(result), {}, {}};
            };
            if (statements.size() == 1)
                return execute(statements.front(), pin);
            QJsonArray results;
            for (const auto &statement : statements) {
                if (deadline.token->load())
                    return failure("TIMEOUT", "The read-only query exceeded its time limit.");
                auto result = execute(statement, pin || !results.isEmpty());
                if (!result.code.isEmpty()) {
                    result.message = QStringLiteral("SQL %1 · %2").arg(results.size() + 1).arg(result.message);
                    return result;
                }
                results.append(result.data);
            }
            return {QJsonObject{{"results", results}}, {}, {}};
        } catch (const std::exception &error) {
            if (deadline.token->load())
                return failure("TIMEOUT", "The read-only query exceeded its time limit.");
            return failure("QUERY_FAILED", QString::fromUtf8(error.what()).left(600));
        }
    }

    bool readingObjectCatalog = false;
    try {
        auto owned = pin ? nullptr : connectDatabase(profile);
        auto *db = pin ? session->handle.get() : owned.get();
        if (schemas)
            return readAgentSchemaCatalog(*db, profile.driver, requestedSchema, args.value("filter").toString(),
                                          args.value("limit").toInt(50), deadline.token);
        if (sample)
            return sampleAgentTable(*db, profile, args, deadline.token, pin);
        const auto schema = args.value("schema").toString();
        const auto filter = args.value("filter").toString();
        const auto kind = tableObjects ? QString{} : args.value("kind").toString();
        readingObjectCatalog = true;
        const auto snapshot = collectMetadata(*db, profile, schema, deadline.token);
        if (deadline.token->load())
            return failure("TIMEOUT", "Schema inspection exceeded its time limit.");
        const auto limit = args.value("limit").toInt(context ? 12 : 50);
        int budget = 96000;
        const auto objectName = args.value("object").toString();
        const MetadataObject *match = nullptr;
        QJsonArray objects;
        bool truncated = false;
        for (const auto &object : snapshot.objects) {
            if ((kind.isEmpty() ? !isRelation(object.kind) : object.kind.compare(kind, Qt::CaseInsensitive) != 0) ||
                (!schema.isEmpty() && object.schema != schema) ||
                (!filter.isEmpty() && !object.name.contains(filter, Qt::CaseInsensitive)))
                continue;
            if (describe || tableObjects) {
                if (object.name != objectName)
                    continue;
                if (match)
                    return failure("AMBIGUOUS_OBJECT", "More than one schema has this name. Specify the schema returned by quesail_objects.");
                match = &object;
            } else if (objects.size() < limit) {
                auto item = agentMetadataObject(object, context);
                if (context) {
                    const auto size = QJsonDocument(item).toJson(QJsonDocument::Compact).size();
                    if (size > budget) {
                        truncated = true;
                        break;
                    }
                    budget -= size;
                }
                objects.append(item);
            } else {
                truncated = true;
                break;
            }
        }
        if (describe || tableObjects) {
            if (!match)
                return failure("OBJECT_NOT_FOUND", "Use quesail_objects to obtain the exact schema and table or view name.");
            if (tableObjects) {
                const auto group = args.value("kind").toString();
                if (!QStringList{"indexes", "triggers", "primaryKeys", "foreignKeys", "uniqueKeys", "checks"}.contains(group))
                    return failure("INVALID_ARGUMENTS", "Choose an index, trigger or constraint catalog.");
                CatalogNode table;
                table.kind = match->kind;
                table.name = table.object = match->name;
                table.schema = match->schema;
                table.database = resolvedDatabase;
                const auto folders = loadCatalog(*db, profile, table, deadline.token);
                const auto folder = std::find_if(folders.nodes.cbegin(), folders.nodes.cend(),
                    [&group](const auto &node) { return node.kind == group; });
                if (deadline.token->load() || folders.cancelled)
                    return failure("TIMEOUT", "The catalog read exceeded its time limit.");
                if (!folders.error.isEmpty())
                    return failure("DATABASE_ERROR", folders.error.left(600));
                if (folder == folders.nodes.cend())
                    return failure("CATALOG_UNSUPPORTED", "This driver and object do not expose the requested catalog.");
                const auto entries = loadCatalog(*db, profile, *folder, deadline.token);
                if (deadline.token->load() || entries.cancelled)
                    return failure("TIMEOUT", "The catalog read exceeded its time limit.");
                if (!entries.error.isEmpty())
                    return failure("DATABASE_ERROR", entries.error.left(600));
                for (const auto &entry : entries.nodes) {
                    if (objects.size() >= limit)
                        break;
                    objects.append(QJsonObject{{"name", entry.name.left(256)}, {"kind", entry.kind}, {"detail", entry.detail.left(512)}});
                }
                return {QJsonObject{{"objects", objects}, {"truncated", entries.truncated || entries.nodes.size() > limit}}, {}, {}};
            }
            auto object = agentMetadataObject(*match, true);
            object.insert("columnsComplete", snapshot.columnsComplete);
            return {object, {}, {}};
        }
        return {QJsonObject{{context ? "context" : "objects", objects}, {"truncated",
                    truncated || !snapshot.tablesComplete || (context && !snapshot.columnsComplete)}}, {}, {}};
    } catch (const std::exception &error) {
        if (deadline.token->load())
            return failure("TIMEOUT", "Database inspection exceeded its time limit.");
        if (readingObjectCatalog)
            return failure("CATALOG_ERROR", "数据库连接已建立，对象目录读取失败。");
        return failure("DATABASE_ERROR", databaseError(error));
    }
}
}
