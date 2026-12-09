#include "quesail/database.hpp"
#include "quesail/etcd_commands.hpp"
#include "collector.hpp"
#include "http_json.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QUrlQuery>

namespace quesail {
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
    if (response.status == 401 || response.status == 403) fail("etcd 凭据无效或当前账号没有操作权限");
    const auto error = QJsonDocument::fromJson(response.body).object();
    const auto message = error.value("message").toString(error.value("error").toString());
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
    QByteArray after;
};

Request parseRequest(const QJsonObject &object, const QString &defaultPrefix, bool legacy) {
    for (auto field = object.begin(); field != object.end(); ++field)
        if (!field.value().isString() || !QStringList{"operation","key","key_b64","prefix","revision","after_b64"}.contains(field.key()))
            fail("etcd 查询包含不支持的参数");
    Request request;
    request.operation = object.value("operation").toString();
    if ((request.operation == "status" || request.operation == "memberStatus" || request.operation == "health") &&
        object.size() == 1) return request;
    const bool exact = request.operation=="get" || request.operation=="getRevision";
    if (!exact && request.operation != "prefix" && request.operation != "keys" && request.operation != "watch")
        fail("etcd 查询支持 status、get、prefix、keys 和 watch");
    const int selectors = int(object.contains("key")) + int(object.contains("key_b64")) + int(object.contains("prefix"));
    if (selectors > 1 || (exact && (selectors!=1 || object.contains("prefix"))) ||
        (legacy && object.contains("key_b64")))
        fail("etcd 键或前缀选择无效");
    request.prefix = (request.operation == "prefix" || request.operation == "keys") || object.contains("prefix") ||
                     (request.operation == "watch" && selectors == 0);
    request.key = object.contains("key_b64") ? bytes(object, "key_b64") :
                  object.contains("key") ? object.value("key").toString().toUtf8() :
                  object.value("prefix").toString(defaultPrefix).toUtf8();
    if (request.key.size() > 4096 || (!request.prefix && request.key.isEmpty()))
        fail("etcd 键为空或超过长度上限");
    if (object.contains("after_b64")) {
        if (legacy || (request.operation!="prefix" && request.operation!="keys")) fail("after_b64 只用于 etcd v3 前缀读取");
        request.after=bytes(object,"after_b64");
        if (request.after.isEmpty() || request.after.size()>4096 || !request.after.startsWith(request.key))
            fail("分页游标必须属于当前前缀");
    }
    if (object.contains("revision")) {
        bool valid = false;
        const auto value = object.value("revision").toString().toLongLong(&valid);
        if (!valid || value < 1 || (legacy && request.operation != "watch"))
            fail("etcd revision 必须为正整数，v2 仅用于 watch");
        request.revision = QString::number(value);
    }
    return request;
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
    QString version_, clusterVersion_, prefix_, user_;
    int timeoutMs_;
    bool legacy_;
    bool readOnly_;
    bool httpTunnel_;

    native::HttpResponse call(const QByteArray &method, const QByteArray &path, const QJsonObject &body,
                              const Cancellation &cancel, int timeoutMs, const native::HttpJsonTransport::Consume &consume = {}) {
        const auto encoded = body.isEmpty() && (method=="GET" || method=="DELETE") ? QByteArray{} :
            QJsonDocument(body).toJson(QJsonDocument::Compact);
        return http_.request(method,path,encoded,headers_,cancel,timeoutMs,consume);
    }

    void range(const Request &request, native::Collector &collector, const Cancellation &cancel) {
        auto &out = collector.result;
        const auto key = !request.after.isEmpty() ? request.after + '\0' :
            request.key.isEmpty() ? QByteArray(1,'\0') : request.key;
        QJsonObject args{{"key", QString::fromLatin1(key.toBase64())}};
        if (request.prefix) args["range_end"] = QString::fromLatin1(etcdPrefixEnd(request.key).toBase64());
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
            out.columnTypes = QStringList{"TEXT","BYTES","BYTES","BIGINT"};
            const auto response = call("POST","/v3/watch",{{"create_request",args}},cancel,timeoutMs_,consume);
            if (!response.cancelled) verifyStatus(response);
            return;
        }
        if (request.operation == "keys" || request.operation=="getRevision") args["keys_only"] = true;
        args["limit"] = QString::number(collector.limits.maxRows + 1);
        args["sort_order"] = "ASCEND";
        args["sort_target"] = "KEY";
        if (!request.revision.isEmpty()) args["revision"] = request.revision;
        const auto response = call("POST","/v3/kv/range",args,cancel,timeoutMs_);
        out.columns = QStringList{"键","值","修改 Revision","创建 Revision","租约","读取 Revision"};
        out.columnTypes = QStringList{"BYTES","BYTES","BIGINT","BIGINT","BIGINT","BIGINT"};
        if (response.cancelled) return;
        verifyStatus(response);
        const auto body = decodeObject(response.body);
        const auto readRevision=etcdWireInteger(body.value("header").toObject().value("revision"));
        for (const auto &entry : body.value("kvs").toArray()) {
            if (cancel->load()) break;
            const auto kv = entry.toObject();
            if (!collector.add({limited(bytes(kv,"key"),collector),limited(bytes(kv,"value"),collector),
                                etcdWireInteger(kv.value("mod_revision")),etcdWireInteger(kv.value("create_revision")),
                                etcdWireInteger(kv.value("lease")),readRevision})) break;
        }
        out.truncated |= body.value("more").toBool();
        if (!out.cellTruncated && request.revision.isEmpty() &&
            (request.operation=="get" || request.operation=="prefix"))
            out.cachedRecordKind=CachedRecordKind::EtcdKey;
    }

    QueryResult changeV3(const QJsonObject& command, QueryLimits limits, const Cancellation& cancel) {
        ConnectionProfile capabilities;
        capabilities.driver=DatabaseKind::Etcd;
        capabilities.readOnly=readOnly_;
        const auto request=etcdV3Mutation(capabilities,command);
        QueryResult result;
        try {
            if (cancel->load()) { result.cancelled=true; return result; }
            result.executionUnknown=true;
            const auto response=call("POST","/v3/kv/txn",request.transaction,cancel,timeoutMs_);
            if (response.cancelled || cancel->load()) {
                result.cancelled=true;
                result.executionUnknown=true;
                return result;
            }
            result.executionUnknown=response.status>=500 || (response.status>=200 && response.status<300);
            verifyStatus(response);
            return decodeEtcdV3Mutation(request,decodeObject(response.body),limits);
        } catch (const std::exception& error) {
            result.error=QString::fromUtf8(error.what());
            return result;
        }
    }

    void memberStatus(bool health, native::Collector& collector, const Cancellation& cancel) {
        const auto response=health ? call("GET","/health",{},cancel,timeoutMs_) :
            legacy_ ? call("GET","/v2/stats/self",{},cancel,timeoutMs_) :
            call("POST","/v3/maintenance/status",{},cancel,timeoutMs_);
        if (response.cancelled) return;
        const auto body=decodeObject(response.body);
        if (!health || !body.contains("health")) verifyStatus(response);
        collector.result.columns=QStringList{"属性","值"};
        collector.result.columnTypes=QStringList{"TEXT","TEXT"};
        for (auto field=body.constBegin(); field!=body.constEnd(); ++field) {
            if (field.value().isObject() || field.value().isArray()) {
                const auto json=field.value().isObject() ? QJsonDocument(field.value().toObject()) :
                    QJsonDocument(field.value().toArray());
                if (!collector.add({field.key(),limited(json.toJson(QJsonDocument::Compact),collector)})) break;
            } else if (!collector.add({field.key(),field.value().toVariant()})) break;
        }
    }

    void readV2(const Request &request, native::Collector &collector, const Cancellation &cancel) {
        QUrlQuery params;
        const bool watch = request.operation == "watch";
        if (watch) {
            params.addQueryItem("wait","true");
            if (request.prefix) params.addQueryItem("recursive","true");
            if (!request.revision.isEmpty()) params.addQueryItem("waitIndex",request.revision);
        } else {
            params.addQueryItem("quorum","true");
            if (request.prefix) params.addQueryItem("sorted","true");
        }
        auto path = etcdV2Path(QString::fromUtf8(request.key));
        if (!params.isEmpty()) path += '?' + params.toString(QUrl::FullyEncoded).toLatin1();
        auto response = call("GET",path,{},cancel,timeoutMs_);
        auto &out = collector.result;
        out.columns = QStringList{"键","值","目录","修改索引","创建索引","事件","TTL","到期时间"};
        out.columnTypes = QStringList{"TEXT","TEXT","BOOLEAN","BIGINT","BIGINT","TEXT","BIGINT","TEXT"};
        if (request.operation=="get" || request.operation=="prefix") out.cachedRecordKind=CachedRecordKind::EtcdV2Key;
        if (response.cancelled) return;
        const auto body = decodeObject(response.body);
        if (response.status == 404 && body.value("errorCode").toInt() == 100 && !watch) return;
        verifyStatus(response);
        if (!body.value("node").isObject()) fail("etcd v2 未返回键节点");
        const auto root = body.value("node").toObject();
        const auto action = body.value("action").toString();
        const auto add = [&](const QJsonObject &node) {
            const auto versionNumber=[](const QJsonValue& value)->QVariant {
                bool ok=false;
                if (value.isString()) {
                    const auto index=value.toString().toULongLong(&ok);
                    if (ok) return QVariant::fromValue(index);
                }
                return QVariant::fromValue(etcdWireInteger(value));
            };
            const bool omitValue=request.operation=="keys" || request.operation=="getRevision";
            const auto displayValue=omitValue ? QByteArray{} : node.value("value").toString().toUtf8();
            return collector.add({limited(node.value("key").toString().toUtf8(),collector),
                limited(displayValue,collector),node.value("dir").toBool(),
                versionNumber(node.value("modifiedIndex")),versionNumber(node.value("createdIndex")),
                action,node.value("ttl").toVariant(),node.value("expiration").toVariant()});
        };
        if (!watch && request.prefix && root.value("dir").toBool()) {
            for (const auto &entry : root.value("nodes").toArray())
                if (cancel->load() || !add(entry.toObject())) break;
        } else {
            add(root);
        }
        if (out.cellTruncated) out.cachedRecordKind=CachedRecordKind::None;
    }

    QueryResult changeV2(const QJsonObject& command,QueryLimits limits,const Cancellation& cancel) {
        ConnectionProfile capabilities;
        capabilities.driver=DatabaseKind::EtcdV2;
        capabilities.readOnly=readOnly_;
        const auto request=etcdV2Mutation(capabilities,command);
        QueryResult result;
        try {
            if (cancel->load()) { result.cancelled=true; return result; }
            result.executionUnknown=true;
            auto headers=headers_;
            headers[0].second="application/x-www-form-urlencoded";
            const auto response=http_.request(request.method,request.path,request.body,headers,cancel,timeoutMs_);
            if (response.cancelled || cancel->load()) { result.cancelled=true; return result; }
            if (response.status>=400 && response.status<500) {
                result.executionUnknown=false;
                const auto object=QJsonDocument::fromJson(response.body).object();
                if (QList<int>{100,101,105,108}.contains(object.value("errorCode").toInt()))
                    return decodeEtcdV2Mutation(request,object,limits);
            }
            verifyStatus(response);
            return decodeEtcdV2Mutation(request,decodeObject(response.body),limits);
        } catch (const std::exception& error) {
            result.error=QString::fromUtf8(error.what());
            return result;
        }
    }

