#include "agent_documents.hpp"
#include "agent_sample.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/database.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/redis_commands.hpp"
#include <QJsonDocument>
#include <algorithm>

namespace quesail {
namespace {
AgentToolResult fail(const QString &code, const QString &message) { return {{}, code, message}; }

QJsonObject str(int limit) { return {{"type", "string"}, {"maxLength", limit}}; }

QJsonObject define(const QString &name, const QString &description, QJsonObject properties, QJsonArray required, bool readOnly = true) {
    properties.insert("connection", str(256));
    properties.insert("database", str(256));
    if (readOnly)
        properties.insert("limit", QJsonObject{{"type", "integer"}, {"minimum", 1}, {"maximum", 100}});
    required.prepend("connection");
    return {{"name", name}, {"description", description}, {"annotations", QJsonObject{{"readOnlyHint", readOnly}, {"destructiveHint", !readOnly}}},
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
    return QStringLiteral("{\"%1\":%2%3").arg(name,
        QString::fromUtf8(argument.mid(1, argument.size() - 2)),
        options.isEmpty() ? QStringLiteral("}") : QStringLiteral(",") + QString::fromUtf8(tail.mid(1)));
}
QString redisWriteCommand(const QJsonObject &args, const QString &op) {
    const auto key = textField(args, "key", 512);
    if (key.isEmpty()) return {};
    const auto quoted = quoteRedisArgument(key.toUtf8());
    if (op == "delete")
        return args.contains("value") ? QString{} : "DEL " + quoted;
    const auto value = args.value("value");
    if (op != "set" || !value.isString() || value.toString().size() > 8192 || value.toString().contains(QChar::Null))
        return {};
    return "SET " + quoted + ' ' + quoteRedisArgument(value.toString().toUtf8());
}

QString mongoWriteCommand(const QJsonObject &args, const QString &op, const QString &collection) {
    const bool whole = op == "clear_collection" || op == "create_collection" || op == "drop_collection";
    const auto id = args.value("id");
    const auto fields = args.value("fields").toObject();
    if (whole && (args.contains("id") || args.contains("fields"))) return {};
    if (!whole && !(id.isDouble() || (id.isString() && !textField(args, "id", 512).isEmpty()))) return {};
    const bool writeFields = op == "insert" || op == "update";
    if ((writeFields && (fields.isEmpty() || fields.size() > 32)) || (!writeFields && args.contains("fields")))
        return {};
    for (auto it = fields.constBegin(); it != fields.constEnd(); ++it) {
        const auto &key = it.key();
        const auto value = it.value();
        if (key.isEmpty() || key.size() > 128 || key == "_id" || key.contains('.') || key.contains('$') ||
            key.contains(QChar::Null) || (value.isString() && value.toString().size() > 4096) ||
            !(value.isNull() || value.isBool() || value.isDouble() || value.isString()))
            return {};
    }
    const QJsonObject target{{"_id", id}};
    if (op == "insert") {
        auto row = fields;
        row.insert("_id", id);
        return mongoCommand("insert", collection, {{"documents", QJsonArray{row}}, {"ordered", true}});
    }
    if (op == "update")
        return mongoCommand("update", collection, {{"updates", QJsonArray{QJsonObject{{"q", target},
            {"u", QJsonObject{{"$set", fields}}}, {"multi", false}, {"upsert", false}}}}});
    if (op == "delete" || op == "clear_collection")
        return mongoCommand("delete", collection, {{"deletes", QJsonArray{QJsonObject{
            {"q", whole ? QJsonObject{} : target}, {"limit", whole ? 0 : 1}}}}});
    if (op == "create_collection" || op == "drop_collection")
        return mongoCommand(op == "create_collection" ? "create" : "drop", collection, {});
    return {};
}

}

bool isAgentDocumentTool(const QString &name) {
    return isAgentDocumentWriteTool(name) || QStringList{"quesail_redis_scan", "quesail_redis_read", "quesail_mongo_collections", "quesail_mongo_find"}.contains(name);
}

bool isAgentDocumentWriteTool(const QString &name) {
    return name == "quesail_redis_write" || name == "quesail_mongo_write";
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
                   {"object", "fields"}),
            define("quesail_redis_write", "Set or delete one exact Redis key. Full Access additionally allows clearing the configured logical database.",
                   {{"operation", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"set", "delete", "clear_database"}}}},
                    {"key", str(512)}, {"value", str(8192)}}, {"operation"}, false),
            define("quesail_mongo_write", "Insert, update or delete a single document by exact _id. Full Access also allows creating, clearing or dropping an ordinary collection.",
                   {{"operation", QJsonObject{{"type", "string"}, {"enum", QJsonArray{
                        "insert", "update", "delete", "create_collection", "clear_collection", "drop_collection"}}}},
                    {"object", str(256)}, {"id", QJsonObject{{"type", QJsonArray{"string", "number"}}}},
                    {"fields", QJsonObject{{"type", "object"}}}}, {"operation", "object"}, false)};
}

