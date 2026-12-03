#include "navidog/database.hpp"
#include "collector.hpp"
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QSslConfiguration>
#include <QTimer>

namespace navidog {
namespace {
constexpr int maxResponseBytes = 8 * 1024 * 1024;
constexpr int maxPages = 100;

enum class Response { Object, Array, Pages };

struct View {
    QStringList columns;
    QStringList fields;
    QByteArray path;
    Response response = Response::Object;
};

QByteArray pathSegment(const QString &name) {
    if (name.isEmpty() || name == "." || name == ".." || name.contains(QChar(0)) || name.toUtf8().size() > 1024)
        native::fail("RabbitMQ 资源名称无效");
    return QUrl::toPercentEncoding(name);
}

View parseView(const QString &text) {
    if (text.size() > 4096) native::fail("RabbitMQ 查询超过长度上限");
    const auto command = QJsonDocument::fromJson(text.toUtf8());
    if (!command.isObject()) native::fail("请输入 RabbitMQ 查询 JSON，例如 {\"resource\":\"overview\"}");
    const auto object = command.object();
    for (auto field = object.begin(); field != object.end(); ++field)
        if (!field.value().isString() || !QStringList{"resource", "vhost", "name"}.contains(field.key()))
            native::fail("RabbitMQ 查询字段仅支持 resource、vhost 和 name");

    const auto resource = object.value("resource").toString();
    if (resource == "overview" && object.size() == 1)
        return {{"RabbitMQ 版本", "集群", "队列", "连接", "就绪消息", "未确认消息", "发布/秒", "投递/秒"},
                {"rabbitmq_version", "cluster_name", "object_totals.queues", "object_totals.connections",
                 "queue_totals.messages_ready", "queue_totals.messages_unacknowledged",
                 "message_stats.publish_details.rate", "message_stats.deliver_get_details.rate"}, "/api/overview"};

    if (resource == "vhosts" && !object.contains("vhost")) {
        auto path = QByteArray("/api/vhosts");
        if (object.contains("name")) path += '/' + pathSegment(object.value("name").toString());
        // RabbitMQ 4.2 can return HTTP 500 when this endpoint receives pagination parameters.
        return {{"虚拟主机", "描述", "默认队列类型", "消息", "发布/秒", "投递/秒"},
                {"name", "description", "default_queue_type", "messages", "message_stats.publish_details.rate",
                 "message_stats.deliver_get_details.rate"}, path, object.contains("name") ? Response::Object : Response::Array};
    }

    if (resource != "queues" && resource != "exchanges" && resource != "bindings")
        native::fail("RabbitMQ 只支持 overview、vhosts、queues、exchanges 和 bindings 查询");
    const bool single = object.contains("name");
    if (single && resource == "bindings") native::fail("请通过 vhost 查询绑定列表");
    auto path = "/api/" + resource.toLatin1() + '/' + pathSegment(object.value("vhost").toString());
    if (single) {
        const auto name = object.value("name").toString();
        path += '/' + (resource == "exchanges" && name.isEmpty() ? QByteArray("amq.default") : pathSegment(name));
    }
    if (resource == "queues")
        return {{"队列", "类型", "节点", "就绪", "未确认", "消费者", "发布/秒", "投递/秒", "状态"},
                {"name", "type", "node", "messages_ready", "messages_unacknowledged", "consumers",
                 "message_stats.publish_details.rate", "message_stats.deliver_get_details.rate", "state"}, path, single ? Response::Object : Response::Pages};
    if (resource == "exchanges")
        return {{"交换机", "类型", "持久", "内部", "进入/秒", "发送/秒"},
                {"name", "type", "durable", "internal", "message_stats.publish_in_details.rate",
                 "message_stats.publish_out_details.rate"}, path, single ? Response::Object : Response::Pages};
    return {{"来源交换机", "目标", "目标类型", "路由键", "参数"},
            {"source", "destination", "destination_type", "routing_key", "arguments"}, path, Response::Pages};
}

QVariant cell(const QJsonObject &row, const QString &field, native::Collector &collector) {
    QJsonValue value(row);
    for (const auto &part : field.split('.')) value = value.toObject().value(part);
    if (value.isDouble() || value.isBool()) return value.toVariant();
    if (value.isUndefined() || value.isNull()) return {};
    auto bytes = value.isObject() ? QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact) :
                                    value.toString().toUtf8();
    if (bytes.size() > collector.limits.maxCellBytes) {
        bytes.truncate(collector.limits.maxCellBytes);
        collector.result.cellTruncated = true;
    }
    return QString::fromUtf8(bytes);
}

class RabbitMqDatabase final : public Database {
    QNetworkAccessManager network_;
    QUrl origin_;
    QByteArray authorization_;
    QSslConfiguration tls_;
    QString peerName_, version_;
    int readTimeout_;

