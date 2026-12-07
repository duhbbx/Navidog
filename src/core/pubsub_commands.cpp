#include "quesail/pubsub_commands.hpp"

#include "../drivers/collector.hpp"

#include <QJsonArray>
#include <QRegularExpression>

namespace quesail {
namespace {
using native::fail;

QString text(const QJsonObject& object,const QString& field,int maximum,bool required=true) {
    const auto value=object.value(field);
    if (!required && value.isUndefined()) return {};
    if (!value.isString() || value.toString().toUtf8().size()>maximum || value.toString().contains(QChar(0)) ||
        (required && value.toString().isEmpty())) fail(field+" 格式无效。");
    return value.toString();
}

int bounded(const QJsonObject& object,const QString& field,int fallback,int maximum) {
    const auto value=object.value(field);
    if (value.isUndefined()) return fallback;
    const int n=value.toInt(-1);
    if (n<1 || n>maximum || value.toDouble()!=n) fail(field+" 超出允许范围。");
    return n;
}
}

QByteArray pubSubResourcePath(const ConnectionProfile& profile,const QString& resource,bool topic) {
    const QString collection=topic?"topics":"subscriptions";
    const auto parent="projects/"+profile.database+"/"+collection+"/";
    static const QRegularExpression project(R"(\A[a-z][a-z0-9-]{2,62}\z)");
    if (!project.match(profile.database).hasMatch()) fail("Pub/Sub 项目 ID 无效。");
    const auto name=resource.startsWith(parent)?resource.mid(parent.size()):resource;
    static const QRegularExpression pattern(R"(\A[A-Za-z][A-Za-z0-9._~+%-]{2,254}\z)");
    if (!pattern.match(name).hasMatch() || name.startsWith("goog",Qt::CaseInsensitive))
        fail("Pub/Sub 资源必须属于当前项目，名称格式无效。");
    return "/v1/"+parent.toLatin1()+QUrl::toPercentEncoding(name);
}

PubSubCommand parsePubSubCommand(const ConnectionProfile& profile,const QJsonObject& input,QueryLimits limits) {
    using O=PubSubCommand::Operation;
    PubSubCommand command;
    const auto op=input.value("operation").toString();
    if (op=="publish") command.operation=O::Publish;
    else if (op=="subscribe") command.operation=O::Subscribe;
    else if (op!="pull") fail("支持 publish、pull 和 subscribe。");
    if (profile.readOnly) fail("Pub/Sub 发布、接收和临时订阅需要使用可写连接。");
    const bool publish=command.operation==O::Publish;
    command.ephemeral=command.operation==O::Subscribe;
    const auto resource=text(input,"resource",1024);
    command.path=pubSubResourcePath(profile,resource,publish || command.ephemeral);
    if (text(input,"confirm",255)!=resource.section('/',-1)) fail("请在 confirm 中输入完整资源名称。");
    QStringList allowed{"operation","resource","confirm"};
    if (publish) {
        allowed<<"body"<<"body_b64"<<"attributes"<<"orderingKey";
        const auto plain=input.value("body"), base64=input.value("body_b64"), attributes=input.value("attributes");
        if ((!plain.isUndefined() && !plain.isString()) || (!base64.isUndefined() && !base64.isString()) ||
            (!plain.isUndefined() && !base64.isUndefined()) || (!attributes.isUndefined() && !attributes.isObject()))
            fail("请提供 body、body_b64 或字符串 attributes。");
        const auto props=attributes.toObject();
        if (props.size()>100) fail("Pub/Sub 消息属性最多 100 个。");
        for (auto it=props.constBegin();it!=props.constEnd();++it)
            if (it.key().isEmpty() || it.key().toUtf8().size()>256 || !it.value().isString() ||
                it.value().toString().toUtf8().size()>1024 ||
                it.key().startsWith("goog",Qt::CaseInsensitive))
                fail("Pub/Sub 消息属性格式无效。");
        QByteArray data;
        if (base64.isString()) {
            const auto decoded=QByteArray::fromBase64Encoding(base64.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            if (!decoded || QString::fromLatin1(decoded.decoded.toBase64())!=base64.toString()) fail("body_b64 必须是标准 Base64。");
            data=decoded.decoded;
        } else data=plain.toString().toUtf8();
        if (data.size()>1024*1024 || (data.isEmpty() && props.isEmpty()))
            fail("请提供消息体或属性。消息体最大 1 MiB。");
        QJsonObject message;
        if (!data.isEmpty()) message["data"]=QString::fromLatin1(data.toBase64());
        if (!props.isEmpty()) message["attributes"]=props;
        if (input.contains("orderingKey")) {
            command.orderingKey=text(input,"orderingKey",1024);
            message["orderingKey"]=command.orderingKey;
        }
        command.body["messages"]=QJsonArray{message};
    } else {
        allowed<<"count"<<"seconds"<<"messageId"<<"orderingKey";
        command.count=qMin(limits.maxRows,bounded(input,"count",10,50));
        command.seconds=bounded(input,"seconds",10,60);
        command.filterId=text(input,"messageId",128,false);
        command.orderingKey=text(input,"orderingKey",1024,false);
        command.body["maxMessages"]=command.count;
    }
    for (auto it=input.constBegin();it!=input.constEnd();++it)
        if (!allowed.contains(it.key())) fail("Pub/Sub 消息操作不支持参数 "+it.key()+"。");
    return command;
}

}
