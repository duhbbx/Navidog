#include "quesail/catalog.hpp"
#include "quesail/mqtt_commands.hpp"
#include "collector.hpp"

#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QSet>
#include <QUuid>

namespace quesail {
namespace {
struct Cancelled {};

QByteArray packetId(quint16 id) {
    QByteArray wire;
    wire += char(id >> 8);
    wire += char(id & 0xff);
    return wire;
}

QByteArray connectPacket(const ConnectionProfile &profile) {
    const auto user = profile.user.toUtf8();
    auto pass = profile.password.toUtf8();
    QByteArray body = mqttField("MQTT");
    body += char(4);
    body += char(0x02 | (user.isEmpty()?0:0x80) | (pass.isEmpty()?0:0x40));
    // A zero Keep Alive permits an idle desktop session without a background ping loop.
    body += QByteArray::fromHex("0000");
    body += mqttField("quesail" + QUuid::createUuid().toByteArray(QUuid::Id128).left(16));
    if (!user.isEmpty()) body += mqttField(user);
    if (!pass.isEmpty()) body += mqttField(pass);
    auto packet=mqttPacket(0x10,body);
    body.fill(char(0));
    pass.fill(char(0));
    return packet;
}

class MqttDatabase final : public Database {
    QSslSocket socket_;
    const int readMs_;
    const bool readOnly_;

    struct Packet {
        quint8 header=0;
        QByteArray body;
    };

    bool readExact(QByteArray& buffer,int size,const Cancellation& cancel,QDeadlineTimer& deadline) {
        while (buffer.size()<size) {
            if (cancel->load()) throw Cancelled{};
            if (socket_.bytesAvailable()>0) buffer+=socket_.read(size-buffer.size());
            if (buffer.size()==size) return true;
            if (socket_.state()!=QAbstractSocket::ConnectedState) native::fail("MQTT 会话已断开。");
            if (deadline.hasExpired()) return false;
            socket_.waitForReadyRead(int(qMin<qint64>(50,deadline.remainingTime())));
        }
        return true;
    }

    std::optional<Packet> readPacket(const Cancellation& cancel,QDeadlineTimer& deadline) {
        Packet reply;
        QByteArray byte;
        if (!readExact(byte,1,cancel,deadline)) return {};
        reply.header=quint8(byte.front());
        int remaining=0, scale=1;
        for (int i=0;i<4;++i) {
            byte.clear();
            if (!readExact(byte,1,cancel,deadline)) native::fail("MQTT 头部读取超时。");
            const auto n=quint8(byte.front());
            remaining+=(n&127)*scale;
            if (!(n&128)) {
                if ((i>0 && n==0) || remaining>2*1024*1024) native::fail("MQTT 帧长度无效或超限。");
                if (!readExact(reply.body,remaining,cancel,deadline)) native::fail("MQTT 消息读取超时。");
                return reply;
            }
            scale*=128;
        }
        native::fail("MQTT 帧长度无效。");
    }

    void send(const QByteArray& packet,const Cancellation& cancel) {
        if (cancel->load()) throw Cancelled{};
        if (socket_.state()!=QAbstractSocket::ConnectedState || socket_.write(packet)!=packet.size())
            native::fail("MQTT 会话已断开。");
    }

    Packet expect(quint8 header,const Cancellation& cancel,int timeout) {
        QDeadlineTimer deadline(timeout);
        const auto result=readPacket(cancel,deadline);
        if (!result || result->header!=header) native::fail("MQTT 未返回预期的应答。");
        return *result;
    }

    void awaitControl(quint8 header,const QByteArray& id,const Cancellation& cancel,int timeout,bool allowMessages=false) {
        QDeadlineTimer deadline(timeout);
        while (const auto packet=readPacket(cancel,deadline)) {
            if (packet->header==header && packet->body==id) return;
            if (allowMessages && packet->header>>4==3) {
                const auto message=parseMqttPublication(packet->header,packet->body);
                if (message.id) send(mqttPacket(0x40,packetId(message.id)),cancel);
                continue;
            }
            native::fail("MQTT 应答与请求不匹配。");
        }
        native::fail("MQTT 等待应答超时。");
    }

