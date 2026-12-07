#include "navidog/zookeeper_commands.hpp"
#include "../drivers/collector.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <cmath>
#include <limits>

namespace navidog {
namespace {
using native::fail;

int integer(const QJsonValue& value,const QString& field,int low,int high) {
    const auto number=value.toDouble(-1);
    if (number<low || number>high || std::floor(number)!=number)
        fail(field + " 超出允许的整数范围。");
    return int(number);
}

QVector<ZooKeeperAcl> readAcl(const QJsonValue& value) {
    const auto entries=value.toArray();
    if (entries.isEmpty() || entries.size()>64) fail("请填写包含 1–64 项的 ACL。");
    QVector<ZooKeeperAcl> result;
    for (const auto& item : entries) {
        const auto entry=item.toObject();
        const auto scheme=entry.value("scheme").toString();
        const auto identity=entry.value("id").toString();
        const auto permissions=integer(entry.value("permissions"),"permissions",1,31);
        if (entry.size()!=3 || scheme.isEmpty() || scheme.size()>32 || scheme.contains(QChar(0)) ||
            !entry.value("id").isString() || identity.toUtf8().size()>4096 || identity.contains(QChar(0)))
            fail("ACL 需要 scheme、id 和权限位。");
        if ((scheme=="world" && identity!="anyone") || (scheme=="auth" && !identity.isEmpty()) ||
            (scheme!="auth" && identity.isEmpty())) fail("ACL 主体格式不符。");
        result << ZooKeeperAcl{scheme,identity,permissions};
    }
    return result;
}
}

bool isZooKeeperMutation(const QString& operation) {
    return operation=="create" || operation=="set" || operation=="delete" || operation=="setAcl";
}

bool validZooKeeperPath(const QString& path) {
    if (!path.startsWith('/') || path.toUtf8().size()>4096 || path.contains(QChar(0))) return false;
    if (path=="/") return true;
    const auto parts=path.mid(1).split('/');
    for (const auto& part : parts) {
        if (part.isEmpty() || part=="." || part=="..") return false;
        for (QChar c : part) {
            const auto n=c.unicode();
            if (n<32 || (n>=0x7f && n<=0x9f) || (n>=0xd800 && n<=0xf8ff) || n>=0xfff0) return false;
        }
    }
    return true;
}

ZooKeeperCommand parseZooKeeperCommand(const ConnectionProfile& profile,const QString& script) {
    if (script.size()>1536*1024) fail("ZooKeeper 命令超过长度上限。");
    const auto json=QJsonDocument::fromJson(script.toUtf8());
    if (!json.isObject()) fail("请输入 ZooKeeper 查询 JSON。");
    const auto request=json.object();
    ZooKeeperCommand out;
    out.operation=request.value("operation").toString();
    out.writes=isZooKeeperMutation(out.operation);
    if (!out.writes && !QStringList{"stat","get","children","acl","watch","watchChildren","service","sync"}.contains(out.operation))
        fail("未知的 ZooKeeper 命令。");
    if (!out.writes && script.size()>16384) fail("ZooKeeper 查询超过长度上限。");
    if (out.writes && profile.readOnly) fail("此 ZooKeeper 连接处于只读模式。");
    if (request.contains("path") && !request.value("path").isString()) fail("path 必须是字符串。");
    out.path=request.value("path").toString(profile.database.isEmpty() ? "/" : profile.database);
    if (!validZooKeeperPath(out.path) || (out.writes && !request.contains("path"))) fail("ZooKeeper 节点路径无效。");
    if (out.writes && out.path=="/" && (out.operation=="delete" || out.operation=="create"))
        fail("请选择根节点以外的路径。");
    QStringList allowed{"operation","path"};
    if (out.operation=="create") {
        allowed << "mode" << "acl";
        out.mode=request.value("mode").toString("persistent");
        if ((request.contains("mode") && !request.value("mode").isString()) ||
            !QStringList{"persistent","persistentSequential"}.contains(out.mode))
            fail("请选择持久节点或持久顺序节点。");
        if (request.contains("acl")) out.acl=readAcl(request.value("acl"));
    }
    if (out.operation=="set" || out.operation=="delete" || out.operation=="setAcl") {
        allowed << "version" << "creation_zxid";
        out.version=integer(request.value("version"),"version",0,std::numeric_limits<int>::max());
        if (request.contains("creation_zxid")) {
            const auto text=request.value("creation_zxid").toString();
            bool ok=false;
            const auto parsed=text.toLongLong(&ok);
            if (!ok || parsed<0 || QString::number(parsed)!=text) fail("creation_zxid 必须是十进制事务 ID。");
            out.creationZxid=parsed;
        }
    }
    if (out.operation=="setAcl") {
        allowed << "acl";
        out.acl=readAcl(request.value("acl"));
    }
    if (out.operation=="delete" || out.operation=="setAcl") {
        allowed << "confirm";
        if (request.value("confirm").toString()!=out.path) fail("请核对并输入完整节点路径。");
    }
    if (out.operation=="create" || out.operation=="set") {
        allowed << "data" << "data_b64";
        const bool plain=request.contains("data"), encoded=request.contains("data_b64");
        if ((plain && encoded) || (out.operation=="set" && !plain && !encoded))
            fail("请指定 data 或 data_b64。");
        if (encoded) {
            const auto value=request.value("data_b64");
            if (!value.isString()) fail("data_b64 必须为 Base64 字符串。");
            const auto decoded=QByteArray::fromBase64Encoding(value.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded) fail("节点数据不是有效的 Base64。");
            out.data=decoded.decoded;
        } else if (plain) {
            const auto value=request.value("data");
            if (!value.isString() && !value.isNull()) fail("data 必须是字符串或 null。");
            if (value.isNull()) out.nullData=true;
            else out.data=value.toString().toUtf8();
        }
        if (out.data.size()>1024*1024) fail("节点数据不能超过 1 MiB。");
    }
    for (auto it=request.constBegin(); it!=request.constEnd(); ++it)
        if (!allowed.contains(it.key())) fail("ZooKeeper 命令不支持参数 " + it.key() + "。");
    return out;
}

}
