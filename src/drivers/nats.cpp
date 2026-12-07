#include "navidog/database.hpp"
#include "navidog/catalog.hpp"
#include "navidog/nats_commands.hpp"
#include "collector.hpp"

#include <QDeadlineTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <QUuid>
#include <QThread>
#include <limits>
#include <nats/nats.h>

namespace navidog {
namespace {
using native::fail;

void check(natsStatus status) {
    if (status != NATS_OK) fail(QString("NATS 请求失败：%1").arg(natsStatus_GetText(status)));
}

QByteArray nameToken(const QJsonObject &command, const char *key) {
    static const QRegularExpression pattern(R"(\A[A-Za-z0-9_-]{1,128}\z)");
    const auto text = command.value(key).toString();
    if (!pattern.match(text).hasMatch()) fail("请输入有效的 JetStream 资源名");
    return text.toUtf8();
}

QString number(const QJsonValue &value) {
    return value.isDouble() ? value.toVariant().toString() : QString{};
}

class JetStreamDatabase final : public Database {
    std::unique_ptr<natsConnection, decltype(&natsConnection_Destroy)> connection_{nullptr, natsConnection_Destroy};
    std::unique_ptr<jsCtx, decltype(&jsCtx_Destroy)> stream_{nullptr, jsCtx_Destroy};
    int timeout_=0;
    bool readOnly_=false;

    QByteArray requestBytes(const QByteArray& subject,const QByteArray& data,int timeout) {
        natsMsg* reply=nullptr;
        const auto status=natsConnection_Request(&reply,connection_.get(),subject.constData(),
            data.constData(),int(data.size()),timeout);
        const std::unique_ptr<natsMsg,decltype(&natsMsg_Destroy)> owned(reply,natsMsg_Destroy);
        check(status);
        const auto size=natsMsg_GetDataLength(reply);
        if (size>4*1024*1024) fail("JetStream 响应超过读取上限。");
        return QByteArray(natsMsg_GetData(reply),size);
    }

    QJsonObject request(const QByteArray& subject,const QJsonObject& body={}) {
        const auto raw=requestBytes(subject,QJsonDocument(body).toJson(QJsonDocument::Compact),timeout_);
        const auto doc=QJsonDocument::fromJson(raw);
        if (!doc.isObject()) fail("JetStream 返回了无效的 JSON。");
        const auto result=doc.object();
        if (result.contains("error"))
            fail(QString("JetStream 拒绝请求（%1）").arg(result.value("error").toObject().value("err_code").toInt()));
        return result;
    }

    std::unique_ptr<jsStreamInfo,decltype(&jsStreamInfo_Destroy)> streamInfo(const QByteArray& name) {
        jsStreamInfo* info=nullptr;
        const auto status=js_GetStreamInfo(&info,stream_.get(),name.constData(),nullptr,nullptr);
        std::unique_ptr<jsStreamInfo,decltype(&jsStreamInfo_Destroy)> owned(info,jsStreamInfo_Destroy);
        check(status);
        if (!info || !info->Config || !info->Config->Name || name!=info->Config->Name)
            fail("服务端未确认指定的 JetStream Stream。");
        return owned;
    }

