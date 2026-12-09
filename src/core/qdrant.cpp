#include "vector_service_internal.hpp"
#include "../drivers/collector.hpp"
#include <QJsonDocument>
#include <QUrl>
#include <QUuid>
#include <algorithm>
#include <cmath>

namespace quesail::vector_service {
namespace {
using native::fail;

enum class Shape { Collections, Aliases, Properties, Fields, Indexes, PointPage, Points, Mutation };
struct QdrantOperation {
    const char *name, *method, *suffix;
    QStringList properties;
    Shape shape;
    bool collection = true, confirm = false;
};

const QdrantOperation& qdrantOperation(const QString& name) {
    using S = Shape;
    static const QVector<QdrantOperation> operations{
        {"collections","GET","/collections",{},S::Collections,false},
        {"aliases","GET","/aliases",{},S::Aliases,false},
        {"alias","GET","/aliases",{"aliasName"},S::Aliases,false},
        {"collectionAliases","GET","/aliases",{},S::Aliases},
        {"describe","GET","",{},S::Properties},
        {"fields","GET","",{},S::Fields},
        {"describeField","GET","",{"fieldName"},S::Fields},
        {"indexes","GET","",{},S::Indexes},
        {"describeIndex","GET","",{"fieldName"},S::Indexes},
        {"cluster","GET","/cluster",{},S::Properties},
        {"createCollection","PUT","",{"vectors","sparse_vectors","hnsw_config","optimizers_config","wal_config",
            "quantization_config","shard_number","sharding_method","replication_factor","write_consistency_factor",
            "on_disk_payload","strict_mode_config","metadata"},S::Mutation},
        {"updateCollection","PATCH","",{"vectors","sparse_vectors","optimizers_config","hnsw_config","params",
            "quantization_config","strict_mode_config","metadata"},S::Mutation},
        {"dropCollection","DELETE","",{},S::Mutation,true,true},
        {"createIndex","PUT","/index",{"field_name","field_schema"},S::Mutation},
        {"dropIndex","DELETE","/index",{"fieldName"},S::Mutation,true,true},
        {"createAlias","POST","/collections/aliases",{"collectionName","aliasName"},S::Mutation,false},
        {"renameAlias","POST","/collections/aliases",{"aliasName","newAliasName"},S::Mutation,false,true},
        {"dropAlias","POST","/collections/aliases",{"aliasName"},S::Mutation,false,true},
        {"scroll","POST","/points/scroll",{"limit","filter","offset","with_payload","with_vector","shard_key"},
            S::PointPage},
        {"get","POST","/points",{"ids","with_payload","with_vector","shard_key"},S::Points},
        {"query","POST","/points/query",{"query","using","filter","limit","offset","params","score_threshold",
            "with_payload","with_vector","shard_key"},S::PointPage},
        {"recordGet","POST","/points",{"ids","shard_key"},S::Points},
        {"recordSetPayload","POST","/points/payload",{"points","payload","shard_key"},S::Mutation,true,true},
        {"recordUpdateVector","PUT","/points/vectors",{"points","shard_key"},S::Mutation,true,true},
        {"recordDelete","POST","/points/delete",{"points","shard_key"},S::Mutation,true,true},
        {"count","POST","/points/count",{"filter","exact","shard_key"},S::Properties},
        {"upsert","PUT","/points",{"points","shard_key"},S::Mutation,true,true},
        {"setPayload","POST","/points/payload",{"points","filter","payload","key","shard_key"},S::Mutation,true,true},
        {"delete","POST","/points/delete",{"points","filter","shard_key"},S::Mutation,true,true},
    };
    const auto found = std::find_if(operations.cbegin(), operations.cend(),
        [&](const auto& item) { return name == QLatin1String(item.name); });
    if (found == operations.cend()) fail("未知的 Qdrant 命令。请选择工作区模板中的操作。");
    return *found;
}

QString nativeName(const QJsonValue& value, const QString& field) {
    const auto name = value.toString();
    if (name.trimmed().isEmpty() || name.size() > 1024 || name == "." || name == ".." ||
        name.contains('/') || name.contains('\\') || name.contains(QChar(0)) ||
        name.contains('\r') || name.contains('\n')) fail(field + " 必须是有效的名称。");
    return name;
}

bool recordVectorValue(const QJsonValue& value, bool nested = false) {
    const auto numericArray=[](const QJsonValue& array) {
        const auto values=array.toArray();
        return !values.isEmpty() && std::all_of(values.cbegin(),values.cend(),[](const auto& entry) {
            return entry.isDouble() && std::isfinite(entry.toDouble());
        });
    };
    if (value.isArray()) {
        if (numericArray(value)) return true;
        const auto vectors=value.toArray();
        return !vectors.isEmpty() && std::all_of(vectors.cbegin(),vectors.cend(),numericArray);
    }
    const auto object=value.toObject();
    if (object.isEmpty()) return false;
    if (nested) {
        const auto indices=object.value("indices").toArray();
        return object.size()==2 && !indices.isEmpty() && numericArray(object.value("values")) &&
            indices.size()==object.value("values").toArray().size() &&
            std::all_of(indices.cbegin(),indices.cend(),[](const auto& entry) {
                const auto number=entry.toDouble(-1);
                return number>=0 && number<=4294967295.0 && std::floor(number)==number;
            });
    }
    return std::all_of(object.constBegin(),object.constEnd(),[](const auto& vector) {
        return recordVectorValue(vector,true);
    });
}

QByteArray jsonValue(const QJsonValue& value) {
    const auto wrapped = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return wrapped.mid(1, wrapped.size() - 2);
}

QByteArray pointId(const QJsonValue& value) {
    if (!value.isDouble() && !value.isString()) fail("点 ID 必须是无符号 64 位整数或 UUID。");
    const auto label = value.toVariant().toString();
    const auto asciiDigits = std::all_of(label.cbegin(), label.cend(), [](QChar c) { return c >= '0' && c <= '9'; });
    if (asciiDigits && !label.isEmpty()) {
        bool ok = false;
        const auto id = label.toULongLong(&ok);
        if (ok) return QByteArray::number(id);
    }
    if (value.isString() && (label == "00000000-0000-0000-0000-000000000000" || !QUuid(label).isNull()))
        return jsonValue(QUuid(label).toString(QUuid::WithoutBraces));
    fail("点 ID 必须是无符号 64 位整数或 UUID。");
}

QByteArray objectBody(const QJsonObject& object, const QHash<QString,QByteArray>& encoded = {}) {
    QByteArray bytes = "{";
    for (auto entry = object.constBegin(); entry != object.constEnd(); ++entry) {
        if (bytes.size() > 1) bytes += ',';
        bytes += jsonValue(entry.key()) + ':';
        const auto exact = encoded.constFind(entry.key());
        bytes += exact == encoded.cend() ? jsonValue(entry.value()) : exact.value();
    }
    return bytes + '}';
}

QByteArray pointList(const QJsonValue& value, bool includesPayload) {
    const auto points = value.toArray();
    if (points.isEmpty() || points.size() > 1000) fail("请提供 1–1000 个点。");
    QByteArray bytes = "[";
    for (const auto& entry : points) {
        if (bytes.size() > 1) bytes += ',';
        if (includesPayload) {
            const auto point = entry.toObject();
            if (!point.contains("vector")) fail("写入点需要明确提供 vector。");
            bytes += objectBody(point, {{"id",pointId(point.value("id"))}});
        } else bytes += pointId(entry);
    }
    return bytes + ']';
}

void validateFilter(const QJsonObject& body, bool required = false) {
    if (!body.contains("filter") && !required) return;
    if (!body.value("filter").isObject()) fail("filter 必须是 Qdrant 的 JSON 条件。");
    const auto filter = body.value("filter").toObject();
    if (required && std::none_of(filter.constBegin(), filter.constEnd(), [](const auto& condition) {
            return (condition.isArray() && !condition.toArray().isEmpty()) ||
                (condition.isObject() && !condition.toObject().isEmpty());
        })) fail("请填写明确的点 ID 或非空过滤条件。");
}

QJsonArray properties(const QJsonObject& object) {
    QJsonArray list;
    for (auto field = object.constBegin(); field != object.constEnd(); ++field)
        list.append(QJsonObject{{"属性",field.key()},{"值",field.value()}});
    return list;
}

QJsonArray qdrantFields(const QJsonObject& collection, const QString& filter, bool indexes) {
    QJsonArray fields;
    const auto payload = collection.value("payload_schema").toObject();
    for (auto entry = payload.constBegin(); entry != payload.constEnd(); ++entry) {
        if (!filter.isEmpty() && filter != entry.key()) continue;
        auto field = entry.value().toObject();
        field["name"] = entry.key();
        field["type"] = field.value("data_type");
        fields.append(field);
    }
    if (indexes) return fields;
    const auto params = collection.value("config").toObject().value("params").toObject();
    for (const auto* group : {"vectors","sparse_vectors"}) {
        const auto kind = QString::fromLatin1(group);
        const auto definition = params.value(kind).toObject();
        if (definition.contains("size") && definition.value("size").isDouble()) {
            if (filter.isEmpty() || filter == kind)
                fields.append(QJsonObject{{"name",kind},{"type","稠密向量"},{"config",definition}});
        } else {
            for (auto name = definition.constBegin(); name != definition.constEnd(); ++name) {
                const auto field = kind + '.' + name.key();
                if (filter.isEmpty() || filter == field)
                    fields.append(QJsonObject{{"name",field},{"type",kind=="vectors"?"稠密向量":"稀疏向量"},{"config",name.value()}});
            }
        }
    }
    return fields;
}

}

VectorServiceRequest qdrantRequest(const ConnectionProfile& profile, const QJsonObject& command, QueryLimits limits) {
    const auto name = command.value("operation").toString();
    const auto& operation = qdrantOperation(name);
    const bool writes = operation.shape == Shape::Mutation;
    if (profile.readOnly && writes) fail("此 Qdrant 连接处于只读模式。");
    auto body = command;
    body.remove("operation");
    const auto confirmation = body.take("confirm").toString();
    QString collection;
    QByteArray path = operation.suffix;
    if (operation.collection) {
        collection = nativeName(body.take("collectionName"), "collectionName");
        path = QByteArray("/collections/") + QUrl::toPercentEncoding(collection) + path;
    }
    for (auto field = body.constBegin(); field != body.constEnd(); ++field)
        if (!operation.properties.contains(field.key())) fail(name + " 不支持参数 " + field.key() + "。");
    QString selectedField;
    if (name == "describeField" || name == "describeIndex" || name == "dropIndex") {
        selectedField = nativeName(body.take("fieldName"), "fieldName");
        if (name == "dropIndex") path += '/' + QUrl::toPercentEncoding(selectedField);
    }
    if (name == "createAlias" || name == "renameAlias" || name == "dropAlias" || name == "alias") {
        const auto alias = nativeName(body.take("aliasName"), "aliasName");
        if (name == "alias") selectedField = alias;
        else if (name == "createAlias") {
            const auto target = nativeName(body.take("collectionName"), "collectionName");
            body["actions"] = QJsonArray{QJsonObject{{"create_alias",QJsonObject{{"alias_name",alias},{"collection_name",target}}}}};
        } else {
            if (confirmation != alias) fail("请将 confirm 设置为别名 " + alias + "。");
            if (name == "renameAlias") {
                const auto newName = nativeName(body.take("newAliasName"), "newAliasName");
                body["actions"] = QJsonArray{QJsonObject{{"rename_alias",QJsonObject{{"old_alias_name",alias},{"new_alias_name",newName}}}}};
            } else body["actions"] = QJsonArray{QJsonObject{{"delete_alias",QJsonObject{{"alias_name",alias}}}}};
        }
    } else if (operation.confirm) {
        const auto target = selectedField.isEmpty() ? collection : collection + '/' + selectedField;
        if (confirmation != target) fail("请将 confirm 设置为完整目标 " + target + "。");
    }
    if (name == "createCollection" || name == "updateCollection") {
        if (body.isEmpty()) fail("请填写集合配置。");
        if (name == "createCollection" && !body.contains("vectors") && !body.contains("sparse_vectors"))
            fail("请填写 vectors 或 sparse_vectors 配置。");
    }
    if (name == "createIndex") {
        nativeName(body.value("field_name"), "field_name");
        if (!body.value("field_schema").isString() && !body.value("field_schema").isObject())
            fail("field_schema 必须是索引类型名称或配置对象。");
    }
    if (name == "setPayload" && body.value("payload").toObject().isEmpty())
        fail("请填写非空 payload 对象。");
    if (name == "setPayload" || name == "delete") {
        if (body.contains("points") == body.contains("filter")) fail("请选择 points 或 filter 其中一项。");
        validateFilter(body, !body.contains("points"));
    } else validateFilter(body);
    if (name == "scroll" || name == "query") {
        const auto limit = body.contains("limit") ? body.value("limit").toDouble(-1) : 100.0;
        if (limit < 1 || limit > 10000 || limit != std::floor(limit)) fail("limit 必须是 1–10000 之间的整数。");
        body["limit"] = qMin(int(limit),qBound(1,limits.maxRows,10000));
    }
    if (name == "query" && (!body.contains("query") || body.value("query").isNull() ||
        (body.value("query").isArray() && body.value("query").toArray().isEmpty())))
        fail("请输入向量、点 ID 或原生 query 对象。");
    if (name == "query" && body.contains("offset")) {
        const auto offset = body.value("offset").toDouble(-1);
        if (offset < 0 || offset > 100000 || offset != std::floor(offset)) fail("offset 必须是 0–100000 之间的整数。");
    }

    if (name.startsWith("record")) {
        const auto ids=body.value(name=="recordGet"?"ids":"points").toArray();
        if (ids.size()!=1) fail("结果编辑只接受一个点 ID。");
        const auto shard=body.value("shard_key");
        if (body.contains("shard_key") && !shard.isString() &&
            (!shard.isDouble() || shard.toVariant().toLongLong()<0 || shard.toDouble()!=std::floor(shard.toDouble())))
            fail("结果编辑需要一个明确的分片键。");
        if (name=="recordGet") {
            body["with_payload"]=true;
            body["with_vector"]=true;
            path+="?consistency=all";
        } else {
            if (name=="recordSetPayload" && body.value("payload").toObject().isEmpty())
                fail("请填写修改后的 Payload 字段。");
            if (name=="recordUpdateVector") {
                const auto point=ids.at(0).toObject();
                if (point.size()!=2 || !recordVectorValue(point.value("vector")))
                    fail("请填写稠密、具名或稀疏向量的数值。");
            }
            path+="?wait=true&ordering=strong";
        }
    }
    QHash<QString,QByteArray> encoded;
    if (name == "get" || name == "recordGet") encoded.insert("ids",pointList(body.value("ids"),false));
    if (name == "upsert" || name == "recordUpdateVector")
        encoded.insert("points",pointList(body.value("points"),true));
    if (name=="recordSetPayload" || name=="recordDelete")
        encoded.insert("points",pointList(body.value("points"),false));
    if ((name == "delete" || name == "setPayload") && body.contains("points"))
        encoded.insert("points",pointList(body.value("points"),false));
    if (name == "scroll" && body.contains("offset")) encoded.insert("offset",pointId(body.value("offset")));
    if (name == "query" && (body.value("query").isString() || body.value("query").isDouble()))
        encoded.insert("query",pointId(body.value("query")));
    if (name == "upsert" || name == "delete" || name == "setPayload" || name == "createIndex" || name == "dropIndex")
        path += "?wait=true";
    const auto method = QByteArray(operation.method);
    const auto wire = method == "GET" || method == "DELETE" ? QByteArray{} : objectBody(body, encoded);
    VectorServiceRequest request{method,path,body,{{"Content-Type","application/json"}},name,writes,selectedField,wire};
    if (operation.shape==Shape::Points || operation.shape==Shape::PointPage)
        request.recordScope={{"collection",collection}};
    return request;
}

QueryResult decodeQdrantResult(const VectorServiceRequest& request, int status, const QByteArray& bytes,
                                QueryLimits limits, const Cancellation& cancel) {
    native::Collector out(limits);
    if (cancel->load()) { out.result.cancelled = true; return std::move(out.result); }
    const auto original = QJsonDocument::fromJson(bytes);
    const auto envelope = original.isObject() ? QJsonDocument::fromJson(preserveWideJsonIntegers(bytes)).object() : QJsonObject{};
    if (status < 200 || status >= 300 || envelope.value("status").toString() != "ok") {
        const auto statusText = envelope.value("status").toObject().value("error").toString();
        out.result.error = QString("Qdrant · HTTP %1 · %2").arg(status)
            .arg(statusText.isEmpty() ? QString("请求失败或响应格式无效") : statusText.left(2048));
        return std::move(out.result);
    }
    const auto data = envelope.value("result");
    const auto object = data.toObject();
    switch (qdrantOperation(request.operation).shape) {
    case Shape::Collections: {
        if (!object.value("collections").isArray()) fail("Qdrant 返回了无效的集合列表。");
        return objectRows(object.value("collections").toArray(),{"name"},limits,cancel);
    }
    case Shape::Aliases: {
        if (!object.value("aliases").isArray()) fail("Qdrant 返回了无效的别名列表。");
        auto aliases = object.value("aliases").toArray();
        if (!request.selectedField.isEmpty()) {
            QJsonArray selected;
            for (const auto& alias : aliases)
                if (alias.toObject().value("alias_name").toString()==request.selectedField) selected.append(alias);
            aliases = selected;
        }
        return objectRows(aliases,{"alias_name","collection_name"},limits,cancel);
    }
    case Shape::Properties:
        if (!data.isObject()) fail("Qdrant 返回了无效的对象属性。");
        return objectRows(properties(object),{"属性","值"},limits,cancel);
    case Shape::Fields: case Shape::Indexes:
        if (!data.isObject()) fail("Qdrant 返回了无效的集合定义。");
        return objectRows(qdrantFields(object, request.selectedField,
            qdrantOperation(request.operation).shape == Shape::Indexes),{"name","type"},limits,cancel);
    case Shape::Points: case Shape::PointPage: {
        const auto items = data.isArray() ? data : object.value("points");
        if (!items.isArray()) fail("Qdrant 返回了无效的点结果。");
        QJsonArray points;
        bool preciseShardKeys=true;
        const auto raw=original.object().value("result");
        const auto rawItems=(raw.isArray()?raw:raw.toObject().value("points")).toArray();
        const auto values=items.toArray();
        for (qsizetype i=0;i<values.size();++i) {
            auto row=values.at(i).toObject();
            if (!row.contains("id")) fail("Qdrant 返回了缺少 ID 的点。");
            const auto shard=row.value("shard_key");
            if (shard.isString() && rawItems.at(i).toObject().value("shard_key").isDouble()) preciseShardKeys=false;
            const auto payload = row.value("payload").toObject();
            if (request.operation=="recordGet") {
                // Numeric payload values beyond Qt's integer range are preserved as strings for display.
                // Editing those payloads could otherwise change the original value type.
                row["payloadHasWideIntegers"]=rawItems.at(i).toObject().value("payload")!=row.value("payload");
                if (row.value("id").toVariant().toString()!=request.body.value("ids").toArray().at(0).toVariant().toString() ||
                    (shard.isNull()?QJsonValue(QJsonValue::Undefined):shard)!=request.body.value("shard_key"))
                    preciseShardKeys=false;
            }
            for (auto field = payload.constBegin(); field != payload.constEnd(); ++field)
                row.insert("payload." + field.key(),field.value());
            points.append(row);
        }
        auto result = objectRows(points,{"id","score","payload","vector"},limits,cancel);
        if (preciseShardKeys && !result.cancelled && !result.cellTruncated) result.vectorRecordScope=request.recordScope;
        const auto cursor = object.value("next_page_offset");
        if (request.operation=="scroll" && !cursor.isUndefined() && !cursor.isNull() && !result.cancelled) {
            native::Collector metadata({1,4096,1024});
            metadata.result.columns =QStringList{"下一页偏移"};
            metadata.result.columnTypes =QStringList{"TEXT"};
            metadata.add({QString::fromUtf8(pointId(cursor))});
            result.moreResults << metadata.result;
        }
        return result;
    }
    case Shape::Mutation:
        if (request.operation.startsWith("record")) {
            if (object.value("status").toString()=="completed") out.result.affectedRows=1;
            else {
                out.result.error="Qdrant 未确认此次写入已完成，请重新读取记录。";
                out.result.executionUnknown=true;
            }
            return std::move(out.result);
        }
        if (data.isObject() && !object.isEmpty())
            return objectRows({object},{"status","operation_id"},limits,cancel);
        if (data != QJsonValue(true)) fail("Qdrant 未确认操作结果。");
        out.result.columns =QStringList{"状态"};
        out.result.columnTypes =QStringList{"TEXT"};
        out.add({QString("成功")});
        return std::move(out.result);
    }
    fail("Qdrant 返回了未知的结果格式。");
}

QJsonObject qdrantCommand(const CatalogNode& node, bool definition) {
    const auto kind = node.kind;
    if (kind == "vectorCollections") return {{"operation","collections"}};
    if (kind == "vectorAliases") return {{"operation","aliases"}};
    if (kind == "vectorAlias") return {{"operation","alias"},{"aliasName",node.name}};
    QJsonObject command{{"collectionName",node.object}};
    if (kind == "vectorCollection") {
        command["operation"] = definition ? "describe" : "scroll";
        if (!definition) {
            command["with_payload"] = true;
            command["with_vector"] = false;
        }
    } else if (kind == "vectorFields") command["operation"] = "fields";
    else if (kind == "vectorIndexes") command["operation"] = "indexes";
    else if (kind == "vectorField" || kind == "vectorIndex") {
        command["operation"] = kind == "vectorField" ? "describeField" : "describeIndex";
        command["fieldName"] = node.key;
    } else return {{"operation","info"}};
    return command;
}

QVector<VectorServiceTemplate> qdrantTemplates(const CatalogNode& node) {
    QVector<VectorServiceTemplate> templates;
    const auto add = [&](const QString& label, const QString& operation, QJsonObject command = {}) {
        const auto& spec = qdrantOperation(operation);
        if (spec.collection && !node.object.isEmpty()) command["collectionName"] = node.object;
        if (spec.confirm) command["confirm"] = "";
        command["operation"] = operation;
        templates << VectorServiceTemplate{label,std::move(command),spec.shape==Shape::Mutation};
    };
    const auto& kind = node.kind;
    if (kind == "connection" || kind == "vectorCollections") {
        add("列出集合","collections");
        add("新建集合","createCollection",{{"collectionName",""},{"vectors",QJsonObject{{"size",128},{"distance","Cosine"}}}});
    }
    if (kind == "connection" || kind == "vectorAliases") add("列出别名","aliases");
    if (kind == "vectorCollection") {
        add("相似度查询","query",{{"query",QJsonArray{}},{"limit",20},{"with_payload",true}});
        add("按 ID 查找","get",{{"ids",QJsonArray{}},{"with_payload",true}});
        add("统计集合点数","count",{{"exact",true}});
        add("查看分片与副本","cluster");
        add("修改集合配置","updateCollection",{{"optimizers_config",QJsonObject{}}});
        add("创建集合别名","createAlias",{{"collectionName",node.object},{"aliasName",""}});
        add("插入或替换点","upsert",{{"points",QJsonArray{QJsonObject{{"id",0},{"vector",QJsonArray{}}}}}});
        add("修改点属性","setPayload",{{"points",QJsonArray{}},{"payload",QJsonObject{}}});
        add("删除点","delete",{{"points",QJsonArray{}}});
        add("删除集合","dropCollection");
    }
    if (kind == "vectorAlias") {
        add("重命名别名","renameAlias",{{"aliasName",node.name},{"newAliasName",""}});
        add("删除别名","dropAlias",{{"aliasName",node.name}});
    }
    if (kind == "vectorIndexes" || kind == "vectorCollection")
        add("创建属性索引","createIndex",{{"field_name",""},{"field_schema","keyword"}});
    if (kind == "vectorIndex")
        add("删除属性索引","dropIndex",{{"fieldName",node.key}});
    return templates;
}
}

