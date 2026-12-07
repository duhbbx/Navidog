#include "navidog/kafka_commands.hpp"

#include "../drivers/collector.hpp"

#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QRegularExpression>
#include <cmath>
#include <limits>

namespace navidog {
namespace {

using native::fail;

int integer(const QJsonValue& value, const QString& field, int minimum, int maximum) {
    const auto number=value.toDouble(-1);
    if (number<minimum || number>maximum || std::floor(number)!=number)
        fail(field+" 必须是允许范围内的整数。");
    return int(number);
}

std::optional<QByteArray> messageBytes(const QJsonObject& request, const QString& field) {
    const auto text=request.value(field);
    const auto encoded=request.value(field+"_b64");
    if (!text.isUndefined() && !encoded.isUndefined()) fail(field+" 与 "+field+"_b64 只能填写一项。");
    if (!encoded.isUndefined()) {
        if (!encoded.isString()) fail(field+"_b64 必须是 Base64 字符串。");
        const auto bytes=QByteArray::fromBase64Encoding(encoded.toString().toLatin1(),
            QByteArray::AbortOnBase64DecodingErrors);
        if (!bytes || QString::fromLatin1(bytes.decoded.toBase64())!=encoded.toString())
            fail(field+"_b64 必须是标准 Base64，包含所需的填充字符。");
        return bytes.decoded;
    }
    if (text.isUndefined() || text.isNull()) return std::nullopt;
    if (!text.isString()) fail(field+" 必须是字符串或 null。");
    return text.toString().toUtf8();
}

}

KafkaCommand parseKafkaCommand(const ConnectionProfile& profile, const QString& script) {
    using O=KafkaCommand::Operation;
    constexpr auto maxMessageBytes=1024*1024;
    if (script.size()>2*maxMessageBytes) fail("Kafka 命令超过长度上限。");
    const auto json=QJsonDocument::fromJson(script.toUtf8());
    if (!json.isObject()) fail("请输入 Kafka 管理查询 JSON。");
    const auto request=json.object();
    const auto operation=request.value("operation").toString();
    static const auto operations=QMap<QString,O>{{"status",O::Status},{"topics",O::Topics},{"partitions",O::Partitions},
        {"groups",O::Groups},{"lag",O::Lag},{"preview",O::Preview},{"subscribe",O::Subscribe},{"publish",O::Publish}};
    const auto value=operations.constFind(operation);
    if (value==operations.cend()) fail("Kafka 查询支持 status、topics、partitions、groups、lag、preview、subscribe 和 publish。");
    KafkaCommand out;
    out.operation=*value;
    if (out.operation!=O::Publish && script.size()>8192) fail("Kafka 查询超过长度上限。");
    QStringList allowed{"operation"};
    if (out.operation==O::Partitions || out.operation==O::Preview || out.operation==O::Subscribe ||
        out.operation==O::Publish) {
        static const QRegularExpression valid(R"(\A[a-zA-Z0-9_.-]{1,249}\z)");
        allowed<<"topic";
        out.topic=request.value("topic").toString();
        if (out.topic=="." || out.topic==".." || !valid.match(out.topic).hasMatch()) fail("Kafka Topic 名称无效。");
    }
    if (out.operation==O::Lag) {
        allowed<<"group";
        out.group=request.value("group").toString();
        if (out.group.isEmpty() || out.group.contains(QChar(0)) || out.group.toUtf8().size()>512)
            fail("请指定有效的消费组名。");
    }
    if (out.operation==O::Preview || out.operation==O::Publish) {
        allowed<<"partition"<<"key"<<"key_b64";
        if (out.operation==O::Preview || request.contains("partition"))
            out.partition=integer(request.value("partition"),"partition",0,std::numeric_limits<int>::max());
        out.key=messageBytes(request,"key");
    }
    if (out.operation==O::Preview) {
        allowed<<"offset";
        bool ok=false;
        const auto offsetText=request.value("offset").toString();
        if (offsetText=="earliest") {
            out.offset=-1;
        } else {
            out.offset=offsetText.toLongLong(&ok);
            if (!ok || out.offset<0 || QString::number(out.offset)!=offsetText)
                fail("offset 必须是非负十进制字符串或 earliest。");
        }
    }
    if (out.operation==O::Subscribe) {
        allowed<<"from"<<"seconds";
        const auto origin=request.value("from").toString("earliest");
        if ((request.contains("from") && !request.value("from").isString()) ||
            (origin!="earliest" && origin!="latest")) fail("from 请选择 earliest 或 latest。");
        out.latest=origin=="latest";
        if (request.contains("seconds")) out.seconds=integer(request.value("seconds"),"seconds",1,60);
    }
    if (out.operation==O::Publish) {
        if (profile.readOnly) fail("此 Kafka 连接处于只读模式。");
        allowed<<"value"<<"value_b64"<<"confirm";
        if (request.value("confirm").toString()!=out.topic) fail("请核对并在 confirm 中输入完整 Topic 名称。");
        if (!request.contains("value") && !request.contains("value_b64")) fail("请填写 value 或 value_b64。");
        out.value=messageBytes(request,"value");
        const auto bytes=(out.key ? out.key->size() : 0)+(out.value ? out.value->size() : 0);
        if (bytes>maxMessageBytes) fail("Kafka 消息的键和值合计不能超过 1 MiB。");
    }
    for (auto it=request.constBegin(); it!=request.constEnd(); ++it)
        if (!allowed.contains(it.key())) fail("Kafka 命令不支持参数 "+it.key()+"。");
    return out;
}

}
