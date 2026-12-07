#include "navidog/etcd_commands.hpp"
#include "navidog/json_integer.hpp"
#include "../drivers/collector.hpp"
#include <QJsonArray>

namespace navidog {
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
    return operation=="create" || operation=="update" || operation=="delete";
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
            prefix[i-1]=char(byte+1);
            return prefix.left(i);
        }
    }
    return QByteArray(1,'\0');
}

EtcdMutation etcdV3Mutation(const ConnectionProfile& profile, const QJsonObject& command) {
    if (profile.driver!=DatabaseKind::Etcd) fail("此连接没有启用 etcd v3 写入。");
    if (profile.readOnly) fail("此 etcd 连接处于只读模式。");
    const QString operation=command.value("operation").toString();
    if (!isEtcdMutation(operation)) fail("未知的键值写入操作。");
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
    out.result.columns={"键","Revision"};
    out.result.columnTypes={"TEXT","BIGINT"};
    out.result.affectedRows=1;
    out.add({etcdKeyLabel(request.key),revision});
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
        out.result.columns={"名称"};
        for (const auto& name : records.toArray()) {
            if (!name.isString()) fail("etcd 账号列表中存在无效名称。");
            if (!out.add({name.toString()})) break;
        }
    } else {
        out.result.columns={"权限","键","范围终点"};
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

}
