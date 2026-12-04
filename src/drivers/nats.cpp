#include "navidog/database.hpp"
#include "navidog/catalog.hpp"
#include "collector.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QUrl>
#include <nats/nats.h>

namespace navidog {
namespace {
using native::fail;

void check(natsStatus status) {
    if (status != NATS_OK) fail(QString("NATS 请求失败：%1").arg(natsStatus_GetText(status)));
}

QByteArray nameToken(const QJsonObject &command, const char *key) {
    static const QRegularExpression pattern("^[A-Za-z0-9_-]{1,128}$");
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
    int timeout_ = 0;

    QJsonObject request(const QByteArray &subject, const QJsonObject &body = {}) {
        const auto data = QJsonDocument(body).toJson(QJsonDocument::Compact);
        natsMsg *reply = nullptr;
        const auto status = natsConnection_Request(&reply, connection_.get(), subject.constData(),
                                                    data.constData(), data.size(), timeout_);
        const std::unique_ptr<natsMsg, decltype(&natsMsg_Destroy)> owned(reply, natsMsg_Destroy);
        check(status);
        const int size = natsMsg_GetDataLength(reply);
        if (size > 2 * 1024 * 1024) fail("JetStream 响应超过读取上限");
        const auto doc = QJsonDocument::fromJson(QByteArray(natsMsg_GetData(reply), size));
        if (!doc.isObject()) fail("JetStream 返回了无效的 JSON");
        const auto result = doc.object();
        if (result.contains("error"))
            fail(QString("JetStream 拒绝请求（%1）").arg(result.value("error").toObject().value("code").toInt()));
        return result;
    }

public:
    explicit JetStreamDatabase(const ConnectionProfile &profile)
        : timeout_(1000 * qBound(1, profile.advanced.readTimeout ? profile.advanced.readTimeout : 3, 5)) {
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
            const auto command = QJsonDocument::fromJson(script.toUtf8()).object();
            const auto op = command.value("operation").toString();
            if (op == "info") {
                const auto info = request("$JS.API.INFO");
                out.result.columns = QStringList{"服务", "Streams", "Consumers"};
                out.add({"NATS JetStream", number(info.value("streams")), number(info.value("consumers"))});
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
            } else if (op == "preview") {
                const auto streamName = nameToken(command, "stream");
                bool ok = false;
                const auto seq = command.value("sequence").toVariant().toString().toULongLong(&ok);
                if (!ok || !seq) fail("请输入 Stream 中的正整数消息序号");
                natsMsg *message = nullptr;
                const auto status = js_GetMsg(&message, stream_.get(), streamName.constData(), seq, nullptr, nullptr);
                const std::unique_ptr<natsMsg, decltype(&natsMsg_Destroy)> owned(message, natsMsg_Destroy);
                check(status);
                const auto size = natsMsg_GetDataLength(message);
                out.result.cellTruncated = size > limits.maxCellBytes;
                out.result.columns = QStringList{"Stream 序号", "主题", "消息体"};
                out.add({QString::number(seq), QString::fromUtf8(natsMsg_GetSubject(message)),
                         QByteArray(natsMsg_GetData(message), qMin(size, limits.maxCellBytes))});
            } else fail("支持 info、streams、consumers 和 preview");
            out.result.cancelled = cancel->load();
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
