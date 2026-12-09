#include "vector_service_internal.hpp"
#include "../drivers/collector.hpp"
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <cmath>

namespace quesail::vector_service {
namespace {

using native::fail;

enum class ResultShape { Names, Object, Rows, Fields, Mutation };
struct Operation {
    const char* name;
    const char* endpoint;
    QStringList requiredNames, optionalProperties;
    ResultShape shape;
    bool confirm = false;
};

const Operation& milvusOperation(const QString& name) {
    using S = ResultShape;
    static const QVector<Operation> operations{
        {"databases", "databases/list", {}, {}, S::Names},
        {"databaseProperties", "databases/describe", {"dbName"}, {}, S::Object},
        {"createDatabase", "databases/create", {"dbName"}, {"properties"}, S::Mutation},
        {"alterDatabase", "databases/alter_properties", {"dbName"}, {"properties"}, S::Mutation},
        {"dropDatabase", "databases/drop", {"dbName"}, {}, S::Mutation, true},
        {"collections", "collections/list", {}, {}, S::Names},
        {"describe", "collections/describe", {"collectionName"}, {}, S::Object},
        {"fields", "collections/describe", {"collectionName"}, {}, S::Fields},
        {"describeField", "collections/describe", {"collectionName"}, {}, S::Fields},
        {"addField", "collections/fields/add", {"collectionName"}, {"schema"}, S::Mutation},
        {"alterField", "collections/fields/alter_properties", {"collectionName","fieldName"}, {"fieldParams"}, S::Mutation},
        {"collectionStats", "collections/get_stats", {"collectionName"}, {}, S::Object},
        {"loadState", "collections/get_load_state", {"collectionName"}, {"partitionNames"}, S::Object},
        {"createCollection", "collections/create", {"collectionName"},
            {"dimension","idType","autoID","primaryFieldName","vectorFieldName","metricType","schema","indexParams","params","description"}, S::Mutation},
        {"alterCollection", "collections/alter_properties", {"collectionName"}, {"properties"}, S::Mutation},
        {"renameCollection", "collections/rename", {"collectionName","newCollectionName"}, {"newDbName"}, S::Mutation, true},
        {"dropCollection", "collections/drop", {"collectionName"}, {}, S::Mutation, true},
        {"loadCollection", "collections/load", {"collectionName"}, {}, S::Mutation},
        {"releaseCollection", "collections/release", {"collectionName"}, {}, S::Mutation, true},
        {"partitions", "partitions/list", {"collectionName"}, {}, S::Names},
        {"partitionStats", "partitions/get_stats", {"collectionName","partitionName"}, {}, S::Object},
        {"createPartition", "partitions/create", {"collectionName","partitionName"}, {}, S::Mutation},
        {"dropPartition", "partitions/drop", {"collectionName","partitionName"}, {}, S::Mutation, true},
        {"indexes", "indexes/list", {"collectionName"}, {}, S::Names},
        {"describeIndex", "indexes/describe", {"collectionName","indexName"}, {}, S::Rows},
        {"createIndex", "indexes/create", {"collectionName"}, {"indexParams"}, S::Mutation},
        {"alterIndex", "indexes/alter_properties", {"collectionName","indexName"}, {"properties"}, S::Mutation},
        {"dropIndex", "indexes/drop", {"collectionName","indexName"}, {}, S::Mutation, true},
        {"query", "entities/query", {"collectionName"},
            {"filter","outputFields","partitionNames","limit","offset","consistencyLevel","exprParams"}, S::Rows},
        {"get", "entities/get", {"collectionName"}, {"id","outputFields","partitionNames","consistencyLevel"}, S::Rows},
        {"search", "entities/search", {"collectionName"},
            {"data","filter","annsField","outputFields","partitionNames","limit","offset","searchParams","groupingField","consistencyLevel","exprParams"}, S::Rows},
        {"insert", "entities/insert", {"collectionName"}, {"data","partitionName"}, S::Mutation},
        {"upsert", "entities/upsert", {"collectionName"}, {"data","partitionName","partialUpdate"}, S::Mutation, true},
        {"delete", "entities/delete", {"collectionName"}, {"filter","partitionName","exprParams"}, S::Mutation, true},
        {"accountListUsers", "users/list", {}, {}, S::Names},
        {"accountListRoles", "roles/list", {}, {}, S::Names},
        {"accountUser", "users/describe", {"userName"}, {}, S::Names},
        {"accountRole", "roles/describe", {"roleName"}, {"dbName"}, S::Rows},
        {"accountCreateUser", "users/create", {"userName","password"}, {}, S::Mutation},
        {"accountPassword", "users/update_password", {"userName","password","newPassword"}, {}, S::Mutation},
        {"accountDropUser", "users/drop", {"userName"}, {}, S::Mutation},
        {"accountCreateRole", "roles/create", {"roleName"}, {}, S::Mutation},
        {"accountDropRole", "roles/drop", {"roleName"}, {}, S::Mutation},
        {"accountGrantRole", "users/grant_role", {"userName","roleName"}, {}, S::Mutation},
        {"accountRevokeRole", "users/revoke_role", {"userName","roleName"}, {}, S::Mutation},
        {"accountGrantPrivilege", "roles/grant_privilege_v2", {"roleName","dbName","collectionName","privilege"}, {}, S::Mutation},
        {"accountRevokePrivilege", "roles/revoke_privilege_v2", {"roleName","dbName","collectionName","privilege"}, {}, S::Mutation},
    };
    const auto found = std::find_if(operations.cbegin(), operations.cend(), [&](const auto& item) {
        return name == QLatin1String(item.name);
    });
    if (found == operations.cend()) fail("未知的 Milvus 命令。请选择工作区模板中的操作。");
    return *found;
}

QString requiredName(const QJsonValue& value, const QString& field) {
    const auto name = value.toString();
    if (name.trimmed().isEmpty() || name.toUtf8().size() > 1024 || name.contains(QChar(0)))
        fail(field + " 必须是非空名称。");
    return name;
}

int integer(const QJsonValue& value, const QString& field, int minimum, int maximum) {
    const auto number = value.toDouble(-1);
    if (number < minimum || number > maximum || std::floor(number) != number)
        fail(QString("%1 必须是 %2–%3 之间的整数。").arg(field).arg(minimum).arg(maximum));
    return int(number);
}

void checkArray(const QJsonValue& value, const QString& field, int maximum, bool names = false) {
    const auto array = value.toArray();
    if (array.isEmpty() || array.size() > maximum)
        fail(QString("%1 必须是含 1–%2 项的数组。").arg(field).arg(maximum));
    if (names) for (const auto& item : array) requiredName(item, field);
}

void checkEntityData(const QJsonValue& value) {
    if (value.isObject() && !value.toObject().isEmpty()) return;
    checkArray(value, "data", 1000);
    const auto rows = value.toArray();
    for (const auto& row : rows)
        if (!row.isObject() || row.toObject().isEmpty()) fail("data 中的每条记录必须是非空 JSON 对象。");
}

QString confirmation(const QJsonObject& body) {
    QStringList scope{body.value("dbName").toString("default")};
    for (const auto& field : {"collectionName","partitionName","indexName"})
        if (body.contains(field)) scope << body.value(field).toString();
    return scope.join('/');
}

QJsonObject milvusScope(const CatalogNode& node) {
    QJsonObject body;
    if (!node.database.isEmpty()) body["dbName"] = node.database;
    if (!node.object.isEmpty()) body["collectionName"] = node.object;
    return body;
}

bool isInt64Id(const QJsonValue& id) {
#if QT_VERSION < QT_VERSION_CHECK(6,0,0)
    if (id.isDouble() && std::floor(id.toDouble()) == id.toDouble() && std::abs(id.toDouble()) <= 9007199254740991.0)
        return true;
#endif
    const auto type = id.toVariant().userType();
    return type == QMetaType::LongLong || type == QMetaType::Int;
}

void checkId(const QJsonValue& id) {
    if (!isInt64Id(id)) requiredName(id, "id");
}

}

VectorServiceRequest milvusRequest(const ConnectionProfile& profile, const QJsonObject& command, QueryLimits limits) {
    const auto name = command.value("operation").toString();
    const auto& operation = milvusOperation(name);
    const bool writes = operation.shape == ResultShape::Mutation;
    if (writes && profile.readOnly) fail("此 Milvus 连接处于只读模式。");
    auto body = command;
    body.remove("operation");
    const auto enteredConfirmation = body.take("confirm").toString();
    QString selectedField;
    if (name == "describeField") selectedField = requiredName(body.take("fieldName"), "fieldName");
    for (auto field = body.constBegin(); field != body.constEnd(); ++field) {
        const bool isDatabase = field.key() == "dbName" && name != "databases" && !name.startsWith("account");
        if (!isDatabase && !operation.requiredNames.contains(field.key()) && !operation.optionalProperties.contains(field.key()))
            fail(name + " 不支持参数 " + field.key() + "。");
    }
    if (name != "databases" && name != "createDatabase" && !name.startsWith("account") &&
        !body.contains("dbName") && !profile.database.isEmpty())
        body["dbName"] = profile.database;
    if (body.contains("dbName")) requiredName(body.value("dbName"), "dbName");
    for (const auto& field : operation.requiredNames) requiredName(body.value(field), field);
    for (const auto* field : {"partitionName","newDbName","annsField","groupingField","consistencyLevel",
                             "primaryFieldName","vectorFieldName","metricType","idType"})
        if (body.contains(field)) requiredName(body.value(field), QString::fromLatin1(field));
    if (name == "renameCollection" && !body.contains("newDbName"))
        body["newDbName"] = body.value("dbName").toString("default");
    if (operation.confirm) {
        const auto target = confirmation(body);
        if (enteredConfirmation != target) fail("请将 confirm 设置为完整目标 " + target + "。");
    }
    for (const auto* field : {"properties","schema","params","searchParams","fieldParams","exprParams"})
        if (body.contains(field) && !body.value(field).isObject()) fail(QString(field) + " 必须是 JSON 对象。");
    if (body.contains("description") && !body.value("description").isString()) fail("description 必须是字符串。");
    for (const auto* field : {"partialUpdate","autoID"})
        if (body.contains(field) && !body.value(field).isBool()) fail(QString(field) + " 必须是布尔值。");
    for (const auto* field : {"outputFields","partitionNames"})
        if (body.contains(field)) checkArray(body.value(field), QString::fromLatin1(field), 256, true);
    if (body.contains("filter")) {
        const auto filter = body.value("filter");
        if (!filter.isString() || filter.toString().size() > 65536 || filter.toString().contains(QChar(0)))
            fail("filter 必须是有效的 Milvus 条件字符串。");
    }
    if (name == "delete" && body.value("filter").toString().trimmed().isEmpty())
        fail("删除实体必须填写 filter。");
    if ((name == "alterCollection" || name == "alterIndex" || name == "alterDatabase") &&
        body.value("properties").toObject().isEmpty()) fail("修改对象属性必须填写 properties。");
    if (name == "alterField" && body.value("fieldParams").toObject().isEmpty()) fail("修改字段属性必须填写 fieldParams。");
    if (name == "addField") {
        const auto field = body.value("schema").toObject();
        requiredName(field.value("fieldName"), "schema.fieldName");
        requiredName(field.value("dataType"), "schema.dataType");
        if (field.value("nullable") != QJsonValue(true)) fail("新增 Milvus 字段需要设置 nullable 为 true。");
    }
    if (name == "createCollection") {
        if (body.contains("schema")) checkArray(body.value("schema").toObject().value("fields"), "schema.fields", 256);
        else integer(body.value("dimension"), "dimension", 1, 32768);
    }
    if (name == "createIndex" || body.contains("indexParams")) {
        const auto value = body.value("indexParams");
        checkArray(value, "indexParams", 256);
        for (const auto& index : value.toArray()) requiredName(index.toObject().value("fieldName"), "fieldName");
    }
    if (name == "insert" || name == "upsert") {
        checkEntityData(body.value("data"));
        if (body.value("data").isObject()) body["data"] = QJsonArray{body.value("data")};
    }
    if (name == "get") {
        const auto id = body.value("id");
        if (id.isArray()) {
            checkArray(id, "id", 1000);
            for (const auto& item : id.toArray()) checkId(item);
        } else checkId(id);
    }
    if (name == "query" || name == "search") {
        constexpr int maximumWindow = 16384;
        const auto offset = body.contains("offset") ? integer(body.value("offset"), "offset", 0, maximumWindow - 1) : 0;
        const auto limit = body.contains("limit") ? integer(body.value("limit"), "limit", 1, maximumWindow - offset) : qMin(100, maximumWindow - offset);
        body["limit"] = qMin(limit, qBound(1, limits.maxRows, maximumWindow));
        if (name == "query" && !body.contains("filter")) body["filter"] = "";
        if (name == "search") {
            // The REST result is a flat array and cannot reliably label independent searches in a batch.
            const auto queries = body.value("data").toArray();
            if (queries.size() != 1) fail("向量检索需要在 data 中提供一个查询向量。");
            const auto vector = queries.first();
            if ((!vector.isArray() || vector.toArray().isEmpty()) && (!vector.isObject() || vector.toObject().isEmpty()) &&
                (!vector.isString() || vector.toString().isEmpty())) fail("data 中的查询向量不能为空。");
        }
    }
    // Selected field is local presentation metadata. The describe endpoint always returns the full schema.
    return {"POST", QByteArray("/v2/vectordb/") + operation.endpoint, std::move(body),
            {{"Content-Type","application/json"},{"Accept-Type-Allow-Int64","true"}}, name, writes,
            selectedField};
}

QueryResult decodeMilvusResult(const VectorServiceRequest& request, int status, const QByteArray& bytes,
                               QueryLimits limits, const Cancellation& cancel) {
    native::Collector out(limits);
    if (cancel->load()) { out.result.cancelled = true; return std::move(out.result); }
    const auto response = QJsonDocument::fromJson(QT_VERSION < QT_VERSION_CHECK(6,0,0) ?
        preserveWideJsonIntegers(bytes) : bytes).object();
    const auto code = response.value("code");
    if (status < 200 || status >= 300 || !code.isDouble() || code.toInt(-1) != 0) {
        auto message = response.value("message").toString().left(2048);
        if (message.isEmpty()) message = "请求失败或响应格式无效";
        out.result.error = QString("Milvus · HTTP %1 · %2").arg(status).arg(message);
        if (code.isDouble()) out.result.error += QString("（%1）").arg(code.toInt());
        return std::move(out.result);
    }
    const auto data = response.value("data");
    switch (milvusOperation(request.operation).shape) {
    case ResultShape::Names:
        if (!data.isArray()) fail("Milvus 返回了无效的对象名称列表。");
        out.result.columns =QStringList{"名称"};
        out.result.columnTypes =QStringList{"TEXT"};
        for (const auto& name : data.toArray()) {
            if (cancel->load()) { out.result.cancelled = true; break; }
            const auto text = requiredName(name, "名称");
            if (text.size() * int(sizeof(QChar)) > limits.maxCellBytes) {
                out.result.cellTruncated = true;
                if (!out.add({text.left(limits.maxCellBytes / int(sizeof(QChar)))})) break;
            } else if (!out.add({text})) break;
        }
        break;
    case ResultShape::Fields: {
        const auto fields = data.toObject().value("fields");
        if (!fields.isArray()) fail("Milvus 返回了无效的字段定义。");
        if (request.operation == "describeField") {
            for (const auto& field : fields.toArray())
                if (field.toObject().value("name").toString() == request.selectedField)
                    return objectRows({field}, {"name","type","primaryKey"}, limits, cancel);
            fail("Milvus 集合中没有该字段，请刷新目录。");
        }
        return objectRows(fields.toArray(), {"name","type","primaryKey"}, limits, cancel);
    }
    case ResultShape::Rows: {
        if (!data.isArray()) fail("Milvus 返回了无效的结果列表。");
        QStringList fields;
        if (request.operation == "describeIndex") fields << "indexName" << "fieldName" << "indexType" << "metricType";
        if (request.operation == "search") fields << "id" << "distance";
        for (const auto& field : request.body.value("outputFields").toArray())
            if (field.toString() != "*") fields << field.toString();
        auto result=objectRows(data.toArray(),fields,limits,cancel);
        const auto partitions=request.body.value("partitionNames").toArray();
        if (!result.cancelled && !result.cellTruncated && partitions.size()<=1 &&
            QStringList{"get","query","search"}.contains(request.operation)) {
            result.vectorRecordScope={{"database",request.body.value("dbName").toString("default")},
                {"collection",request.body.value("collectionName").toString()},
                {"partition",partitions.at(0).toString()}};
        }
        return result;
    }
    case ResultShape::Object:
        if (!data.isObject()) fail("Milvus 返回了无效的对象属性。");
        {
            QJsonArray properties;
            const auto object = data.toObject();
            for (auto field = object.constBegin(); field != object.constEnd(); ++field)
                properties.append(QJsonObject{{"属性",field.key()},{"值",field.value()}});
            return objectRows(properties, {"属性","值"}, limits, cancel);
        }
    case ResultShape::Mutation:
        if (data.isObject() && !data.toObject().isEmpty()) {
            auto result = objectRows({data}, {}, limits, cancel);
            for (const auto& key : {"insertCount","upsertCount","deleteCount"}) {
                if (data.toObject().contains(key)) {
                    result.affectedRows = data.toObject().value(key).toVariant().toLongLong();
                    break;
                }
            }
            return result;
        }
        out.result.columns =QStringList{"状态"};
        out.result.columnTypes =QStringList{"TEXT"};
        out.add({QString("已接受")});
        break;
    }
    return std::move(out.result);
}

QJsonObject milvusCommand(const CatalogNode& node, bool definition) {
    auto command = milvusScope(node);
    if (node.kind == "vectorDatabases") return {{"operation","databases"}};
    if (node.kind == "vectorDatabase") command["operation"] = definition ? "databaseProperties" : "collections";
    else if (node.kind == "vectorCollections") command["operation"] = "collections";
    else if (node.kind == "vectorFields") command["operation"] = "fields";
    else if (node.kind == "vectorField") {
        command["operation"] = "describeField";
        command["fieldName"] = node.key;
    }
    else if (node.kind == "vectorPartitions") command["operation"] = "partitions";
    else if (node.kind == "vectorIndexes") command["operation"] = "indexes";
    else if (node.kind == "vectorIndex") {
        command["operation"] = "describeIndex";
        command["indexName"] = node.key;
    } else if (node.kind == "vectorCollection" || node.kind == "vectorPartition") {
        if (definition) {
            command["operation"] = node.kind == "vectorPartition" ? "partitionStats" : "describe";
            if (node.kind == "vectorPartition") command["partitionName"] = node.key;
        } else {
            command["operation"] = "query";
            command["filter"] = "";
            command["limit"] = 100;
            command["outputFields"] = QJsonArray{"*"};
            if (node.kind == "vectorPartition") command["partitionNames"] = QJsonArray{node.key};
        }
    } else return {{"operation","info"}};
    return command;
}

QVector<VectorServiceTemplate> milvusTemplates(const CatalogNode& node) {
    QVector<VectorServiceTemplate> templates;
    const auto add = [&](const QString& label, const QString& operation, const QJsonObject& values = {}) {
        auto command = milvusScope(node);
        for (auto field = values.constBegin(); field != values.constEnd(); ++field) command[field.key()] = field.value();
        const auto& spec = milvusOperation(operation);
        if (spec.confirm) command["confirm"] = "";
        command["operation"] = operation;
        templates << VectorServiceTemplate{label, std::move(command), spec.shape == ResultShape::Mutation};
    };
    const auto& kind = node.kind;
    if (kind == "connection" || kind == "vectorDatabases") {
        add("列出数据库", "databases");
        add("新建数据库", "createDatabase", {{"dbName",""}});
    }
    if (kind == "connection" || kind == "vectorDatabase" || kind == "vectorCollections") {
        add("列出集合", "collections");
        add("新建集合", "createCollection", {{"collectionName",""},{"dimension",128}});
    }
    if (kind == "vectorDatabase") {
        add("修改数据库属性", "alterDatabase", {{"properties",QJsonObject{}}});
        if (node.database != "default") add("删除数据库", "dropDatabase");
    }
    if (kind == "vectorCollection" || kind == "vectorPartition") {
        const bool partition = kind == "vectorPartition";
        const auto forRead = partition ? QJsonObject{{"partitionNames",QJsonArray{node.key}}} : QJsonObject{};
        const auto forWrite = partition ? QJsonObject{{"partitionName",node.key}} : QJsonObject{};
        auto search = forRead;
        search["data"] = QJsonArray{QJsonArray{}};
        search["limit"] = 10;
        add("向量相似度搜索", "search", search);
        auto get = forRead;
        get["id"] = QJsonArray{};
        add("按主键查询", "get", get);
        auto entityData = forWrite;
        entityData["data"] = QJsonArray{QJsonObject{}};
        add("插入实体", "insert", entityData);
        add("更新或插入实体", "upsert", entityData);
        auto entityFilter = forWrite;
        entityFilter["filter"] = "";
        add("按条件删除实体", "delete", entityFilter);
        if (partition && node.key != "_default") add("删除分区", "dropPartition", forWrite);
    }
    if (kind == "vectorCollection") {
        add("查看集合统计", "collectionStats");
        add("检查加载状态", "loadState");
        add("加载集合", "loadCollection");
        add("释放集合", "releaseCollection");
        add("修改集合属性", "alterCollection", {{"properties",QJsonObject{}}});
        add("重命名集合", "renameCollection", {{"newCollectionName",""}});
        add("删除集合", "dropCollection");
    }
    if (kind == "vectorCollection" || kind == "vectorPartitions")
        add("新建分区", "createPartition", {{"partitionName",""}});
    if (kind == "vectorCollection" || kind == "vectorFields")
        add("新增可空字段", "addField", {{"schema",QJsonObject{{"fieldName",""},{"dataType","Int64"},{"nullable",true}}}});
    if (kind == "vectorField")
        add("修改字段属性", "alterField", {{"fieldName",node.key},{"fieldParams",QJsonObject{}}});
    if (kind == "vectorCollection" || kind == "vectorIndexes")
        add("新建索引", "createIndex", {{"indexParams",QJsonArray{QJsonObject{
            {"fieldName",""},{"indexName",""},{"metricType","COSINE"},{"params",QJsonObject{{"index_type","AUTOINDEX"}}}
        }}}});
    if (kind == "vectorIndex") {
        add("修改索引属性", "alterIndex", {{"indexName",node.key},{"properties",QJsonObject{}}});
        add("删除索引", "dropIndex", {{"indexName",node.key}});
    }
    return templates;
}

}


