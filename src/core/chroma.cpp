#include "vector_service_internal.hpp"
#include "../drivers/collector.hpp"
#include "quesail/json_integer.hpp"
#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QUrl>
#include <QSet>
#include <algorithm>
#include <cmath>
#include <limits>

namespace quesail::vector_service {
namespace {
using native::fail;

enum class Scope { Instance, Tenants, Tenant, Databases, Database, Collections, CollectionName, CollectionId };
enum class Shape { Databases, Collections, Properties, Fields, Indexes, Count, Records, ConditionalRecord, Query, ConditionalCommit, Mutation };
struct Operation {
    const char *name, *method, *suffix;
    Scope scope;
    QStringList allowed;
    Shape shape;
    bool confirm = false;
};

const Operation& operationFor(const QString& name) {
    using C = Scope;
    using S = Shape;
    static const QVector<Operation> operations{
        {"identity","GET","/auth/identity",C::Instance,{},S::Properties},
        {"tenant","GET","",C::Tenant,{},S::Properties},
        {"createTenant","POST","",C::Tenants,{"name"},S::Mutation},
        {"updateTenant","PATCH","",C::Tenant,{"resource_name"},S::Mutation,true},
        {"databases","GET","",C::Databases,{"limit","offset"},S::Databases},
        {"databaseProperties","GET","",C::Database,{"databaseId"},S::Properties},
        {"createDatabase","POST","",C::Databases,{"name"},S::Mutation},
        {"dropDatabase","DELETE","",C::Database,{"databaseId"},S::Mutation,true},
        {"collections","GET","",C::Collections,{"limit","offset"},S::Collections},
        {"collectionsCount","GET","/collections_count",C::Database,{},S::Count},
        {"describe","GET","",C::CollectionName,{"collectionId"},S::Properties},
        {"fields","GET","",C::CollectionName,{"collectionId"},S::Fields},
        {"describeField","GET","",C::CollectionName,{"collectionId","fieldName"},S::Fields},
        {"indexes","GET","",C::CollectionName,{"collectionId"},S::Indexes},
        {"describeIndex","GET","",C::CollectionName,{"collectionId","fieldName"},S::Indexes},
        {"createCollection","POST","",C::Collections,{"name","metadata","configuration","schema","get_or_create"},S::Mutation},
        {"updateCollection","PUT","",C::CollectionId,{"new_name","new_metadata","new_configuration"},S::Mutation,true},
        {"dropCollection","DELETE","",C::CollectionName,{"collectionId"},S::Mutation,true},
        {"forkCollection","POST","/fork",C::CollectionId,{"new_name"},S::Mutation},
        {"count","GET","/count",C::CollectionId,{},S::Count},
        {"get","POST","/get",C::CollectionId,{"ids","where","where_document","include","limit","offset"},S::Records},
        {"conditionalRecord","POST","/conditional/get",C::CollectionId,{"ids","include"},S::ConditionalRecord},
        {"conditionalCommit","POST","/conditional/commit",C::CollectionId,{"read_ids","read_token","operations"},S::ConditionalCommit,true},
        {"query","POST","/query",C::CollectionId,{"ids","where","where_document","include","query_embeddings","n_results"},S::Query},
        {"insert","POST","/add",C::CollectionId,{"ids","documents","embeddings","metadatas","uris"},S::Mutation},
        {"update","POST","/update",C::CollectionId,{"ids","documents","embeddings","metadatas","uris"},S::Mutation,true},
        {"upsert","POST","/upsert",C::CollectionId,{"ids","documents","embeddings","metadatas","uris"},S::Mutation,true},
        {"delete","POST","/delete",C::CollectionId,{"ids","where","where_document"},S::Mutation,true},
    };
    const auto found=std::find_if(operations.cbegin(),operations.cend(),[&](const auto& item) {
        return name==QLatin1String(item.name);
    });
    if (found==operations.cend()) fail("未知的 ChromaDB 命令。请选择工作区模板中的操作。");
    return *found;
}

QString pathName(const QJsonValue& value, const QString& label) {
    const auto name=value.toString();
    if (name.trimmed().isEmpty() || name.toUtf8().size()>1024 || name=="." || name==".." ||
        name.contains('/') || name.contains('\\') || name.contains(QChar(0)) ||
        name.contains('\r') || name.contains('\n')) fail(label + " 必须是有效的资源名称。");
    return name;
}

QString uuid(const QJsonValue& value, const QString& label) {
    const auto name=value.toString();
    static const QRegularExpression names(R"(^[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}$)");
    if (!names.match(name).hasMatch()) fail(label + " 必须是有效的 UUID。");
    return name.toLower();
}

QPair<QString,QString> profileScope(const ConnectionProfile& profile) {
    const auto setting=profile.database.trimmed();
    const auto split=setting.indexOf('/');
    if (split>=0) return {setting.left(split),setting.mid(split+1)};
    return {QString("default_tenant"),setting.isEmpty() ? QString("default_database") : setting};
}

QByteArray jsonBody(const QJsonObject& object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact);
}

QByteArray scopeQuery(const QMap<QString,int>& filters) {
    QByteArray query;
    for (auto filter=filters.constBegin();filter!=filters.constEnd();++filter) {
        query += query.isEmpty() ? '?' : '&';
        query += filter.key().toLatin1() + '=' + QByteArray::number(filter.value());
    }
    return query;
}

int integer(const QJsonValue& value, const QString& label, int min, int max) {
    const auto number=value.toDouble(-1);
    if (number<min || number>max || number!=std::floor(number))
        fail(QString("%1 必须是 %2–%3 之间的整数。").arg(label).arg(min).arg(max));
    return int(number);
}

int validateIds(const QJsonValue& value) {
    const auto ids=value.toArray();
    if (ids.isEmpty() || ids.size()>1000) fail("ids 必须包含 1–1000 个记录 ID。");
    QSet<QString> seen;
    for (const auto& id : ids) {
        const auto text=id.toString();
        if (text.isEmpty() || text.toUtf8().size()>8192 || text.contains(QChar(0)) || seen.contains(text))
            fail("记录 ID 必须是非空且不重复的字符串。");
        seen.insert(text);
    }
    return int(ids.size());
}

int validateEmbeddings(const QJsonValue& value, bool nullable, int expectedCount=-1) {
    const auto entries=value.toArray();
    if (entries.isEmpty() || (expectedCount>=0 && entries.size()!=expectedCount))
        fail("向量数组不能为空，且必须与记录 ID 逐项对应。");
    int dimension=0;
    for (const auto& entry : entries) {
        if (nullable && entry.isNull()) continue;
        const auto vector=entry.toArray();
        if (vector.isEmpty() || vector.size()>65536 ||
            (dimension && vector.size()!=dimension)) fail("向量维数必须相同且非空。");
        for (const auto& coordinate : vector)
            if (!coordinate.isDouble() || !std::isfinite(coordinate.toDouble()) ||
                std::abs(coordinate.toDouble())>std::numeric_limits<float>::max()) fail("向量必须包含有限浮点数。");
        dimension=int(vector.size());
    }
    return int(entries.size());
}

void validateBatch(const QJsonObject& body, bool update) {
    const auto count=validateIds(body.value("ids"));
    if (!update && !body.contains("embeddings")) fail("Chroma REST 写入需要提供 embeddings。");
    if (body.contains("embeddings")) validateEmbeddings(body.value("embeddings"),update,count);
    if (update && body.size()==1) fail("修改记录需要提供文档、向量、元数据或 URI。");
    for (const auto* field : {"documents","metadatas","uris"}) {
        if (!body.contains(field)) continue;
        const auto entries=body.value(field).toArray();
        if (entries.size()!=count) fail(QString::fromLatin1(field) + " 必须与 ids 逐项对应。");
        for (const auto& entry : entries)
            if (!entry.isNull() && (QByteArray(field)=="metadatas" ? !entry.isObject() : !entry.isString()))
                fail(QString::fromLatin1(field) + " 的数组元素类型无效。");
    }
}

QJsonObject nodeScope(const CatalogNode& node) {
    QJsonObject command;
    if (!node.database.isEmpty()) {
        const auto split=node.database.indexOf('/');
        if (split>=0) {
            command["tenant"]=node.database.left(split);
            command["database"]=node.database.mid(split+1);
        } else command["database"]=node.database;
    }
    return command;
}

QJsonArray propertyRows(const QJsonObject& object) {
    QJsonArray rows;
    for (auto it=object.constBegin();it!=object.constEnd();++it)
        rows.append(QJsonObject{{"属性",it.key()},{"值",it.value()}});
    return rows;
}

QJsonArray fields(const QJsonObject& data, const QString& selected) {
    QJsonArray rows;
    const auto metadata=data.value("schema").toObject().value("keys").toObject();
    const auto add=[&](const QString& name,const QString& type,const QJsonValue& config={}) {
        if (selected.isEmpty() || selected==name) rows.append(QJsonObject{{"name",name},{"type",type},{"config",config}});
    };
    add("id","文本");
    add("document","文本");
    add("embedding","向量",data.value("dimension"));
    add("uri","文本");
    for (auto member=metadata.constBegin();member!=metadata.constEnd();++member)
        add(member.key(),"元数据",member.value());
    return rows;
}

QJsonArray indexRows(const QJsonObject& data, const QString& selected) {
    QJsonArray rows;
    const auto config=data.value("configuration_json").toObject();
    for (auto value=config.constBegin();value!=config.constEnd();++value) {
        if (value.value().isNull() || (!selected.isEmpty() && selected!=value.key())) continue;
        if (value.key().contains("hnsw",Qt::CaseInsensitive) || value.key().contains("spann",Qt::CaseInsensitive))
            rows.append(QJsonObject{{"name",value.key()},{"type", value.key().contains("spann",Qt::CaseInsensitive) ? "SPANN" : "HNSW"},
                {"config",value.value()}});
    }
    const auto schema=data.value("schema").toObject().value("keys").toObject();
    for (auto key=schema.constBegin();key!=schema.constEnd();++key)
        if (selected.isEmpty() || key.key()==selected)
            rows.append(QJsonObject{{"name",key.key()},{"type","Schema"},{"config",key.value()}});
    return rows;
}

QJsonArray recordRows(const QJsonObject& response, bool grouped, int maximum, const Cancellation& cancel, bool& truncated) {
    if (!response.value("ids").isArray()) fail("ChromaDB 返回了无效的记录 ID。");
    const auto ids=response.value("ids").toArray();
    const auto groups=grouped ? ids : QJsonArray{QJsonValue(ids)};
    const QVector<QPair<QString,QString>> fields{{"documents","document"},{"metadatas","metadata"},
        {"embeddings","embedding"},{"uris","uri"},{"distances","distance"}};
    QJsonArray rows;
    for (qsizetype group=0;group<groups.size();++group) {
        if (cancel->load()) break;
        const auto idGroup=groups.at(group);
        if (!idGroup.isArray()) fail("ChromaDB 返回了无效的查询分组。");
        const auto groupIds=idGroup.toArray();
        QMap<QString,QJsonArray> columns;
        for (const auto& field : fields) {
            auto value=response.value(field.first);
            if (value.isNull() || value.isUndefined()) continue;
            if (grouped) {
                if (!value.isArray() || value.toArray().size()!=groups.size()) fail("ChromaDB 返回的查询分组不匹配。");
                value=value.toArray().at(group);
            }
            if (!value.isArray() || value.toArray().size()!=groupIds.size()) fail("ChromaDB 返回的记录字段数量不匹配。");
            columns.insert(field.second,value.toArray());
        }
        for (qsizetype row=0;row<groupIds.size();++row) {
            if (cancel->load()) break;
            if (rows.size()>=maximum) { truncated=true; return rows; }
            const auto id=groupIds.at(row);
            if (!id.isString()) fail("ChromaDB 返回了无效的记录 ID。");
            QJsonObject fields{{"id",id}};
            if (grouped && groups.size()>1) fields["query_index"]=int(group+1);
            for (auto col=columns.constBegin();col!=columns.constEnd();++col) fields[col.key()]=col.value().at(row);
            const auto metadata=fields.value("metadata").toObject();
            for (auto col=metadata.constBegin();col!=metadata.constEnd();++col) fields["metadata."+col.key()]=col.value();
            rows.append(fields);
        }
    }
    return rows;
}
}