    void publish(const NatsMessageCommand& command,native::Collector& collector,const Cancellation& cancel) {
        const auto info=streamInfo(command.stream);
        const auto& config=*info->Config;
        bool captures=false;
        for (int i=0;i<config.SubjectsLen;++i)
            captures|=natsSubjectMatches(config.Subjects[i],command.subject);
        if (!captures || config.Mirror || config.Sealed || config.NoAck)
            fail("此 Subject 不在允许发布并返回确认的 Stream 范围内。");
        if (config.MaxMsgSize>0 && command.payload.size()>config.MaxMsgSize)
            fail("消息超过 Stream 设置的尺寸限制。");
        if (cancel->load()) return;
        const auto messageId=command.messageId.isEmpty()?QUuid::createUuid().toByteArray(QUuid::Id128):command.messageId;
        jsPubOptions options;
        check(jsPubOptions_Init(&options));
        options.ExpectStream=command.stream.constData();
        options.MsgId=messageId.constData();
        options.MaxWait=timeout_;
        jsPubAck* ack=nullptr;
        jsErrCode error{};
        const auto status=js_Publish(&ack,stream_.get(),command.subject.constData(),command.payload.constData(),
            int(command.payload.size()),&options,&error);
        const std::unique_ptr<jsPubAck,decltype(&jsPubAck_Destroy)> owned(ack,jsPubAck_Destroy);
        auto& result=collector.result;
        if (status!=NATS_OK || !ack || !ack->Stream || command.stream!=ack->Stream || !ack->Sequence) {
            result.executionUnknown=true;
            result.error=QString("JetStream 未确认写入，去重 ID %1。请核对后再尝试（%2，服务端错误 %3）。")
                .arg(QString::fromLatin1(messageId),QString::fromLatin1(natsStatus_GetText(status))).arg(int(error));
            return;
        }
        result.columns=QStringList{"Stream","Subject","消息序号","去重 ID","重复投递"};
        result.affectedRows=ack->Duplicate?0:1;
        collector.add({QString::fromUtf8(command.stream),QString::fromUtf8(command.subject),
            QString::number(ack->Sequence),QString::fromLatin1(messageId),ack->Duplicate});
    }

    void readMessages(const NatsMessageCommand& command,native::Collector& collector,const Cancellation& cancel) {
        auto& result=collector.result;
        result.columns=QStringList{"Stream 序号","Subject","发布时间","头部","消息体"};
        if (cancel->load()) return;
        const auto info=streamInfo(command.stream);
        const bool follow=command.operation==NatsMessageCommand::Operation::Follow;
        const bool exact=!follow && command.sequence && command.count==1 && command.subject.isEmpty();
        const auto last=info->State.LastSeq;
        const auto maxSeq=std::numeric_limits<quint64>::max();
        if (follow && !command.sequence && last==maxSeq) return;
        auto sequence=command.sequence?command.sequence:(follow?last+1:qMax<quint64>(1,info->State.FirstSeq));
        const auto filter=command.subject.isEmpty()?QByteArray(">"):command.subject;
        const auto endpoint="$JS.API.STREAM.MSG.GET."+command.stream;
        const auto count=qMin(command.count,collector.limits.maxRows);
        QDeadlineTimer deadline(command.seconds*1000);
        const auto clip=[&](const QByteArray& value) {
            result.cellTruncated|=value.size()>collector.limits.maxCellBytes;
            return value.left(collector.limits.maxCellBytes);
        };
        while (!cancel->load() && (!follow || !deadline.hasExpired())) {
            if (!follow && sequence>last) break;
            const auto query=natsMessageGetBody(sequence,exact?QByteArray{}:filter);
            const auto wait=follow?qMax(1,qMin(timeout_,int(deadline.remainingTime()))):timeout_;
            auto message=parseNatsStoredMessage(requestBytes(endpoint,query,wait));
            if (cancel->load()) return;
            if (!message) {
                if (!follow) break;
                for (int i=0;i<5 && !cancel->load() && !deadline.hasExpired();++i) QThread::msleep(40);
                continue;
            }
            if (message->sequence<sequence || (exact && message->sequence!=sequence) ||
                (!command.subject.isEmpty() && message->subject!=command.subject))
                fail("JetStream 响应与请求的消息范围不一致。");
            if (!follow && message->sequence>last) break;
            if (result.rows.size()>=count) { result.truncated=true; break; }
            if (!collector.add({QString::number(message->sequence),QString::fromUtf8(clip(message->subject)),
                QString::fromUtf8(clip(message->time)),clip(message->headers),clip(message->body)})) break;
            if (exact || message->sequence==maxSeq) break;
            if (follow && result.rows.size()>=count) { result.truncated=true; break; }
            sequence=message->sequence+1;
        }
    }

public:
    explicit JetStreamDatabase(const ConnectionProfile &profile)
        : timeout_(1000 * qBound(1, profile.advanced.readTimeout ? profile.advanced.readTimeout : 3, 5)),readOnly_(profile.readOnly) {
        natsOptions *opts = nullptr;
        check(natsOptions_Create(&opts));
        const std::unique_ptr<natsOptions, decltype(&natsOptions_Destroy)> options(opts, natsOptions_Destroy);
        QUrl address;
        address.setScheme("nats");
        auto host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
        if (host.startsWith('[') && host.endsWith(']')) host = host.mid(1, host.size() - 2);
        address.setHost(host);
        address.setPort(profile.transportPort ? profile.transportPort : profile.port);
        if (!address.isValid() || address.host().isEmpty()) fail("NATS 服务地址无效");
        check(natsOptions_SetURL(opts, address.toEncoded().constData()));
        check(natsOptions_SetTimeout(opts, 1000 * qBound(1, profile.advanced.connectTimeout, 10)));
        check(natsOptions_SetAllowReconnect(opts, false));
        if (!profile.user.isEmpty())
            check(natsOptions_SetUserInfo(opts, profile.user.toUtf8().constData(), profile.password.toUtf8().constData()));
        else if (!profile.password.isEmpty())
            check(natsOptions_SetToken(opts, profile.password.toUtf8().constData()));

        if (profile.tls) {
            check(natsOptions_SetSecure(opts, true));
            const auto peer = profile.ssl.serverName.isEmpty() ? profile.host : profile.ssl.serverName;
            check(natsOptions_SetExpectedHostname(opts, peer.toUtf8().constData()));
            if (!profile.ssl.caFile.isEmpty())
                check(natsOptions_LoadCATrustedCertificates(opts, profile.ssl.caFile.toUtf8().constData()));
        }

        natsConnection *connection = nullptr;
        const auto connected = natsConnection_Connect(&connection, opts);
        connection_.reset(connection);
        check(connected);
        jsOptions jsOpts;
        check(jsOptions_Init(&jsOpts));
        jsOpts.Wait = timeout_;
        jsCtx *ctx = nullptr;
        const auto ready = natsConnection_JetStream(&ctx, connection, &jsOpts);
        stream_.reset(ctx);
        check(ready);
        request("$JS.API.INFO");
    }

