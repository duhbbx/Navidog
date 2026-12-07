#include "quesail/sqs_commands.hpp"

#include "../drivers/collector.hpp"

#include <QJsonArray>
#include <QRegularExpression>

namespace quesail {
namespace {
using native::fail;

QString string(const QJsonObject& object,const QString& key,int maximum) {
    const auto value=object.value(key);
    const auto text=value.toString();
    if (!value.isString() || text.isEmpty() || text.toUtf8().size()>maximum || text.contains(QChar(0)))
        fail(key+" 格式无效。");
    return text;
}

int integer(const QJsonObject& object,const QString& key,int fallback,int min,int max) {
    const auto value=object.value(key);
    if (value.isUndefined()) return fallback;
    const auto number=value.toInt(-1);
    if (!value.isDouble() || number<min || number>max || value.toDouble()!=number)
        fail(key+" 超出允许的整数范围。");
    return number;
}

QString fifoId(const QJsonObject& object,const QString& key) {
    const auto value=string(object,key,128);
    static const QRegularExpression id(R"(\A[!-~]{1,128}\z)");
    if (!id.match(value).hasMatch()) fail(key+" 仅允许 ASCII 字母、数字和标点。");
    return value;
}
}

QUrl sqsQueueUrl(const ConnectionProfile& profile,const QString& url) {
    const auto address=QUrl(url,QUrl::StrictMode);
    const auto scheme=profile.tls?QString("https"):QString("http");
    auto host=profile.host;
    if (host.startsWith('[') && host.endsWith(']')) host=host.mid(1,host.size()-2);
    QUrl endpoint;
    endpoint.setHost(host);
    if (url.size()>2048 || !address.isValid() || address.host().isEmpty() ||
        address.scheme()!=scheme || address.host().compare(endpoint.host(),Qt::CaseInsensitive)!=0 ||
        address.port(profile.tls?443:80)!=profile.port || address.hasQuery() || address.hasFragment() ||
        address.authority().contains('@'))
        fail("SQS 队列 URL 必须与配置的服务端点同源。");
    static const QRegularExpression path(R"(\A/[0-9]{12}/[a-zA-Z0-9_-]{1,80}(?:\.fifo)?\z)");
    if (!path.match(address.path(QUrl::FullyEncoded)).hasMatch()) fail("SQS 队列 URL 路径无效。");
    return address;
}

SqsMessageCommand parseSqsMessageCommand(const ConnectionProfile& profile,const QJsonObject& input,QueryLimits limits) {
    using O=SqsMessageCommand::Operation;
    SqsMessageCommand command;
    const auto operation=input.value("operation").toString();
    if (operation=="publish") command.operation=O::Publish;
    else if (operation=="subscribe") command.operation=O::Subscribe;
    else if (operation!="preview") fail("未知的 SQS 消息操作。");
    if (profile.readOnly) fail("接收会增加次数，发布会写入消息。请选择具备相应权限的可写 SQS 连接。");
    const auto url=string(input,"resource",2048);
    command.queue=sqsQueueUrl(profile,url);
    const auto name=command.queue.path().section('/',-1);
    const bool fifo=name.endsWith(".fifo");
    if (string(input,"confirm",1024)!=name) fail("请在 confirm 中输入完整队列名称。");
    command.request["QueueUrl"]=command.queue.toString(QUrl::FullyEncoded);
    QStringList allowed{"operation","resource","confirm"};
    if (command.operation==O::Publish) {
        allowed<<"body"<<"groupId";
        const auto body=string(input,"body",1024*1024);
        for (const auto scalar:body.toUcs4()) {
            if (scalar==9 || scalar==10 || scalar==13 || (scalar>=0x20 && scalar<=0xd7ff) ||
                (scalar>=0xe000 && scalar<=0xfffd) || (scalar>=0x10000 && scalar<=0x10ffff)) continue;
            fail("SQS 消息体包含不支持的 Unicode 字符。");
        }
        command.request["MessageBody"]=body;
        if (input.contains("groupId") || fifo) command.request["MessageGroupId"]=fifoId(input,"groupId");
        if (fifo) {
            allowed<<"deduplicationId";
            if (input.contains("deduplicationId")) command.request["MessageDeduplicationId"]=fifoId(input,"deduplicationId");
        } else {
            allowed<<"delay";
            if (input.contains("delay")) command.request["DelaySeconds"]=integer(input,"delay",0,0,900);
        }
    } else {
        allowed<<"count"<<"wait"<<"messageId";
        const auto count=qMin(limits.maxRows,integer(input,"count",5,1,10));
        command.wait=integer(input,"wait",command.operation==O::Subscribe?10:0,0,20);
        if (input.contains("messageId")) command.messageId=string(input,"messageId",128);
        command.request["MaxNumberOfMessages"]=count;
        command.request["WaitTimeSeconds"]=command.wait;
        command.request["VisibilityTimeout"]=0;
        command.request["MessageSystemAttributeNames"]=QJsonArray{"All"};
        command.request["MessageAttributeNames"]=QJsonArray{"All"};
    }
    for (auto it=input.constBegin();it!=input.constEnd();++it)
        if (!allowed.contains(it.key())) fail("SQS 消息操作不支持参数 "+it.key()+"。");
    return command;
}

}
