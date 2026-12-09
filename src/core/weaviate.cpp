#include "vector_service_internal.hpp"
#include "../drivers/collector.hpp"
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrl>
#include <QUuid>
#include <algorithm>
#include <cmath>

namespace quesail::vector_service {
namespace {
using native::fail;

enum class Shape { Collections, Aliases, Definition, Fields, Indexes, PropertyIndexes, Objects, Object, Graph, Tenants, Tenant, Mutation,
    UserList, RoleList, AccountInfo, Credential };
struct Operation {
    const char *name, *method, *suffix;
    QStringList allowed;
    Shape shape;
    bool collection = true, confirm = false;
};

const Operation& operationFor(const QString& name) {
    using S = Shape;
    static const QVector<Operation> operations{
        {"collections","GET","/schema",{},S::Collections,false},
        {"aliases","GET","/aliases",{},S::Aliases,false},
        {"alias","GET","/aliases",{"aliasName"},S::Aliases,false},
        {"describe","GET","",{},S::Definition},
        {"definitionJson","GET","",{},S::Definition},
        {"fields","GET","",{},S::Fields},
        {"describeField","GET","",{"fieldName"},S::Fields},
        {"indexes","GET","",{},S::Indexes},
        {"describeIndex","GET","",{"indexName"},S::Indexes},
        {"propertyIndexes","GET","/indexes",{},S::PropertyIndexes},
        {"propertyIndex","GET","/indexes",{"fieldName","indexName"},S::PropertyIndexes},
        {"tenants","GET","/tenants",{},S::Tenants},
        {"tenant","GET","/tenants",{"tenant"},S::Tenant},
        {"objects","GET","/objects",{"tenant","limit","after","offset","sort","order","include"},S::Objects},
        {"object","GET","/objects",{"tenant","id","include","consistency_level"},S::Object},
        {"query","POST","/graphql",{"tenant","properties","nearVector","nearText","bm25","hybrid","where","sort","limit","offset"},
            S::Graph},
        {"createCollection","POST","/schema",{"definition"},S::Mutation},
        {"updateCollection","PUT","",{"definition"},S::Mutation,true,true},
        {"dropCollection","DELETE","",{},S::Mutation,true,true},
        {"addField","POST","/properties",{"property"},S::Mutation},
        {"upsertPropertyIndex","PUT","/properties",{"fieldName","indexName","config"},S::Mutation,true,true},
        {"dropPropertyIndex","DELETE","/properties",{"fieldName","indexName"},S::Mutation,true,true},
        {"rebuildPropertyIndex","POST","/properties",{"fieldName","indexName"},S::Mutation,true,true},
        {"cancelPropertyIndex","POST","/properties",{"fieldName","indexName"},S::Mutation,true,true},
        {"insert","POST","/objects",{"tenant","id","properties","vector","vectors","consistency_level"},S::Mutation},
        {"update","PATCH","/objects",{"tenant","id","properties","vector","vectors","consistency_level"},S::Mutation,true,true},
        {"delete","DELETE","/objects",{"tenant","id","consistency_level"},S::Mutation,true,true},
        {"createTenant","POST","/tenants",{"tenant","activityStatus"},S::Mutation},
        {"updateTenant","PUT","/tenants",{"tenant","activityStatus"},S::Mutation,true,true},
        {"dropTenant","DELETE","/tenants",{"tenant"},S::Mutation,true,true},
        {"createAlias","POST","/aliases",{"aliasName","target"},S::Mutation,false},
        {"retargetAlias","PUT","/aliases",{"aliasName","target"},S::Mutation,false,true},
        {"dropAlias","DELETE","/aliases",{"aliasName"},S::Mutation,false,true},
        {"accountListUsers","GET","/users/db",{},S::UserList,false},
        {"accountListRoles","GET","/authz/roles",{},S::RoleList,false},
        {"accountOwnInfo","GET","/users/own-info",{},S::AccountInfo,false},
        {"accountUser","GET","/authz/users",{"principal"},S::RoleList,false},
        {"accountRole","GET","/authz/roles",{"principal"},S::AccountInfo,false},
        {"accountCreateUser","POST","/users/db",{"principal"},S::Credential,false},
        {"accountRotateKey","POST","/users/db",{"principal"},S::Credential,false},
        {"accountDropUser","DELETE","/users/db",{"principal"},S::Mutation,false},
        {"accountEnableUser","POST","/users/db",{"principal"},S::Mutation,false},
        {"accountDisableUser","POST","/users/db",{"principal"},S::Mutation,false},
        {"accountCreateRole","POST","/authz/roles",{"principal"},S::Mutation,false},
        {"accountDropRole","DELETE","/authz/roles",{"principal"},S::Mutation,false},
        {"accountGrantRole","POST","/authz/users",{"principal","role"},S::Mutation,false},
        {"accountRevokeRole","POST","/authz/users",{"principal","role"},S::Mutation,false},
        {"accountGrantPrivilege","POST","/authz/roles",{"principal","permission"},S::Mutation,false},
        {"accountRevokePrivilege","POST","/authz/roles",{"principal","permission"},S::Mutation,false},
    };
    const auto found = std::find_if(operations.cbegin(), operations.cend(),
        [&](const auto &operation) { return name == QLatin1String(operation.name); });
    if (found == operations.cend()) fail("未知的 Weaviate 命令。请选择工作区模板中的操作。");
    return *found;
}

QString identifier(const QJsonValue& value, const QString& label, bool collection = false) {
    static const QRegularExpression names(R"(^[_A-Za-z][_A-Za-z0-9]{0,254}$)");
    const auto name = value.toString();
    if (!names.match(name).hasMatch() || name.startsWith("__") ||
        (collection && (!name.front().isUpper() || name.front() == '_')))
        fail(label + " 必须符合 Weaviate 命名规则。");
    return name;
}

QString tenantName(const QJsonValue& value) {
    static const QRegularExpression names(R"(^[-_A-Za-z0-9]{1,64}$)");
    const auto name = value.toString();
    if (!names.match(name).hasMatch()) fail("tenant 必须是有效的租户名称。");
    return name;
}

QString objectId(const QJsonValue& value) {
    const auto id = value.toString();
    static const QRegularExpression uuid(R"(^[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}$)");
    if (!uuid.match(id).hasMatch()) fail("id 必须是 UUID。");
    return id.toLower();
}

QByteArray accountPathSegment(const QJsonValue& value) {
    const auto name=value.toString();
    if (name.isEmpty() || name.toUtf8().size()>256 || name=="." || name==".." || name.contains('/') || name.contains('\\'))
        fail("Weaviate 账号名称无效。");
    for (auto ch : name) if (ch.category()==QChar::Other_Control) fail("Weaviate 账号名称无效。");
    return QUrl::toPercentEncoding(name);
}

int boundedInteger(const QJsonValue& value, const QString& field, int minimum, int maximum) {
    const auto number = value.toDouble(-1);
    if (number < minimum || number > maximum || number != std::floor(number))
        fail(QString("%1 必须是 %2–%3 之间的整数。").arg(field).arg(minimum).arg(maximum));
    return int(number);
}

QString jsonText(const QJsonValue& value) {
    const auto wrapped = QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(wrapped.mid(1,wrapped.size()-2));
}

QString graphValue(const QJsonValue& value, const QString& field = {}, int level = 0) {
    if (level > 24) fail("Weaviate 查询参数层级过深。");
    if (value.isObject()) {
        const auto object = value.toObject();
        QStringList fields;
        for (auto item = object.constBegin(); item != object.constEnd(); ++item) {
            const auto name = identifier(item.key(),"GraphQL 参数");
            fields << name + ':' + graphValue(item.value(), name, level + 1);
        }
        return '{' + fields.join(',') + '}';
    }
    if (value.isArray()) {
        QStringList items;
        for (const auto& item : value.toArray()) items << graphValue(item, field, level + 1);
        return '[' + items.join(',') + ']';
    }
    if (field == "operator" || field == "order" || field == "fusionType") return identifier(value,field);
    return jsonText(value);
}

QString graphQuery(const QString& collection, const QJsonObject& body) {
    QStringList properties, args;
    if (body.contains("properties") && !body.value("properties").isArray()) fail("properties 必须是字段名称数组。");
    const auto projection = body.value("properties").toArray();
    if (projection.size() > 128) fail("一次查询最多返回 128 个属性。");
    for (const auto& name : projection) properties << identifier(name,"属性");
    properties.removeDuplicates();
    const bool semantic = body.contains("nearVector") || body.contains("nearText");
    const bool scored = body.contains("bm25") || body.contains("hybrid");
    properties << (semantic ? "_additional { id distance }" : scored ? "_additional { id score }" : "_additional { id }");
    for (auto field = body.constBegin(); field != body.constEnd(); ++field)
        if (field.key() != "properties") args << field.key() + ':' + graphValue(field.value(),field.key());
    return "{Get{" + collection + '(' + args.join(',') + "){" + properties.join(' ') + "}}}";
}

QByteArray nativeQuery(const QMap<QString,QString>& terms) {
    QByteArray query;
    for (auto field = terms.constBegin(); field != terms.constEnd(); ++field) {
        query += query.isEmpty() ? '?' : '&';
        query += field.key().toLatin1() + '=' + QUrl::toPercentEncoding(field.value());
    }
    return query;
}

QJsonArray propertyRows(const QJsonObject& object) {
    QJsonArray rows;
    for (auto property = object.constBegin(); property != object.constEnd(); ++property)
        rows.append(QJsonObject{{"属性",property.key()},{"值",property.value()}});
    return rows;
}

QJsonObject flattenObject(const QJsonObject& object) {
    auto row = object;
    const auto properties = row.value("properties").toObject();
    for (auto field = properties.constBegin(); field != properties.constEnd(); ++field)
        row.insert("properties." + field.key(),field.value());
    return row;
}

QJsonArray indexRows(const QJsonObject& object, const QString& selected) {
    QJsonArray rows;
    const auto append = [&](const QString& name, const QString& type, const QJsonValue& config) {
        if (selected.isEmpty() || selected==name)
            rows.append(QJsonObject{{"name",name},{"type",type},{"config",config}});
    };
    if (object.contains("vectorIndexConfig"))
        append("vector",object.value("vectorIndexType").toString(),object.value("vectorIndexConfig"));
    if (object.contains("invertedIndexConfig"))
        append("inverted","inverted",object.value("invertedIndexConfig"));
    const auto vectors = object.value("vectorConfig").toObject();
    for (auto item = vectors.constBegin(); item != vectors.constEnd(); ++item)
        append("vector." + item.key(),item.value().toObject().value("vectorIndexType").toString(),item.value());
    return rows;
}

}

VectorServiceRequest weaviateRequest(const ConnectionProfile& profile, const QJsonObject& command, QueryLimits limits) {
    const auto name = command.value("operation").toString();
    const auto& operation = operationFor(name);
    const bool writes = operation.shape == Shape::Mutation || operation.shape == Shape::Credential;
    if (writes && profile.readOnly) fail("此 Weaviate 连接处于只读模式。");
    auto body = command;
    body.remove("operation");
    const auto confirmation = body.take("confirm").toString();
    const auto collection = operation.collection ? identifier(body.take("collectionName"),"collectionName",true) : QString{};
    for (auto field = body.constBegin(); field != body.constEnd(); ++field)
        if (!operation.allowed.contains(field.key())) fail(name + " 不支持参数 " + field.key() + "。");
    const auto tenant = body.contains("tenant") ? tenantName(body.value("tenant")) : QString{};
    const auto prefix = QByteArray("/v1");
    auto path = prefix + operation.suffix;
    const bool objects = QByteArray(operation.suffix)=="/objects";
    const bool tenants = QByteArray(operation.suffix)=="/tenants";
    if (operation.collection && !objects && name!="query" && name!="createCollection")
        path = prefix + "/schema/" + collection.toLatin1() + operation.suffix;
    QString id, selectedField;
    QString propertyIndex;
    if (body.contains("id")) id = objectId(body.value("id"));
    if (name=="describeField") selectedField=identifier(body.take("fieldName"),"fieldName");
    if (name=="describeIndex") selectedField=body.take("indexName").toString();
    if (name.endsWith("PropertyIndex") || name=="propertyIndex") {
        const auto field=identifier(body.take("fieldName"),"fieldName");
        const auto index=body.take("indexName").toString();
        if (!QStringList{"filterable","searchable","rangeFilters"}.contains(index)) fail("请选择原生属性索引类型。");
        propertyIndex=field + " · " + index;
        if (name=="propertyIndex") selectedField=propertyIndex;
        else {
            path += '/' + field.toLatin1() + "/index/" + index.toLatin1();
            if (name=="rebuildPropertyIndex") path += "/rebuild";
            if (name=="cancelPropertyIndex") path += "/cancel";
        }
        if (name=="upsertPropertyIndex") {
            if (!body.value("config").isObject()) fail("config 必须是索引设置对象。");
            body=body.value("config").toObject();
            for (auto field=body.constBegin(); field!=body.constEnd(); ++field)
                if (!QStringList{"tokenization","algorithm"}.contains(field.key()) || !field.value().isString())
                    fail("索引设置只支持 tokenization 和 algorithm 字符串。");
        }
    }
    QMap<QString,QString> url;
    if (body.contains("consistency_level")) {
        const auto value=body.take("consistency_level").toString();
        if (!QStringList{"ONE","QUORUM","ALL"}.contains(value)) fail("consistency_level 必须是 ONE、QUORUM 或 ALL。");
        url["consistency_level"]=value;
    }
    if (name=="objects" || name=="object") {
        if (!tenant.isEmpty()) url["tenant"]=tenant;
        if (body.contains("include")) {
            const auto field=body.value("include").toString();
            if (!QStringList{"vector","classification","vector,classification"}.contains(field)) fail("include 的值无效。");
            url["include"]=field;
        }
        if (name=="objects") {
            url["class"]=collection;
            const auto cap=qBound(1,limits.maxRows,10000);
            url["limit"]=QString::number(body.contains("limit") ? qMin(cap,boundedInteger(body.value("limit"),"limit",1,10000)) : qMin(cap,100));
            if (body.contains("after")) {
                if (body.contains("sort") || body.contains("order") || body.contains("offset"))
                    fail("使用 after 翻页时请选择默认顺序，移除 offset 和排序。");
                url["after"]=objectId(body.value("after"));
            }
            if (body.contains("sort")) url["sort"]=identifier(body.value("sort"),"sort");
            if (body.contains("offset")) url["offset"]=QString::number(boundedInteger(body.value("offset"),"offset",0,100000));
            if (body.contains("order")) {
                const auto order=body.value("order").toString();
                if (!body.contains("sort") || !QStringList{"asc","desc"}.contains(order)) fail("order 需要 sort 字段和 asc 或 desc。");
                url["order"]=order;
            }
        } else path += '/' + collection.toLatin1() + '/' + objectId(body.value("id")).toLatin1();
        body = {};
    } else if (name=="query") {
        const auto cap=qBound(1,limits.maxRows,10000);
        body["limit"]=body.contains("limit") ? qMin(cap,boundedInteger(body.value("limit"),"limit",1,10000)) : qMin(cap,100);
        int modes=0;
        for (const auto* mode : {"nearVector","nearText","bm25","hybrid"}) {
            if (!body.contains(mode)) continue;
            ++modes;
            if (body.value(mode).toObject().isEmpty()) fail(QString::fromLatin1(mode) + " 必须是非空对象。");
        }
        if (modes>1) fail("一次查询请选择一种检索方式。");
        if (body.contains("offset")) boundedInteger(body.value("offset"),"offset",0,100000);
        body = {{"query",graphQuery(collection,body)}};
        selectedField=collection;
    } else if (name=="createCollection" || name=="updateCollection") {
        body=body.value("definition").toObject();
        if (name=="updateCollection" && (!body.value("properties").isArray() ||
            identifier(body.value("class"),"definition.class",true) != collection))
            fail("修改集合需要从定义中保留原集合名和完整属性列表。");
        if (body.isEmpty()) fail("请填写集合 definition。");
        if (body.contains("class") && body.value("class").toString()!=collection) fail("definition.class 与目标集合不一致。");
        body["class"]=collection;
    } else if (name=="addField") {
        body=body.value("property").toObject();
        identifier(body.value("name"),"property.name");
        if (body.value("dataType").toArray().isEmpty()) fail("property.dataType 必须是非空数组。");
    } else if (name=="insert" || name=="update" || name=="delete") {
        if (name!="insert") {
            id=objectId(body.value("id"));
            path += '/' + collection.toLatin1() + '/' + id.toLatin1();
        }
        if (name=="delete") {
            if (!tenant.isEmpty()) url["tenant"]=tenant;
            body={};
        } else {
            if (body.value("properties").toObject().isEmpty() && !body.value("vector").isArray() && !body.value("vectors").isObject())
                fail("请输入属性或向量数据。");
            body["class"]=collection;
            if (!id.isEmpty()) body["id"]=id;
        }
    } else if (name=="tenant") {
        path += '/' + tenantName(body.value("tenant")).toLatin1();
        body={};
    }
    if (operation.confirm) {
        QStringList target;
        if (!collection.isEmpty()) target << collection;
        if (tenants || !tenant.isEmpty()) {
            if (tenant.isEmpty()) fail("请填写租户名称。");
            target << tenant;
        }
        if (!id.isEmpty()) target << id;
        if (!propertyIndex.isEmpty()) target << propertyIndex;
        if (target.isEmpty()) target << identifier(body.value("aliasName"),"aliasName",true);
        const auto expected=target.join('/');
        if (confirmation!=expected) fail("请将 confirm 设置为完整目标 " + expected + "。");
    }
    QByteArray wire;
    if (tenants && writes) {
        const auto member=tenantName(body.value("tenant"));
        if (name=="dropTenant") wire=QJsonDocument(QJsonArray{member}).toJson(QJsonDocument::Compact);
        else {
            const auto status=body.value("activityStatus").toString("ACTIVE");
            if (!QStringList{"ACTIVE","INACTIVE","OFFLOADED"}.contains(status) ||
                (name=="createTenant" && status=="OFFLOADED")) fail("activityStatus 不支持此租户操作。");
            wire=QJsonDocument(QJsonArray{QJsonObject{{"name",member},{"activityStatus",status}}}).toJson(QJsonDocument::Compact);
        }
    }
    if (name=="alias" || name=="createAlias" || name=="retargetAlias" || name=="dropAlias") {
        const auto alias=identifier(body.value("aliasName"),"aliasName",true);
        if (name!="createAlias") path += '/' + alias.toLatin1();
        if (name=="createAlias" || name=="retargetAlias") {
            body={{"class",identifier(body.value("target"),"target",true)}};
            if (name=="createAlias") body["alias"]=alias;
        } else body={};
    }
    if (name.startsWith("account") && operation.allowed.contains("principal")) {
        const auto principal=body.take("principal");
        const auto segment=accountPathSegment(principal);
        if (name!="accountCreateRole") path += '/' + segment;
        if (name=="accountUser") path += "/roles/db";
        if (name=="accountCreateRole") body={{"name",principal},{"permissions",QJsonArray{}}};
        if (name=="accountRotateKey") path += "/rotate-key";
        if (name=="accountEnableUser") path += "/activate";
        if (name=="accountDisableUser") path += "/deactivate";
        if (name=="accountGrantRole" || name=="accountRevokeRole") {
            path += name=="accountGrantRole" ? "/assign" : "/revoke";
            const auto role=body.take("role");
            accountPathSegment(role);
            body={{"roles",QJsonArray{role}},{"userType","db"}};
        }
        if (name=="accountGrantPrivilege" || name=="accountRevokePrivilege") {
            path += name=="accountGrantPrivilege" ? "/add-permissions" : "/remove-permissions";
            const auto permission=body.take("permission").toObject();
            if (!permission.value("action").isString()) fail("Weaviate 权限名称无效。");
            body={{"permissions",QJsonArray{permission}}};
            if (name=="accountGrantPrivilege") body["name"]=principal;
        }
    }
    VectorServiceRequest request{QByteArray(operation.method),path+nativeQuery(url),std::move(body),
        {{"Content-Type","application/json"}},name,writes,selectedField,wire};
    if (operation.shape==Shape::Objects || operation.shape==Shape::Object || operation.shape==Shape::Graph)
        request.recordScope={{"collection",collection},{"tenant",tenant},{"idColumn",name=="query"?"_id":"id"}};
    return request;
}

QueryResult decodeWeaviateResult(const VectorServiceRequest& request, int status, const QByteArray& bytes,
                                  QueryLimits limits, const Cancellation& cancel) {
    native::Collector out(limits);
    if (cancel->load()) { out.result.cancelled=true; return std::move(out.result); }
    const auto document=QJsonDocument::fromJson(bytes);
    const auto data=document.object();
    const auto errors=data.value("errors").toArray();
    if (status<200 || status>=300 || !errors.isEmpty()) {
        const auto messages=errors.isEmpty() ? data.value("error").toArray() : errors;
        QStringList details;
        for (const auto& item : messages) if (details.size()<5) details << item.toObject().value("message").toString().left(512);
        out.result.error=QString("Weaviate · HTTP %1").arg(status);
        if (!details.isEmpty()) out.result.error += " · " + details.join("；");
        return std::move(out.result);
    }
    const auto shape=operationFor(request.operation).shape;
    if (shape != Shape::Mutation && document.isNull()) fail("Weaviate 返回了无效的 JSON。");
    switch (shape) {
    case Shape::Collections: {
        const auto classes=data.value("classes");
        if (!classes.isArray() && !classes.isNull() && !classes.isUndefined()) fail("Weaviate 返回了无效的集合目录。");
        QJsonArray entries;
        for (const auto& item : classes.toArray()) {
            const auto entry=item.toObject();
            entries.append(QJsonObject{{"name",entry.value("class")},{"description",entry.value("description")},
                {"multiTenant",entry.value("multiTenancyConfig").toObject().value("enabled").toBool()}});
        }
        return objectRows(entries,{"name","description","multiTenant"},limits,cancel);
    }
    case Shape::Aliases: {
        QJsonArray source;
        if (request.operation=="alias") source=QJsonArray{data};
        else {
            if (data.contains("aliases") && !data.value("aliases").isArray() && !data.value("aliases").isNull())
                fail("Weaviate 返回了无效的别名目录。");
            source=data.value("aliases").toArray();
        }
        return objectRows(source,{"alias","class"},limits,cancel);
    }
    case Shape::Definition:
    case Shape::Tenant:
        if (!document.isObject()) fail("Weaviate 返回了无效的对象定义。");
        if (request.operation=="definitionJson") return objectRows({QJsonObject{{"definition",data}}},{"definition"},limits,cancel);
        return objectRows(propertyRows(data),{"属性","值"},limits,cancel);
    case Shape::Fields: {
        const auto fields=data.value("properties");
        if (!fields.isArray() && !fields.isNull() && !fields.isUndefined()) fail("Weaviate 返回了无效的属性定义。");
        QJsonArray rows;
        for (const auto& item : fields.toArray()) {
            auto field=item.toObject();
            if (!request.selectedField.isEmpty() && field.value("name").toString()!=request.selectedField) continue;
            QStringList types;
            for (const auto& type : field.value("dataType").toArray()) types << type.toString();
            field["type"]=types.join(", ");
            rows.append(field);
        }
        return objectRows(rows,{"name","type","description"},limits,cancel);
    }
    case Shape::Indexes:
        if (!document.isObject()) fail("Weaviate 返回了无效的索引设置。");
        return objectRows(indexRows(data,request.selectedField),{"name","type"},limits,cancel);
    case Shape::PropertyIndexes: {
        const auto properties=data.value("properties");
        if (!properties.isArray() && !properties.isNull() && !properties.isUndefined())
            fail("Weaviate 返回了无效的属性索引目录。");
        QJsonArray rows;
        for (const auto& item : properties.toArray()) {
            const auto field=item.toObject().value("name").toString();
            for (const auto& index : item.toObject().value("indexes").toArray()) {
                auto row=index.toObject();
                const auto name=field + " · " + row.value("type").toString();
                if (!request.selectedField.isEmpty() && request.selectedField!=name) continue;
                row["name"]=name;
                row["field"]=field;
                rows.append(row);
            }
        }
        return objectRows(rows,{"name","field","type","status","progress"},limits,cancel);
    }
    case Shape::Tenants:
        if (!document.isArray()) fail("Weaviate 返回了无效的租户列表。");
        return objectRows(document.array(),{"name","activityStatus"},limits,cancel);
    case Shape::Objects: {
        const auto objects=data.value("objects");
        if (!objects.isArray() && !objects.isNull() && !objects.isUndefined()) fail("Weaviate 返回了无效的对象列表。");
        QJsonArray rows;
        bool hasExactScope=true;
        for (const auto& item : objects.toArray()) {
            const auto object=item.toObject();
            hasExactScope &= object.value("class").toString()==request.recordScope.value("collection").toString() &&
                object.value("tenant").toString()==request.recordScope.value("tenant").toString();
            rows.append(flattenObject(object));
        }
        auto result=objectRows(rows,{"id","tenant","properties"},limits,cancel);
        if (hasExactScope && !result.cancelled && !result.cellTruncated) result.vectorRecordScope=request.recordScope;
        if (!rows.isEmpty() && !result.cancelled) {
            const auto id=rows.last().toObject().value("id").toString();
            native::Collector footer({1,4096,1024});
            footer.result.columns=QStringList{"最后一个对象 ID"};
            footer.result.columnTypes=QStringList{"TEXT"};
            footer.add({id});
            result.moreResults << footer.result;
        }
        return result;
    }
    case Shape::Object: {
        if (!data.contains("id")) fail("Weaviate 返回了无效的对象。");
        auto result=objectRows({flattenObject(data)},{"id","tenant","properties"},limits,cancel);
        if (!result.cancelled && !result.cellTruncated &&
            data.value("class").toString()==request.recordScope.value("collection").toString() &&
            data.value("tenant").toString()==request.recordScope.value("tenant").toString())
            result.vectorRecordScope=request.recordScope;
        return result;
    }
    case Shape::Graph: {
        const auto entries=data.value("data").toObject().value("Get").toObject().value(request.selectedField);
        if (!entries.isArray()) fail("Weaviate 返回了无效的 GraphQL 检索结果。");
        QJsonArray rows;
        for (const auto& item : entries.toArray()) {
            auto row=item.toObject();
            const auto additional=row.take("_additional").toObject();
            row.remove("_id");
            for (auto field=additional.constBegin();field!=additional.constEnd();++field)
                row.insert("_" + field.key(),field.value());
            rows.append(row);
        }
        auto result=objectRows(rows,{"_id","_distance","_score"},limits,cancel);
        if (!result.cancelled && !result.cellTruncated) result.vectorRecordScope=request.recordScope;
        return result;
    }
    case Shape::UserList:
        if (!document.isArray()) fail("Weaviate 返回了无效的用户目录。");
        return objectRows(document.array(),{"userId","active","dbUserType"},limits,cancel);
    case Shape::RoleList:
        if (!document.isArray()) fail("Weaviate 返回了无效的角色目录。");
        return objectRows(document.array(),{"name","permissions"},limits,cancel);
    case Shape::AccountInfo:
        if (!document.isObject()) fail("Weaviate 返回了无效的账号信息。");
        return objectRows({data},{"username","name","permissions"},limits,cancel);
    case Shape::Credential: {
        const auto key=data.value("apikey").toString();
        if (key.isEmpty() || key.size()>8192) fail("Weaviate 未返回可读取的 API 密钥，请核对账号状态。");
        out.result.columns=QStringList{"apikey"};
        out.result.columnTypes=QStringList{"TEXT"};
        out.add({key});
        return std::move(out.result);
    }
    case Shape::Mutation:
        if ((request.operation=="update" || request.operation=="delete") && status==204 && bytes.trimmed().isEmpty())
            out.result.affectedRows=1;
        if (!data.isEmpty()) return objectRows({data},{"id","class"},limits,cancel);
        if (document.isArray()) return objectRows(document.array(),{"name","activityStatus"},limits,cancel);
        if (!bytes.trimmed().isEmpty() && document.isNull()) fail("Weaviate 未确认写入结果。");
        out.result.columns=QStringList{"状态"};
        out.result.columnTypes=QStringList{"TEXT"};
        out.add({QString("成功")});
        return std::move(out.result);
    }
    fail("Weaviate 返回了未知的结果格式。");
}

QJsonObject weaviateCommand(const CatalogNode& node, bool definition) {
    if (node.kind=="vectorCollections") return {{"operation","collections"}};
    if (node.kind=="vectorAliases") return {{"operation","aliases"}};
    if (node.kind=="vectorAlias") return {{"operation","alias"},{"aliasName",node.name}};
    QJsonObject command{{"collectionName",node.object}};
    if (node.kind=="vectorCollection" || node.kind=="vectorTenant") {
        command["operation"]=definition ? (node.kind=="vectorTenant" ? "tenant" : "describe") :
            node.kind=="vectorCollection" && node.tableProperties.value("vectorTenants").toBool() ? "tenants" : "objects";
        if (node.kind=="vectorTenant") command["tenant"]=node.key;
    } else if (node.kind=="vectorTenants") command["operation"]="tenants";
    else if (node.kind=="vectorFields") command["operation"]="fields";
    else if (node.kind=="vectorIndexes") command["operation"]="indexes";
    else if (node.kind=="vectorPropertyIndexes") command["operation"]="propertyIndexes";
    else if (node.kind=="vectorPropertyIndex") {
        command["operation"]="propertyIndex";
        command["fieldName"]=node.name.section(" · ",0,0);
        command["indexName"]=node.name.section(" · ",1,1);
    }
    else if (node.kind=="vectorField" || node.kind=="vectorIndex") {
        command["operation"]=node.kind=="vectorField" ? "describeField" : "describeIndex";
        command[node.kind=="vectorField" ? "fieldName" : "indexName"]=node.key;
    } else return {{"operation","info"}};
    return command;
}

QVector<VectorServiceTemplate> weaviateTemplates(const CatalogNode& node) {
    QVector<VectorServiceTemplate> templates;
    const auto add=[&](const QString& label,const QString& operation,QJsonObject command={}) {
        const auto& spec=operationFor(operation);
        if (spec.collection && !node.object.isEmpty()) command["collectionName"]=node.object;
        if (spec.confirm) command["confirm"]="";
        command["operation"]=operation;
        templates << VectorServiceTemplate{label,std::move(command),spec.shape==Shape::Mutation};
    };
    const auto& kind=node.kind;
    if (kind=="connection" || kind=="vectorCollections") {
        add("列出集合","collections");
        add("新建集合","createCollection",{{"collectionName",""},{"definition",QJsonObject{{"properties",QJsonArray{}}}}});
    }
    if (kind=="vectorCollection" || kind=="vectorFields")
        add("添加集合属性","addField",{{"property",QJsonObject{{"name",""},{"dataType",QJsonArray{"text"}}}}});
    if (kind=="vectorPropertyIndexes" || (kind=="vectorField" && node.tableProperties.value("vectorPropertyIndexes").toBool()))
        add("创建或调整属性索引","upsertPropertyIndex",{{"fieldName",kind=="vectorField" ? node.key : QString{}},
            {"indexName","filterable"},{"config",QJsonObject{}}});
    if (kind=="vectorPropertyIndex") {
        QJsonObject target{{"fieldName",node.name.section(" · ",0,0)},{"indexName",node.name.section(" · ",1,1)}};
        add("重建属性索引","rebuildPropertyIndex",target);
        add("取消索引任务","cancelPropertyIndex",target);
        add("删除属性索引","dropPropertyIndex",target);
        target["config"]=QJsonObject{};
        add("调整属性索引","upsertPropertyIndex",target);
    }
    if (kind=="vectorCollection") {
        add("修改集合定义","updateCollection",{{"definition",QJsonObject{{"class",node.object},{"properties",QJsonArray{}}}}});
        if (node.tableProperties.value("vectorAliasesEnabled").toBool())
            add("创建集合别名","createAlias",{{"aliasName",""},{"target",node.object}});
        add("删除集合","dropCollection");
    }
    if (kind=="vectorTenants" || (kind=="vectorCollection" && node.tableProperties.value("vectorTenants").toBool()))
        add("新建租户","createTenant",{{"tenant",""},{"activityStatus","ACTIVE"}});
    if (kind=="vectorTenant") {
        add("修改租户状态","updateTenant",{{"tenant",node.key},{"activityStatus","ACTIVE"}});
        add("删除租户","dropTenant",{{"tenant",node.key}});
    }
    if (kind=="vectorCollection" || kind=="vectorTenant") {
        const auto scoped = kind=="vectorTenant" ? QJsonObject{{"tenant",node.key}} :
            node.tableProperties.value("vectorTenants").toBool() ? QJsonObject{{"tenant",""}} : QJsonObject{};
        auto query=scoped;
        query["nearVector"]=QJsonObject{{"vector",QJsonArray{}}};
        query["properties"]=QJsonArray{};
        add("向量相似度查询","query",query);
        auto get=scoped;
        get["id"]="";
        add("按 UUID 查找","object",get);
        auto insert=scoped;
        insert["properties"]=QJsonObject{};
        add("插入对象","insert",insert);
        auto update=insert;
        update["id"]="";
        add("修改对象属性","update",update);
        add("删除对象","delete",get);
    }
    if (kind=="vectorAlias") {
        add("修改别名目标","retargetAlias",{{"aliasName",node.name},{"target",node.object}});
        add("删除别名","dropAlias",{{"aliasName",node.name}});
    }
    return templates;
}
}
