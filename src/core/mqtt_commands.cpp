#include "navidog/mqtt_commands.hpp"

#include "../drivers/collector.hpp"

#include <QStringList>

namespace navidog {
namespace {
using native::fail;

bool validTopic(const QByteArray& wire,bool filter) {
    const auto name=QString::fromUtf8(wire);
    if (wire.isEmpty() || wire.size()>65535 || name.toUtf8()!=wire || name.contains(QChar(0))) return false;
    for (const auto scalar:name.toUcs4())
        if (scalar==0xfffe || scalar==0xffff) return false;
    const auto levels=wire.split('/');
    for (qsizetype i=0;i<levels.size();++i) {
        const auto& level=levels.at(i);
        if (level.contains('#') && (!filter || level!="#" || i+1!=levels.size())) return false;
        if (level.contains('+') && (!filter || level!="+")) return false;
    }
    return true;
}

int bounded(const QJsonObject& object,const QString& field,int fallback,int maximum) {
    const auto value=object.value(field);
    if (value.isUndefined()) return fallback;
    const auto number=value.toInt(-1);
    if (number<1 || number>maximum || value.toDouble()!=number) fail(field+" 超出允许范围。");
    return number;
}
}

MqttCommand parseMqttCommand(bool readOnly,const QJsonObject& input) {
    MqttCommand command;
    using O=MqttCommand::Operation;
    const auto op=input.value("operation").toString();
    if (op=="info" && input.size()==1) return command;
    if (op=="topics") command.operation=O::Topics;
    else if (op=="subscribe") command.operation=O::Subscribe;
    else if (op=="publish") command.operation=O::Publish;
    else fail("支持 info、topics、subscribe 和 publish。");
    const bool publish=command.operation==O::Publish;
    if (publish && readOnly) fail("此 MQTT 连接处于只读模式。");
    const auto text=input.value(publish?"topic":"filter");
    command.topic=text.toString().toUtf8();
    if (!text.isString() || !validTopic(command.topic,!publish) || command.topic.size()>1024)
        fail(publish?"请输入具体的 MQTT Topic。":"请输入有效的 MQTT Topic Filter。");
    if (command.topic.startsWith("$share/") || command.topic.startsWith("$queue/"))
        fail("请使用独立订阅，不使用共享组前缀。");
    QStringList allowed{"operation",publish?"topic":"filter"};
    if (publish) {
        allowed<<"confirm"<<"body"<<"body_b64"<<"retain";
        if (input.value("confirm")!=text) fail("请在 confirm 中输入完整 Topic。");
        const auto body=input.value("body"), binary=input.value("body_b64");
        if (body.isUndefined()==binary.isUndefined() || (!body.isUndefined() && !body.isString()) ||
            (!binary.isUndefined() && !binary.isString())) fail("请提供 body 或 body_b64 字符串。");
        if (binary.isString()) {
            const auto decoded=QByteArray::fromBase64Encoding(binary.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded || QString::fromLatin1(decoded.decoded.toBase64())!=binary.toString())
                fail("body_b64 必须是标准 Base64。");
            command.payload=decoded.decoded;
        } else command.payload=body.toString().toUtf8();
        if (command.payload.size()>1024*1024) fail("MQTT 消息体超过 1 MiB。");
        const auto retain=input.value("retain");
        if (!retain.isUndefined() && !retain.isBool()) fail("retain 需要布尔值。");
        command.retain=retain.toBool();
        if (command.retain && command.payload.isEmpty())
            fail("空保留消息会清除 Broker 上的保留值，请填写消息内容。");
    } else {
        allowed<<"count"<<"seconds"<<"retainedOnly";
        const auto retained=input.value("retainedOnly");
        if (!retained.isUndefined() && !retained.isBool()) fail("retainedOnly 需要布尔值。");
        command.count=bounded(input,"count",20,200);
        command.seconds=bounded(input,"seconds",5,60);
        command.retainedOnly=retained.toBool(op=="topics");
    }
    for (auto it=input.constBegin();it!=input.constEnd();++it)
        if (!allowed.contains(it.key())) fail("MQTT 命令不支持参数 "+it.key()+"。");
    return command;
}

bool mqttTopicMatches(const QByteArray& filter,const QByteArray& topic) {
    if (!validTopic(filter,true) || !validTopic(topic,false)) return false;
    const auto masks=filter.split('/'), topics=topic.split('/');
    if (topic.startsWith('$') && (masks.first()=="#" || masks.first()=="+")) return false;
    for (qsizetype i=0;i<masks.size();++i) {
        if (masks.at(i)=="#") return true;
        if (i>=topics.size() || (masks.at(i)!="+" && masks.at(i)!=topics.at(i))) return false;
    }
    return masks.size()==topics.size();
}

QByteArray mqttPacket(quint8 header,const QByteArray& body) {
    QByteArray packet(1,char(header));
    auto remaining=body.size();
    do {
        auto byte=remaining&127;
        remaining>>=7;
        packet+=char(byte|(remaining?128:0));
    } while (remaining);
    return packet+body;
}

QByteArray mqttField(const QByteArray& value) {
    if (value.size()>65535) fail("MQTT 字段超过协议上限。");
    QByteArray wire;
    wire+=char(value.size()>>8);
    wire+=char(value.size()&255);
    return wire+value;
}

MqttPublication parseMqttPublication(quint8 header,const QByteArray& body) {
    const auto qos=(header>>1)&3;
    if ((header>>4)!=3 || qos>1 || (qos==0 && (header&8)) || body.size()<2)
        fail("MQTT 投递格式无效或使用了未请求的 QoS。");
    const auto length=(uchar(body.at(0))<<8)|uchar(body.at(1));
    auto cursor=length+2;
    if (cursor+(qos?2:0)>body.size()) fail("MQTT 投递长度无效。");
    MqttPublication result;
    result.topic=body.mid(2,length);
    if (!validTopic(result.topic,false)) fail("MQTT 投递包含无效 Topic。");
    if (qos) {
        result.id=(uchar(body.at(cursor))<<8)|uchar(body.at(cursor+1));
        if (!result.id) fail("MQTT 投递包含无效的 Packet ID。");
        cursor+=2;
    }
    result.payload=body.mid(cursor);
    result.duplicate=header&8;
    result.retained=header&1;
    return result;
}

}