AgentToolResult runAgentDocumentTool(const QString &workspace, const QString &name, const QJsonObject &arguments,
                                     const Cancellation &external, const ConnectionProfile *runtime, int timeoutSeconds) {
    const bool redis = name.startsWith("quesail_redis_");
    const bool scan = name == "quesail_redis_scan";
    const bool listing = name == "quesail_mongo_collections";
    const bool writing = isAgentDocumentWriteTool(name);
    const auto operation = arguments.value("operation").toString();
    const auto collection = textField(arguments, "object", 256);
    QStringList allowed{"connection", "database"};
    if (writing)
        allowed << "operation" << (redis ? QStringList{"key", "value"} : QStringList{"object", "id", "fields"});
    else
        allowed << "limit";
    if (!writing && redis)
        allowed << (scan ? QStringList{"pattern", "cursor"} : QStringList{"key", "keyBase64"});
    else if (!writing && !listing)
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
    auto database = arguments.value("database").toString(selected->database);
    if (redis) {
        if (database.isEmpty()) database = "0";
        bool numeric = false;
        const int index = database.toInt(&numeric);
        if (!numeric || index < 0 || QString::number(index) != database ||
            (index != 0 && selected->driver == DatabaseKind::Redis && selected->redis.mode == RedisMode::Cluster))
            return fail("DATABASE_OUT_OF_SCOPE", "Choose a valid logical database for the Redis connection.");
    } else if (database.isEmpty() || isSystemMongoDatabase(database)) {
        return fail("DATABASE_OUT_OF_SCOPE", "Use the connection's configured user database.");
    }
    const auto permission = agentDatabasePermission(policy, *selected, database);
    if (permission == AgentPermission::Disabled)
        return fail("DATABASE_OUT_OF_SCOPE", "Choose a database shared by the connection's MCP permissions.");
    if (agentDocumentToolReadsData(name) && !agentAllowsRead(permission))
        return fail("QUERY_NOT_ALLOWED", "An explicit read grant is required for keys and documents.");
    QString command;
    if (writing) {
        const bool highRisk = operation == "clear_database" || operation == "clear_collection" ||
            operation == "create_collection" || operation == "drop_collection";
        if (permission < (highRisk ? AgentPermission::FullAccess : AgentPermission::DataWrite))
            return fail("WRITE_NOT_ALLOWED", "This operation needs a higher effective MCP permission.");
        if (redis) {
            if (operation == "clear_database" && selected->redis.mode == RedisMode::Cluster)
                return fail("OPERATION_UNSUPPORTED", "Cluster-wide clearing is outside the logical database tool.");
            if (operation == "clear_database") {
                if (arguments.contains("key") || arguments.contains("value"))
                    return fail("INVALID_ARGUMENTS", "Clear applies to the configured logical database.");
            } else {
                command = redisWriteCommand(arguments, operation);
            }
        } else {
            if (collection.isEmpty() || collection.startsWith("system.") || collection.contains('$'))
                return fail("INVALID_COLLECTION", "Choose an ordinary MongoDB collection.");
            command = mongoWriteCommand(arguments, operation, collection);
        }
        if (command.isEmpty() && !(redis && operation == "clear_database"))
            return fail("INVALID_ARGUMENTS", "Provide the operation's exact target and required values.");
    }
    const bool runtimeReady = runtime && runtime->id == selected->id &&
        agentProfileIdentity(*runtime) == agentProfileIdentity(*selected);
    if (selected->ssh.enabled && !selected->ssh.jumpIds.isEmpty() && !runtimeReady)
        return fail("SSH_RUNTIME_REQUIRED", "Open the jump-host connection in Quesail's desktop Agent first.");
    if (!runtimeReady && selected->credentialSource != CredentialSource::Passwordless &&
        (selected->credentialSource != CredentialSource::LocalEncrypted || !selected->savePassword))
        return fail("CREDENTIALS_REQUIRED", "Save connection credentials or configure explicit passwordless access in Quesail.");
    auto profile = runtimeReady ? *runtime : *selected;
    profile.database = database;
    profile.advanced.initialSql.clear();
    profile.advanced.connectTimeout = qMin(5, timeoutSeconds);
    profile.advanced.readTimeout = timeoutSeconds;
    profile.advanced.writeTimeout = timeoutSeconds;
    if (writing && (profile.readOnly || profile.ssh.environment == SshEnvironment::Production))
        return fail("WRITE_NOT_ALLOWED", "The active connection is read-only or protected.");
    if (redis && !writing)
        profile.readOnly = true;
    const auto cancel = external ? external : std::make_shared<std::atomic_bool>(false);
    try {
        auto db = connectDatabase(profile);
        if (writing && redis) {
            const QueryLimits limits{1, 4096, 256};
            QueryResult result;
            if (operation == "clear_database") {
                RedisOperationRequest request;
                request.operation = RedisOperation::FlushDatabase;
                request.value = "SYNC";
                result = db->redisOperation(request, limits, cancel, {});
            } else {
                result = db->execute(command, limits, cancel);
            }
            if (result.cancelled || cancel->load())
                return fail("WRITE_OUTCOME_UNKNOWN", "The connection stopped before the write outcome was confirmed. Check the exact target before retrying.");
            if (!result.error.isEmpty())
                return fail("REDIS_WRITE_FAILED", "Redis rejected the operation. Check the target and account permissions.");
            return {agentResultData(result), {}, {}};
        }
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
        if (listed.rows.isEmpty() && operation != "create_collection")
            return fail("INVALID_COLLECTION", "The name did not identify an authorized ordinary collection.");
        if (writing) {
            const auto result = db->execute(command, {1, 4096, 256}, cancel);
            if (result.cancelled || cancel->load())
                return fail("WRITE_OUTCOME_UNKNOWN", "The connection stopped before the write outcome was confirmed. Check the exact target before retrying.");
            if (!result.error.isEmpty())
                return fail("MONGO_WRITE_FAILED", "MongoDB rejected the operation. Check the target and account permissions.");
            auto data = agentResultData(result);
            data.insert("affectedRows", double(result.affectedRows));
            return {data, {}, {}};
        }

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
