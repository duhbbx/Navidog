#include "navidog/catalog.hpp"
#include "navidog/http_services.hpp"
#include "collector.hpp"
#include "http_json.hpp"
#include "http_service_probes.hpp"

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace navidog {
namespace {
using K = DatabaseKind;
using Auth = HttpServiceAuth;
using native::fail;

const QVector<HttpServiceInfo> services{
    {K::Rqlite,"rqlite","rqlite",4001,Auth::Basic,"https://rqlite.io/docs/guides/monitoring-rqlite/"},
    {K::Qdrant,"qdrant","Qdrant",6333,Auth::ApiKey,"https://api.qdrant.tech/api-reference/"},
    {K::Weaviate,"weaviate","Weaviate",8080,Auth::Bearer,"https://docs.weaviate.io/weaviate/api/rest"},
    {K::ChromaDb,"chromadb","ChromaDB",8000,Auth::ChromaToken,"https://docs.trychroma.com/reference/chroma-server"},
    {K::CouchDb,"couchdb","Apache CouchDB",5984,Auth::Basic,"https://docs.couchdb.org/en/stable/api/server/common.html"},
    {K::Meilisearch,"meilisearch","Meilisearch",7700,Auth::Bearer,"https://www.meilisearch.com/docs/reference/api/version"},
    {K::Elasticsearch,"elasticsearch","Elasticsearch",9200,Auth::Basic,"https://www.elastic.co/docs/api/doc/elasticsearch/operation/operation-info"},
    {K::Easysearch,"easysearch","Easysearch",9200,Auth::Basic,"https://docs.easysearch.cc/"},
    {K::Solr,"solr","Apache Solr",8983,Auth::Basic,"https://solr.apache.org/guide/solr/latest/deployment-guide/system-info-handler.html"},
    {K::HBase,"hbase","Apache HBase REST",8080,Auth::Basic,"https://hbase.apache.org/book.html#_rest"},
    {K::Milvus,"milvus","Milvus",19530,Auth::Bearer,"https://milvus.io/api-reference/restful/","数据库："},
    {K::Pulsar,"pulsar","Apache Pulsar",8080,Auth::Bearer,"https://pulsar.apache.org/admin-rest-api/"},
    {K::Consul,"consul","Consul",8500,Auth::ConsulToken,"https://developer.hashicorp.com/consul/api-docs/agent"},
    {K::VictoriaMetrics,"victoriametrics","VictoriaMetrics",8428,Auth::Basic,"https://docs.victoriametrics.com/victoriametrics/"},
    {K::Nacos,"nacos","Nacos",8848,Auth::Nacos,"https://nacos.io/en/docs/latest/manual/admin/admin-api/"},
    {K::InfluxDb,"influxdb","InfluxDB",8086,Auth::Influx,"https://docs.influxdata.com/influxdb/v2/api/"},
    {K::InfluxDb3,"influxdb3","InfluxDB 3.x",8181,Auth::Bearer,"https://docs.influxdata.com/influxdb3/core/api/server-information/"},
    {K::Turso,"turso","Turso",443,Auth::Bearer,"https://docs.turso.tech/sdk/http/reference"},
    {K::CloudflareD1,"cloudflare-d1","Cloudflare D1",443,Auth::Bearer,
     "https://developers.cloudflare.com/api/resources/d1/subresources/database/methods/get/","账户 ID / 数据库 ID："},
    {K::DynamoDb,"dynamodb","Amazon DynamoDB",443,Auth::Dynamo,
     "https://docs.aws.amazon.com/amazondynamodb/latest/APIReference/","AWS 区域："},
    {K::Salesforce,"salesforce","Salesforce",443,Auth::Bearer,"https://developer.salesforce.com/docs/atlas.en-us.api_rest.meta/api_rest/"}
};

using Interrupted = native::ServiceProbeCancelled;

class HttpServiceDatabase final : public Database {
    const HttpServiceInfo &info_;
    const ConnectionProfile profile_;
    native::HttpJsonTransport transport_;
    native::HttpHeaders headers_;
    const QString user_;
    const int timeout_;
    QString version_;

    QByteArray get(const QByteArray &target,const Cancellation &cancel) {
        const auto response = transport_.request("GET",target,{},headers_,cancel,timeout_);
        if (response.cancelled) throw Interrupted{};
        if (response.status == 401 || response.status == 403)
            fail(QString(info_.name) + " 拒绝凭据或此账号无权访问探测接口");
        if (response.status != 200)
            fail(QString("%1 探测接口返回 HTTP %2").arg(info_.name).arg(response.status));
        return response.body;
    }

    QJsonObject json(const QByteArray &target,const Cancellation &cancel) {
        const auto document = QJsonDocument::fromJson(get(target,cancel));
        if (!document.isObject()) fail(QString(info_.name) + " 返回的服务信息格式无效");
        return document.object();
    }

    QString detect(const Cancellation &cancel) {
        switch (info_.kind) {
        case K::Rqlite:
            return json("/status",cancel).value("build").toObject().value("version").toString();
        case K::Qdrant: {
            const auto root = json("/",cancel);
            const auto lists = json("/collections",cancel).value("result").toObject();
            return lists.value("collections").isArray() ? root.value("version").toString() : QString{};
        }
        case K::Weaviate: {
            const auto meta = json("/v1/meta",cancel);
            return meta.contains("modules") && meta.contains("hostname") ? meta.value("version").toString() : QString{};
        }
        case K::ChromaDb: {
            const auto heartbeat = json("/api/v2/heartbeat",cancel);
            if (!heartbeat.contains("nanosecond heartbeat")) return {};
            const auto raw = get("/api/v2/version",cancel).trimmed();
            const auto encoded = QJsonDocument::fromJson("[" + raw + "]").array();
            return encoded.isEmpty() ? QString::fromUtf8(raw.left(128)) : encoded.first().toString();
        }
        case K::CouchDb: {
            const auto root = json("/",cancel);
            if (!user_.isEmpty() && json("/_session",cancel).value("userCtx").toObject().value("name").toString() != user_)
                fail("CouchDB 未将请求识别为指定账号");
            return root.value("couchdb").toString() == "Welcome" ? root.value("version").toString() : QString{};
        }
        case K::Meilisearch: {
            const auto version = json("/version",cancel);
            return version.contains("commitSha") ? version.value("pkgVersion").toString() : QString{};
        }
        default:
            return native::probeHttpService(profile_,transport_,headers_,cancel,timeout_);
        }
    }

public:
    explicit HttpServiceDatabase(const ConnectionProfile &profile)
        : info_(*httpServiceInfo(profile.driver)), profile_(profile), transport_(profile), user_(profile.user),
          timeout_(1000 * profile.advanced.connectTimeout) {
        if (info_.auth == Auth::Basic && !user_.isEmpty())
            headers_ << qMakePair(QByteArray("Authorization"),native::HttpJsonTransport::basicAuth(user_,profile.password));
        if (!profile.password.isEmpty()) {
            const auto password = profile.password.toUtf8();
            if (info_.auth == Auth::ApiKey) headers_ << qMakePair(QByteArray("api-key"),password);
            if (info_.auth == Auth::Bearer || info_.auth == Auth::Influx)
                headers_ << qMakePair(QByteArray("Authorization"),(info_.auth == Auth::Influx ? "Token " : "Bearer ") + password);
            if (info_.auth == Auth::ChromaToken) headers_ << qMakePair(QByteArray("X-Chroma-Token"),password);
            if (info_.auth == Auth::ConsulToken) headers_ << qMakePair(QByteArray("X-Consul-Token"),password);
        }
        version_ = detect(cancellation());
        static const QRegularExpression release(R"(^[A-Za-z0-9][A-Za-z0-9._+\-]{0,127}$)");
        if (!release.match(version_).hasMatch()) fail(QString(info_.name) + " 未返回可识别的服务版本");
    }

    QStringList tables() override { return {}; }
    QString serverVersion() override { return version_; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QueryResult execute(const QString &script,QueryLimits limits,const Cancellation &cancel) override {
        native::Collector out(limits);
        try {
            if (cancel->load()) throw Interrupted{};
            const auto command = QJsonDocument::fromJson(script.toUtf8()).object();
            if (command.size() != 1 || command.value("operation").toString() != "info")
                fail("当前连接支持查看服务信息，使用 {\"operation\":\"info\"}");
            const auto version = detect(cancel);
            if (version != version_) fail(QString(info_.name) + " 返回的服务版本已变更，请重新连接");
            out.result.columns = {"服务","版本"};
            out.result.columnTypes = {"TEXT","TEXT"};
            out.add({QString(info_.name),version});
        } catch (const Interrupted &) {
            out.result.cancelled = true;
        } catch (const std::exception &error) {
            out.result.error = QString::fromUtf8(error.what());
        }
        return std::move(out.result);
    }
    CatalogResult nativeCatalog(const CatalogNode &parent,const Cancellation &cancel) override {
        CatalogResult out;
        out.cancelled = cancel->load();
        if (!out.cancelled && parent.kind == "connection") {
            auto node = parent;
            node.kind = "httpServiceInfo";
            node.name = "服务信息";
            node.detail = version_;
            node.expandable = false;
            out.nodes << node;
        }
        return out;
    }
};
}

const HttpServiceInfo *httpServiceInfo(DatabaseKind kind) {
    const auto found = std::find_if(std::begin(services),std::end(services),[kind](const auto &service) {
        return service.kind == kind;
    });
    return found != std::end(services) ? &*found : nullptr;
}

const QVector<HttpServiceInfo> &httpServiceInfos() { return services; }

void validateHttpService(const ConnectionProfile &profile) {
    const auto info = httpServiceInfo(profile.driver);
    if (!info) return;
    if (profile.host.isEmpty() || profile.port < 1 || profile.port > 65535)
        fail(QString(info->name) + " 需要 HTTP(S) 服务主机和端口");
    if (profile.password.size() > 4096 || profile.password.contains(QRegularExpression("[\\r\\n\\x00]")))
        fail("登录凭据格式无效");
    if (info->auth == Auth::Basic && ((!profile.password.isEmpty() && profile.user.isEmpty()) || profile.user.contains(':')))
        fail("请填写有效的服务账号");
    if (info->auth == Auth::Nacos && !profile.password.isEmpty() && profile.user.isEmpty())
        fail("请填写 Nacos 账号");
    if (profile.driver == K::CloudflareD1 && !QRegularExpression(R"(^[0-9a-fA-F]{32}/[0-9a-fA-F-]{36}$)").match(profile.database).hasMatch())
        fail("请填写账户 ID / 数据库 ID");
    if ((profile.driver == K::CloudflareD1 || profile.driver == K::Salesforce) && profile.password.isEmpty())
        fail("请填写服务 API 访问令牌");
    if (profile.driver == K::DynamoDb) {
        const auto region = profile.database.isEmpty() ? QString("us-east-1") : profile.database;
        if (!QRegularExpression(R"(^[a-z0-9]+(?:-[a-z0-9]+)+$)").match(region).hasMatch() || region.size() > 64)
            fail("请填写有效的 AWS 区域");
        if (!QRegularExpression("^[A-Za-z0-9]{1,128}$").match(profile.user).hasMatch() || profile.password.isEmpty())
            fail("请填写 AWS Access Key ID 与 Secret Access Key");
    }
    const bool local = QHostAddress(profile.host).isLoopback() || profile.host.compare("localhost",Qt::CaseInsensitive) == 0;
    if (!profile.tls && !profile.ssh.enabled && !local && (!profile.user.isEmpty() || !profile.password.isEmpty()))
        fail("远程服务的凭据需要 HTTPS 或 SSH 隧道");
    if (profile.tls && (!profile.ssl.keyFile.isEmpty() || !profile.ssl.certificateFile.isEmpty() ||
                        !profile.ssl.ciphers.isEmpty() || !profile.ssl.tlsVersions.isEmpty()))
        fail("此 HTTPS 连接使用服务器名称及 CA 验证");
}

std::unique_ptr<Database> connectHttpService(const ConnectionProfile &profile) {
    return std::make_unique<HttpServiceDatabase>(profile);
}
}
