#include "navidog/database.hpp"
#include "navidog/rabbitmq_commands.hpp"
#include "navidog/json_integer.hpp"
#include "http_json.hpp"
#include "rabbitmq_stomp.hpp"
#include "collector.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>

namespace navidog {
namespace {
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

    if (resource=="consumers" && !object.contains("name")) {
        const auto path="/api/consumers/"+pathSegment(object.value("vhost").toString());
        return {{"消费者标签","队列","连接","Channel","预取","确认模式","活动","状态"},
            {"consumer_tag","queue.name","channel_details.connection_name","channel_details.name",
             "prefetch_count","ack_required","active","activity_status"},path,Response::Pages};
    }
    if (resource != "queues" && resource != "exchanges" && resource != "bindings")
        native::fail("RabbitMQ 查询支持 overview、vhosts、queues、exchanges、bindings、consumers、publish、messages 和 subscribe");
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
    native::HttpJsonTransport transport_;
    native::HttpHeaders headers_;
    QString version_, user_, password_;
    int readTimeout_;
    bool readOnly_;

    QJsonDocument get(const QByteArray& path,int timeout,const Cancellation& cancel) {
        const auto reply=transport_.request("GET",path,{},headers_,cancel,timeout*1000);
        if (reply.cancelled || cancel->load()) return {};
        if (reply.status==401 || reply.status==403) native::fail("RabbitMQ 管理接口拒绝访问，请检查凭据和资源权限。");
        if (reply.status>=300 && reply.status<400) native::fail("RabbitMQ 管理接口返回重定向，请直接填写管理端点。");
        if (reply.status!=200) native::fail(QString("RabbitMQ 管理接口返回 HTTP %1。").arg(reply.status));
        const auto document=QJsonDocument::fromJson(reply.body);
        if (document.isNull()) native::fail("RabbitMQ 管理接口未返回有效 JSON。");
        return document;
    }

