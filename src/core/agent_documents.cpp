#include "agent_documents.hpp"
#include "agent_sample.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/database.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/profile_store.hpp"
#include <QJsonDocument>
#include <algorithm>

namespace quesail {
namespace {
AgentToolResult fail(const QString &code, const QString &message) { return {{}, code, message}; }

QJsonObject str(int limit) { return {{"type", "string"}, {"maxLength", limit}}; }

QJsonObject define(const QString &name, const QString &description, QJsonObject properties, QJsonArray required) {
    properties.insert("connection", str(256));
    properties.insert("database", str(256));
    properties.insert("limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 100}});
    required.prepend("connection");
    return {{"name", name}, {"description", description}, {"annotations", QJsonObject{{"readOnlyHint", true}}},
            {"inputSchema", QJsonObject{{"type", "object"}, {"properties", properties}, {"required", required},
                                        {"additionalProperties", false}}}};
}

QString textField(const QJsonObject &args, const QString &key, int size) {
    const auto value = args.value(key).toString();
    return value.size() <= size && !value.contains(QChar::Null) ? value : QString();
}

QString mongoCommand(const QString &name, const QJsonValue &value, const QJsonObject &options) {
    // MongoDB reads the command name from the first BSON field.
    const auto argument = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    const auto tail = QJsonDocument(options).toJson(QJsonDocument::Compact);
    return QStringLiteral("{\"%1\":%2,%3").arg(name,
        QString::fromUtf8(argument.mid(1, argument.size() - 2)), QString::fromUtf8(tail.mid(1)));
}
}

bool isAgentDocumentTool(const QString &name) {
    return QStringList{"quesail_redis_scan", "quesail_redis_read", "quesail_mongo_collections", "quesail_mongo_find"}.contains(name);
}

bool agentDocumentToolReadsData(const QString &name) {
    return name != "quesail_mongo_collections";
}

QJsonArray agentDocumentTools() {
    return {define("quesail_redis_scan", "Scan Redis keys in the authorized logical database. Use the returned cursor for another page.",
                   {{"pattern", str(256)}, {"cursor", str(128)}}, {}),
            define("quesail_redis_read", "Read a bounded preview, type and TTL for one Redis key.",
                   {{"key", str(512)}, {"keyBase64", str(1024)}}, {}),
            define("quesail_mongo_collections", "List collections in the authorized MongoDB database.",
                   {}, {}),
            define("quesail_mongo_find", "Read selected fields from one ordinary MongoDB collection with exact scalar equality filters.",
                   {{"object", str(256)}, {"equals", QJsonObject{{"type", "object"}}},
                    {"fields", QJsonObject{{"type", "array"}, {"items", str(128)}, {"minItems", 1}, {"maxItems", 24}}}},
                   {"object", "fields"})};
}

AgentToolResult runAgentDocumentTool(const QString &workspace, const QString &name, const QJsonObject &arguments,
                                     const Cancellation &external, const ConnectionProfile *runtime, int timeoutSeconds) {
    const bool redis = name.startsWith("quesail_redis_");
    const bool scan = name == "quesail_redis_scan";
    const bool listing = name == "quesail_mongo_collections";
    QStringList allowed{"connection", "database", "limit"};
    if (redis)
        allowed << (scan ? QStringList{"pattern", "cursor"} : QStringList{"key", "keyBase64"});
    else if (!listing)
        allowed << "object" << "equals" << "fields";
    for (auto it = arguments.constBegin(); it != arguments.constEnd(); ++it)
        if (!allowed.contains(it.key()))
            return fail("INVALID_ARGUMENTS", "This document tool does not support one of the supplied options.");
    const int rowLimit = arguments.value("limit").toInt(30);
    if (rowLimit < 1 || rowLimit > 100)
        return fail("INVALID_ARGUMENTS", "Use a row limit between 1 and 100.");
    const auto id = textField(arguments, "connection", 256);
    if (id.isEmpty())
        return fail("INVALID_ARGUMENTS", "Choose a connection from quesail_connections.");
    const auto policy = loadAgentPolicy(workspace);
    if (policy.isEmpty())
        return fail("ACCESS_DENIED", "Authorize the database connection in Quesail.");
    const auto profiles = ProfileStore(workspace).load();
    const auto selected = std::find_if(profiles.cbegin(), profiles.cend(), [&id](const auto &profile) {
        return profile.id == id;
    });
    if (selected == profiles.cend() || agentPermission(policy, *selected) == AgentPermission::Disabled ||
        (redis ? !isRedisFamily(selected->driver) : !isMongoFamily(selected->driver)))
        return fail("ACCESS_DENIED", "The workspace did not authorize this database connection.");
    if (agentDocumentToolReadsData(name) && agentPermission(policy, *selected) != AgentPermission::ReadOnly)
        return fail("QUERY_NOT_ALLOWED", "An explicit read grant is required for keys and documents.");
    const auto database = arguments.value("database").toString(selected->database);
    if (database != selected->database || (!redis && (database.isEmpty() || isSystemMongoDatabase(database))))
        return fail("DATABASE_OUT_OF_SCOPE", "Use the connection's configured user database.");
    const bool runtimeReady = runtime && runtime->id == selected->id &&
        agentProfileIdentity(*runtime) == agentProfileIdentity(*selected);
    if (selected->ssh.enabled && !selected->ssh.jumpIds.isEmpty() && !runtimeReady)
        return fail("SSH_RUNTIME_REQUIRED", "Open the jump-host connection in Quesail's desktop Agent first.");
    if (!runtimeReady && selected->credentialSource != CredentialSource::Passwordless &&
        (selected->credentialSource != CredentialSource::LocalEncrypted || !selected->savePassword))
        return fail("CREDENTIALS_REQUIRED", "Save connection credentials or configure explicit passwordless access in Quesail.");
    auto profile = runtimeReady ? *runtime : *selected;
    profile.advanced.initialSql.clear();
    profile.advanced.connectTimeout = qMin(5, timeoutSeconds);
    profile.advanced.readTimeout = timeoutSeconds;
    profile.advanced.writeTimeout = timeoutSeconds;
    // MongoDB authorizes individual commands with database roles. This path only issues reads.
    profile.readOnly = redis;
    const auto cancel = external ? external : std::make_shared<std::atomic_bool>(false);
    try {
        auto db = connectDatabase(profile);
        if (redis) {
            QueryResult result;
            if (scan) {
                RedisScanRequest request;
                request.cursor = arguments.value("cursor").toString("0").toLatin1();
                request.pattern = textField(arguments, "pattern", 256).toUtf8();
                request.includeMetadata = true;
                result = db->redisScan(request, {rowLimit, 128 * 1024, 4096}, cancel);
            } else {
                auto key = textField(arguments, "key", 512).toUtf8();
                const auto encoded = textField(arguments, "keyBase64", 1024).toLatin1();
                if (!encoded.isEmpty() && key.isEmpty())
                    key = QByteArray::fromBase64(encoded, QByteArray::AbortOnBase64DecodingErrors);
                if (key.isEmpty() || (!encoded.isEmpty() && arguments.contains("key")))
                    return fail("INVALID_KEY", "Supply either a key or its exact base64 representation.");
                RedisValuePage page;
                page.stringPreviewBytes = 4096;
                result = db->redisPreview(key, {rowLimit, 128 * 1024, 4096}, cancel, page);
            }
            if (result.cancelled || !result.error.isEmpty())
                return fail("REDIS_READ_FAILED", "Redis read failed. Check the key, cursor and permissions.");
            auto data = agentResultData(result);
            data.insert("nextCursor", QString::fromLatin1(result.redisNextCursor));
            if (!result.redisType.isEmpty())
                data.insert("type", result.redisType);
            if (result.redisTtlMs)
                data.insert("ttlMs", double(*result.redisTtlMs));
            return {data, {}, {}};
        }

        const auto collection = textField(arguments, "object", 256);
        QJsonObject options{{"nameOnly", true}, {"maxTimeMS", timeoutSeconds * 1000}};
        if (!listing) {
            if (collection.isEmpty() || collection.startsWith("system.") || collection.contains('$'))
                return fail("INVALID_COLLECTION", "Choose an ordinary MongoDB collection.");
            options.insert("filter", QJsonObject{{"name", collection}, {"type", "collection"}});
        }
        const auto listed = db->execute(mongoCommand("listCollections", 1, options),
                                        {rowLimit, 128 * 1024, 4096}, cancel);
        if (listed.cancelled || !listed.error.isEmpty())
            return fail("MONGO_READ_FAILED", "MongoDB could not read the collection catalog.");
        if (listing)
            return {agentResultData(listed), {}, {}};
        if (listed.rows.isEmpty())
            return fail("INVALID_COLLECTION", "The name did not identify an authorized ordinary collection.");

        const auto equals = arguments.value("equals").toObject();
        const auto fields = arguments.value("fields").toArray();
        if (fields.isEmpty() || fields.size() > 24 || equals.size() > 16)
            return fail("INVALID_FILTER", "Specify one to 24 field names and at most 16 scalar equality filters.");
        QJsonObject projection{{"_id", 0}};
        const auto valid = [](const QString &field) { return !field.isEmpty() && field.size() <= 128 &&
            !field.contains('$') && !field.contains(QChar::Null); };
        for (const auto &field : fields) {
            if (!valid(field.toString()))
                return fail("INVALID_FIELD", "Select exact MongoDB document field names.");
            projection.insert(field.toString(), 1);
        }
        for (auto it = equals.constBegin(); it != equals.constEnd(); ++it)
            if (!valid(it.key()) || it.value().isObject() || it.value().isArray() ||
                (it.value().isString() && it.value().toString().size() > 1024))
                return fail("INVALID_FILTER", "Only scalar equality filters are supported.");
        const QJsonObject find{{"projection", projection}, {"filter", equals},
            {"limit", rowLimit + 1}, {"batchSize", rowLimit + 1}, {"singleBatch", true}, {"maxTimeMS", timeoutSeconds * 1000}};
        const auto result = db->execute(mongoCommand("find", collection, find),
                                        {rowLimit, 128 * 1024, 4096}, cancel);
        if (result.cancelled || !result.error.isEmpty())
            return fail("MONGO_READ_FAILED", "MongoDB could not read the selected collection fields.");
        return {agentResultData(result), {}, {}};
    } catch (const std::exception &) {
        return fail("DATABASE_ERROR", "Test the saved connection, local drivers and read privileges in Quesail.");
    }
}
}