namespace quesail {
namespace {

QJsonValue milvusPrimaryValue(const CatalogNode& node,const MilvusRecordSchema& schema) {
    if (schema.primaryType=="VarChar") return node.key;
    bool ok=false;
    const auto key=node.key.toLongLong(&ok);
    if (!ok || QString::number(key)!=node.key) native::fail("Milvus 主键必须是精确的 Int64 整数。");
#if QT_VERSION < QT_VERSION_CHECK(6,0,0)
    if (key>9007199254740991LL || key< -9007199254740991LL)
        native::fail("当前运行时无法精确写入此 Int64 主键。");
    return double(key);
#else
    return key;
#endif
}

QString milvusFieldName(const QJsonValue& value) {
    static const QRegularExpression name(R"(\A[A-Za-z_][A-Za-z0-9_]{0,254}\z)");
    const auto text=value.toString();
    if (!name.match(text).hasMatch()) native::fail("Milvus 返回了无效的字段名称。");
    return text;
}
}

MilvusRecordSchema milvusRecordSchema(const QueryResult& result,const QString& collection) {
    if (result.cancelled || result.truncated || result.cellTruncated || !result.error.isEmpty())
        native::fail("无法完整读取 Milvus 集合定义。");
    QHash<QString,QVariant> properties;
    for (const auto& row:result.rows) properties[row.value(0).toString()]=row.value(1);
    if (properties.value("collectionName").toString()!=collection)
        native::fail("请使用实际集合名称查询后再编辑 Milvus 实体。");
    const auto raw=properties.value("fields").toString().toUtf8();
    const auto fields=QJsonDocument::fromJson(raw);
    if (!fields.isArray() || fields.array().isEmpty())
        native::fail("Milvus 集合定义缺少字段。");
    MilvusRecordSchema schema;
    schema.collectionId=properties.value("collectionID").toString();
    schema.autoId=properties.value("autoId").toBool();
    for (const auto& entry:fields.array()) {
        const auto field=entry.toObject();
        const auto name=milvusFieldName(field.value("name"));
        const auto type=field.value("type").toString();
        if (field.value("primaryKey").toBool()) {
            if (!schema.primaryKey.isEmpty() || (type!="Int64" && type!="VarChar"))
                native::fail("Milvus 集合必须有一个可识别的主键。");
            schema.primaryKey=name;
            schema.primaryType=type;
            schema.autoId |= field.value("autoId").toBool();
        }
        schema.partitionKey |= field.value("partitionKey").toBool();
        if (field.value("isFunctionOutput").toBool()) schema.generatedFields.insert(name);
        if (!field.value("primaryKey").toBool() && !field.value("partitionKey").toBool() &&
            !schema.generatedFields.contains(name)) {
            schema.fields.insert(name);
            if (!field.value("nullable").toBool() && !field.contains("defaultValue") && type.endsWith("Vector"))
                schema.requiredVectors.insert(name);
        }
    }
    if (schema.collectionId.isEmpty() || schema.primaryKey.isEmpty()) native::fail("无法核对 Milvus 集合或主键。");
    return schema;
}

QJsonObject milvusRecordRead(const CatalogNode& node,const MilvusRecordSchema& schema) {
    auto command=vector_service::milvusScope(node);
    command["operation"]="get";
    command["id"]=milvusPrimaryValue(node,schema);
    command["consistencyLevel"]="Strong";
    command["outputFields"]=QJsonArray{"*"};
    if (!node.schema.isEmpty()) command["partitionNames"]=QJsonArray{node.schema};
    return command;
}

QJsonObject milvusRecordChange(const CatalogNode& node,const MilvusRecordSchema& schema,
                               const QJsonObject& changes,bool remove) {
    if (node.schema.isEmpty() && !schema.partitionKey)
        native::fail("请从一个明确的 Milvus 分区打开实体。");
    if (!node.schema.isEmpty() && schema.partitionKey)
        native::fail("按分区键自动路由的集合使用集合范围写入。");
    auto command=vector_service::milvusScope(node);
    command["operation"]=remove?"delete":"upsert";
    if (!node.schema.isEmpty()) command["partitionName"]=node.schema;
    command["confirm"]=vector_service::confirmation(command);
    const auto key=milvusPrimaryValue(node,schema);
    if (remove) {
        command["filter"]=schema.primaryKey+" == {quesail_record_id}";
        command["exprParams"]=QJsonObject{{"quesail_record_id",key}};
    } else {
        if (schema.autoId) native::fail("当前 Milvus 结果编辑仅支持手动主键集合。");
        if (schema.partitionKey) native::fail("自动分区键集合仅支持从结果行删除。");
        if (changes.isEmpty()) native::fail("请修改至少一个字段。");
        for (auto field=changes.constBegin();field!=changes.constEnd();++field)
            if (!schema.fields.contains(field.key())) native::fail("只能直接编辑已有普通字段。");
        auto omitted=schema.requiredVectors;
        for (auto field=changes.constBegin();field!=changes.constEnd();++field) omitted.remove(field.key());
        // Omitting a required field prevents a concurrent delete from becoming an insert.
        if (omitted.isEmpty()) native::fail("请保留至少一个必填向量字段原样，以免意外插入新实体。");
        auto data=changes;
        data[schema.primaryKey]=key;
        command["data"]=QJsonArray{data};
        command["partialUpdate"]=true;
    }
    return command;
}
}