namespace quesail {

QJsonObject qdrantRecordRead(const CatalogNode& node) {
    QJsonObject command{{"operation","recordGet"},{"collectionName",node.object},{"ids",QJsonArray{node.key}}};
    if (node.tableProperties.contains("shardKey"))
        command["shard_key"]=QJsonValue::fromVariant(node.tableProperties.value("shardKey"));
    return command;
}

QJsonObject qdrantRecordChange(const CatalogNode& node,const QString& operation,const QJsonObject& changes) {
    QJsonObject command{{"collectionName",node.object},{"confirm",node.object}};
    if (node.tableProperties.contains("shardKey"))
        command["shard_key"]=QJsonValue::fromVariant(node.tableProperties.value("shardKey"));
    if (operation=="delete") {
        command["operation"]="recordDelete";
        command["points"]=QJsonArray{node.key};
    } else if (operation=="payload") {
        command["operation"]="recordSetPayload";
        command["points"]=QJsonArray{node.key};
        command["payload"]=changes.value("payload");
    } else if (operation=="vector") {
        command["operation"]="recordUpdateVector";
        command["points"]=QJsonArray{QJsonObject{{"id",node.key},{"vector",changes.value("vector")}}};
    } else native::fail("未知的 Qdrant 结果操作。");
    return command;
}

QJsonObject qdrantRecordPatch(const QJsonObject& snapshot,const QJsonObject& edited) {
    QJsonObject changes;
    for (const auto* name : {"payload","vector"}) {
        if (!edited.contains(name)) continue;
        const auto edit=edited.value(name), before=snapshot.value(name);
        if (edit==before) continue;
        if (QString::fromLatin1(name)=="vector" && edit.isArray()) {
            if (!vector_service::recordVectorValue(edit)) native::fail("请填写向量的数值。");
            changes[name]=edit;
            continue;
        }
        if (!edit.isObject()) native::fail("请输入 Payload 或具名向量的 JSON 对象。");
        const auto original=before.toObject(), proposed=edit.toObject();
        QJsonObject patch;
        for (auto field=proposed.constBegin();field!=proposed.constEnd();++field)
            if (original.value(field.key())!=field.value()) patch[field.key()]=field.value();
        if (!patch.isEmpty()) {
            if (QString::fromLatin1(name)=="vector" && !vector_service::recordVectorValue(patch))
                native::fail("请填写具名向量的数值。");
            changes[name]=patch;
        }
    }
    return changes;
}

}
