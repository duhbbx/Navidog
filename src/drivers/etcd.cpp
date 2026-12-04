#include "navidog/database.hpp"
#include "collector.hpp"
#include "http_json.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrlQuery>

namespace navidog {
namespace {
using native::fail;
constexpr int maxEventSize = 8 * 1024 * 1024;

QJsonObject decodeObject(const QByteArray &bytes) {
    const auto json = QJsonDocument::fromJson(bytes);
    if (!json.isObject()) fail("etcd 未返回有效的 JSON 对象");
    return json.object();
}

void verifyStatus(const native::HttpResponse &response) {
    if (response.status >= 200 && response.status < 300) return;
    if (response.status == 401 || response.status == 403) fail("etcd 凭据或读取权限无效");
    const auto message = QJsonDocument::fromJson(response.body).object().value("message").toString();
    fail(QString("etcd 返回 HTTP %1").arg(response.status) +
         (message.isEmpty() ? QString{} : "：" + message.left(240)));
}

QByteArray bytes(const QJsonObject &object, const QString &field) {
    const auto encoded = object.value(field).toString().toLatin1();
    const auto parsed = QByteArray::fromBase64Encoding(encoded, QByteArray::AbortOnBase64DecodingErrors);
    if (!parsed) fail("etcd 返回了无效的 Base64 键值");
    return parsed.decoded;
}

struct Request {
    QString operation;
    QByteArray key;
    QString revision;
    bool prefix = false;
};

Request parseRequest(const QString &text, const QString &defaultPrefix, bool legacy) {
    if (text.size() > 16384) fail("etcd 查询超过长度上限");
    const auto object = decodeObject(text.toUtf8());
    for (auto field = object.begin(); field != object.end(); ++field)
        if (!field.value().isString() || !QStringList{"operation","key","key_b64","prefix","revision"}.contains(field.key()))
            fail("etcd 查询只接受 operation、key、key_b64、prefix 和 revision");
    Request request;
    request.operation = object.value("operation").toString();
    if (request.operation == "status" && object.size() == 1) return request;
    if (request.operation != "get" && request.operation != "prefix" && request.operation != "keys" && request.operation != "watch")
        fail("etcd 查询支持 status、get、prefix、keys 和 watch");
    const int selectors = int(object.contains("key")) + int(object.contains("key_b64")) + int(object.contains("prefix"));
    if (selectors > 1 || (request.operation == "get" && selectors != 1) ||
        (request.operation == "get" && object.contains("prefix")) ||
        (legacy && object.contains("key_b64")))
        fail("etcd 键或前缀选择无效");
    request.prefix = (request.operation == "prefix" || request.operation == "keys") || object.contains("prefix") ||
                     (request.operation == "watch" && selectors == 0);
    request.key = object.contains("key_b64") ? bytes(object, "key_b64") :
                  object.contains("key") ? object.value("key").toString().toUtf8() :
                  object.value("prefix").toString(defaultPrefix).toUtf8();
    if (request.key.size() > 4096 || (!request.prefix && request.key.isEmpty()))
        fail("etcd 键为空或超过长度上限");
    if (object.contains("revision")) {
        bool valid = false;
        const auto value = object.value("revision").toString().toLongLong(&valid);
        if (!valid || value < 1 || (legacy && request.operation != "watch"))
            fail("etcd revision 必须为正整数，v2 仅用于 watch");
        request.revision = QString::number(value);
    }
    return request;
}

QByteArray rangeEnd(QByteArray prefix) {
    for (int i = prefix.size() - 1; i >= 0; --i) {
        const auto byte = static_cast<unsigned char>(prefix.at(i));
        if (byte < 255) {
            prefix[i] = char(byte + 1);
            return prefix.left(i + 1);
        }
    }
    return QByteArray(1, '\0');
}

QByteArray legacyPath(QByteArray key) {
    if (key.isEmpty()) key = "/";
    if (!key.startsWith('/') || key.contains('\0')) fail("etcd v2 键必须是以 / 开头的路径");
    QByteArray path("/v2/keys");
    for (const auto &part : key.split('/').mid(1)) {
        if (part == "." || part == "..") fail("etcd v2 路径包含无效的层级");
        path += '/' + QUrl::toPercentEncoding(QString::fromUtf8(part));
    }
    return path;
}

QVariant limited(QByteArray data, native::Collector &collector) {
    const auto asText = QString::fromUtf8(data);
    const bool utf8 = asText.toUtf8() == data && !data.contains('\0');
    if (data.size() > collector.limits.maxCellBytes) {
        collector.result.cellTruncated = true;
        data.truncate(collector.limits.maxCellBytes);
    }
    return utf8 ? QVariant(QString::fromUtf8(data)) : QVariant(data);
}

QString integer(const QJsonValue &value) {
    return value.isString() ? value.toString() : QString::number(value.toVariant().toLongLong());
}

class EtcdDatabase final : public Database {
    native::HttpJsonTransport http_;
    native::HttpHeaders headers_{{"Content-Type","application/json"}};
    QString version_, clusterVersion_, prefix_;
    int timeoutMs_;
    bool legacy_;