QString chromaProfileNamespace(const ConnectionProfile& profile) {
    const auto scope=profileScope(profile);
    return scope.first + '/' + scope.second;
}

VectorServiceRequest chromaRequest(const ConnectionProfile& profile, const QJsonObject& command, QueryLimits limits) {
    const auto name=command.value("operation").toString();
    const auto& operation=operationFor(name);
    const bool writes=operation.shape==Shape::Mutation || operation.shape==Shape::ConditionalCommit;
    if (writes && profile.readOnly) fail("此 ChromaDB 连接处于只读模式。");
    auto body=command;
    body.remove("operation");
    const auto confirmation=body.take("confirm").toString();
    const auto [defaultTenant, defaultDatabase]=profileScope(profile);
    const auto tenantValue=body.contains("tenant") ? body.take("tenant") : QJsonValue(defaultTenant);
    const auto databaseValue=body.contains("database") ? body.take("database") : QJsonValue(defaultDatabase);
    const auto tenant=operation.scope>=Scope::Tenant ? pathName(tenantValue,"tenant") : QString{};
    const auto database=operation.scope>=Scope::Database ? pathName(databaseValue,"database") : QString{};
    const auto collection=operation.scope==Scope::CollectionName ? pathName(body.take("collectionName"),"collectionName") : QString{};
    const auto id=operation.scope==Scope::CollectionId ? uuid(body.take("collectionId"),"collectionId") : QString{};
    for (auto field=body.constBegin();field!=body.constEnd();++field)
        if (!operation.allowed.contains(field.key())) fail(name + " 不支持参数 " + field.key() + "。");
    QJsonObject responseOptions;
    if (body.contains("collectionId")) responseOptions["expectedId"]=uuid(body.take("collectionId"),"collectionId");
    if (body.contains("databaseId")) responseOptions["expectedId"]=uuid(body.take("databaseId"),"databaseId");
    const auto pickedField=body.take("fieldName").toString();
    QByteArray path="/api/v2";
    QStringList target;
    if (operation.scope>=Scope::Tenants) path += "/tenants";
    if (!tenant.isEmpty()) {
        path += '/' + QUrl::toPercentEncoding(tenant);
        target << tenant;
    }
    if (operation.scope>=Scope::Databases) path += "/databases";
    if (!database.isEmpty()) {
        path += '/' + QUrl::toPercentEncoding(database);
        target << database;
    }
    if (operation.scope>=Scope::Collections) path += "/collections";
    if (!collection.isEmpty()) {
        path += '/' + QUrl::toPercentEncoding(collection);
        target << collection;
    }
    if (!id.isEmpty()) {
        path += '/' + id.toLatin1();
        target << id;
    }
    path += operation.suffix;
    if (operation.confirm && confirmation!=target.join('/'))
        fail("请将 confirm 设置为完整目标 " + target.join('/') + "。");
    if ((name=="dropCollection" || name=="dropDatabase") && !responseOptions.contains("expectedId"))
        fail("删除前需要从目录读取对象的 UUID。");
    if (name=="createTenant" || name=="createDatabase" || name=="createCollection") pathName(body.value("name"),"name");
    if (name=="updateCollection" && body.isEmpty()) fail("请填写集合名称、元数据或索引配置。");
    if (body.contains("new_name")) pathName(body.value("new_name"),"new_name");
    if (name=="forkCollection") pathName(body.value("new_name"),"new_name");
    if (name=="updateTenant") pathName(body.value("resource_name"),"resource_name");
    if (name=="insert" || name=="upsert" || name=="update") validateBatch(body,name=="update");
    if (body.contains("ids")) validateIds(body.value("ids"));
    for (const auto* field : {"where","where_document","metadata","configuration","schema","new_metadata","new_configuration"})
        if (body.contains(field) && !body.value(field).isObject()) fail(QString::fromLatin1(field) + " 必须是 JSON 对象。");
    if (name=="delete" && !body.contains("ids") && body.value("where").toObject().isEmpty() &&
        body.value("where_document").toObject().isEmpty()) fail("删除记录需要明确的 ID 或过滤条件。");
    if (body.contains("include")) {
        const auto include=body.value("include");
        if (!include.isArray()) fail("include 必须是字段数组。");
        for (const auto& field : include.toArray())
            if (!QStringList{"documents","metadatas","embeddings","uris","distances"}.contains(field.toString()) ||
                (name=="get" && field=="distances")) fail("include 中的返回字段无效。");
    }
    if (operation.shape==Shape::ConditionalRecord &&
        (validateIds(body.value("ids"))!=1 || limits.maxRows<1))
        fail("Chroma 条件编辑需要明确的单条记录。");
    if (operation.shape==Shape::ConditionalCommit) {
        const auto ids=body.value("read_ids");
        const auto ops=body.value("operations").toArray();
        const auto edit=ops.isEmpty()?QJsonObject{}:ops.first().toObject();
        const auto action=edit.value("operation").toString();
        const auto payload=edit.value("payload").toObject();
        if (validateIds(ids)!=1 || ops.size()!=1 || edit.size()!=2 || payload.value("ids")!=ids ||
            (action!="update" && action!="delete"))
            fail("Chroma 条件提交只能处理读取过的单条记录。");
        auto token=body.value("read_token").toString();
        if (body.value("read_token").isDouble())
            token=QString::number(jsonInteger(body.value("read_token"),-1));
        static const QRegularExpression digits(R"(\A[0-9]{1,19}\z)");
        bool exact=false;
        const auto offset=token.toLongLong(&exact);
        if (!exact || offset<0 || !digits.match(token).hasMatch())
            fail("Chroma 条件事务的读取标记无效。");
        if (action=="update") {
            for (auto field=payload.constBegin();field!=payload.constEnd();++field)
                if (!QStringList{"ids","documents","metadatas","embeddings","uris"}.contains(field.key()))
                    fail("Chroma 条件提交包含未知字段。");
            validateBatch(payload,true);
        } else if (payload.size()!=1) fail("Chroma 条件删除只接受记录 ID。");
        body.remove("read_token");
        auto wire=jsonBody(body);
        wire.chop(1);
        wire+=",\"read_token\":"+QByteArray::number(offset)+'}';
        return {"POST",path,body,{{"Content-Type","application/json"}},name,true,{},wire};
    }
    const auto cap=qBound(1,limits.maxRows,10000);
    QMap<QString,int> url;
    if (name=="collections" || name=="databases" || name=="get") {
        const auto limit=body.contains("limit") ? qMin(cap,integer(body.value("limit"),"limit",1,10000)) :
            name=="get" ? qMin(cap,100) : cap;
        if (name=="get") body["limit"]=limit;
        else { body.remove("limit"); url["limit"]=limit; }
        if (body.contains("offset")) {
            const auto offset=integer(body.value("offset"),"offset",0,1000000000);
            if (name!="get") { body.remove("offset"); url["offset"]=offset; }
        }
    }
    if (name=="query") {
        const auto count=validateEmbeddings(body.value("query_embeddings"),false);
        if (count>qMin(cap,32)) fail("请缩小向量查询批次。");
        const auto requested=body.contains("n_results") ? integer(body.value("n_results"),"n_results",1,10000) : 10;
        body["n_results"]=qMin(requested,cap/count);
    }
    const auto method=QByteArray(operation.method);
    const auto wire=method=="GET" || method=="DELETE" ? QByteArray{} : jsonBody(body);
    // The lookup stores an expected identity separately from the server payload.
    if (!responseOptions.isEmpty()) body=responseOptions;
    VectorServiceRequest request{method,path+scopeQuery(url),std::move(body),
        {{"Content-Type","application/json"}},name,writes,pickedField,wire};
    if (operation.shape==Shape::Records || operation.shape==Shape::Query)
        request.recordScope={{"tenant",tenant},{"database",database},{"collectionId",id}};
    return request;
}