    void publish(const MqttCommand& command,native::Collector& collector,const Cancellation& cancel) {
        const auto id=packetId(1);
        const auto packet=mqttPacket(command.retain?0x33:0x32,mqttField(command.topic)+id+command.payload);
        if (cancel->load()) throw Cancelled{};
        bool sent=false;
        auto& out=collector.result;
        try {
            send(packet,cancel);
            sent=true;
            awaitControl(0x40,id,cancel,readMs_);
        } catch (...) {
            if (!sent) throw;
            socket_.abort();
            out.executionUnknown=true;
            out.error="MQTT 未收到 PUBACK，请先核对投递结果。";
            return;
        }
        out.columns=QStringList{"Topic","QoS","保留","Broker 确认"};
        out.affectedRows=1;
        collector.add({QString::fromUtf8(command.topic),1,command.retain,true});
    }

    void subscribe(const MqttCommand& command,native::Collector& collector,const Cancellation& cancel) {
        const bool topics=command.operation==MqttCommand::Operation::Topics;
        const auto id=packetId(1);
        send(mqttPacket(0x82,id+mqttField(command.topic)+QByteArray(1,char(1))),cancel);
        auto& out=collector.result;
        out.columns=topics?QStringList{"Topic","保留","QoS"}:
            QStringList{"Topic","保留","QoS","重复","消息大小","消息体"};
        const auto maximum=qMin(command.count,collector.limits.maxRows);
        QSet<QByteArray> seen;
        int received=0;
        const auto consume = [&](const Packet& packet) {
            const auto message=parseMqttPublication(packet.header,packet.body);
            if (!mqttTopicMatches(command.topic,message.topic)) native::fail("MQTT 投递与订阅范围不一致。");
            if (message.id) {
                const auto ack=packetId(message.id);
                send(mqttPacket(0x40,ack),cancel);
            }
            if (++received>2000) native::fail("MQTT 投递超过检查上限。");
            if (out.truncated || (command.retainedOnly && !message.retained)) return;
            if (topics) {
                if (seen.contains(message.topic)) return;
                seen.insert(message.topic);
            }
            const auto length=qMin<qsizetype>(message.topic.size(),collector.limits.maxCellBytes);
            out.cellTruncated|=length<message.topic.size();
            QVector<QVariant> row{QString::fromUtf8(message.topic.left(length)),message.retained,message.id?1:0};
            if (!topics) {
                const auto take=qMin<qsizetype>(message.payload.size(),collector.limits.maxCellBytes);
                out.cellTruncated|=take<message.payload.size();
                row<<message.duplicate<<qlonglong(message.payload.size())<<message.payload.left(take);
            }
            if (!collector.add(std::move(row)) || out.rows.size()>=maximum) out.truncated=true;
        };
        // MQTT 3.1.1 permits matching PUBLISH packets before SUBACK.
        QDeadlineTimer handshake(qMin(readMs_,10000));
        bool acknowledged=false;
        while (const auto packet=readPacket(cancel,handshake)) {
            if ((packet->header>>4)==3) {
                consume(*packet);
                continue;
            }
            acknowledged=packet->header==0x90 && packet->body.size()==3 &&
                         packet->body.startsWith(id) && uchar(packet->body.at(2))<=1;
            break;
        }
        if (!acknowledged) {
            out.rows.clear();
            native::fail("MQTT Broker 未确认此 Topic Filter，请检查订阅权限。");
        }
        QDeadlineTimer deadline(command.seconds*1000);
        while (!out.truncated) {
            const auto packet=readPacket(cancel,deadline);
            if (!packet) break;
            if (received>=2000) { out.truncated=true; break; }
            consume(*packet);
        }
        if (cancel->load()) throw Cancelled{};
        const auto unsubscribe=packetId(2);
        send(mqttPacket(0xa2,unsubscribe+mqttField(command.topic)),cancel);
        awaitControl(0xb0,unsubscribe,cancel,qMin(readMs_,2000),true);
    }

public:
    explicit MqttDatabase(const ConnectionProfile &profile)
        : readMs_(1000 * qBound(1,profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 15,600)),readOnly_(profile.readOnly) {
        const auto host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
        const int port = profile.transportPort ? profile.transportPort : profile.port;
        const int connectMs = 1000 * profile.advanced.connectTimeout;
        socket_.setReadBufferSize(64*1024);
        if (profile.tls) {
            auto config = QSslConfiguration::defaultConfiguration();
            config.setPeerVerifyMode(QSslSocket::VerifyPeer);
            config.setProtocol(QSsl::TlsV1_2OrLater);
            if (!profile.ssl.caFile.isEmpty()) {
                const auto certificates = QSslCertificate::fromPath(profile.ssl.caFile,QSsl::Pem);
                if (certificates.isEmpty()) native::fail("无法读取 MQTT CA 文件");
                config.setCaCertificates(certificates);
            }
            socket_.setSslConfiguration(config);
            const auto peer = profile.ssl.serverName.isEmpty() ? profile.host : profile.ssl.serverName;
            socket_.connectToHostEncrypted(host,port,peer);
            if (!socket_.waitForEncrypted(connectMs)) native::fail("MQTT TLS 连接失败：" + socket_.errorString());
        } else {
            socket_.connectToHost(host,port);
            if (!socket_.waitForConnected(connectMs)) native::fail("MQTT 连接失败：" + socket_.errorString());
        }
        auto request=connectPacket(profile);
        const auto stop=cancellation();
        send(request,stop);
        request.fill(char(0));
        const auto reply=expect(0x20,stop,connectMs).body;
        if (reply.size()!=2 || reply.front()!=0) native::fail("MQTT 服务端未返回有效的 CONNACK。");
        if (reply.back()!=0) native::fail(QString("MQTT 服务端拒绝连接（%1）").arg(int(uchar(reply.back()))));
    }

