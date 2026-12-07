#include "navidog/nacos_accounts.hpp"
#include "../drivers/collector.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrl>

namespace navidog {
namespace {
using native::fail;
constexpr auto adminRole="ROLE_ADMIN";
using Form=QVector<QPair<QByteArray,QString>>;

QString identifier(const QJsonValue& value) {
    const auto text=value.toString();
    if (text.isEmpty() || text.size()>128 || text.trimmed()!=text ||
        text.contains(QRegularExpression("[\\x00-\\x1F\\x7F]")))
        fail("Nacos 用户名或角色名无效。");
    return text;
}

QByteArray encode(const Form& form) {
    QList<QByteArray> parts;
    for (const auto& pair : form) parts << pair.first+'='+QUrl::toPercentEncoding(pair.second);
    return parts.join('&');
}
}

QJsonObject nacosAccountCommand(const ConnectionProfile& profile,const ServerAccountChange& change) {
    using A=AccountAction;
    const bool role=change.principal.kind==PrincipalKind::Role;
    if (!accountActionAvailable(AccountEngine::Nacos,change.action,change.principal,profile.driver))
        fail("此 Nacos 账号操作不可用。");
    QJsonObject command;
    switch (change.action) {
    case A::Create:
        command={{"operation",role ? "accountBind" : "accountCreateUser"}};
        command[role ? "role" : "username"]=change.principal.name;
        if (role) command["username"]=change.extra;
        break;
    case A::Drop:
        command={{"operation",role ? "accountDropRole" : "accountDropUser"}};
        command[role ? "role" : "username"]=change.principal.name;
        break;
    case A::Password:
        command={{"operation","accountPassword"},{"username",change.principal.name}};
        break;
    case A::Grant:
    case A::Revoke:
        if (change.scope==AccountScope::Membership && !role) {
            command={{"operation",change.action==A::Grant ? "accountBind" : "accountUnbind"},
                     {"username",change.principal.name},{"role",change.object}};
        } else if (change.scope==AccountScope::NacosResource && role) {
            command={{"operation",change.action==A::Grant ? "accountGrant" : "accountRevoke"},
                     {"role",change.principal.name},{"resource",change.object},{"action",change.privilege}};
        } else fail("请选择 Nacos 角色或资源权限。");
        break;
    default:
        fail("此 Nacos 账号操作不可用。");
    }
    return command;
}

NacosRequest nacosAccountRequest(const ConnectionProfile& profile,const QJsonObject& command,const QString& password) {
    NacosRequest request;
    request.operation=command.value("operation").toString();
    const auto& op=request.operation;
    const bool users=op=="accountUsers";
    const bool roles=op=="accountRoles";
    const bool permissions=op=="accountPermissions";
    const bool read=users || roles || permissions;
    request.writes=!read;
    if (profile.driver!=DatabaseKind::Nacos || (profile.readOnly && !read)) fail("该连接未启用 Nacos 账号写入。");
    auto allowed=QStringList{"operation"};
    Form parameters;
    const auto add=[&](const char* field) {
        allowed << field;
        const auto value=identifier(command.value(field));
        parameters << qMakePair(QByteArray(field),value);
        return value;
    };
    request.method="GET";
    request.path="/nacos/v3/auth/";
    if (read) {
        request.path+=users ? "user/list" : roles ? "role/list" : "permission/list";
        allowed << "pageNo";
        request.page=command.value("pageNo").toInt(1);
        if (request.page<1 || request.page>26) fail("Nacos 账号分页超出读取上限。");
        parameters << qMakePair(QByteArray("pageNo"),QString::number(request.page))
                   << qMakePair(QByteArray("pageSize"),QString("200"));
        if (command.contains("username") && !permissions) request.dataId=add("username");
        if (command.contains("role") && !users) request.group=add("role");
    } else if (op=="accountCreateUser" || op=="accountDropUser" || op=="accountPassword") {
        request.path+="user";
        const auto user=add("username");
        request.method=op=="accountCreateUser" ? "POST" : op=="accountPassword" ? "PUT" : "DELETE";
        if (op=="accountDropUser" && user==profile.user) fail("无法删除当前连接账号。");
        if (request.method!="DELETE") {
            if (password.isEmpty() || password.size()>1024 || password.contains(QChar(0))) fail("Nacos 密码无效。");
            parameters << qMakePair(request.method=="PUT" ? QByteArray("newPassword") : QByteArray("password"),password);
        }
    } else if (op=="accountBind" || op=="accountUnbind" || op=="accountDropRole") {
        request.path+="role";
        request.method=op=="accountBind" ? "POST" : "DELETE";
        if (add("role")==adminRole) fail("无法从此处管理 Nacos 全局管理员角色。");
        if (op!="accountDropRole") add("username");
    } else if (op=="accountGrant" || op=="accountRevoke") {
        request.path+="permission";
        request.method=op=="accountGrant" ? "POST" : "DELETE";
        if (add("role")==adminRole) fail("无法修改 Nacos 全局管理员角色权限。");
        const auto resource=command.value("resource").toString();
        if (resource.isEmpty() || resource.size()>512 || resource.trimmed()!=resource ||
            resource.contains(QRegularExpression("[\\x00-\\x1F\\x7F]")))
            fail("Nacos 权限资源无效。");
        allowed << "resource" << "action";
        parameters << qMakePair(QByteArray("resource"),resource);
        const auto action=command.value("action").toString();
        if (action!="r" && action!="w" && action!="rw") fail("请选择读取、写入或读写权限。");
        parameters << qMakePair(QByteArray("action"),action);
    } else fail("Nacos 账号操作无效。");
    for (auto it=command.constBegin();it!=command.constEnd();++it)
        if (!allowed.contains(it.key())) fail("不支持 Nacos 账号参数 "+it.key()+"。");
    const auto form=encode(parameters);
    if (request.method=="POST" || request.method=="PUT") request.body=form;
    else request.path+='?'+form;
    return request;
}

QueryResult decodeNacosAccounts(const NacosRequest& request,int status,const QByteArray& bytes,QueryLimits limits,
                               const Cancellation& cancel) {
    native::Collector out(limits);
    if (cancel->load()) { out.result.cancelled=true; return std::move(out.result); }
    const auto doc=QJsonDocument::fromJson(bytes).object();
    const auto code=doc.value("code").toInt(-1);
    if (status<200 || status>=300 || code!=0) {
        out.result.error=status==401 || status==403 || code==10001 ? QString("Nacos 账号权限不足。") :
            QString("Nacos 账号操作失败（HTTP %1，服务代码 %2）。").arg(status).arg(code);
        out.result.executionUnknown=request.writes && status>=500;
        return std::move(out.result);
    }
    const auto data=doc.value("data");
    if (request.writes) {
        if (data.isString() && !data.toString().isEmpty()) out.result.affectedRows=1;
        else { out.result.executionUnknown=true; out.result.error="Nacos 未确认账号操作。"; }
        return std::move(out.result);
    }
    const bool users=request.operation=="accountUsers";
    const bool roles=request.operation=="accountRoles";
    out.result.columns=users ? QStringList{"用户名"} : roles ? QStringList{"角色","用户"} : QStringList{"角色","资源","权限"};
    const auto page=data.toObject();
    if (!page.value("pageItems").isArray() || page.value("pageNumber").toInt(request.page)!=request.page)
        fail("Nacos 账号分页响应无效。");
    out.result.nativeNextPage=page.value("pagesAvailable").toInt()>request.page ? request.page+1 : 0;
    for (const auto& value : page.value("pageItems").toArray()) {
        if (cancel->load()) { out.result.cancelled=true; break; }
        const auto item=value.toObject();
        const auto user=item.value("username").toString(),role=item.value("role").toString();
        if ((!request.dataId.isEmpty() && request.dataId!=user) ||
            (!request.group.isEmpty() && request.group!=role)) continue;
        if (users) {
            if (user.isEmpty() || user.toUtf8().size()>limits.maxCellBytes) continue;
            if (!out.add({user})) break;
        } else {
            if (role.isEmpty() || role.toUtf8().size()>limits.maxCellBytes) continue;
            if (roles) {
                if (user.toUtf8().size()>limits.maxCellBytes) { out.result.cellTruncated=true; continue; }
                if (!out.add({role,user})) break;
            } else {
                const auto resource=item.value("resource").toString(), action=item.value("action").toString();
                if (resource.toUtf8().size()>limits.maxCellBytes || action.toUtf8().size()>limits.maxCellBytes) {
                    out.result.cellTruncated=true;
                    continue;
                }
                if (!out.add({role,resource,action})) break;
            }
        }
    }
    return std::move(out.result);
}

}
