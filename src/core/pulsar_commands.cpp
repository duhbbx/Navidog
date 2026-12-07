#include "quesail/pulsar_commands.hpp"

#include "../drivers/collector.hpp"

#include <QJsonDocument>
#include <QMap>
#include <QRegularExpression>
#include <QUrl>

namespace quesail {
namespace {

using native::fail;

QByteArray pathPart(const QString& part) {
    if (part.isEmpty() || part=="." || part==".." || part.contains(QChar(0)) ||
        part.contains('\\') || part.toUtf8().size()>1024)
        fail("Pulsar 对象名无效。");
    return QUrl::toPercentEncoding(part);
}

QString scopePart(const QJsonObject& request,const QString& name) {
    static const QRegularExpression valid(R"(\A[A-Za-z0-9_.=:\-]{1,255}\z)");
    const auto value=request.value(name).toString();
    if (value=="." || value==".." || !valid.match(value).hasMatch())
        fail("请填写有效的 Pulsar "+name+"。");
    return value;
}

QByteArray base64(const QString& text,const QString& field) {
    const auto bytes=QByteArray::fromBase64Encoding(text.toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
    if (!bytes || QString::fromLatin1(bytes.decoded.toBase64())!=text)
        fail(field+" 必须是标准 Base64。");
    return bytes.decoded;
}

}

PulsarCommand parsePulsarCommand(const ConnectionProfile& profile,const QJsonObject& request) {
    using O=PulsarCommand::Operation;
    const auto name=request.value("operation").toString();
    static const QMap<QString,O> operations{{"tenants",O::Tenants},{"namespaces",O::Namespaces},
        {"topics",O::Topics},{"stats",O::Stats},{"subscriptions",O::Subscriptions},
        {"partitions",O::Partitions},{"read",O::Read},{"publish",O::Publish}};
    const auto item=operations.constFind(name);
    if (item==operations.cend()) fail("未知的 Pulsar 命令。");
    PulsarCommand out;
    out.operation=*item;
    QStringList allowed{"operation"};
    if (out.operation==O::Tenants) {
        out.httpPath="/admin/v2/tenants";
    } else if (out.operation==O::Namespaces) {
        allowed<<"tenant";
        out.tenant=scopePart(request,"tenant");
        out.httpPath="/admin/v2/namespaces/"+pathPart(out.tenant);
    } else if (out.operation==O::Topics) {
        allowed<<"tenant"<<"namespace"<<"domain";
        out.tenant=scopePart(request,"tenant");
        out.nameSpace=scopePart(request,"namespace");
        out.domain=request.value("domain").toString();
        if (out.domain!="persistent" && out.domain!="non-persistent")
            fail("Pulsar domain 请选择 persistent 或 non-persistent。");
        out.httpPath="/admin/v2/"+out.domain.toLatin1()+"/"+pathPart(out.tenant)+"/"+pathPart(out.nameSpace);
    } else {
        allowed<<"topic";
        out.topic=request.value("topic").toString();
        const auto separator=out.topic.indexOf("://");
        out.domain=separator>0 ? out.topic.left(separator) : QString{};
        const auto original=separator>0 ? out.topic.mid(separator+3) : QString{};
        const auto parts=original.split('/');
        if ((out.domain!="persistent" && out.domain!="non-persistent") || parts.size()<3)
            fail("请输入带类型、Tenant 和 Namespace 的完整 Pulsar Topic。");
        out.tenant=scopePart({{"tenant",parts[0]}},"tenant");
        out.nameSpace=scopePart({{"namespace",parts[1]}},"namespace");
        const auto localName=parts.mid(2).join('/');
        const auto path="/"+out.domain.toLatin1()+"/"+pathPart(out.tenant)+"/"+
            pathPart(out.nameSpace)+"/"+pathPart(localName);
        out.httpPath="/admin/v2"+path;
        static const QRegularExpression partitionSuffix(R"(-partition-([0-9]+)\z)");
        if (const auto match=partitionSuffix.match(localName); match.hasMatch()) {
            bool valid=false;
            const auto partition=match.captured(1).toInt(&valid);
            if (valid) out.partition=partition;
        }
        if (out.operation==O::Stats) out.httpPath+="/stats";
        if (out.operation==O::Subscriptions) {
            allowed<<"subscription";
            if (request.contains("subscription")) {
                out.subscription=request.value("subscription").toString();
                pathPart(out.subscription);
            }
            out.httpPath+="/subscriptions";
        }
        if (out.operation==O::Partitions) out.httpPath+="/partitions";
        if (out.operation==O::Read || out.operation==O::Publish) {
            if (localName.contains('/')) fail("WebSocket 消息操作需要 Topic 名称不含斜线。");
            // Use base-topic metadata for a selected partition.
            if (out.partition) out.httpPath.chop(localName.mid(localName.lastIndexOf("-partition-")).toUtf8().size());
            out.httpPath+="/partitions";
            out.socketPath="/ws/v2/"+QByteArray(out.operation==O::Publish?"producer":"reader")+path;
            allowed<<"key";
            if (request.contains("key")) {
                const auto key=request.value("key");
                if (!key.isString() || key.toString().toUtf8().size()>4096) fail("Pulsar 消息键必须是长度不超过 4 KiB 的字符串。");
                out.key=key.toString();
                out.keySpecified=true;
            }
        }
        if (out.operation==O::Read) {
            allowed<<"messageId"<<"seconds";
            if (request.contains("seconds")) {
                const auto seconds=request.value("seconds");
                out.seconds=seconds.toInt(-1);
                if (out.seconds<1 || out.seconds>60 || seconds.toDouble()!=out.seconds) fail("seconds 须为 1–60 的整数。");
            }
            if (request.contains("messageId")) {
                out.start=request.value("messageId").toString();
                if (out.start!="earliest" && out.start!="latest" &&
                    (out.start.size()>4096 || base64(out.start,"messageId").isEmpty()))
                    fail("请输入有效的消息 ID。");
            }
            if (out.domain=="non-persistent" && out.start!="latest")
                fail("非持久 Topic 只支持订阅新消息。");
        }
        if (out.operation==O::Publish) {
            if (profile.readOnly) fail("此 Pulsar 连接处于只读模式。");
            allowed<<"confirm"<<"payload"<<"payload_b64";
            if (request.value("confirm").toString()!=out.topic) fail("请在 confirm 中输入完整 Topic 名称。");
            const auto text=request.value("payload"), encoded=request.value("payload_b64");
            if (text.isUndefined()==encoded.isUndefined() || (!text.isUndefined() && !text.isString()) ||
                (!encoded.isUndefined() && !encoded.isString()))
                fail("请填写 payload 或 payload_b64 字符串。");
            out.payload=text.isString() ? text.toString().toUtf8() : base64(encoded.toString(),"payload_b64");
            if (out.payload.size()>1024*1024) fail("Pulsar 消息不能超过 1 MiB。");
        }
    }
    for (auto it=request.constBegin();it!=request.constEnd();++it)
        if (!allowed.contains(it.key())) fail("Pulsar 命令不支持参数 "+it.key()+"。");
    return out;
}

bool pulsarMessageTransportAvailable() {
#ifdef QUESAIL_HAS_PULSAR_WEBSOCKET
    return true;
#else
    return false;
#endif
}

QString pulsarPreviewSql(const CatalogNode& node) {
    QJsonObject request{{"operation","info"}};
    if (node.kind=="pulsarTenants") request={{"operation","tenants"}};
    if (node.kind=="pulsarTenant") request={{"operation","namespaces"},{"tenant",node.object}};
    if (node.kind=="pulsarTopics") request={{"operation","topics"},{"tenant",node.database},{"namespace",node.schema},{"domain",node.key}};
    if (node.kind=="pulsarTopic" || node.kind=="pulsarPartition") request={{"operation","stats"},{"topic",node.object}};
    if (node.kind=="pulsarPartitions") request={{"operation","partitions"},{"topic",node.object}};
    if (node.kind=="pulsarSubscriptions") request={{"operation","subscriptions"},{"topic",node.object}};
    if (node.kind=="pulsarSubscription") request={{"operation","subscriptions"},{"topic",node.object},{"subscription",node.key}};
    return QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact));
}

}