QueryResult decodeChromaResult(const VectorServiceRequest& request, int status, const QByteArray& bytes,
                               QueryLimits limits, const Cancellation& cancel) {
    native::Collector out(limits);
    if (cancel->load()) { out.result.cancelled=true; return std::move(out.result); }
    // A Chroma count can be a top-level JSON number.
    const auto transport=QJsonDocument::fromJson("[" + bytes + "]").array();
    const auto envelope=transport.size()==1 ? transport.first() : QJsonValue(QJsonValue::Undefined);
    const auto data=envelope.toObject();
    const bool conditional=request.operation=="conditionalRecord" || request.operation=="conditionalCommit";
    if (conditional && (status==405 || status==501 || (status==404 && data.isEmpty()))) {
        out.result.error="当前 ChromaDB 服务未提供条件事务接口。结果行编辑和删除需要支持该接口的部署。";
        return std::move(out.result);
    }
    if (request.operation=="conditionalCommit" && status==409) {
        out.result.error="ChromaDB 记录在编辑期间已变化，请重新打开该记录。";
        return std::move(out.result);
    }
    if (status<200 || status>=300 || data.contains("error")) {
        const auto details=data.value("message").toString(data.value("error").toString()).left(2048);
        out.result.error=QString("ChromaDB · HTTP %1").arg(status) + (details.isEmpty() ? QString{} : " · "+details);
        return std::move(out.result);
    }
    const auto expected=request.body.value("expectedId").toString();
    if (!request.writes && !expected.isEmpty() && data.value("id").toString().compare(expected,Qt::CaseInsensitive)!=0)
        fail("ChromaDB 目录的对象 UUID 已变化，请刷新后重新选择。");
    switch (operationFor(request.operation).shape) {
    case Shape::Collections: case Shape::Databases: {
        if (!envelope.isArray()) fail("ChromaDB 返回了无效的目录。");
        QJsonArray rows;
        for (const auto& item : envelope.toArray()) {
            const auto object=item.toObject();
            const auto name=object.value("name");
            const auto id=object.value("id");
            if (!name.isString() || !id.isString()) fail("ChromaDB 目录缺少名称或 UUID。");
            auto metadata=object.value("metadata").toObject();
            rows.append(QJsonObject{{"name",name},{"id",id},{"tenant",object.value("tenant")},
                {"description",metadata.value("description")}});
        }
        return objectRows(rows,{"name","id","tenant","description"},limits,cancel);
    }
    case Shape::Properties:
        if (!envelope.isObject()) fail("ChromaDB 返回了无效的对象属性。");
        return objectRows(propertyRows(data),{"属性","值"},limits,cancel);
    case Shape::Fields:
        if (!envelope.isObject()) fail("ChromaDB 返回了无效的字段定义。");
        return objectRows(fields(data,request.selectedField),{"name","type"},limits,cancel);
    case Shape::Indexes:
        if (!envelope.isObject()) fail("ChromaDB 返回了无效的索引定义。");
        return objectRows(indexRows(data,request.selectedField),{"name","type"},limits,cancel);
    case Shape::Count: {
        const auto count=jsonInteger(envelope,-1);
        if (count<0) fail("ChromaDB 返回了无效的统计值。");
        out.result.columns=QStringList{"总数"};
        out.result.columnTypes=QStringList{"BIGINT"};
        out.add({count});
        return std::move(out.result);
    }
    case Shape::Records: case Shape::ConditionalRecord: case Shape::Query: {
        bool truncated=false;
        const auto rows=recordRows(data,request.operation=="query",limits.maxRows,cancel,truncated);
        auto result=objectRows(rows,{"id","query_index","distance","document","metadata","embedding","uri"},limits,cancel);
        result.truncated |= truncated;
        result.cancelled |= cancel->load();
        if (request.operation=="conditionalRecord") {
            // The read token is a server-side log offset and may exceed JSON double precision.
            const auto exact=QJsonDocument::fromJson(preserveWideJsonIntegers(bytes)).object().value("read_token");
            const auto token=exact.isString() ? exact.toString() : QString::number(jsonInteger(exact,-1));
            bool valid=false;
            const auto offset=token.toLongLong(&valid);
            if (!valid || offset<0 || !data.value("read_token").isDouble()) fail("Chroma 记录缺少有效读取标记。");
            result.vectorReadToken=QString::number(offset);
        } else if (!result.cancelled && !result.cellTruncated) result.vectorRecordScope=request.recordScope;
        return result;
    }
    case Shape::ConditionalCommit: {
        const auto count=jsonInteger(data.value("record_count"),-1);
        if (count!=1) {
            out.result.error="ChromaDB 未确认单条记录的提交结果，请重新读取。";
            out.result.executionUnknown=true;
        } else out.result.affectedRows=count;
        return std::move(out.result);
    }
    case Shape::Mutation:
        if (!data.isEmpty()) return objectRows({data},{"name","id","deleted"},limits,cancel);
        if (!bytes.trimmed().isEmpty() && envelope.isUndefined()) fail("ChromaDB 返回了无效的写入响应。");
        out.result.columns=QStringList{"状态"};
        out.result.columnTypes=QStringList{"TEXT"};
        out.add({QString("已接受")});
        return std::move(out.result);
    }
    fail("ChromaDB 返回了未知的结果格式。");
}