public:
    explicit EtcdDatabase(const ConnectionProfile &profile)
        : http_(profile), prefix_(profile.database), user_(profile.user), timeoutMs_(1000 * qBound(1,
            profile.advanced.readTimeout > 0 ? profile.advanced.readTimeout : 30, 600)),
          legacy_(profile.driver == DatabaseKind::EtcdV2), readOnly_(profile.readOnly), httpTunnel_(profile.http.enabled) {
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
            response = call("GET",etcdV2Path(prefix_),{},token,profile.advanced.connectTimeout * 1000);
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

    QueryResult executeBound(const QString& text, const QVector<QVariant>& parameters, QueryLimits limits,
                             const Cancellation& cancel) override {
        if (text.size()>16384) return Database::executeBound(text,parameters,limits,cancel);
        const auto command=QJsonDocument::fromJson(text.toUtf8()).object();
        const auto operation=command.value("operation").toString();
        if (!operation.startsWith("account"))
            return Database::executeBound(text,parameters,limits,cancel);
        QueryResult out;
        try {
            if (cancel->load()) { out.cancelled=true; return out; }
            ConnectionProfile capabilities;
            capabilities.driver=legacy_ ? DatabaseKind::EtcdV2 : DatabaseKind::Etcd;
            capabilities.user=user_;
            capabilities.readOnly=readOnly_;
            capabilities.http.enabled=httpTunnel_;
            auto request=legacy_ ? etcdV2AccountRequest(capabilities,command) : etcdV3AccountRequest(capabilities,command);
            if (parameters.size()!=(request.needsPassword ? 1 : 0))
                fail("etcd 账号操作参数数量无效。");
            if (request.needsPassword) {
                const auto secret=parameters.front().toString();
                if (secret.isEmpty() || secret.size()>1024 || secret.contains(QChar(0)))
                    fail("请输入有效的密码。");
                request.body["password"]=secret;
            }
            out.executionUnknown=request.writes;
            const auto response=call(request.method,request.path,request.body,cancel,timeoutMs_);
            if (response.cancelled || cancel->load()) { out.cancelled=true; return out; }
            if (response.status>=400 && response.status<500) out.executionUnknown=false;
            verifyStatus(response);
            if (legacy_) {
                if (operation=="accountPassword" && response.status==201) {
                    out.error="用户在核对后被删除，服务器按新用户创建。请打开用户列表核对账号。";
                    return out;
                }
                if ((operation=="accountCreateUser" || operation=="accountCreateRole") && response.status!=201) {
                    out.error="etcd v2 未明确确认新建操作。请打开用户与角色列表核对。";
                    return out;
                }
                return decodeEtcdV2Account(request,response.body.trimmed().isEmpty() ?
                    QJsonObject{} : decodeObject(response.body),limits);
            }
            return decodeEtcdV3Account(request,decodeObject(response.body),limits);
        } catch (const std::exception& error) {
            out.error=parameters.isEmpty() ? QString::fromUtf8(error.what()) : QString("etcd 拒绝密码操作或请求失败。");
            return out;
        }
    }

    QueryResult execute(const QString &text, QueryLimits limits, const Cancellation &cancel) override {
        native::Collector collector(limits);
        try {
            if (text.size() > 1536*1024) fail("etcd 命令超过长度上限");
            const auto object=decodeObject(text.toUtf8());
            const bool mutation=isEtcdMutation(object.value("operation").toString());
            if (mutation) return legacy_ ? changeV2(object,limits,cancel) : changeV3(object,limits,cancel);
            if (text.size()>16384) fail("etcd 查询超过长度上限");
            const auto request = parseRequest(object,prefix_,legacy_);
            if (request.operation == "status") {
                collector.result.columns = QStringList{"服务版本","集群版本","API"};
                collector.add({version_,clusterVersion_,legacy_ ? "v2" : "v3"});
            } else if (!cancel->load()) {
                if (request.operation=="memberStatus" || request.operation=="health")
                    memberStatus(request.operation=="health",collector,cancel);
                else if (legacy_) readV2(request,collector,cancel);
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
