#include "navidog/catalog.hpp"
#include "collector.hpp"

#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QUuid>

namespace navidog {
namespace {
struct Cancelled {};

QByteArray field(const QByteArray &value) {
    QByteArray wire;
    wire.append(char(value.size() >> 8));
    wire.append(char(value.size() & 255));
    return wire + value;
}

QByteArray connectPacket(const ConnectionProfile &profile) {
    const auto user = profile.user.toUtf8();
    const auto pass = profile.password.toUtf8();
    QByteArray body = field("MQTT");
    body += char(4);
    body += char(0x02 | (user.isEmpty()?0:0x80) | (pass.isEmpty()?0:0x40));
    body += QByteArray::fromHex("001e");
    body += field("navidog-" + QUuid::createUuid().toByteArray(QUuid::Id128).left(15));
    if (!user.isEmpty()) body += field(user);
    if (!pass.isEmpty()) body += field(pass);
    QByteArray packet(1,char(0x10));
    auto remaining = body.size();
    do {
        const auto value = remaining & 127;
        remaining >>= 7;
        packet += char(value | (remaining ? 128 : 0));
    } while (remaining);
    return packet + body;
}

class MqttDatabase final : public Database {
    QSslSocket socket_;
    int readMs_;

    QByteArray exchange(const QByteArray &packet,int expected,const Cancellation &cancel,int timeout) {
        if (cancel->load()) throw Cancelled{};
        if (socket_.state()!=QAbstractSocket::ConnectedState || socket_.write(packet)!=packet.size())
            native::fail("MQTT 会话已断开");
        QDeadlineTimer deadline(timeout);
        QByteArray reply;
        while (!deadline.hasExpired()) {
            if (cancel->load()) {
                socket_.abort();
                throw Cancelled{};
            }
            if (socket_.bytesAvailable() > 0) reply += socket_.read(expected - reply.size());
            if (reply.size() == expected) return reply;
            if (socket_.state() != QAbstractSocket::ConnectedState) break;
            socket_.waitForReadyRead(int(qMin<qint64>(50,deadline.remainingTime())));
        }
        socket_.abort();
        native::fail(deadline.hasExpired() ? "MQTT 响应超时" : "MQTT 服务端关闭了会话");
    }

public:
    explicit MqttDatabase(const ConnectionProfile &profile)
        : readMs_(1000 * qBound(1,profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 15,600)) {
        const auto host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
        const int port = profile.transportPort ? profile.transportPort : profile.port;
        const int connectMs = 1000 * profile.advanced.connectTimeout;
        socket_.setReadBufferSize(4096);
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
        const auto reply = exchange(connectPacket(profile),4,cancellation(),connectMs);
        if (reply.left(3) != QByteArray::fromHex("200200"))
            native::fail("MQTT 服务端未返回有效的 CONNACK");
        if (reply[3] != '\0') native::fail(QString("MQTT 服务端拒绝连接（%1）").arg(int(uchar(reply[3]))));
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
        try {
            const auto command = QJsonDocument::fromJson(script.toUtf8()).object();
            if (command.size()!=1 || command.value("operation").toString()!="info")
                native::fail("当前仅支持 MQTT 连接测试和服务信息");
            if (exchange(QByteArray::fromHex("c000"),2,cancel,readMs_) != QByteArray::fromHex("d000"))
                native::fail("MQTT 服务未返回 PINGRESP");
            out.result.columns = QStringList{"协议","状态"};
            out.result.columnTypes = QStringList{"TEXT","TEXT"};
            out.add({serverVersion(),QString("已连接")});
        } catch (const Cancelled &) {
            out.result.cancelled = true;
        } catch (const std::exception &error) {
            out.result.error = QString::fromUtf8(error.what());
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
        }
        return result;
    }
};
}

std::unique_ptr<Database> connectMqtt(const ConnectionProfile &profile) {
    return std::make_unique<MqttDatabase>(profile);
}
}