QJsonObject chromaCommand(const CatalogNode& node, bool definition) {
    auto command=nodeScope(node);
    if (node.kind=="vectorDatabases") {
        command.remove("database");
        command["operation"]="databases";
    } else if (node.kind=="vectorDatabase") {
        command["operation"]=definition ? "databaseProperties" : "collections";
        if (definition && !node.key.isEmpty()) command["databaseId"]=node.key;
    } else if (node.kind=="vectorCollections") command["operation"]="collections";
    else if (node.kind=="vectorTenant") command["operation"]="tenant";
    else if (node.kind=="vectorCollection" || node.kind=="vectorFields" || node.kind=="vectorField" ||
             node.kind=="vectorIndexes" || node.kind=="vectorIndex") {
        const auto collectionId = node.kind=="vectorCollection" || node.kind=="vectorFields" || node.kind=="vectorIndexes" ?
            node.key : node.tableProperties.value("vectorCollectionId").toString();
        if (node.kind=="vectorCollection") command["operation"]=definition ? "describe" : "get";
        else if (node.kind=="vectorFields") command["operation"]="fields";
        else if (node.kind=="vectorField") { command["operation"]="describeField"; command["fieldName"]=node.key; }
        else if (node.kind=="vectorIndexes") command["operation"]="indexes";
        else { command["operation"]="describeIndex"; command["fieldName"]=node.key; }
        if (command.value("operation")!="get") command["collectionName"]=node.object;
        if (!collectionId.isEmpty()) command["collectionId"]=collectionId;
    } else return {{"operation","info"}};
    return command;
}

