#include "quesail/rocketmq_commands.hpp"

#include "../drivers/collector.hpp"

#include <QRegularExpression>
#include <limits>

namespace quesail {
namespace {

using native::fail;

int integer(const QJsonValue& value,const QString& name,int minimum,int maximum) {
    const auto parsed=value.toInt(-1);
    if (parsed<minimum || parsed>maximum || value.toDouble()!=parsed) fail(name+" 超出允许的整数范围。");
    return parsed;
}

QString field(const QJsonObject& object,const QString& name,int size) {
    const auto entry=object.value(name);
    if (entry.isUndefined()) return {};
    static const QRegularExpression control(R"([\p{Cc}])");
    const auto value=entry.toString();
    if (!entry.isString() || value.toUtf8().size()>size || value.contains(control)) fail(name+" 格式无效。");
    return value;
}

}

RocketMqMessageCommand parseRocketMqMessageCommand(bool readOnly,const QJsonObject& command) {
    using O=RocketMqMessageCommand::Operation;
    RocketMqMessageCommand out;
    const auto operation=command.value("op").toString();
    if (operation=="publish") out.operation=O::Publish;
    else if (operation=="preview") out.operation=O::Preview;
    else if (operation=="follow") out.operation=O::Follow;
    else fail("未知的 RocketMQ 消息操作。");
    out.topic=field(command,"topic",127);
    out.broker=field(command,"broker",255);
    static const QRegularExpression topicName(R"(\A[A-Za-z0-9_+|-]{1,127}\z)");
    if (!topicName.match(out.topic).hasMatch() || out.broker.isEmpty())
        fail("请填写有效的 Topic 和 Broker 名称。");
    out.queue=integer(command.value("queue"),"queue",0,std::numeric_limits<int>::max());
    out.key=field(command,"key",255);
    if (out.key.contains(QRegularExpression(R"(\s)"))) fail("key 需要一个消息键。");
    QStringList allowed{"op","topic","broker","queue","key"};
    if (out.operation==O::Publish) {
        if (readOnly) fail("此 RocketMQ 连接处于只读模式。");
        allowed<<"tag"<<"confirm"<<"body"<<"body_b64";
        if (command.value("confirm").toString()!=out.topic) fail("请在 confirm 中输入完整 Topic 名称。");
        out.tag=field(command,"tag",255);
        if (out.topic=="TBW102" || out.topic.startsWith("RMQ_SYS_",Qt::CaseInsensitive) ||
            out.tag.contains('|')) fail("请选择普通业务 Topic 和单个消息标签。");
        const auto text=command.value("body"), encoded=command.value("body_b64");
        if (text.isUndefined()==encoded.isUndefined() || (!text.isUndefined() && !text.isString()) ||
            (!encoded.isUndefined() && !encoded.isString())) fail("请填写 body 或 body_b64 字符串。");
        if (encoded.isString()) {
            const auto bytes=QByteArray::fromBase64Encoding(encoded.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            if (!bytes || QString::fromLatin1(bytes.decoded.toBase64())!=encoded.toString())
                fail("body_b64 必须是标准 Base64。");
            out.payload=bytes.decoded;
        } else out.payload=text.toString().toUtf8();
        if (out.payload.isEmpty() || out.payload.size()>64*1024) fail("RocketMQ 消息需包含 1–65536 字节。");
    } else {
        allowed<<"offset"<<"count";
        const auto offset=command.value("offset").toString(out.operation==O::Follow?"latest":"earliest");
        if (command.contains("offset") && !command.value("offset").isString()) fail("offset 必须是字符串。");
        if (offset=="latest") out.latest=true;
        else if (offset!="earliest") {
            bool valid=false;
            out.offset=offset.toLongLong(&valid);
            if (!valid || out.offset<0 || QString::number(out.offset)!=offset) fail("offset 位点格式无效。");
        }
        if (command.contains("count")) out.count=integer(command.value("count"),"count",1,128);
        if (out.operation==O::Follow) {
            allowed<<"seconds";
            if (command.contains("seconds")) out.seconds=integer(command.value("seconds"),"seconds",1,60);
        }
    }
    for (auto it=command.constBegin();it!=command.constEnd();++it)
        if (!allowed.contains(it.key())) fail("RocketMQ 命令不支持参数 "+it.key()+"。");
    return out;
}

}
