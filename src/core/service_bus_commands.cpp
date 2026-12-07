#include "navidog/service_bus_commands.hpp"

#include "../drivers/collector.hpp"

#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QProcess>
#include <QRegularExpression>
#include <QUuid>

namespace navidog {
namespace {
using native::fail;
constexpr int workerLimit=8*1024*1024;

QString helperPath() {
    auto directory=QCoreApplication::applicationDirPath();
    const QString name=
#ifdef Q_OS_WIN
        "navidog-servicebus-worker.exe";
#else
        "navidog-servicebus-worker";
#endif
#ifdef Q_OS_MACOS
    const auto bundled=directory+"/../Helpers/"+name;
    if (QFileInfo(bundled).isExecutable()) return bundled;
    if (directory.endsWith("/navidog.app/Contents/MacOS")) directory+="/../../..";
#endif
    const auto path=directory+'/'+name;
    return QFileInfo(path).isExecutable()?path:QString{};
}

QString text(const QJsonObject& object,const QString& field,int maximum,bool required=true) {
    const auto value=object.value(field);
    if (!required && value.isUndefined()) return {};
    const auto string=value.toString();
    if (!value.isString() || (required && string.isEmpty()) || string.toUtf8().size()>maximum ||
        string.contains(QChar(0))) fail(field+" 格式无效。");
    return string;
}

int bounded(const QJsonObject& object,const QString& field,int fallback,int maximum) {
    const auto value=object.value(field);
    if (value.isUndefined()) return fallback;
    const auto number=value.toInt(-1);
    if (number<1 || number>maximum || value.toDouble()!=number) fail(field+" 超出允许范围。");
    return number;
}

QString entity(const QJsonObject& input,const QString& field) {
    const auto value=text(input,field,260);
    static const QRegularExpression valid(R"(\A[A-Za-z0-9][A-Za-z0-9_.-]{0,259}\z)");
    if (!valid.match(value).hasMatch()) fail("Service Bus 资源名称无效。");
    return value;
}
}

bool serviceBusMessageWorkerAvailable() {
    return !helperPath().isEmpty();
}

QJsonObject serviceBusMessageCommand(const ConnectionProfile& profile,const QJsonObject& input,QueryLimits limits) {
    const auto operation=input.value("operation").toString();
    const bool publish=operation=="publish", follow=operation=="follow";
    if (!publish && !follow && operation!="peek") fail("不支持此 Service Bus 消息操作。");
    if (publish && profile.readOnly) fail("此 Service Bus 连接处于只读模式。");
    const auto name=profile.database.section('/',2,2).toLower();
    static const QRegularExpression namespaceName(R"(\A[a-z0-9][a-z0-9-]{4,49}\z)");
    if (!namespaceName.match(name).hasMatch() || name.endsWith('-')) fail("Service Bus 命名空间名称无效。");
    const auto management=profile.host.toLower();
    QString suffix;
    if (management=="management.azure.com") suffix="windows.net";
    else if (management=="management.chinacloudapi.cn") suffix="chinacloudapi.cn";
    else if (management=="management.usgovcloudapi.net") suffix="usgovcloudapi.net";
    else fail("数据操作需要当前 Azure 云的 ARM 服务地址。");
    if (!profile.tls || profile.ssh.enabled)
        fail("Service Bus 数据操作需要直连 Azure 命名空间 TLS 端点。");
    const auto queue=input.contains("queue")?entity(input,"queue"):QString{};
    const auto topic=input.contains("topic")?entity(input,"topic"):QString{};
    const auto subscription=input.contains("subscription")?entity(input,"subscription"):QString{};
    if (queue.isEmpty()==topic.isEmpty() || (!queue.isEmpty() && !subscription.isEmpty()) ||
        (publish && !subscription.isEmpty()) || (!publish && !topic.isEmpty() && subscription.isEmpty()))
        fail("请填写一个队列或有效的主题 / 订阅组合。");
    QJsonObject command{{"Operation",operation},{"Host",name+".servicebus."+suffix},
        {"Queue",queue},{"Topic",topic},{"Subscription",subscription},{"MaxCell",limits.maxCellBytes},
        {"Count",qMin(limits.maxRows,bounded(input,"count",20,100))},
        {"Seconds",bounded(input,"seconds",follow?10:20,60)}};
    QStringList allowed{"operation","queue","topic","subscription","seconds","count","messageId"};
    if (publish) {
        allowed<<"confirm"<<"body"<<"body_b64"<<"subject"<<"correlationId"<<"sessionId";
        if (text(input,"confirm",260)!=(queue.isEmpty()?topic:queue)) fail("请在 confirm 中填写完整目标名称。");
        const auto plain=input.value("body"), base64=input.value("body_b64");
        if (plain.isUndefined()==base64.isUndefined() || (!plain.isUndefined() && !plain.isString()) ||
            (!base64.isUndefined() && !base64.isString())) fail("请填写 body 或 body_b64 字符串。");
        QByteArray payload;
        if (plain.isString()) payload=plain.toString().toUtf8();
        else {
            const auto bytes=QByteArray::fromBase64Encoding(base64.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            if (!bytes || QString::fromLatin1(bytes.decoded.toBase64())!=base64.toString()) fail("body_b64 须为标准 Base64。");
            payload=bytes.decoded;
        }
        if (payload.size()>1024*1024) fail("Service Bus 消息体超过 1 MiB。");
        auto id=text(input,"messageId",128,false);
        if (id.isEmpty()) id=QUuid::createUuid().toString(QUuid::Id128);
        for (const auto character:id)
            if (character.category()==QChar::Other_Control) fail("消息 ID 包含控制字符。");
        command["MessageID"]=id;
        command["Body"]=QString::fromLatin1(payload.toBase64());
        command["Subject"]=text(input,"subject",1024,false);
        command["CorrelationID"]=text(input,"correlationId",128,false);
        command["SessionID"]=text(input,"sessionId",128,false);
    } else {
        allowed<<"fromSequence";
        const auto start=input.contains("fromSequence")?text(input,"fromSequence",19):QString("0");
        bool valid=false;
        const auto sequence=start.toLongLong(&valid);
        if (!valid || sequence<0 || QString::number(sequence)!=start) fail("fromSequence 须为非负十进制序号字符串。");
        command["FromSequence"]=start;
        command["MessageID"]=text(input,"messageId",128,false);
    }
    for (auto it=input.constBegin();it!=input.constEnd();++it)
        if (!allowed.contains(it.key())) fail("Service Bus 消息操作不支持参数 "+it.key()+"。");
    return command;
}

QueryResult serviceBusMessageResult(const ConnectionProfile& profile,QJsonObject command,QueryLimits limits,
                                    const Cancellation& cancel) {
    native::Collector collector(limits);
    auto& result=collector.result;
    if (cancel->load()) { result.cancelled=true; return result; }
    const bool publish=command.value("Operation")=="publish";
    const auto path=helperPath();
    if (path.isEmpty()) fail("此版本缺少 Service Bus AMQP 数据客户端。");
    const auto token=profile.http.password;
    if (token.isEmpty() || token.size()>16384 || token.contains(QChar(0)) || token.contains('\n') || token.contains('\r'))
        fail("请填写用于 Service Bus 数据平面的 Entra 访问令牌。");
    command["Token"]=token;
    if (!profile.ssl.caFile.isEmpty()) {
        QFile file(profile.ssl.caFile);
        if (!file.open(QIODevice::ReadOnly) || file.size()>1024*1024) fail("无法读取 TLS CA 文件。");
        command["CA"]=QString::fromUtf8(file.readAll());
    }
    QProcess process;
    process.setStandardErrorFile(QProcess::nullDevice());
    process.start(path, QStringList{});
    if (!process.waitForStarted(3000)) fail("无法启动 Service Bus AMQP 数据客户端。");
    auto bytes=QJsonDocument(command).toJson(QJsonDocument::Compact);
    const auto size=bytes.size();
    const auto accepted=process.write(bytes);
    bytes.fill(char(0));
    process.closeWriteChannel();
    QByteArray response;
    const auto unknown=[&] {
        result.executionUnknown=publish;
        if (publish) result.error="Service Bus 发布结果未知，请先核对消息 ID "+command.value("MessageID").toString()+"。";
        return result;
    };
    if (accepted!=size) {
        process.kill();
        process.waitForFinished(1000);
        if (!publish) result.error="无法将请求交给 Service Bus 数据客户端。";
        return unknown();
    }
    QDeadlineTimer deadline((command.value("Seconds").toInt()+4)*1000);
    while (process.state()!=QProcess::NotRunning && !cancel->load() && !deadline.hasExpired()) {
        process.waitForReadyRead(int(qMin<qint64>(40,deadline.remainingTime())));
        response+=process.readAllStandardOutput();
        if (response.size()>workerLimit) break;
    }
    if (process.state()!=QProcess::NotRunning) {
        process.kill();
        process.waitForFinished(1000);
        result.cancelled=cancel->load() && !publish;
        if (!publish && !result.cancelled) result.error="Service Bus 请求超时或响应过大。";
        return unknown();
    }
    response+=process.readAllStandardOutput();
    if (response.size()>workerLimit || process.exitStatus()!=QProcess::NormalExit || process.exitCode()!=0) {
        if (!publish) result.error="Service Bus 数据客户端异常退出。";
        return unknown();
    }
    const auto reply=QJsonDocument::fromJson(response).object();
    if (!reply.contains("Error")) {
        if (!publish) result.error="Service Bus 数据客户端未返回有效结果。";
        return unknown();
    }
    result.error=reply.value("Error").toString();
    result.executionUnknown=reply.value("Unknown").toBool();
    if (!result.error.isEmpty()) {
        if (result.executionUnknown) return unknown();
        if (cancel->load() && !publish) {
            result.cancelled=true;
            result.error.clear();
        }
        return result;
    }
    const auto rows=reply.value("Rows").toArray();
    if (publish) {
        const auto id=command.value("MessageID").toString();
        if (rows.size()!=1 || rows.first().toObject().value("ID")!=id) return unknown();
        result.affectedRows=1;
        result.columns=QStringList{"队列或主题","消息 ID"};
        collector.add({command.value("Queue").toString().isEmpty()?command.value("Topic").toString():
            command.value("Queue").toString(),id});
        return result;
    }
    result.columns=QStringList{"消息序号","消息 ID","主题","排队时间","消息大小","消息体"};
    for (const auto& value:rows) {
        if (cancel->load()) { result.cancelled=true; break; }
        const auto row=value.toObject();
        const auto decoded=QByteArray::fromBase64Encoding(row.value("Body").toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
        if (!decoded) fail("Service Bus 消息体格式无效。");
        if (!collector.add({row.value("Sequence").toString(),row.value("ID").toString(),
            row.value("Subject").toString(),row.value("Enqueued").toString(),row.value("Bytes").toInt(),decoded.decoded})) break;
    }
    result.cellTruncated=reply.value("CellTruncated").toBool();
    result.truncated|=reply.value("Truncated").toBool();
    return result;
}

}