    QJsonDocument get(const QByteArray &path, int timeout, const Cancellation &cancel) {
        if (cancel->load()) return {};
        QNetworkRequest request(QUrl::fromEncoded(origin_.toEncoded() + path, QUrl::StrictMode));
        request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
        request.setHeader(QNetworkRequest::UserAgentHeader, "Navidog");
        request.setRawHeader("Accept", "application/json");
        request.setRawHeader("Authorization", authorization_);
        if (origin_.scheme() == "https") {
            request.setSslConfiguration(tls_);
            request.setPeerVerifyName(peerName_);
        }
        std::unique_ptr<QNetworkReply> reply(network_.get(request));
        reply->setReadBufferSize(64 * 1024);
        QEventLoop loop;
        QTimer poll, deadline;
        deadline.setSingleShot(true);
        QByteArray data;
        bool oversized = false;
        const auto read = [&] {
            data += reply->read(maxResponseBytes + 1 - data.size());
            if (data.size() > maxResponseBytes && !oversized) {
                oversized = true;
                reply->abort();
            }
        };
        QObject::connect(reply.get(), &QIODevice::readyRead, &loop, read);
        QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
        QObject::connect(&poll, &QTimer::timeout, &loop, [&] { if (cancel->load()) reply->abort(); });
        QObject::connect(&deadline, &QTimer::timeout, reply.get(), &QNetworkReply::abort);
        poll.start(25);
        deadline.start(timeout * 1000);
        if (!reply->isFinished()) loop.exec();
        if (reply->isOpen() && !oversized) read();
        if (cancel->load()) return {};
        if (oversized) native::fail("RabbitMQ HTTP 响应超过 8 MiB");
        if (!deadline.isActive()) native::fail("RabbitMQ 管理接口请求超时");
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (status == 401 || status == 403) native::fail("RabbitMQ 管理接口拒绝访问，请检查凭据和资源权限");
        if (status >= 300 && status < 400) native::fail("RabbitMQ 管理接口返回重定向，请直接填写管理端点");
        if (status >= 400) native::fail(QString("RabbitMQ 管理接口返回 HTTP %1").arg(status));
        if (reply->error() != QNetworkReply::NoError) native::fail("RabbitMQ 管理接口请求失败：" + reply->errorString());
        QJsonParseError error;
        const auto json = QJsonDocument::fromJson(data, &error);
        if (error.error != QJsonParseError::NoError) native::fail("RabbitMQ 管理接口未返回有效 JSON");
        return json;
    }

public:
    explicit RabbitMqDatabase(const ConnectionProfile &profile)
        : peerName_(profile.ssl.serverName.isEmpty() ? profile.host : profile.ssl.serverName),
          readTimeout_(profile.advanced.readTimeout > 0 ? qMin(profile.advanced.readTimeout, 600) : 30) {
        network_.setProxy(QNetworkProxy::NoProxy);
        origin_.setScheme(profile.tls ? "https" : "http");
        origin_.setHost(profile.transportHost.isEmpty() ? profile.host : profile.transportHost);
        origin_.setPort(profile.transportPort ? profile.transportPort : profile.port);
        if (!origin_.isValid() || origin_.host().isEmpty()) native::fail("RabbitMQ 管理接口地址无效");
        if (profile.tls) {
            tls_ = QSslConfiguration::defaultConfiguration();
            tls_.setPeerVerifyMode(QSslSocket::VerifyPeer);
            tls_.setProtocol(QSsl::TlsV1_2OrLater);
            if (!profile.ssl.caFile.isEmpty()) {
                const auto certificates = QSslCertificate::fromPath(profile.ssl.caFile, QSsl::Pem);
                if (certificates.isEmpty()) native::fail("无法读取 RabbitMQ CA 证书");
                tls_.setCaCertificates(certificates);
            }
        }
        auto credentials = (profile.user + ':' + profile.password).toUtf8();
        authorization_ = "Basic " + credentials.toBase64();
        credentials.fill('\0');
        auto overview = get("/api/overview", profile.advanced.connectTimeout, cancellation());
        version_ = overview.object().value("rabbitmq_version").toString();
        if (version_.isEmpty()) native::fail("该端口未提供 RabbitMQ Management HTTP API");
    }

    ~RabbitMqDatabase() override { authorization_.fill('\0'); }
    QString serverVersion() override { return version_; }
    QStringList tables() override { return {}; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }

    QueryResult execute(const QString &text, QueryLimits limits, const Cancellation &cancel) override {
        native::Collector collector(limits);
        auto &out = collector.result;
        try {
            const auto view = parseView(text);
            out.columns = view.columns;
            const auto append = [&](const QJsonObject &row) {
                if (out.rows.size() >= limits.maxRows) { out.truncated = true; return false; }
                QVector<QVariant> cells;
                cells.reserve(view.fields.size());
                for (const auto &field : view.fields) cells << cell(row, field, collector);
                return collector.add(std::move(cells));
            };
            if (view.response != Response::Pages && !cancel->load()) {
                const auto json = get(view.path, readTimeout_, cancel);
                if (!cancel->load() && view.response == Response::Object) {
                    if (!json.isObject()) native::fail("RabbitMQ 资源详情格式无效");
                    append(json.object());
                } else if (!cancel->load()) {
                    if (!json.isArray()) native::fail("RabbitMQ 资源列表格式无效");
                    for (const auto &entry : json.array())
                        if (cancel->load() || !append(entry.toObject())) break;
                }
            }
            const auto pageSize = QByteArray::number(qMin(100, limits.maxRows));
            for (int page = 1; view.response == Response::Pages && !out.truncated && !cancel->load() && page <= maxPages; ++page) {
                const auto json = get(view.path + "?pagination=true&page_size=" + pageSize +
                    "&page=" + QByteArray::number(page), readTimeout_, cancel);
                if (cancel->load()) break;
                const auto object = json.object();
                if (!json.isArray() && !object.value("items").isArray()) native::fail("RabbitMQ 资源列表格式无效");
                const auto items = json.isArray() ? json.array() : object.value("items").toArray();
                for (const auto &entry : items) {
                    if (cancel->load() || !append(entry.toObject())) break;
                }
                if (out.truncated || json.isArray() || page >= object.value("page_count").toInt()) break;
                if (out.rows.size() >= limits.maxRows || page == maxPages) out.truncated = true;
            }
        } catch (const std::exception &error) {
            if (!cancel->load()) out.error = QString::fromUtf8(error.what());
        }
        out.cancelled = cancel->load();
        return out;
    }
};
}

std::unique_ptr<Database> connectRabbitMq(const ConnectionProfile &profile) {
    return std::make_unique<RabbitMqDatabase>(profile);
}
}