    native::HttpResponse call(const QByteArray &method, const QByteArray &path, const QJsonObject &body,
                              const Cancellation &cancel, int timeoutMs, const native::HttpJsonTransport::Consume &consume = {}) {
        const auto encoded = body.isEmpty() ? QByteArray{} : QJsonDocument(body).toJson(QJsonDocument::Compact);
        return http_.request(method,path,encoded,headers_,cancel,timeoutMs,consume);
    }

    void range(const Request &request, native::Collector &collector, const Cancellation &cancel) {
        auto &out = collector.result;
        const auto key = request.key.isEmpty() ? QByteArray(1,'\0') : request.key;
        QJsonObject args{{"key", QString::fromLatin1(key.toBase64())}};
        if (request.prefix) args["range_end"] = QString::fromLatin1(rangeEnd(request.key).toBase64());
        if (request.operation == "watch") {
            if (!request.revision.isEmpty()) args["start_revision"] = request.revision;
            args["progress_notify"] = true;
            QByteArray pending;
            const auto consume = [&](const QByteArray &incoming) {
                if (pending.size() + incoming.size() > maxEventSize) fail("etcd watch 事件超过大小上限");
                pending += incoming;
                for (auto end = pending.indexOf('\n'); end >= 0; end = pending.indexOf('\n')) {
                    const auto message = pending.left(end).trimmed();
                    pending.remove(0, end + 1);
                    if (message.isEmpty()) continue;
                    const auto packet = decodeObject(message).value("result").toObject();
                    if (packet.value("canceled").toBool())
                        fail("etcd 已关闭 watch：" + packet.value("cancel_reason").toString().left(240));
                    for (const auto &entry : packet.value("events").toArray()) {
                        const auto event = entry.toObject();
                        const auto kv = event.value("kv").toObject();
                        if (!collector.add({event.value("type").toString("PUT"), limited(bytes(kv,"key"),collector),
                                            limited(bytes(kv,"value"),collector), integer(kv.value("mod_revision"))}))
                            return false;
                        if (preview_) preview_(out);
                    }
                }
                return !cancel->load();
            };
            out.columns = QStringList{"事件","键","值","Revision"};
            const auto response = call("POST","/v3/watch",{{"create_request",args}},cancel,timeoutMs_,consume);
            if (!response.cancelled) verifyStatus(response);
            return;
        }
        if (request.operation == "keys") args["keys_only"] = true;
        args["limit"] = QString::number(collector.limits.maxRows + 1);
        args["sort_order"] = "ASCEND";
        args["sort_target"] = "KEY";
        if (!request.revision.isEmpty()) args["revision"] = request.revision;
        const auto response = call("POST","/v3/kv/range",args,cancel,timeoutMs_);
        out.columns = QStringList{"键","值","修改 Revision","创建 Revision","租约"};
        if (response.cancelled) return;
        verifyStatus(response);
        const auto body = decodeObject(response.body);
        for (const auto &entry : body.value("kvs").toArray()) {
            if (cancel->load()) break;
            const auto kv = entry.toObject();
            if (!collector.add({limited(bytes(kv,"key"),collector),limited(bytes(kv,"value"),collector),
                                integer(kv.value("mod_revision")),integer(kv.value("create_revision")),
                                integer(kv.value("lease"))})) break;
        }
        out.truncated |= body.value("more").toBool();
    }

