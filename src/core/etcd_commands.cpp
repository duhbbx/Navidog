#include "quesail/etcd_commands.hpp"
#include "quesail/json_integer.hpp"
#include "../drivers/collector.hpp"
#include <QJsonArray>
#include <QUrl>

namespace quesail {
namespace {
using native::fail;

QString wireBytes(const QByteArray& bytes) {
    return QString::fromLatin1(bytes.toBase64());
}

QByteArray readBytes(const QJsonObject& command, const QString& field, const QString& encodedField) {
    const auto plain=command.contains(field);
    if (plain==command.contains(encodedField)) fail("请指定 " + field + " 或 " + encodedField + "。");
    if (plain) return command.value(field).toString().toUtf8();
    const auto decoded=QByteArray::fromBase64Encoding(command.value(encodedField).toString().toLatin1(),
                                                    QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) fail(encodedField + " 不是有效的 Base64。");
    return decoded.decoded;
}

QString decimal(const QJsonValue& value, const QString& field, qint64 minimum) {
    const auto text=value.toString();
    bool valid=false;
    const auto number=text.toLongLong(&valid);
    if (!valid || number<minimum || QString::number(number)!=text)
        fail(field + " 必须为有效的十进制整数字符串。");
    return text;
}
}

bool isEtcdMutation(const QString& operation) {
    return operation=="create" || operation=="update" || operation=="delete" ||
        operation=="createDirectory" || operation=="deleteDirectory";
}

QString etcdKeyLabel(const QByteArray& key) {
    const auto text=QString::fromUtf8(key);
    return text.toUtf8()==key && !key.contains('\0') ?
        text : "0x" + QString::fromLatin1(key.toHex());
}

QJsonObject etcdKeySelector(const QByteArray& key) {
    const auto text=QString::fromUtf8(key);
    if (text.toUtf8()==key && !key.contains('\0')) return {{"key",text}};
    return {{"key_b64",wireBytes(key)}};
}

qint64 etcdWireInteger(const QJsonValue& value, qint64 fallback) {
    if (!value.isString()) return jsonInteger(value,fallback);
    bool valid=false;
    const auto number=value.toString().toLongLong(&valid);
    return valid ? number : fallback;
}

QByteArray etcdPrefixEnd(QByteArray prefix) {
    for (qsizetype i=prefix.size(); i>0; --i) {
        const auto byte=static_cast<unsigned char>(prefix.at(i-1));
        if (byte!=255) {
            prefix.data()[i-1]=char(byte+1);
            return prefix.left(i);
        }
    }
    return QByteArray(1,'\0');
}

EtcdMutation etcdV3Mutation(const ConnectionProfile& profile, const QJsonObject& command) {
    if (profile.driver!=DatabaseKind::Etcd) fail("此连接没有启用 etcd v3 写入。");
    if (profile.readOnly) fail("此 etcd 连接处于只读模式。");
    const QString operation=command.value("operation").toString();
    if (operation!="create" && operation!="update" && operation!="delete") fail("未知的键值写入操作。");
    const auto change=operation=="create" ? EtcdChange::Create : operation=="update" ? EtcdChange::Update : EtcdChange::Delete;
    QStringList allowed{"operation","key","key_b64"};
    if (change!=EtcdChange::Create) allowed << "expected_revision";
    if (change==EtcdChange::Delete) allowed << "confirm";
    else allowed << "value" << "value_b64" << "lease";
    for (auto field=command.constBegin(); field!=command.constEnd(); ++field)
        if (!allowed.contains(field.key()) || !field.value().isString())
            fail("此 etcd 命令不支持参数 " + field.key() + "。");
    const auto key=readBytes(command,"key","key_b64");
    if (key.isEmpty() || key.size()>4096) fail("键名必须包含 1–4096 字节。");
    const auto encoded=wireBytes(key);
    QJsonObject compare{{"key",encoded},{"result","EQUAL"}};
    if (change==EtcdChange::Create) {
        compare["target"]="VERSION";
        compare["version"]="0";
    } else {
        compare["target"]="MOD";
        compare["mod_revision"]=decimal(command.value("expected_revision"),"expected_revision",1);
    }
    QJsonObject success;
    if (change==EtcdChange::Delete) {
        if (command.value("confirm").toString()!=etcdKeyLabel(key)) fail("请核对并输入完整键名。");
        success["request_delete_range"]=QJsonObject{{"key",encoded}};
    } else {
        const auto value=readBytes(command,"value","value_b64");
        if (value.size()>1024*1024) fail("单个值不能超过 1 MiB。");
        QJsonObject put{{"key",encoded},{"value",wireBytes(value)}};
        if (command.contains("lease")) put["lease"]=decimal(command.value("lease"),"lease",0);
        else if (change==EtcdChange::Update) put["ignore_lease"]=true;
        success["request_put"]=put;
    }
    return {change,key,{{"compare",QJsonArray{compare}},{"success",QJsonArray{success}}}};
}

QueryResult decodeEtcdV3Mutation(const EtcdMutation& request, const QJsonObject& reply, QueryLimits limits) {
    native::Collector out(limits);
    const auto revision=etcdWireInteger(reply.value("header").toObject().value("revision"),-1);
    if (revision<0) fail("etcd 返回了无效的事务结果。");
    if (!reply.value("succeeded").toBool()) {
        out.result.error=request.change==EtcdChange::Create ? "键已存在，请刷新目录。" :
            "键已变化或已删除，请重新读取后再提交。";
        return std::move(out.result);
    }
    const auto results=reply.value("responses").toArray();
    const auto change=results.size()==1 ? results.first().toObject() : QJsonObject{};
    if (request.change==EtcdChange::Delete) {
        if (etcdWireInteger(change.value("response_delete_range").toObject().value("deleted"),-1)!=1)
            fail("etcd 未确认该键已删除。");
    } else if (!change.value("response_put").isObject()) {
        fail("etcd 未确认该键已写入。");
    }
    out.result.columns=QStringList{"键","Revision"};
    out.result.columnTypes=QStringList{"TEXT","BIGINT"};
    out.result.affectedRows=1;
    out.add({etcdKeyLabel(request.key),revision});
    return std::move(out.result);
}

QByteArray etcdV2Path(const QString& key) {
    if (key.isEmpty() || key=="/") return "/v2/keys/";
    if (!key.startsWith('/') || key.toUtf8().size()>4096 || key.contains(QChar(0)) ||
        key.contains('\r') || key.contains('\n')) fail("etcd v2 键须为有效的绝对路径。");
    QByteArray path="/v2/keys";
    const auto items=key.mid(1).split('/');
    for (const auto& part : items) {
        if (part=="." || part=="..") fail("etcd v2 路径包含无效的层级。");
        path += '/' + QUrl::toPercentEncoding(part);
    }
    return path;
}

EtcdV2KeyRequest etcdV2Mutation(const ConnectionProfile& profile, const QJsonObject& command) {
    if (profile.driver!=DatabaseKind::EtcdV2 || profile.readOnly) fail("该连接未启用 etcd v2 写入。");
    const auto operation=command.value("operation").toString();
    if (!isEtcdMutation(operation)) fail("未知的 etcd v2 写入操作。");
    const bool directory=operation=="createDirectory" || operation=="deleteDirectory";
    const bool remove=operation=="delete" || operation=="deleteDirectory";
    const bool create=operation=="create" || operation=="createDirectory";
    const auto key=command.value("key").toString();
    // The legacy server cleans paths before applying changes. Require a single canonical target.
    if (key=="/" || key.isEmpty() || key.endsWith('/') || key.contains("//") || key.contains('\\'))
        fail("请指定根目录以外的完整键或目录路径。");
    EtcdV2KeyRequest request{remove ? QByteArray("DELETE") : QByteArray("PUT"),etcdV2Path(key),{},key,directory};
    QStringList allowed{"operation","key"};
    if (remove) {
        allowed << "confirm";
        if (command.value("confirm").toString()!=key) fail("请输入完整的待删除路径。");
    }
    if (!create && !directory) allowed << "expected_revision";
    if (!remove) {
        allowed << "ttl";
        if (!directory) allowed << "value";
    }
    for (auto it=command.constBegin(); it!=command.constEnd(); ++it)
        if (!allowed.contains(it.key()) || !it.value().isString()) fail("此 etcd v2 操作不支持参数 " + it.key() + "。");
    if (directory && remove) {
        request.path+="?dir=true";
        return request;
    }
    if (create) request.body="prevExist=false";
    else {
        const auto revision=command.value("expected_revision").toString();
        bool valid=false;
        const auto parsed=revision.toULongLong(&valid);
        if (!valid || !parsed || revision!=QString::number(parsed)) fail("请输入有效的 modifiedIndex。");
        if (remove) request.path+="?prevIndex="+revision.toLatin1();
        else request.body="prevIndex="+revision.toLatin1();
    }
    if (remove) return request;
    if (directory) request.body+="&dir=true";
    else {
        if (!command.contains("value")) fail("请填写值，可以为空字符串。");
        const auto value=command.value("value").toString();
        if (value.toUtf8().size()>1024*1024) fail("单个值不能超过 1 MiB。");
        request.body+="&value="+QUrl::toPercentEncoding(value);
    }
    if (command.contains("ttl")) {
        const auto ttl=decimal(command.value("ttl"),"ttl",1);
        if (ttl.toLongLong()>31536000) fail("TTL 最长为 31536000 秒。");
        request.body+="&ttl="+ttl.toLatin1();
    }
    return request;
}

QueryResult decodeEtcdV2Mutation(const EtcdV2KeyRequest& request,const QJsonObject& reply,QueryLimits limits) {
    native::Collector out(limits);
    switch (reply.value("errorCode").toInt()) {
    case 100: case 101: out.result.error="键已变化或已删除，请重新读取后再提交。"; return std::move(out.result);
    case 105: out.result.error="路径已存在，请刷新目录。"; return std::move(out.result);
    case 108: out.result.error="目录仍有子项，请先处理子项。"; return std::move(out.result);
    default: break;
    }
    const auto node=reply.value("node").toObject();
    const auto action=reply.value("action").toString();
    if (node.value("key").toString()!=request.key || node.value("dir").toBool()!=request.directory ||
        !QStringList{"create","set","update","delete","compareAndSwap","compareAndDelete"}.contains(action))
        fail("etcd v2 未确认键操作结果。");
    out.result.columns=QStringList{"键","修改索引"};
    out.result.columnTypes=QStringList{"TEXT","BIGINT"};
    out.result.affectedRows=1;
    out.add({request.key,etcdWireInteger(node.value("modifiedIndex"))});
    return std::move(out.result);
}

EtcdAccountRequest etcdV3AccountRequest(const ConnectionProfile& profile, const QJsonObject& command) {
    struct Spec {
        const char* operation;
        const char* endpoint;
        const char* field;
        const char* results;
        bool writes;
        bool password = false;
    };
    static constexpr Spec supported[] = {
        {"accountListUsers","user/list","","users",false},
        {"accountListRoles","role/list","","roles",false},
        {"accountUser","user/get","name","roles",false},
        {"accountRole","role/get","role","perm",false},
        {"accountCreateUser","user/add","name","",true,true},
        {"accountDropUser","user/delete","name","",true},
        {"accountPassword","user/changepw","name","",true,true},
        {"accountCreateRole","role/add","name","",true},
        {"accountDropRole","role/delete","role","",true},
        {"accountGrantRole","user/grant","user","",true},
        {"accountRevokeRole","user/revoke","name","",true},
        {"accountGrantPermission","role/grant","name","",true},
        {"accountRevokePermission","role/revoke","role","",true},
    };
    if (profile.driver!=DatabaseKind::Etcd) fail("该连接未启用 etcd v3 账号管理。");
    const auto operation=command.value("operation").toString();
    const auto spec=std::find_if(std::begin(supported),std::end(supported),
        [&](const Spec& candidate) { return operation==QLatin1String(candidate.operation); });
    if (spec==std::end(supported)) fail("etcd 账号操作无效。");
    if (spec->writes && (profile.readOnly || profile.http.enabled)) fail("该连接未启用账号写入。");
    EtcdAccountRequest result{QByteArray("/v3/auth/")+spec->endpoint,{},QString::fromLatin1(spec->results),
                              spec->writes,spec->password};
    auto allowed=QStringList{"operation"};
    const auto nameField=[&](const QString& field) {
        allowed << field;
        const auto name=command.value(field).toString();
        if (name.trimmed().isEmpty() || name.toUtf8().size()>128 || name.contains(QChar(0)) ||
            name.contains('\r') || name.contains('\n')) fail("etcd 用户或角色名称无效。");
        return name;
    };
    const bool membership=operation=="accountGrantRole" || operation=="accountRevokeRole";
    const bool permission=operation=="accountGrantPermission" || operation=="accountRevokePermission";
    if (*spec->field) {
        const auto principal=nameField("principal");
        if (spec->writes && principal=="root" && operation!="accountPassword")
            fail("此工作区保留 etcd 内置 root 用户和角色。");
        if (operation=="accountDropUser" && principal==profile.user)
            fail("不能删除当前连接使用的账号。");
        result.body[QLatin1String(spec->field)]=principal;
    }
    if (membership) result.body["role"]=nameField("role");
    if (permission) {
        allowed << "key" << "key_b64" << "prefix";
        if (command.contains("prefix") && !command.value("prefix").isBool()) fail("prefix 必须为布尔值。");
        for (const auto* keyField : {"key","key_b64"})
            if (command.contains(keyField) && !command.value(keyField).isString()) fail("键必须是字符串。");
        const auto key=readBytes(command,"key","key_b64");
        if (key.isEmpty() || key.size()>4096) fail("授权键或前缀必须包含 1–4096 字节。");
        QJsonObject scope{{"key",wireBytes(key)}};
        if (command.value("prefix").toBool()) scope["range_end"]=wireBytes(etcdPrefixEnd(key));
        if (operation=="accountGrantPermission") {
            allowed << "privilege";
            const auto privilege=command.value("privilege").toString();
            if (!QStringList{"READ","WRITE","READWRITE"}.contains(privilege)) fail("etcd 键权限类型无效。");
            scope["permType"]=privilege;
            result.body["perm"]=scope;
        } else {
            for (auto field=scope.constBegin(); field!=scope.constEnd(); ++field) result.body[field.key()]=field.value();
        }
    }
    for (auto field=command.constBegin(); field!=command.constEnd(); ++field)
        if (!allowed.contains(field.key())) fail("etcd 账号操作不支持参数 " + field.key() + "。");
    return result;
}

QueryResult decodeEtcdV3Account(const EtcdAccountRequest& request, const QJsonObject& reply, QueryLimits limits) {
    native::Collector out(limits);
    if (!reply.value("header").isObject()) fail("etcd 返回了无效的账号响应。");
    if (request.writes) {
        out.result.affectedRows=1;
        return std::move(out.result);
    }
    const auto records=reply.value(request.resultField);
    if (!records.isUndefined() && !records.isArray()) fail("etcd 返回了无效的账号列表。");
    if (request.resultField!="perm") {
        out.result.columns=QStringList{"名称"};
        for (const auto& name : records.toArray()) {
            if (!name.isString()) fail("etcd 账号列表中存在无效名称。");
            if (!out.add({name.toString()})) break;
        }
    } else {
        out.result.columns=QStringList{"权限","键","范围终点"};
        for (const auto& value : records.toArray()) {
            if (!value.isObject()) fail("etcd 返回了无效的角色权限。");
            const auto permission=value.toObject();
            const auto key=readBytes({{"key_b64",permission.value("key")}},"key","key_b64");
            if (key.isEmpty()) fail("etcd 返回了无效的角色权限键。");
            const auto range=permission.value("range_end").toString(permission.value("rangeEnd").toString());
            const auto end=readBytes({{"key_b64",range}},"key","key_b64");
            const auto type=permission.value("permType").toString(permission.value("perm_type").toString("READ"));
            if (!out.add({type,etcdKeyLabel(key),end.isEmpty() ? QString{} : etcdKeyLabel(end)})) break;
        }
    }
    return std::move(out.result);
}

EtcdAccountRequest etcdV2AccountRequest(const ConnectionProfile& profile,const QJsonObject& command) {
    if (profile.driver!=DatabaseKind::EtcdV2) fail("该连接未启用 etcd v2 账号管理。");
    const auto operation=command.value("operation").toString();
    const bool readUsers=operation=="accountListUsers";
    const bool readRoles=operation=="accountListRoles";
    if (readUsers || readRoles) {
        if (command.size()!=1) fail("账号列表不接收额外参数。");
        return {readUsers ? "/v2/auth/users" : "/v2/auth/roles",{},readUsers ? "users" : "roles",false,false,"GET"};
    }
    const auto safeName=[](const QJsonValue& value) {
        const auto name=value.toString();
        if (name.trimmed().isEmpty() || name.toUtf8().size()>128 || name=="." || name==".." ||
            name.contains('/') || name.contains('\\') || name.contains(QChar(0)) ||
            name.contains('\r') || name.contains('\n')) fail("etcd v2 用户或角色名称无效。");
        return name;
    };
    const auto principal=safeName(command.value("principal"));
    const bool createUser=operation=="accountCreateUser";
    const bool createRole=operation=="accountCreateRole";
    const bool password=operation=="accountPassword";
    const bool grantRole=operation=="accountGrantRole", revokeRole=operation=="accountRevokeRole";
    const bool grantKeys=operation=="accountGrantPermission", revokeKeys=operation=="accountRevokePermission";
    const bool dropUser=operation=="accountDropUser", dropRole=operation=="accountDropRole";
    const bool readUser=operation=="accountUser", readRole=operation=="accountRole";
    const bool role=createRole || dropRole || grantKeys || revokeKeys || readRole;
    const bool writes=!readUser && !readRole;
    if (!role && !createUser && !password && !grantRole && !revokeRole && !dropUser && !readUser)
        fail("未知的 etcd v2 账号操作。");
    if (writes && (profile.readOnly || profile.http.enabled)) fail("该连接未启用账号写入。");
    if (writes && principal=="root" && !password) fail("此工作区保留 etcd 内置 root 用户和角色。");
    if (dropUser && principal==profile.user) fail("不能删除当前连接使用的账号。");
    EtcdAccountRequest request;
    request.path=(role ? QByteArray("/v2/auth/roles/") : QByteArray("/v2/auth/users/")) + QUrl::toPercentEncoding(principal);
    request.method=writes ? (dropUser || dropRole ? "DELETE" : "PUT") : "GET";
    request.writes=writes;
    request.needsPassword=createUser || password;
    request.resultField=readRole ? "rolePermissions" : readUser ? "userRoles" : QString{};
    if (request.method=="PUT") request.body[role ? "role" : "user"]=principal;
    QStringList allowed{"operation","principal"};
    if (createUser || grantRole || revokeRole) {
        allowed << "role";
        const auto assigned=safeName(command.value("role"));
        request.body[createUser ? "roles" : grantRole ? "grant" : "revoke"]=QJsonArray{assigned};
    }
    if (grantKeys || revokeKeys) {
        allowed << "key" << "prefix" << "privilege";
        auto path=command.value("key").toString();
        static const QStringList privileges{"READ","WRITE","READWRITE"};
        const auto kind=command.value("privilege").toString();
        if (!privileges.contains(kind)) fail("etcd v2 键权限类型无效。");
        if (path.isEmpty() || path.contains('*') || path.contains('\\') || !command.value("prefix").isBool())
            fail("请填写完整路径。前缀规则会自动添加 *。");
        etcdV2Path(path);
        if (command.value("prefix").toBool()) path+='*';
        QJsonObject access;
        if (kind!="WRITE") access["read"]=QJsonArray{path};
        if (kind!="READ") access["write"]=QJsonArray{path};
        request.body[grantKeys ? "grant" : "revoke"]=QJsonObject{{"kv",access}};
    }
    for (auto it=command.constBegin(); it!=command.constEnd(); ++it)
        if (!allowed.contains(it.key())) fail("etcd v2 账号操作不支持参数 " + it.key() + "。");
    return request;
}

QueryResult decodeEtcdV2Account(const EtcdAccountRequest& request,const QJsonObject& reply,QueryLimits limits) {
    native::Collector out(limits);
    if (request.writes) {
        out.result.affectedRows=1;
        return std::move(out.result);
    }
    if (request.resultField=="rolePermissions") {
        if (!reply.value("role").isString()) fail("etcd v2 返回了无效的角色。");
        const auto permissions=reply.value("permissions").toObject().value("kv").toObject();
        out.result.columns=QStringList{"权限","键","范围终点"};
        for (const auto* field : {"read","write"}) {
            for (const auto& path : permissions.value(field).toArray()) {
                if (!path.isString() || path.toString().isEmpty()) fail("etcd v2 返回了无效的键模式。");
                if (!out.add({QString::fromLatin1(field).toUpper(),path.toString(),QString{}})) return std::move(out.result);
            }
        }
    } else {
        if (request.resultField=="userRoles" && !reply.value("user").isString())
            fail("etcd v2 返回了无效的用户。");
        const auto userList=request.resultField=="users";
        const auto key=userList ? "user" : "role";
        out.result.columns=QStringList{"名称"};
        const auto list=reply.value(userList ? "users" : "roles");
        if (!list.isArray() && !list.isNull() && !list.isUndefined()) fail("etcd v2 返回了无效的账号列表。");
        for (const auto& entry : list.toArray()) {
            const auto name=entry.toObject().value(key).toString();
            if (name.isEmpty()) fail("etcd v2 账号目录缺少名称。");
            if (!out.add({name})) break;
        }
    }
    return std::move(out.result);
}

}