QVector<VectorServiceTemplate> chromaTemplates(const CatalogNode& node) {
    QVector<VectorServiceTemplate> templates;
    const auto add=[&](const QString& title,const QString& operation,const QJsonObject& options={}) {
        auto command=nodeScope(node);
        const auto& spec=operationFor(operation);
        for (auto field=options.constBegin();field!=options.constEnd();++field) command[field.key()]=field.value();
        if (spec.scope==Scope::CollectionId) command["collectionId"]=node.key;
        if (spec.scope==Scope::CollectionName) command["collectionName"]=node.object;
        if (spec.confirm) command["confirm"]="";
        command["operation"]=operation;
        templates << VectorServiceTemplate{title,std::move(command),spec.shape==Shape::Mutation};
    };
    const auto& kind=node.kind;
    if (kind=="connection" || kind=="vectorDatabases" || kind=="vectorTenant") {
        add("读取当前身份与授权范围","identity");
        add("新建租户","createTenant",{{"name",""}});
        add("列出租户数据库","databases");
        add("新建数据库","createDatabase",{{"name",""}});
    }
    if (kind=="vectorTenant") add("修改租户显示名称（Cloud）","updateTenant",{{"resource_name",""}});
    if (kind=="vectorDatabase") {
        add("查看集合数量","collectionsCount");
        if (!node.key.isEmpty()) add("删除数据库及其集合","dropDatabase",{{"databaseId",node.key}});
    }
    if (kind=="connection" || kind=="vectorDatabase" || kind=="vectorCollections")
        add("新建集合","createCollection",{{"name",""}});
    if (kind=="vectorCollection") {
        add("按记录 ID 查询","get",{{"ids",QJsonArray{}}});
        add("相似向量查询","query",{{"query_embeddings",QJsonArray{QJsonArray{}}},{"n_results",10}});
        add("统计记录数","count");
        add("修改集合名称","updateCollection",{{"new_name",""}});
        add("修改集合元数据","updateCollection",{{"new_metadata",QJsonObject{}}});
        add("修改集合索引配置","updateCollection",{{"new_configuration",QJsonObject{}}});
        add("复制集合（支持 Fork 的服务）","forkCollection",{{"new_name",""}});
        const QJsonObject records{{"ids",QJsonArray{}},{"embeddings",QJsonArray{}}};
        add("新增记录","insert",records);
        add("修改记录","update",{{"ids",QJsonArray{}},{"documents",QJsonArray{}}});
        add("新增或替换记录","upsert",records);
        add("删除记录","delete",{{"ids",QJsonArray{}}});
        add("删除集合","dropCollection",{{"collectionId",node.key}});
    }
    return templates;
}
}