    QueryResult execute(const QString &script, QueryLimits limits, const Cancellation &cancel) override {
        native::Collector out(limits);
        try {
            if (cancel->load()) { out.result.cancelled = true; return std::move(out.result); }
            if (script.size()>2*1024*1024) fail("JetStream 命令超过长度上限。");
            const auto document=QJsonDocument::fromJson(script.toUtf8());
            if (!document.isObject()) fail("请输入 JetStream JSON 命令。");
            const auto command=document.object();
            const auto op = command.value("operation").toString();
            if (op == "info") {
                const auto info = request("$JS.API.INFO");
                char id[128]{}, name[256]{};
                check(natsConnection_GetConnectedServerId(connection_.get(),id,sizeof(id)));
                natsConnection_GetConnectedServerName(connection_.get(),name,sizeof(name));
                out.result.columns=QStringList{"服务","服务节点","服务 ID","Streams","Consumers","内存","磁盘"};
                out.add({"NATS JetStream",QString::fromUtf8(name),QString::fromUtf8(id),
                    number(info.value("streams")),number(info.value("consumers")),
                    number(info.value("memory")),number(info.value("storage"))});
            } else if (op == "streams" || op == "consumers") {
                const bool consumers = op == "consumers";
                const auto subject = consumers ? "$JS.API.CONSUMER.LIST." + nameToken(command, "stream")
                                               : QByteArray("$JS.API.STREAM.LIST");
                const auto offset = command.value("offset").toInt();
                if (offset < 0) fail("分页偏移量不可为负值");
                const auto list = request(subject, QJsonObject{{"offset", offset}});
                out.result.columns = QStringList{consumers ? "Consumer" : "Stream", consumers ? "待消费" : "消息数", consumers ? "待确认" : "字节"};
                const auto entries = list.value(consumers ? "consumers" : "streams").toArray();
                for (const auto &item : entries) {
                    if (cancel->load()) break;
                    const auto value = item.toObject();
                    const auto state = consumers ? value : value.value("state").toObject();
                    const auto name = consumers ? value.value("name").toString()
                                                : value.value("config").toObject().value("name").toString();
                    if (!out.add({name, number(state.value(consumers ? "num_pending" : "messages")),
                                  number(state.value(consumers ? "num_ack_pending" : "bytes"))})) break;
                }
                out.result.truncated |= qint64(offset) + entries.size() < list.value("total").toVariant().toLongLong();
            } else if (op=="consumer") {
                const auto streamName=nameToken(command,"stream"), consumer=nameToken(command,"consumer");
                const auto info=request("$JS.API.CONSUMER.INFO."+streamName+"."+consumer);
                if (info.value("name").toString()!=QString::fromUtf8(consumer)) fail("JetStream Consumer 详情无效。");
                out.result.columns=QStringList{"Consumer","待处理","待确认","已投递至","已确认至","重投递"};
                out.add({QString::fromUtf8(consumer),number(info.value("num_pending")),number(info.value("num_ack_pending")),
                    number(info.value("delivered").toObject().value("stream_seq")),
                    number(info.value("ack_floor").toObject().value("stream_seq")),number(info.value("num_redelivered"))});
            } else if (op=="preview" || op=="publish" || op=="follow") {
                const auto operation=parseNatsMessageCommand(readOnly_,command);
                if (op=="publish") {
                    publish(operation,out,cancel);
                    out.result.cancelled=cancel->load() && !out.result.executionUnknown && out.result.columns.isEmpty();
                    return std::move(out.result);
                }
                readMessages(operation,out,cancel);
            } else fail("支持 info、streams、consumers、consumer、preview、follow 和 publish。");
            out.result.cancelled=cancel->load();
        } catch (const std::exception &error) {
            out.result.cancelled = cancel->load();
            if (!out.result.cancelled) out.result.error = QString::fromUtf8(error.what());
        }
        return std::move(out.result);
    }