    void readV2(const Request &request, native::Collector &collector, const Cancellation &cancel) {
        QUrlQuery params;
        const bool watch = request.operation == "watch";
        if (watch) {
            params.addQueryItem("wait","true");
            if (request.prefix) params.addQueryItem("recursive","true");
            if (!request.revision.isEmpty()) params.addQueryItem("waitIndex",request.revision);
        }
        auto path = legacyPath(request.key);
        if (!params.isEmpty()) path += '?' + params.toString(QUrl::FullyEncoded).toLatin1();
        auto response = call("GET",path,{},cancel,timeoutMs_);
        auto &out = collector.result;
        out.columns = QStringList{"键","值","目录","修改 Revision","创建 Revision","事件"};
        if (response.cancelled) return;
        const auto body = decodeObject(response.body);
        if (response.status == 404 && body.value("errorCode").toInt() == 100 && !watch) return;
        verifyStatus(response);
        if (!body.value("node").isObject()) fail("etcd v2 未返回键节点");
        const auto root = body.value("node").toObject();
        const auto action = body.value("action").toString();
        const auto add = [&](const QJsonObject &node) {
            return collector.add({limited(node.value("key").toString().toUtf8(),collector),
                limited(node.value("value").toString().toUtf8(),collector),node.value("dir").toBool(),
                integer(node.value("modifiedIndex")),integer(node.value("createdIndex")),action});
        };
        if (!watch && request.prefix && root.value("dir").toBool()) {
            for (const auto &entry : root.value("nodes").toArray())
                if (cancel->load() || !add(entry.toObject())) break;
        } else {
            add(root);
        }
    }

public:
    explicit EtcdDatabase(const ConnectionProfile &profile)
        : http_(profile), prefix_(profile.database), timeoutMs_(1000 * qBound(1,
            profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 30, 600)),
          legacy_(profile.driver == DatabaseKind::EtcdV2) {
        const auto token = cancellation();
        auto response = call("GET","/version",{},token,profile.advanced.connectTimeout * 1000);
        verifyStatus(response);
        const auto version = decodeObject(response.body);
        version_ = version.value("etcdserver").toString();
        clusterVersion_ = version.value("etcdcluster").toString();
        if (!(version_.startsWith(legacy_ ? "2." : "3.") || (legacy_ && version_.startsWith("3."))))
            fail("服务版本与所选 etcd API 不匹配");
        if (!profile.user.isEmpty()) {
            if (legacy_) headers_ << qMakePair(QByteArray("Authorization"),native::HttpJsonTransport::basicAuth(profile.user,profile.password));
            else {
                response = call("POST","/v3/auth/authenticate",{{"name",profile.user},{"password",profile.password}},
                                token,profile.advanced.connectTimeout * 1000);
                verifyStatus(response);
                const auto credential = decodeObject(response.body).value("token").toString().toUtf8();
                if (credential.isEmpty()) fail("etcd 未返回认证令牌");
                headers_ << qMakePair(QByteArray("Authorization"),credential);
            }
        }
        if (legacy_) {
            response = call("GET",legacyPath(prefix_.toUtf8()),{},token,profile.advanced.connectTimeout * 1000);
            if (response.status != 404 || QJsonDocument::fromJson(response.body).object().value("errorCode").toInt() != 100)
                verifyStatus(response);
            if (response.status == 200 && !decodeObject(response.body).value("node").isObject())
                fail("服务端未启用 etcd v2 API");
        }
    }
    ~EtcdDatabase() override {
        for (auto &header : headers_)
            if (header.first == "Authorization") header.second.fill('\0');
    }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return version_; }

    QueryResult execute(const QString &text, QueryLimits limits, const Cancellation &cancel) override {
        native::Collector collector(limits);
        try {
            const auto request = parseRequest(text,prefix_,legacy_);
            if (request.operation == "status") {
                collector.result.columns = QStringList{"服务版本","集群版本","API"};
                collector.add({version_,clusterVersion_,legacy_ ? "v2" : "v3"});
            } else if (!cancel->load()) {
                if (legacy_) readV2(request,collector,cancel);
                else range(request,collector,cancel);
            }
        } catch (const std::exception &error) {
            if (!cancel->load()) collector.result.error = QString::fromUtf8(error.what());
        }
        collector.result.cancelled = cancel->load();
        return collector.result;
    }
};
}

std::unique_ptr<Database> connectEtcd(const ConnectionProfile &profile) {
    return std::make_unique<EtcdDatabase>(profile);
}
}