    void message(const RabbitMqMessageCommand& operation,native::Collector& collector,const Cancellation& cancel) {
        auto& out=collector.result;
        const bool publish=operation.operation==RabbitMqMessageCommand::Operation::Publish;
        if (!publish) {
            const auto metadata=get(operation.path.left(operation.path.size()-4),readTimeout_,cancel).object();
            if (cancel->load()) return;
            // RabbitMQ quorum queues can drop requeued messages at their delivery
            // limit. Classic queues can requeue safely for this bounded inspection.
            if (metadata.value("type")!="classic" || metadata.value("name")!=operation.name ||
                metadata.value("vhost")!=operation.vhost)
                native::fail("回队列预览适用于普通 Classic 队列。");
            const auto args=metadata.value("arguments").toObject();
            const auto policy=metadata.value("effective_policy_definition").toObject();
            for (const auto& field:{"max-length","max-length-bytes","message-ttl"})
                if (args.contains(QString("x-")+field) || policy.contains(field))
                    native::fail("队列启用了容量或过期限制，预览后重新入队可能影响这些限制。");
        }
        auto headers=headers_;
        headers<<qMakePair(QByteArray("Content-Type"),QByteArray("application/json"));
        const auto body=QJsonDocument(operation.body).toJson(QJsonDocument::Compact);
        if (cancel->load()) return;
        native::HttpResponse reply;
        try {
            reply=transport_.request("POST",operation.path,body,headers,cancel,readTimeout_*1000);
        } catch (const std::exception& error) {
            out.executionUnknown=true;
            out.error=QString(publish?"RabbitMQ 发布结果未知，请先核对。":"RabbitMQ 此次读取和回队列结果未知。")+
                QString::fromUtf8(error.what());
            return;
        }
        if (reply.cancelled || reply.status>=500) {
            out.executionUnknown=true;
            out.error=publish?"RabbitMQ 发布结果未知，请先核对。":"RabbitMQ 此次读取和回队列结果未知。";
            return;
        }
        if (reply.status!=200) native::fail(QString("RabbitMQ 消息请求返回 HTTP %1。").arg(reply.status));
        const auto result=QJsonDocument::fromJson(reply.body);
        if (publish) {
            const auto routed=result.object().value("routed");
            if (!routed.isBool()) {
                out.executionUnknown=true;
                out.error="RabbitMQ 发布结果未知，管理接口未返回路由状态。";
                return;
            }
            if (!routed.toBool()) {
                out.error="消息未路由到任何队列，请检查交换机绑定和路由键。";
                return;
            }
            out.columns=QStringList{"虚拟主机","交换机","路由键","已路由"};
            out.affectedRows=1;
            const QJsonObject target{{"vhost",operation.vhost},{"exchange",operation.name},{"routing_key",operation.key}};
            collector.add({cell(target,"vhost",collector),cell(target,"exchange",collector),cell(target,"routing_key",collector),true});
            return;
        }
        if (!result.isArray()) native::fail("RabbitMQ 管理接口未返回消息列表。");
        out.columns=QStringList{"路由键","交换机","消息 ID","重投递","消息大小","消息体","属性"};
        const auto entries=result.array();
        for (const auto& value:entries) {
            if (cancel->load()) break;
            const auto row=value.toObject();
            if (!operation.key.isEmpty() && row.value("routing_key").toString()!=operation.key) continue;
            const auto encoded=row.value("payload");
            const auto bytes=QByteArray::fromBase64Encoding(encoded.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            const auto size=jsonInteger(row.value("payload_bytes"),-1);
            if (!encoded.isString() || row.value("payload_encoding")!="base64" || !bytes || size<bytes.decoded.size())
                native::fail("RabbitMQ 返回的消息内容格式无效。");
            const auto length=qMin<qsizetype>(collector.limits.maxCellBytes,bytes.decoded.size());
            out.cellTruncated|=size>length;
            if (!collector.add({cell(row,"routing_key",collector),cell(row,"exchange",collector),
                cell(row,"properties.message_id",collector),row.value("redelivered").toBool(),size,
                bytes.decoded.left(length),cell(row,"properties",collector)})) break;
        }
        const auto requested=operation.body.value("count").toInt();
        out.truncated|=entries.size()>=requested && jsonInteger(entries.last().toObject().value("message_count"))>0;
    }

public:
    explicit RabbitMqDatabase(const ConnectionProfile& profile)
        : transport_(profile),headers_{{"Authorization",native::HttpJsonTransport::basicAuth(profile.user,profile.password)}},
          user_(profile.user),password_(profile.password),
          readTimeout_(profile.advanced.readTimeout>0?qMin(profile.advanced.readTimeout,600):30),
          readOnly_(profile.readOnly) {
        const auto overview=get("/api/overview",profile.advanced.connectTimeout,cancellation());
        version_=overview.object().value("rabbitmq_version").toString();
        if (version_.isEmpty()) native::fail("该端口未提供 RabbitMQ Management HTTP API。");
    }

    ~RabbitMqDatabase() override {
        headers_.front().second.fill(char(0));
        password_.fill(QChar(0));
    }
    QString serverVersion() override { return version_; }
    QStringList tables() override { return {}; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }

    QueryResult execute(const QString &text, QueryLimits limits, const Cancellation &cancel) override {
        native::Collector collector(limits);
        auto &out = collector.result;
        try {
            if (cancel->load()) {
                out.cancelled=true;
                return out;
            }
            if (text.size()>2*1024*1024) native::fail("RabbitMQ 命令超过长度上限。");
            const auto command=QJsonDocument::fromJson(text.toUtf8()).object();
            const auto resource=command.value("resource");
            if (resource=="subscribe") {
                if (!rabbitMqStreamAvailable()) native::fail("此版本缺少 Qt WebSockets。");
                const auto subscription=parseRabbitMqMessageCommand(readOnly_,command,limits);
                const auto metadata=get(subscription.path,readTimeout_,cancel).object();
                if (cancel->load()) { out.cancelled=true; return out; }
                if (metadata.value("type")!="stream" || metadata.value("name")!=subscription.name ||
                    metadata.value("vhost")!=subscription.vhost) native::fail("请选择现有的 RabbitMQ Stream 队列。");
                return native::rabbitMqStream(transport_,headers_.front().second,user_,password_,subscription,
                                              limits,qMin(readTimeout_,15)*1000,cancel);
            }
            if (resource=="publish" || resource=="messages") {
                message(parseRabbitMqMessageCommand(readOnly_,command,limits),collector,cancel);
                out.cancelled=cancel->load() && !out.executionUnknown && !out.affectedRows;
                return out;
            }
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