    CatalogResult nativeCatalog(const CatalogNode &parent, const Cancellation &cancel) override {
        CatalogResult out;
        if (cancel->load()) { out.cancelled = true; return out; }
        auto node = parent;
        if (parent.kind == "connection") {
            node.kind = "natsStreams";
            node.name = "Streams";
            node.expandable = true;
            out.nodes << node;
            node.kind="natsInfo";
            node.name="服务信息";
            node.expandable=false;
            out.nodes << node;
            return out;
        }
        const bool streams = parent.kind == "natsStreams";
        if (!streams && parent.kind != "natsStream") return out;
        QJsonObject command{{"operation", streams ? "streams" : "consumers"}};
        if (!streams) command.insert("stream", parent.object);
        const auto result = execute(QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact)), {}, cancel);
        out.error = result.error;
        out.cancelled = result.cancelled;
        out.truncated = result.truncated;
        for (const auto &row : result.rows) {
            node.kind = streams ? "natsStream" : "natsConsumer";
            node.name = row.value(0).toString();
            node.object = streams ? node.name : parent.object;
            node.detail = row.value(1).toString();
            node.expandable = streams;
            out.nodes << node;
        }
        return out;
    }

    QStringList tables() override { return {}; }
    QString serverVersion() override { return "JetStream"; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
};
}

std::unique_ptr<Database> connectNats(const ConnectionProfile &profile) {
    return std::make_unique<JetStreamDatabase>(profile);
}
}
