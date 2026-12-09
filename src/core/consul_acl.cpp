#include "quesail/consul_acl.hpp"
#include "../drivers/collector.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <algorithm>

namespace quesail {
namespace {
using native::fail;

QStringList aclFields(const QString& resource,bool creating) {
    if (resource=="policy") return {"Name","Description","Rules","Datacenters"};
    QStringList fields{"Description","Policies","ServiceIdentities","NodeIdentities","TemplatedPolicies"};
    if (resource=="role") fields << "Name";
    else {
        fields << "Roles" << "Local";
        if (creating) fields << "ExpirationTTL" << "ExpirationTime";
    }
    return fields;
}

bool validId(const QString& id) {
    static const QRegularExpression uuid(R"(^[0-9a-fA-F]{8}(-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12}$)");
    return uuid.match(id).hasMatch();
}

QJsonObject visibleAcl(const QString& resource,const QJsonObject& record) {
    QJsonObject out;
    auto fields=aclFields(resource,true);
    fields << "ID" << "AccessorID" << "Hash" << "Namespace" << "Partition" << "AuthMethod" << "CreateTime";
    for (const auto& field : fields)
        if (record.contains(field)) out[field]=record.value(field);
    return out;
}
}

bool isConsulAclMutation(const QString& operation) {
    return operation=="aclCreate" || operation=="aclUpdate" || operation=="aclDelete";
}

QString consulAclResource(const CatalogNode& node) {
    if (node.kind=="consulTokens" || node.kind=="consulToken") return "token";
    if (node.kind=="consulRoles" || node.kind=="consulRole") return "role";
    if (node.kind=="consulPolicies" || node.kind=="consulPolicy") return "policy";
    return {};
}

QJsonObject consulAclCommand(const CatalogNode& node) {
    const auto resource=consulAclResource(node);
    if (resource.isEmpty()) return {{"operation","aclSelf"}};
    if (node.object.isEmpty()) return {{"operation","aclList"},{"resource",resource}};
    return {{"operation","aclGet"},{"resource",resource},{"id",node.object}};
}

ConsulKvRequest consulAclRequest(const ConnectionProfile& profile,const QJsonObject& command) {
    const auto operation=command.value("operation").toString();
    const auto resource=command.value("resource").toString();
    const bool write=isConsulAclMutation(operation);
    if (profile.driver!=DatabaseKind::Consul || (profile.readOnly && write)) fail("该连接未启用 Consul ACL 写入。");
    if (operation=="aclSelf" && command.size()==1) return {"GET","/v1/acl/token/self",{},operation,"token"};
    if (resource!="token" && resource!="role" && resource!="policy") fail("请选择令牌、角色或策略。");
    const auto path="/v1/acl/"+resource.toLatin1();
    const auto id=command.value("id").toString();
    if (operation=="aclList" && command.size()==2)
        return {"GET",resource=="policy" ? QByteArray("/v1/acl/policies") : path+'s',{},operation,resource};
    if (operation=="aclGet" && command.size()==3 && validId(id))
        return {"GET",path+'/'+id.toLatin1()+"?consistent",{},operation,resource};
    if (operation=="aclDelete" && command.size()==5 && validId(id) && id==command.value("confirm").toString() &&
        !command.value("expectedHash").toString().isEmpty())
        return {"DELETE",path+'/'+id.toLatin1(),{},operation,resource,true};
    const bool create=operation=="aclCreate";
    if ((!create && operation!="aclUpdate") || command.size()!=(create ? 3 : 5) ||
        (!create && (!validId(id) || command.value("expectedHash").toString().isEmpty())) ||
        !command.value("properties").isObject()) fail("无效的 Consul ACL 操作。");
    const auto properties=command.value("properties").toObject();
    const auto fields=aclFields(resource,create);
    for (auto it=properties.constBegin(); it!=properties.constEnd(); ++it)
        if (!fields.contains(it.key())) fail("此 ACL 属性不可修改：" + it.key());
    if (resource!="token" && properties.value("Name").toString().trimmed().isEmpty())
        fail("请填写 ACL 对象名称。");
    if (resource=="policy" && !properties.value("Rules").isString()) fail("规则必须为 HCL 文本。");
    const auto body=QJsonDocument(properties).toJson(QJsonDocument::Compact);
    if (body.size()>512*1024) fail("ACL 属性超过 512 KiB。");
    return {"PUT",create ? path : path+'/'+id.toLatin1(),body,operation,resource,true};
}

QueryResult decodeConsulAcl(const ConsulKvRequest& request,int status,const QByteArray& bytes,QueryLimits limits,
                           const Cancellation& cancel,QString* newToken) {
    native::Collector out(limits);
    if (cancel->load()) { out.result.cancelled=true; return std::move(out.result); }
    if (status<200 || status>=300) {
        out.result.error=status==401 || status==403 ? QString("当前令牌缺少此 ACL 操作的权限。") :
            status==404 ? QString("ACL 对象不存在，或当前集群未启用 ACL。") : QString("Consul ACL 返回 HTTP %1。").arg(status);
        out.result.executionUnknown=request.writes && status>=500;
        return std::move(out.result);
    }
    const auto doc=QJsonDocument::fromJson(bytes);
    if (request.operation=="aclDelete") {
        if (bytes.trimmed()=="true") out.result.affectedRows=1;
        else {
            out.result.error="Consul 未确认删除。";
            out.result.executionUnknown=bytes.trimmed()!="false";
        }
        return std::move(out.result);
    }
    const bool list=request.operation=="aclList";
    if ((list && !doc.isArray()) || (!list && !doc.isObject())) {
        out.result.error="Consul 返回了无效的 ACL 响应。";
        out.result.executionUnknown=request.writes;
        return std::move(out.result);
    }
    out.result.columns=QStringList{"ID","名称","说明","版本","属性"};
    out.result.columnTypes=QStringList{"TEXT","TEXT","TEXT","TEXT","JSON"};
    const auto records=list ? doc.array() : QJsonArray{doc.object()};
    for (const auto& item : records) {
        if (cancel->load()) { out.result.cancelled=true; break; }
        const auto object=item.toObject();
        const auto id=object.value(request.key=="token" ? "AccessorID" : "ID").toString();
        if (!validId(id) || (request.operation=="aclGet" && !request.path.endsWith('/'+id.toLatin1()+"?consistent")))
            continue;
        const auto visible=QString::fromUtf8(QJsonDocument(visibleAcl(request.key,object)).toJson(QJsonDocument::Compact));
        const auto name=object.value("Name").toString(id);
        const auto description=object.value("Description").toString();
        const auto hash=object.value("Hash").toString();
        if (std::max({visible.toUtf8().size(),name.toUtf8().size(),description.toUtf8().size(),hash.toUtf8().size()})>limits.maxCellBytes) {
            out.result.cellTruncated=true;
            if (!out.add({id,id,QString{},hash.left(limits.maxCellBytes),QVariant{}})) break;
        } else if (!out.add({id,name,description,hash,visible})) break;
        if (request.writes) {
            out.result.affectedRows=1;
            if (newToken && request.key=="token" && request.operation=="aclCreate")
                *newToken=object.value("SecretID").toString();
        }
    }
    if (!list && out.result.rows.isEmpty() && !out.result.cancelled) {
        out.result.error="Consul 未返回 ACL 对象标识。";
        out.result.executionUnknown=request.writes;
    }
    return std::move(out.result);
}

CatalogResult consulAclCatalog(Database& database,const CatalogNode& parent,const Cancellation& cancel) {
    CatalogResult out;
    const auto resource=consulAclResource(parent);
    if (parent.kind=="consulAcl") {
        for (const auto& entry : QVector<QPair<QString,QString>>{{"consulTokens","令牌"},{"consulRoles","角色"},{"consulPolicies","策略"}}) {
            auto child=parent;
            child.kind=entry.first;
            child.name=entry.second;
            child.expandable=true;
            out.nodes << std::move(child);
        }
    } else if (!resource.isEmpty() && parent.object.isEmpty()) {
        const auto command=QString::fromUtf8(QJsonDocument(consulAclCommand(parent)).toJson(QJsonDocument::Compact));
        const auto result=database.execute(command,{2048,8*1024*1024,65536},cancel);
        out.error=result.error;
        out.cancelled=result.cancelled;
        out.truncated=result.truncated || result.cellTruncated;
        const auto kind=resource=="token" ? "consulToken" : resource=="role" ? "consulRole" : "consulPolicy";
        for (const auto& row : result.rows) {
            auto child=parent;
            child.kind=kind;
            child.object=row.value(0).toString();
            child.name=row.value(1).toString();
            child.detail=row.value(2).toString();
            if (resource=="token" && !child.detail.isEmpty()) child.name=child.detail;
            child.expandable=false;
            out.nodes << std::move(child);
        }
    }
    return out;
}

}
