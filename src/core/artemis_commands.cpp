#include "navidog/artemis_commands.hpp"

#include "../drivers/collector.hpp"

#include <QRegularExpression>

namespace navidog {
namespace {

using native::fail;

QString name(const QString& value) {
    if (value.isEmpty() || value.toUtf8().size()>1024 || value.contains(QChar(0)) ||
        value.contains(QChar('\r')) || value.contains(QChar('\n')))
        fail("Artemis 资源名称无效。");
    return value;
}

QString quoted(QString value) {
    // JMX ObjectName.quote also quotes pattern characters so exact resources
    // cannot be interpreted as a pattern by Jolokia.
    value.replace("\\","\\\\");
    value.replace("\"","\\\"");
    value.replace("*","\\*");
    value.replace("?","\\?");
    return "\"" + value + "\"";
}

QString text(const QJsonObject& object,const QString& field,bool required=false) {
    const auto value=object.value(field);
    if (!required && value.isUndefined()) return {};
    if (!value.isString()) fail(field+" 须为字符串。");
    return name(value.toString());
}

int bounded(const QJsonObject& object,const QString& field,int fallback,int maximum) {
    const auto value=object.value(field);
    if (value.isUndefined()) return fallback;
    const auto number=value.toInt();
    if (number<1 || number>maximum || value.toDouble()!=number)
        fail(field+" 超出允许的整数范围。");
    return number;
}

}

QString artemisBrokerMBean(const QString& broker) {
    return "org.apache.activemq.artemis:broker="+quoted(name(broker.isEmpty()?QString("0.0.0.0"):broker));
}

QString artemisAddressMBean(const QString& broker,const QString& address) {
    return artemisBrokerMBean(broker)+",component=addresses,address="+quoted(name(address));
}

QString artemisQueueMBean(const QString& broker,const QString& address,const QString& routing,const QString& queue) {
    const auto type=routing.toLower();
    if (type!="anycast" && type!="multicast") fail("Artemis 路由类型无效。");
    return artemisAddressMBean(broker,address)+",subcomponent=queues,routing-type="+quoted(type)+",queue="+quoted(name(queue));
}

ArtemisCommand parseArtemisCommand(bool readOnly,const QJsonObject& object,QueryLimits limits) {
    ArtemisCommand command;
    using O=ArtemisCommand::Operation;
    const auto op=object.value("operation").toString();
    if (op=="queues") command.operation=O::Queues;
    else if (op=="addresses") command.operation=O::Addresses;
    else if (op=="consumers") command.operation=O::Consumers;
    else if (op=="browse") command.operation=O::Browse;
    else if (op=="publish") command.operation=O::Publish;
    else if (op=="subscribe") command.operation=O::Subscribe;
    else fail("Artemis 支持 queues、addresses、consumers、browse、publish 和 subscribe。");

    const bool listing=command.operation==O::Queues || command.operation==O::Addresses;
    command.resource=text(object,"resource",!listing && command.operation!=O::Subscribe);
    QStringList fields{"operation","resource"};
    if (listing || command.operation==O::Browse) {
        fields<<"page"<<"count";
        command.page=bounded(object,"page",1,listing?100:20);
        command.count=qMin(limits.maxRows,bounded(object,"count",25,listing?100:50));
    }
    if (command.operation==O::Browse) {
        fields<<"selector"<<"messageId";
        if (object.contains("messageId") && object.contains("selector")) fail("请使用 selector 或 messageId。");
        if (object.contains("selector")) command.filter=text(object,"selector");
        if (object.contains("messageId")) {
            auto id=text(object,"messageId");
            id.replace("'","''");
            command.filter="AMQUserID = '"+id+"'";
        }
    } else if (command.operation==O::Publish) {
        if (readOnly) fail("此 Artemis 连接处于只读模式。");
        fields<<"confirm"<<"body"<<"body_b64"<<"durable"<<"target";
        command.target=object.value("target").toString("queue");
        if (command.target!="queue" && command.target!="address") fail("target 须为 queue 或 address。");
        if (text(object,"confirm",true)!=command.resource) fail("请在 confirm 中填写完整目标名称。");
        const auto body=object.value("body"), binary=object.value("body_b64");
        if (body.isUndefined()==binary.isUndefined() || (!body.isUndefined() && !body.isString()) ||
            (!binary.isUndefined() && !binary.isString())) fail("请提供 body 或 body_b64 字符串。");
        command.binary=binary.isString();
        command.body=command.binary?binary.toString():body.toString();
        if (command.body.toUtf8().size()>1024*1024) fail("Artemis 消息超过大小上限。");
        if (command.binary) {
            const auto decoded=QByteArray::fromBase64Encoding(command.body.toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded || QString::fromLatin1(decoded.decoded.toBase64())!=command.body)
                fail("body_b64 必须是标准 Base64。");
        }
        const auto durable=object.value("durable");
        if (!durable.isUndefined() && !durable.isBool()) fail("durable 须为布尔值。");
        command.durable=durable.toBool(true);
    } else if (command.operation==O::Subscribe) {
        if (readOnly) fail("临时订阅会创建并清除临时队列，需要使用可写 Artemis 连接。");
        fields<<"address"<<"confirm"<<"count"<<"seconds"<<"selector";
        command.address=text(object,"address",true);
        if (text(object,"confirm",true)!=command.address) fail("请在 confirm 中填写完整组播地址。");
        if (command.address.contains("::")) fail("请选择现有的组播地址。");
        command.count=qMin(limits.maxRows,bounded(object,"count",10,100));
        command.seconds=bounded(object,"seconds",5,60);
        if (object.contains("selector")) command.filter=text(object,"selector");
    }
    for (auto it=object.constBegin();it!=object.constEnd();++it)
        if (!fields.contains(it.key())) fail("Artemis 消息操作不支持参数 "+it.key()+"。");
    return command;
}

}