    ~MqttDatabase() override {
        if (healthy()) {
            socket_.write(QByteArray::fromHex("e000"));
            socket_.flush();
            socket_.disconnectFromHost();
        }
    }

    bool healthy() const override { return socket_.state() == QAbstractSocket::ConnectedState; }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "MQTT 3.1.1"; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }

    QueryResult execute(const QString &script,QueryLimits limits,const Cancellation &cancel) override {
        native::Collector out(limits);
        bool started=false;
        try {
            if (script.size()>2*1024*1024) native::fail("MQTT 命令超过长度上限。");
            const auto input=QJsonDocument::fromJson(script.toUtf8());
            if (!input.isObject()) native::fail("请输入 MQTT JSON 命令。");
            const auto command=parseMqttCommand(readOnly_,input.object());
            using O=MqttCommand::Operation;
            if (cancel->load()) throw Cancelled{};
            started=true;
            if (command.operation==O::Info) {
                send(QByteArray::fromHex("c000"),cancel);
                if (!expect(0xd0,cancel,readMs_).body.isEmpty()) native::fail("MQTT PINGRESP 无效。");
                out.result.columns=QStringList{"协议","状态"};
                out.result.columnTypes=QStringList{"TEXT","TEXT"};
                out.add({serverVersion(),QString("已连接")});
            } else if (command.operation==O::Publish) publish(command,out,cancel);
            else subscribe(command,out,cancel);
        } catch (const Cancelled&) {
            if (started) socket_.abort();
            out.result.cancelled=true;
        } catch (const std::exception& error) {
            if (started) socket_.abort();
            out.result.error=QString::fromUtf8(error.what());
        }
        return std::move(out.result);
    }

    CatalogResult nativeCatalog(const CatalogNode &parent,const Cancellation &cancel) override {
        CatalogResult result;
        result.cancelled = cancel->load();
        if (!result.cancelled && parent.kind == "connection") {
            auto info = parent;
            info.kind = "httpServiceInfo";
            info.name = "服务信息";
            info.detail = serverVersion();
            info.expandable = false;
            result.nodes << info;
            auto topics=parent;
            topics.kind="mqttTopics";
            topics.name="保留 Topic";
            topics.expandable=true;
            result.nodes<<topics;
        } else if (!result.cancelled && parent.kind=="mqttTopics") {
            const auto found=execute(R"({"operation":"topics","filter":"#","count":100,"seconds":2})",{},cancel);
            result.error=found.error;
            result.cancelled=found.cancelled;
            result.truncated=found.truncated || found.cellTruncated;
            for (const auto& row:found.rows) {
                if (found.cellTruncated) break;
                auto node=parent;
                node.kind="mqttTopic";
                node.name=node.object=row.value(0).toString();
                node.expandable=false;
                result.nodes<<node;
            }
        }
        return result;
    }
};
}

std::unique_ptr<Database> connectMqtt(const ConnectionProfile &profile) {
    return std::make_unique<MqttDatabase>(profile);
}
}
