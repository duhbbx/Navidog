#pragma once
#include "navidog/remote_sqlite.hpp"
#include "dynamo_sigv4.hpp"
#include "collector.hpp"
#include "navidog/consul_commands.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>

namespace navidog::native {
struct ServiceProbeCancelled {};

class ServiceProbe {
    HttpJsonTransport &transport_;
    const HttpHeaders &headers_;
    const Cancellation &cancel_;
    int timeout_;

public:
    ServiceProbe(HttpJsonTransport &transport,const HttpHeaders &headers,const Cancellation &cancel,int timeout)
        : transport_(transport),headers_(headers),cancel_(cancel),timeout_(timeout) {}

    HttpResponse call(const QByteArray &method,const QByteArray &path,const QByteArray &data = {},
                      const HttpHeaders &headers = {}, bool allowAclDenial = false, bool allowNotFound = false) {
        const auto sentHeaders = headers.isEmpty() ? headers_ : headers;
        const auto response = transport_.request(method,path,data,sentHeaders,cancel_,timeout_);
        if (response.cancelled) throw ServiceProbeCancelled{};
        if (response.status == 401 || response.status == 403) {
            if (allowAclDenial) return response;
            fail("服务端拒绝凭据或探测权限");
        }
        if (allowNotFound && response.status == 404) return response;
        if (response.status < 200 || response.status >= 300)
            fail(QString("探测接口返回 HTTP %1").arg(response.status));
        return response;
    }

    QJsonDocument get(const QByteArray &path, const HttpHeaders &headers = {}) {
        return QJsonDocument::fromJson(call("GET",path,{},headers).body);
    }

    QJsonObject post(const QByteArray &path,const QJsonObject &body,const HttpHeaders &auth = {}) {
        auto headers = auth.isEmpty() ? headers_ : auth;
        headers << qMakePair(QByteArray("Content-Type"),QByteArray("application/json"));
        return QJsonDocument::fromJson(call("POST",path,QJsonDocument(body).toJson(QJsonDocument::Compact),headers).body).object();
    }
};

inline QString probeInflux(ServiceProbe &probe,const ConnectionProfile &profile) {
    const auto ping = probe.call("GET","/ping");
    auto version = QString::fromUtf8(ping.header("X-Influxdb-Version"));
    if (version.isEmpty()) version = QJsonDocument::fromJson(ping.body).object().value("version").toString();
    const auto family = version.startsWith('v') ? version.mid(1) : version;
    if (profile.driver == DatabaseKind::InfluxDb3)
        return family.startsWith("3.") ? version : QString{};
    if (family.startsWith("1.")) {
        if (!profile.user.isEmpty())
            probe.get("/query?q=SHOW%20DATABASES",{{"Authorization",HttpJsonTransport::basicAuth(profile.user,profile.password)}});
        return version;
    }
    if (family.startsWith("2.")) {
        if (!profile.password.isEmpty() && probe.get("/api/v2/me").object().value("id").toString().isEmpty())
            return {};
        return version;
    }
    return {};
}

inline QString probeNacos(ServiceProbe &probe,const ConnectionProfile &profile) {
    HttpHeaders headers;
    if (!profile.user.isEmpty()) {
        const auto body = "username=" + QUrl::toPercentEncoding(profile.user) +
                          "&password=" + QUrl::toPercentEncoding(profile.password);
        const auto auth = probe.call("POST","/nacos/v3/auth/user/login",body,
                                     {{"Content-Type","application/x-www-form-urlencoded"}});
        const auto token = QJsonDocument::fromJson(auth.body).object().value("accessToken").toString();
        if (token.isEmpty() || token.size() > 8192 || token.contains(QRegularExpression("[\\r\\n\\x00]")))
            fail("Nacos 未返回有效的访问令牌");
        headers << qMakePair(QByteArray("accessToken"),token.toUtf8());
    }
    const auto info = probe.get("/nacos/v3/admin/core/namespace/list",headers).object();
    return info.value("code").toInt(-1)==0 && info.value("data").isArray() ? QString("Admin-v3") : QString{};
}

inline QString probeSalesforce(ServiceProbe &probe) {
    const auto versions = probe.get("/services/data/").array();
    int newest = 0;
    static const QRegularExpression release(R"(^([0-9]{2,3})\.0$)");
    for (const auto &entry : versions) {
        const auto match = release.match(entry.toObject().value("version").toString());
        if (match.hasMatch()) newest = qMax(newest,match.captured(1).toInt());
    }
    if (newest == 0) return {};
    const QByteArray version = QByteArray::number(newest) + ".0";
    const auto info = probe.get("/services/data/v" + version + "/limits").object();
    return info.contains("DailyApiRequests") ? QString("API-") + QString::fromLatin1(version) : QString{};
}

inline QString probeHttpService(const ConnectionProfile &profile,HttpJsonTransport &transport,
                                         const HttpHeaders &headers,const Cancellation &cancel,int timeout) {
    ServiceProbe probe(transport,headers,cancel,timeout);
    using K = DatabaseKind;
    switch (profile.driver) {
    case K::Elasticsearch:
    case K::Easysearch: {
        const auto reply = probe.call("GET","/");
        const auto info = QJsonDocument::fromJson(reply.body).object();
        const auto version = info.value("version").toObject();
        const bool easy = version.value("distribution").toString().contains("easysearch",Qt::CaseInsensitive) ||
                          info.value("tagline").toString().contains("Easysearch",Qt::CaseInsensitive);
        const bool elastic = reply.header("X-Elastic-Product")=="Elasticsearch" ||
                             info.value("tagline").toString()=="You Know, for Search";
        if (profile.driver==K::Easysearch ? !easy : !elastic || easy) return {};
        return version.value("number").toString();
    }
    case K::Solr:
        return probe.get("/solr/admin/info/system?wt=json").object()
            .value("lucene").toObject().value("solr-spec-version").toString();
    case K::HBase:
        return probe.get("/version").object().value("REST").toString();
    case K::Milvus: {
        QJsonObject body;
        if (!profile.database.isEmpty()) body["dbName"] = profile.database;
        const auto list = probe.post("/v2/vectordb/collections/list",body);
        return list.value("code").toInt(-1)==0 && list.value("data").isArray() ? QString("REST-v2") : QString{};
    }
    case K::Pulsar:
        return probe.get("/admin/v2/clusters").isArray() ? QString("Admin-v2") : QString{};
    case K::Consul: {
        const auto self=probe.call("GET","/v1/agent/self",{},{},true);
        if (self.status==200)
            return QJsonDocument::fromJson(self.body).object().value("Config").toObject().value("Version").toString();
        const auto leader=probe.call("GET","/v1/status/leader");
        const auto address=QJsonDocument::fromJson('['+leader.body+']').array();
        if (address.size()!=1 || !address.first().isString()) return {};
        // A KV-only token may lack agent:read. Verify it on its configured starting prefix.
        const auto request=consulKvRequest(profile,{{"operation","keys"}});
        const auto keys=probe.call(request.method,request.path,{},{},false,true);
        return (keys.status==404 || QJsonDocument::fromJson(keys.body).isArray()) ? QString("Consul-KV") : QString{};
    }
    case K::VictoriaMetrics: {
        static const QRegularExpression metric(
            R"re((?m)^vm_app_version\{[^\r\n}]*short_version="([^"]{1,127})")re");
        const auto metrics = QString::fromUtf8(probe.call("GET","/metrics").body);
        return metric.match(metrics).captured(1);
    }
    case K::Nacos:
        return probeNacos(probe,profile);
    case K::InfluxDb:
    case K::InfluxDb3:
        return probeInflux(probe,profile);
    case K::Turso: {
        const auto reply = probe.post("/v2/pipeline",{{"requests",QJsonArray{
            QJsonObject{{"type","execute"},{"stmt",QJsonObject{{"sql","SELECT sqlite_version()"}}}},
            QJsonObject{{"type","close"}}}}});
        const auto records = reply.value("results").toArray();
        if (records.isEmpty() || records.first().toObject().value("type").toString() != "ok") return {};
        const auto rows = records.first().toObject().value("response").toObject().value("result").toObject().value("rows").toArray();
        if (rows.isEmpty() || rows.first().toArray().isEmpty()) return {};
        return rows.first().toArray().first().toObject().value("value").toString();
    }
    case K::CloudflareD1: {
        const auto target = cloudflareD1DatabasePath(profile.database);
        const auto reply = probe.get(target).object();
        const auto uuid = reply.value("result").toObject().value("uuid").toString();
        return reply.value("success").toBool() && uuid.compare(profile.database.section('/',1,1),Qt::CaseInsensitive)==0
            ? QString("API-v4") : QString{};
    }
    case K::DynamoDb: {
        const QByteArray body = R"({"Limit":1})";
        const auto signedHeaders = dynamoListTablesHeaders(profile,body);
        const auto reply = probe.call("POST","/",body,signedHeaders);
        return QJsonDocument::fromJson(reply.body).object().value("TableNames").isArray()
            ? QString("API-2012-08-10") : QString{};
    }
    case K::Salesforce:
        return probeSalesforce(probe);
    default:
        return {};
    }
}
}
