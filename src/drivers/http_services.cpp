#include "quesail/salesforce_commands.hpp"
#include "quesail/pubsub_commands.hpp"
#include "quesail/sqs_commands.hpp"
#include "quesail/service_bus_commands.hpp"
#include "quesail/artemis_commands.hpp"
#include "rabbitmq_stomp.hpp"
#include "pulsar_websocket.hpp"
#include "quesail/json_integer.hpp"
#include "quesail/catalog.hpp"
#include "quesail/http_services.hpp"
#include "quesail/http_documents.hpp"
#include "quesail/vector_service.hpp"
#include "quesail/meilisearch.hpp"
#include "quesail/dynamodb.hpp"
#include "quesail/remote_sqlite.hpp"
#include "quesail/search_index.hpp"
#include "quesail/solr.hpp"
#include "collector.hpp"
#include "http_json.hpp"
#include "http_service_probes.hpp"
#include "timeseries_http.hpp"
#include "dynamo_sigv4.hpp"

#include <QHostAddress>
#include <QDateTime>
#include <QDeadlineTimer>
#include <QLocale>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>
#include <QThread>
#include <QVersionNumber>
#include "quesail/consul_commands.hpp"
#include "quesail/consul_acl.hpp"
#include "quesail/nacos_commands.hpp"
#include "quesail/nacos_accounts.hpp"

namespace quesail {
namespace {
using K = DatabaseKind;
using Auth = HttpServiceAuth;
using native::fail;

const QVector<HttpServiceInfo> services{
    {K::Rqlite,"rqlite","rqlite",4001,Auth::Basic,"https://rqlite.io/docs/guides/monitoring-rqlite/"},
    {K::Qdrant,"qdrant","Qdrant",6333,Auth::ApiKey,"https://api.qdrant.tech/api-reference/"},
    {K::Weaviate,"weaviate","Weaviate",8080,Auth::Bearer,"https://docs.weaviate.io/weaviate/api/rest"},
    {K::ChromaDb,"chromadb","ChromaDB",8000,Auth::ChromaToken,"https://api.trychroma.com/docs/","数据库或租户/数据库："},
    {K::CosmosDb,"cosmosdb","Azure Cosmos DB for NoSQL",443,Auth::Bearer,
     "https://learn.microsoft.com/en-us/rest/api/cosmos-db/"},
    {K::RavenDb,"ravendb","RavenDB",8080,Auth::Basic,
     "https://docs.ravendb.net/7.2/client-api/rest-api/queries/query-the-database","数据库："},
    {K::Firestore,"firestore","Google Cloud Firestore",443,Auth::Bearer,
     "https://firebase.google.com/docs/firestore/reference/rest","项目 ID / 数据库 ID："},
    {K::Couchbase,"couchbase","Couchbase",8093,Auth::Basic,"https://docs.couchbase.com/server/current/n1ql/n1ql-rest-api/index.html"},
    {K::CouchDb,"couchdb","Apache CouchDB",5984,Auth::Basic,"https://docs.couchdb.org/en/stable/api/server/common.html"},
    {K::Meilisearch,"meilisearch","Meilisearch",7700,Auth::Bearer,"https://www.meilisearch.com/docs/reference/api/version"},
    {K::Elasticsearch,"elasticsearch","Elasticsearch",9200,Auth::BasicOrApiKey,"https://www.elastic.co/docs/api/doc/elasticsearch/operation/operation-info"},
    {K::OpenSearch,"opensearch","OpenSearch",9200,Auth::BasicOrApiKey,"https://docs.opensearch.org/latest/api-reference/"},
    {K::Easysearch,"easysearch","Easysearch",9200,Auth::Basic,"https://docs.infinilabs.com/easysearch/"},
    {K::Solr,"solr","Apache Solr",8983,Auth::Basic,"https://solr.apache.org/guide/solr/latest/configuration-guide/system-info-handler.html"},
    {K::HBase,"hbase","Apache HBase REST",8080,Auth::Basic,"https://hbase.apache.org/book.html#_rest"},
    {K::Milvus,"milvus","Milvus",19530,Auth::Bearer,"https://milvus.io/api-reference/restful/","数据库："},
    {K::Pulsar,"pulsar","Apache Pulsar",8080,Auth::Bearer,"https://pulsar.apache.org/admin-rest-api/"},
    {K::Artemis,"artemis","Apache ActiveMQ Artemis",8161,Auth::Basic,
     "https://artemis.apache.org/components/artemis/documentation/latest/management.html","Broker 名称："},
    {K::Sqs,"sqs","Amazon SQS",443,Auth::Dynamo,
     "https://docs.aws.amazon.com/AWSSimpleQueueService/latest/APIReference/","AWS 区域："},
    {K::ServiceBus,"service-bus","Azure Service Bus",443,Auth::Bearer,
     "https://learn.microsoft.com/en-us/rest/api/servicebus/","订阅 ID / 资源组 / 命名空间："},
    {K::PubSub,"pubsub","Google Cloud Pub/Sub",443,Auth::Bearer,
     "https://docs.cloud.google.com/pubsub/docs/reference/rest","项目 ID："},
    {K::Consul,"consul","Consul",8500,Auth::ConsulToken,"https://developer.hashicorp.com/consul/api-docs/kv","起始键前缀："},
    {K::VictoriaMetrics,"victoriametrics","VictoriaMetrics",8428,Auth::Basic,"https://docs.victoriametrics.com/victoriametrics/url-examples/","租户 ID："},
    {K::Nacos,"nacos","Nacos",8848,Auth::Nacos,"https://nacos.io/en/docs/latest/manual/admin/admin-api/","起始命名空间："},
    {K::InfluxDb,"influxdb","InfluxDB",8086,Auth::Influx,"https://docs.influxdata.com/influxdb/v2/api/query/","组织 / 数据库："},
    {K::InfluxDb3,"influxdb3","InfluxDB 3.x",8181,Auth::Bearer,"https://docs.influxdata.com/influxdb3/core/api/query-data/","数据库："},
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
    QByteArray nacosAccessToken_;
    QString nacosAuthType_;
    QDeadlineTimer nacosTokenExpiry_{0};
    SolrMode solrMode_ = SolrMode::Unknown;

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

    QJsonDocument readJson(const QByteArray &path, const Cancellation &cancel,
                             const std::optional<QJsonObject> &body = {}) {
        QByteArray bytes;
        if (body) {
            auto headers = headers_;
            headers << qMakePair(QByteArray("Content-Type"), QByteArray("application/json"));
            const auto response = transport_.request("POST", path, QJsonDocument(*body).toJson(QJsonDocument::Compact),
                                                     headers, cancel, timeout_);
            if (response.cancelled) throw Interrupted{};
            if (response.status != 200) fail(QString("请求失败，服务返回 HTTP %1").arg(response.status));
            bytes = response.body;
        } else {
            bytes = get(path, cancel);
        }
        const auto doc = QJsonDocument::fromJson(bytes);
        if (doc.isNull()) fail("服务返回了无效的 JSON");
        return doc;
    }

    QueryResult timeSeriesQuery(const native::TimeSeriesHttpQuery& query, QueryLimits limits,
                                const Cancellation& cancel,
                                QueryResult (*decode)(const QByteArray&, QueryLimits, const Cancellation&)) {
        auto headers = headers_;
        if (!query.contentType.isEmpty()) headers << qMakePair(QByteArray("Content-Type"), query.contentType);
        headers << qMakePair(QByteArray("Accept"), query.accept);
        if (query.method == "GET" && info_.kind == K::InfluxDb && !user_.isEmpty()) {
            headers.erase(std::remove_if(headers.begin(), headers.end(),
                [](const auto& header) { return header.first == "Authorization"; }), headers.end());
            headers << qMakePair(QByteArray("Authorization"), native::HttpJsonTransport::basicAuth(user_,profile_.password));
        }
        const auto seconds = qBound(1, profile_.advanced.readTimeout > 0 ?
            profile_.advanced.readTimeout : profile_.advanced.connectTimeout, 300);
        const auto response = transport_.request(query.method, query.target, query.body, headers, cancel, seconds * 1000);
        if (response.cancelled) throw Interrupted{};
        if (response.status < 200 || response.status >= 300) {
            const auto error = QJsonDocument::fromJson(response.body).object();
            auto message = error.value("message").toString();
            if (message.isEmpty()) message = error.value("error").toString();
            if (message.isEmpty()) message = QString::fromUtf8(response.body.left(1024)).simplified();
            const auto status = QString("%1 查询返回 HTTP %2").arg(info_.name).arg(response.status);
            fail(message.isEmpty() ? status : status + " · " + message.left(2048));
        }
        return decode(response.body, limits, cancel);
    }

    QueryResult vectorQuery(const QJsonObject& command, QueryLimits limits, const Cancellation& cancel) {
        const auto request = vectorServiceRequest(profile_, command, limits);
        if (info_.kind == K::ChromaDb && (request.operation == "dropCollection" || request.operation == "dropDatabase")) {
            // Chroma deletes by name. Check that the name still resolves to the selected UUID.
            auto probe = command;
            probe["operation"] = request.operation == "dropCollection" ? "describe" : "databaseProperties";
            probe.remove("confirm");
            auto result = vectorQuery(probe, {64, 1024 * 1024, 65536}, cancel);
            if (result.cancelled || !result.error.isEmpty()) return result;
        }
        auto headers = headers_;
        for (const auto& header : request.headers) headers << header;
        const auto body = !request.wireBody.isEmpty() ? request.wireBody :
            request.method == "GET" || request.method == "DELETE" ? QByteArray{} :
            QJsonDocument(request.body).toJson(QJsonDocument::Compact);
        if (body.size() > 8 * 1024 * 1024) fail("向量服务请求超过 8 MiB。");
        const auto seconds = qBound(1, profile_.advanced.readTimeout > 0 ?
            profile_.advanced.readTimeout : profile_.advanced.connectTimeout, 300);
        native::HttpResponse response;
        try {
            response = transport_.request(request.method, request.path, body, headers, cancel, seconds * 1000);
        } catch (const std::exception& error) {
            QueryResult result;
            result.error = QString::fromUtf8(error.what());
            result.executionUnknown = request.writes;
            return result;
        }
        if (response.cancelled || cancel->load()) {
            QueryResult result;
            result.cancelled = true;
            result.executionUnknown = request.writes;
            return result;
        }
        auto result = decodeVectorServiceResult(info_.kind, request, response.status, response.body, limits, cancel);
        result.executionUnknown |= request.writes && (result.cancelled || (response.status >= 500 && !result.error.isEmpty()));
        return result;
    }

    QueryResult consulQuery(const QJsonObject& command,QueryLimits limits,const Cancellation& cancel) {
        const auto request=consulKvRequest(profile_,command);
        auto headers=headers_;
        if (request.method=="PUT") headers << qMakePair(QByteArray("Content-Type"),QByteArray("application/octet-stream"));
        QueryResult out;
        try {
            if (cancel->load()) { out.cancelled=true; return out; }
            out.executionUnknown=request.writes;
            const auto reply=transport_.request(request.method,request.path,request.body,headers,cancel,timeout_);
            if (reply.cancelled || cancel->load()) { out.cancelled=true; return out; }
            auto result=decodeConsulKv(request,reply.status,reply.body,limits,cancel);
            if (reply.header("X-Consul-Results-Filtered-By-ACLs")=="true") result.truncated=true;
            return result;
        } catch (const std::exception& error) {
            out.error=QString::fromUtf8(error.what());
            return out;
        }
    }

    QueryResult consulAclQuery(const QJsonObject& command,QueryLimits limits,const Cancellation& cancel,bool editor) {
        const auto request=consulAclRequest(profile_,command);
        if (request.writes && !editor) fail("请从 Consul ACL 目录编辑对象。");
        const auto send=[&](const ConsulKvRequest& action) {
            auto headers=headers_;
            if (action.method=="PUT") headers << qMakePair(QByteArray("Content-Type"),QByteArray("application/json"));
            return transport_.request(action.method,action.path,action.body,headers,cancel,timeout_);
        };
        QueryResult out;
        try {
            if (request.operation=="aclDelete" || request.operation=="aclUpdate") {
                const auto id=command.value("id").toString();
                if (request.key=="token") {
                    const auto self=consulAclRequest(profile_,{{"operation","aclSelf"}});
                    const auto reply=send(self);
                    const auto current=decodeConsulAcl(self,reply.status,reply.body,{1,1024*1024,262144},cancel);
                    if (!current.error.isEmpty() || current.cancelled) return current;
                    if (current.rows.value(0).value(0).toString()==id)
                        fail("请用其他管理员令牌管理当前连接令牌。");
                }
                const auto get=consulAclRequest(profile_,{{"operation","aclGet"},{"resource",request.key},{"id",id}});
                const auto current=send(get);
                const auto snapshot=decodeConsulAcl(get,current.status,current.body,{1,1024*1024,262144},cancel);
                if (!snapshot.error.isEmpty() || snapshot.cancelled) return snapshot;
                if (snapshot.rows.value(0).value(0).toString()!=id ||
                    snapshot.rows.value(0).value(3).toString()!=command.value("expectedHash").toString())
                    fail("ACL 对象已变化，请重新读取再提交。");
            }
            if (cancel->load()) { out.cancelled=true; return out; }
            out.executionUnknown=request.writes;
            const auto reply=send(request);
            if (reply.cancelled || cancel->load()) { out.cancelled=true; return out; }
            QString newToken;
            auto result=decodeConsulAcl(request,reply.status,reply.body,limits,cancel,editor ? &newToken : nullptr);
            if (reply.header("X-Consul-Results-Filtered-By-ACLs")=="true") result.truncated=true;
            if (!newToken.isEmpty()) {
                result.columns=QStringList{"新令牌"};
                result.columnTypes=QStringList{"TEXT"};
                result.rows={{std::move(newToken)}};
            }
            return result;
        } catch (const std::exception& error) {
            out.error=QString::fromUtf8(error.what());
            return out;
        }
    }

    void refreshNacosToken(const Cancellation& cancel) {
        if (user_.isEmpty() || (!nacosAccessToken_.isEmpty() && !nacosTokenExpiry_.hasExpired())) return;
        auto body="username="+QUrl::toPercentEncoding(user_)+"&password="+QUrl::toPercentEncoding(profile_.password);
        const auto reply=transport_.request("POST","/nacos/v3/auth/user/login",body,
            {{"Content-Type","application/x-www-form-urlencoded"}},cancel,timeout_);
        if (reply.cancelled) throw Interrupted{};
        if (reply.status!=200) fail("Nacos 登录失败，请检查账号和密码。");
        const auto auth=QJsonDocument::fromJson(reply.body).object();
        const auto accessToken=auth.value("accessToken").toString();
        if (accessToken.isEmpty() || accessToken.size()>8192 ||
            accessToken.contains(QRegularExpression("[\\r\\n\\x00]")) ||
            (auth.value("username").isString() && auth.value("username").toString()!=user_))
            fail("Nacos 未返回与当前用户匹配的访问令牌。");
        nacosAccessToken_=accessToken.toUtf8();
        const auto seconds=qBound(1,auth.value("tokenTtl").toInt(300),86400);
        nacosTokenExpiry_=QDeadlineTimer(qint64(seconds-qMin(30,seconds/10))*1000);
    }

    native::HttpResponse sendNacos(const NacosRequest& request,const Cancellation& cancel) {
        refreshNacosToken(cancel);
        native::HttpHeaders headers;
        if (!nacosAccessToken_.isEmpty()) headers << qMakePair(QByteArray("accessToken"),nacosAccessToken_);
        if (!request.body.isEmpty()) headers << qMakePair(QByteArray("Content-Type"),QByteArray("application/x-www-form-urlencoded"));
        if (!request.expectedMd5.isEmpty()) headers << qMakePair(QByteArray("casMd5"),request.expectedMd5);
        const auto reply=transport_.request(request.method,request.path,request.body,headers,cancel,timeout_);
        if (reply.cancelled) throw Interrupted{};
        return reply;
    }

    QueryResult nacosQuery(QJsonObject command,QueryLimits limits,const Cancellation& cancel) {
        auto request=nacosRequest(profile_,command);
        QueryResult out;
        try {
            const auto& op=request.operation;
            if (op=="createConfig" || op=="updateConfig" || op=="deleteConfig") {
                const auto check=nacosRequest(profile_,{{"operation","config"},{"namespaceId",request.namespaceId},
                    {"groupName",request.group},{"dataId",request.dataId}});
                const auto reply=sendNacos(check,cancel);
                const auto body=QJsonDocument::fromJson(reply.body).object();
                if (op=="createConfig") {
                    if (body.value("code").toInt(-1)!=20004) {
                        if (reply.status==200 && body.value("code").toInt(-1)==0)
                            fail("配置已存在，请打开编辑器修改。");
                        return decodeNacos(check,reply.status,reply.body,limits,cancel);
                    }
                } else {
                    const auto current=decodeNacos(check,reply.status,reply.body,{1,5*1024*1024,1048576},cancel);
                    if (!current.error.isEmpty() || current.cancelled) return current;
                    const auto row=current.rows.value(0);
                    if (current.cellTruncated || current.truncated ||
                        row.value(5).toString()!=command.value("expectedMd5").toString() ||
                        row.value(6).toString()!=command.value("expectedId").toString() ||
                        row.value(7).toString()!=command.value("expectedModified").toString())
                        fail("配置已变化，请重新读取后提交。");
                    if (op=="updateConfig") {
                        // The API accepts a complete metadata record. Preserve fields the editor did not change.
                        const auto metadata=QJsonDocument::fromJson(row.value(8).toString().toUtf8()).object();
                        for (auto it=metadata.constBegin();it!=metadata.constEnd();++it)
                            if (!command.contains(it.key())) command[it.key()]=it.value();
                        if (!command.contains("type") && !row.value(4).toString().isEmpty()) command["type"]=row.value(4).toString();
                        request=nacosRequest(profile_,command);
                    }
                }
            }
            if (request.operation=="deleteNamespace") {
                for (const auto* operation : {"configs","services"}) {
                    const auto check=nacosRequest(profile_,{{"operation",operation},{"namespaceId",request.namespaceId},{"pageSize",1}});
                    const auto reply=sendNacos(check,cancel);
                    const auto current=decodeNacos(check,reply.status,reply.body,{1,1024*1024,65536},cancel);
                    if (!current.error.isEmpty() || current.cancelled) return current;
                    if (!current.rows.isEmpty() || current.nativeNextPage || current.truncated || current.cellTruncated)
                        fail("请先清理命名空间中的配置和服务。");
                }
            }
            out.executionUnknown=request.writes;
            const auto reply=sendNacos(request,cancel);
            return decodeNacos(request,reply.status,reply.body,limits,cancel);
        } catch (const Interrupted&) {
            out.cancelled=true;
        } catch (const std::exception& error) {
            out.error=QString::fromUtf8(error.what());
        }
        return out;
    }

    QueryResult nacosAccountQuery(QJsonObject command,const QVector<QVariant>& parameters,
                                  QueryLimits limits,const Cancellation& cancel) {
        QueryResult out;
        try {
            if (nacosAuthType_!="nacos") fail("用户与权限工作区需要 Nacos 默认鉴权插件。");
            const auto action=command.value("operation").toString();
            const bool withPassword=action=="accountCreateUser" || action=="accountPassword";
            if (parameters.size()!=(withPassword ? 1 : 0)) fail("Nacos 账号参数无效。");
            const auto request=nacosAccountRequest(profile_,command,withPassword ? parameters.front().toString() : QString{});
            if (request.writes) {
                out.executionUnknown=true;
                const auto reply=sendNacos(request,cancel);
                return decodeNacosAccounts(request,reply.status,reply.body,limits,cancel);
            }
            native::Collector result(limits);
            const int pageLimit=26;
            for (int page=1; page<=pageLimit && !cancel->load(); ++page) {
                command["pageNo"]=page;
                const auto batch=nacosAccountRequest(profile_,command);
                const auto reply=sendNacos(batch,cancel);
                const auto decoded=decodeNacosAccounts(batch,reply.status,reply.body,limits,cancel);
                if (decoded.cancelled || !decoded.error.isEmpty()) return decoded;
                result.result.columns=decoded.columns;
                result.result.cellTruncated |= decoded.cellTruncated;
                for (const auto& row : decoded.rows)
                    if (!result.add(row)) return std::move(result.result);
                if (!decoded.nativeNextPage) break;
                if (page==pageLimit) result.result.truncated=true;
            }
            result.result.cancelled=cancel->load();
            return std::move(result.result);
        } catch (const Interrupted&) {
            out.cancelled=true;
        } catch (const std::exception& error) {
            out.error=QString::fromUtf8(error.what());
        }
        return out;
    }

    QString detectNacos(const Cancellation& cancel) {
        const auto state=sendNacos(nacosRequest(profile_,{{"operation","info"}}),cancel);
        const auto status=QJsonDocument::fromJson(state.body).object();
        const auto version=status.value("data").toObject().value("version").toString(status.value("version").toString());
        if (state.status!=200 || !version.startsWith("3.")) return {};
        nacosAuthType_=status.value("data").toObject().value("auth_system_type").toString(status.value("auth_system_type").toString());
        const auto check=nacosQuery(profile_.database.isEmpty() ? QJsonObject{{"operation","namespaces"}} :
            QJsonObject{{"operation","configs"},{"pageSize",1}}, {1000,4*1024*1024,65536},cancel);
        if (check.cancelled) throw Interrupted{};
        if (!check.error.isEmpty()) fail(check.error);
        return version;
    }

    CatalogResult vectorCatalog(const CatalogNode& parent, const Cancellation& cancel) {
        CatalogResult out;
        if (parent.kind == "vectorCollection") {
            QVector<QPair<const char*,const char*>> groups{{"vectorFields","字段"},{"vectorIndexes","索引"}};
            if (info_.kind == K::Milvus) groups.append(QPair<const char*,const char*>{"vectorPartitions","分区"});
            if (info_.kind == K::Weaviate && parent.tableProperties.value("vectorTenants").toBool())
                groups.append(QPair<const char*,const char*>{"vectorTenants","租户"});
            if (info_.kind == K::Weaviate && parent.tableProperties.value("vectorPropertyIndexes").toBool())
                groups.append(QPair<const char*,const char*>{"vectorPropertyIndexes","属性索引"});
            for (const auto& group : groups) {
                auto node = parent;
                node.kind = QString::fromLatin1(group.first);
                node.name = QString::fromUtf8(group.second);
                node.expandable = true;
                out.nodes << node;
            }
            return out;
        }
        QString childKind;
        if (parent.kind == "vectorDatabases") childKind = "vectorDatabase";
        else if (parent.kind == "vectorDatabase" || parent.kind == "vectorCollections") childKind = "vectorCollection";
        else if (parent.kind == "vectorFields") childKind = "vectorField";
        else if (parent.kind == "vectorIndexes") childKind = "vectorIndex";
        else if (parent.kind == "vectorPropertyIndexes") childKind = "vectorPropertyIndex";
        else if (parent.kind == "vectorPartitions") childKind = "vectorPartition";
        else if (parent.kind == "vectorTenants") childKind = "vectorTenant";
        else if (parent.kind == "vectorAliases") childKind = "vectorAlias";
        else return out;
        const auto result = execute(vectorServiceCommandText(vectorServiceCommand(info_.kind, parent)),
                                    {10000, 12 * 1024 * 1024, 65536}, cancel);
        out.error = result.error;
        out.cancelled = result.cancelled;
        out.truncated = result.truncated || result.cellTruncated;
        if (result.cellTruncated || result.cancelled || !result.error.isEmpty()) return out;
        for (const auto& row : result.rows) {
            auto node = parent;
            node.kind = childKind;
            node.name = row.value(0).toString();
            if (node.name.isEmpty()) continue;
            node.expandable = childKind == "vectorDatabase" || childKind == "vectorCollection";
            if (childKind == "vectorDatabase") node.database = node.name;
            else if (childKind == "vectorCollection") node.object = node.name;
            else if (childKind == "vectorAlias") node.object = row.value(1).toString();
            else node.key = node.name;
            if (info_.kind == K::ChromaDb && (childKind == "vectorDatabase" || childKind == "vectorCollection")) {
                node.key = row.value(result.columns.indexOf("id")).toString();
                if (childKind == "vectorDatabase") {
                    const auto tenant = row.value(result.columns.indexOf("tenant")).toString();
                    node.database = (tenant.isEmpty() ? vectorProfileNamespace(profile_).section('/',0,0) : tenant) +
                                    '/' + node.name;
                } else {
                    node.tableProperties["vectorCollectionId"] = node.key;
                    node.comment = row.value(result.columns.indexOf("description")).toString();
                }
            }
            if (childKind == "vectorCollection" && info_.kind == K::Weaviate) {
                node.comment = row.value(result.columns.indexOf("description")).toString();
                node.tableProperties["vectorTenants"] = row.value(result.columns.indexOf("multiTenant")).toBool();
                node.tableProperties["vectorAliasesEnabled"] = QVersionNumber::fromString(version_) >= QVersionNumber(1,32);
                node.tableProperties["vectorPropertyIndexes"] = QVersionNumber::fromString(version_) >= QVersionNumber(1,41);
            }
            if (childKind == "vectorTenant") node.detail = row.value(result.columns.indexOf("activityStatus")).toString();
            if (childKind == "vectorField") {
                node.detail = row.value(result.columns.indexOf("type")).toString();
                const int description = result.columns.indexOf("description");
                if (description >= 0) node.comment = row.value(description).toString();
            }
            out.nodes << node;
        }
        return out;
    }

    QJsonObject searchApiObject(const QByteArray& method, const QByteArray& path, const Cancellation& cancel,
                                const std::optional<QJsonObject>& body = {}, int deadlineMs = 0) {
        auto headers=headers_;
        headers << qMakePair(QByteArray("Cache-Control"),QByteArray("no-store"));
        if (body) headers << qMakePair(QByteArray("Content-Type"),QByteArray("application/json"));
        const auto response=transport_.request(method,path,body ? QJsonDocument(*body).toJson(QJsonDocument::Compact) : QByteArray{},
                                               headers,cancel,deadlineMs>0 ? qMin(timeout_,deadlineMs) : timeout_);
        if (response.cancelled || cancel->load()) throw Interrupted{};
        const auto document=QJsonDocument::fromJson(response.body);
        if (response.status<200 || response.status>=300) {
            const auto error=document.object().value("error").toObject().value("msg").toString();
            const auto message=document.object().value("message").toString(error);
            fail(message.isEmpty() ? QString("%1 返回 HTTP %2。").arg(info_.name).arg(response.status) : message);
        }
        if (!document.isObject()) fail(QString(info_.name)+" 返回无效的 JSON 响应。");
        return document.object();
    }

    static QString documentText(native::Collector &out, const QJsonObject &value) {
        auto text = QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Compact));
        const auto maxCharacters = out.limits.maxCellBytes / int(sizeof(QChar));
        if (text.size() > maxCharacters) {
            text.truncate(maxCharacters);
            out.result.cellTruncated = true;
        }
        return text;
    }

    static bool addDocument(native::Collector &out, QVariant id, const QJsonObject &value) {
        return out.add({std::move(id), documentText(out, value)});
    }

    static QByteArray resourceId(const QString &name) {
        if (name.isEmpty() || name == "." || name == ".." || name.toUtf8().size() > 255 ||
            name.contains('/') || name.contains('\\') || name.contains(QChar(0)))
            fail("资源名称无效");
        return QUrl::toPercentEncoding(name);
    }

    void pulsarOperation(const QJsonObject& request,native::Collector& out,const Cancellation& cancel) {
        using O=PulsarCommand::Operation;
        const auto command=parsePulsarCommand(profile_,request);
        const auto partitionResult=[&] {
            const auto metadata=readJson(command.httpPath,cancel);
            const auto count=metadata.object().value("partitions").toInt(-1);
            if (count<0 || count>100000) fail("Pulsar 分区元数据无效。");
            return count;
        };
        if (command.operation==O::Read || command.operation==O::Publish) {
            if (!pulsarMessageTransportAvailable()) fail("此安装包缺少 Qt WebSockets。");
            // Confirm an existing topic before opening the data connection. The
            // Pulsar service can create missing topics automatically.
            const auto base=command.httpPath.left(command.httpPath.lastIndexOf('/'));
            const auto namespacePath=base.left(base.lastIndexOf('/'));
            const auto baseTopic=command.partition ? command.topic.left(command.topic.lastIndexOf("-partition-")) : command.topic;
            const auto topics=readJson(namespacePath,cancel);
            const auto partitioned=readJson(namespacePath+"/partitioned",cancel);
            if (!topics.isArray() || !partitioned.isArray()) fail("Pulsar Topic 目录响应无效。");
            const auto names=topics.array();
            const auto bases=partitioned.array();
            if (command.partition && bases.contains(baseTopic)) {
                if (*command.partition>=partitionResult())
                    fail("Pulsar 目标分区不存在，请刷新目录。");
            } else if (!names.contains(command.topic) && !bases.contains(command.topic)) {
                fail("Pulsar Topic 不存在，请刷新目录。");
            }
            out.result=native::pulsarExchange(transport_,headers_,command,out.limits,timeout_,cancel,preview_);
            return;
        }
        if (command.operation==O::Partitions) {
            out.result.columns=QStringList{"分区","Topic"};
            const int count=partitionResult();
            for (int index=0;index<count && !cancel->load();++index)
                if (!out.add({index,command.topic+"-partition-"+QString::number(index)})) break;
            return;
        }
        if (command.operation==O::Stats || command.operation==O::Subscriptions) {
            const auto base=command.httpPath.left(command.httpPath.lastIndexOf('/'));
            int partitions=0;
            if (!command.partition) {
                const auto metadata=readJson(base+"/partitions",cancel);
                partitions=metadata.object().value("partitions").toInt(-1);
                if (partitions<0) fail("Pulsar 未返回分区元数据。");
            }
            const auto stats=readJson(base+(partitions ? "/partitioned-stats?perPartition=false" : "/stats"),cancel);
            if (!stats.isObject()) fail("Pulsar 未返回 Topic 统计。");
            const auto subscriptions=stats.object().value("subscriptions").toObject();
            if (command.operation==O::Stats) {
                out.result.columns=QStringList{"Topic","分区数","生产速率","消费速率","订阅数","统计"};
                const auto info=stats.object();
                out.add({command.topic,partitions,info.value("msgRateIn").toVariant(),info.value("msgRateOut").toVariant(),
                    subscriptions.size(),documentText(out,info)});
            } else {
                out.result.columns=QStringList{"订阅","类型","积压消息","消费者","未确认消息"};
                if (!command.subscription.isEmpty() && !subscriptions.contains(command.subscription))
                    fail("Pulsar 订阅不存在，请刷新目录。");
                for (auto it=subscriptions.constBegin();it!=subscriptions.constEnd() && !cancel->load();++it) {
                    if (!command.subscription.isEmpty() && it.key()!=command.subscription) continue;
                    const auto info=it.value().toObject();
                    const auto backlog=jsonInteger(info.value("msgBacklog"),-1);
                    if (!out.add({it.key(),info.value("type").toString(),backlog<0?QVariant{}:QVariant::fromValue(backlog),
                        info.value("consumers").toArray().size(),info.value("unackedMessages").toVariant()})) break;
                }
            }
            return;
        }
        const auto list=readJson(command.httpPath,cancel);
        if (!list.isArray()) fail("Pulsar 未返回对象列表。");
        auto values=list.array();
        QSet<QString> partitionedTopics;
        if (command.operation==O::Topics) {
            const auto partitioned=readJson(command.httpPath+"/partitioned",cancel);
            if (!partitioned.isArray()) fail("Pulsar 未返回分区 Topic 列表。");
            for (const auto& partitionedTopic:partitioned.array()) {
                values.append(partitionedTopic);
                partitionedTopics.insert(partitionedTopic.toString());
            }
        }
        out.result.columns=QStringList{command.operation==O::Tenants?"Tenant":
            command.operation==O::Namespaces?"Namespace":"Topic"};
        QSet<QString> unique;
        for (const auto& value:values) {
            if (cancel->load()) return;
            const auto name=value.toString();
            if (name.isEmpty() || name.size()>4096 || name.size()>out.limits.maxCellBytes/2) {
                out.result.truncated=true;
                continue;
            }
            if (command.operation==O::Namespaces &&
                (!name.startsWith(command.tenant+"/") || name.count('/')!=1)) continue;
            if (command.operation==O::Topics) {
                const auto prefix=command.domain+"://"+command.tenant+"/"+command.nameSpace+"/";
                if (!name.startsWith(prefix)) continue;
                static const QRegularExpression partition(R"(-partition-[0-9]+\z)");
                const auto match=partition.match(name);
                if (match.hasMatch() && partitionedTopics.contains(name.left(match.capturedStart()))) continue;
            }
            if (unique.contains(name)) continue;
            unique.insert(name);
            if (!out.add({name})) break;
        }
    }

    CatalogResult pulsarCatalog(const CatalogNode& parent,const Cancellation& cancel) {
        CatalogResult out;
        const auto child=[&](QString kind,QString title,QString key={}) {
            auto node=parent;
            node.kind=std::move(kind);
            node.name=std::move(title);
            node.key=std::move(key);
            node.detail.clear();
            node.expandable=true;
            return node;
        };
        if (parent.kind=="pulsarNamespace") {
            out.nodes<<child("pulsarTopics","持久 Topic","persistent")
                     <<child("pulsarTopics","非持久 Topic","non-persistent");
            return out;
        }
        if (parent.kind=="pulsarTopic") {
            out.nodes<<child("pulsarPartitions","分区")<<child("pulsarSubscriptions","订阅");
            return out;
        }
        if (!QStringList{"pulsarTenants","pulsarTenant","pulsarTopics","pulsarPartitions","pulsarSubscriptions"}.contains(parent.kind))
            return out;
        const auto result=execute(pulsarPreviewSql(parent),{2000,8*1024*1024,8192},cancel);
        out.cancelled=result.cancelled;
        out.error=result.error;
        out.truncated=result.truncated || result.cellTruncated;
        if (out.cancelled || !out.error.isEmpty()) return out;
        for (const auto& row:result.rows) {
            const auto title=row.value(0).toString();
            if (parent.kind=="pulsarTenants") {
                auto node=child("pulsarTenant",title);
                node.database=node.object=title;
                out.nodes<<node;
            } else if (parent.kind=="pulsarTenant") {
                auto node=child("pulsarNamespace",title.section('/',1,1));
                node.schema=node.name;
                out.nodes<<node;
            } else if (parent.kind=="pulsarTopics") {
                const auto prefix=parent.key+"://"+parent.database+"/"+parent.schema+"/";
                auto node=child("pulsarTopic",title.mid(prefix.size()));
                node.object=title;
                out.nodes<<node;
            } else if (parent.kind=="pulsarPartitions") {
                auto node=child("pulsarPartition","分区 "+title,title);
                node.object=row.value(1).toString();
                node.expandable=false;
                out.nodes<<node;
            } else {
                auto node=child("pulsarSubscription",title,title);
                node.detail=row.value(2).isNull()?QString{}:"积压 "+row.value(2).toString();
                node.expandable=false;
                out.nodes<<node;
            }
        }
        return out;
    }

    QList<QPair<QString,QString>> messageGroups() const {
        switch (info_.kind) {
        case K::Sqs: return {{"queues","队列"}};
        case K::Artemis: return {{"queues","队列"},{"addresses","地址"}};
        case K::ServiceBus: return {{"queues","队列"},{"topics","主题"}};
        case K::PubSub: return {{"topics","主题"},{"subscriptions","订阅"}};
        default: return {};
        }
    }

    QJsonValue artemisRequest(const QJsonObject& request,const Cancellation& cancel,
                               QueryResult* delivery=nullptr) {
        auto headers=headers_;
        headers<<qMakePair(QByteArray("Content-Type"),QByteArray("application/json"));
        auto body=QJsonDocument(request).toJson(QJsonDocument::Compact);
        native::HttpResponse response;
        try {
            response=transport_.request("POST","/console/jolokia",body,headers,cancel,timeout_);
        } catch (...) {
            if (!delivery) throw;
            body.fill(char(0));
            delivery->executionUnknown=true;
            delivery->error="Artemis 发布结果未知，请先核对目标。";
            return {};
        }
        if (delivery) body.fill(char(0));
        const auto document=QJsonDocument::fromJson(response.body);
        const auto reply=document.object();
        if (delivery && (response.cancelled || response.status>=500 ||
            (response.status==200 && reply.value("status").toInt()!=200 &&
             reply.value("status").toInt()!=401 && reply.value("status").toInt()!=403))) {
            delivery->executionUnknown=true;
            delivery->error="Artemis 发布结果未知，请先核对目标。";
            return {};
        }
        if (response.cancelled) throw Interrupted{};
        if (response.status!=200 || reply.value("status").toInt()!=200 || !reply.contains("value")) {
            const auto status=response.status!=200?response.status:reply.value("status").toInt();
            fail(QString("Artemis Jolokia 请求失败（%1），请检查资源和操作权限。").arg(status));
        }
        return reply.value("value");
    }

    QJsonValue artemisExec(const QString& mbean,const QString& method,const QJsonArray& args,
                           const Cancellation& cancel,QueryResult* delivery=nullptr) {
        return artemisRequest({{"type","exec"},{"mbean",mbean},{"operation",method},{"arguments",args}},cancel,delivery);
    }

    QJsonObject artemisList(bool queues,const QString& name,int page,int count,const Cancellation& cancel) {
        // Artemis accepts a blank string for an unfiltered list. A JSON object requires all filter keys.
        const QJsonObject filter{{"field","name"},{"operation","EQUALS"},{"value",name}};
        const auto options=name.isEmpty()?QStringLiteral(""):
            QString::fromUtf8(QJsonDocument(filter).toJson(QJsonDocument::Compact));
        const QString method=queues?"listQueues(java.lang.String,int,int)":"listAddresses(java.lang.String,int,int)";
        const auto response=artemisExec(artemisBrokerMBean(profile_.database),method,{options,page,count},cancel);
        const auto data=QJsonDocument::fromJson(response.toString().toUtf8()).object();
        if (!data.value("data").isArray()) fail("Artemis 目录响应格式无效。");
        return data;
    }

    void artemisOperation(const QJsonObject& input,native::Collector& out,const Cancellation& cancel) {
        using O=ArtemisCommand::Operation;
        const auto command=parseArtemisCommand(profile_.readOnly,input,out.limits);
        const auto operation=command.operation;
        auto& result=out.result;
        const bool addressTarget=operation==O::Addresses || operation==O::Subscribe ||
            (operation==O::Publish && command.target=="address");
        const bool list=operation==O::Queues || operation==O::Addresses;
        const auto resource=operation==O::Subscribe?command.address:command.resource;
        const auto page=artemisList(!addressTarget,resource,command.page,list?command.count:2,cancel);
        const auto records=page.value("data").toArray();
        const auto clip=[&](const QString& value) {
            const auto count=qMax(1,out.limits.maxCellBytes/int(sizeof(QChar)));
            result.cellTruncated|=value.size()>count;
            return value.left(count);
        };
        if (list) {
            result.columns=QStringList{"资源","信息","下一页"};
            const auto next=jsonInteger(page.value("count"))>qint64(command.page)*command.count;
            for (const auto& entry:records) {
                if (cancel->load()) break;
                const auto record=entry.toObject();
                const auto name=record.value("name").toString();
                if (name.isEmpty() || (!resource.isEmpty() && name!=resource)) continue;
                if (!out.add({clip(name),documentText(out,record),next?QString::number(command.page+1):QString{}})) break;
            }
            result.truncated|=next;
            return;
        }
        const auto record=records.isEmpty()?QJsonObject{}:records.first().toObject();
        if (records.size()!=1 || record.value("name").toString()!=resource)
            fail("找不到唯一匹配的 Artemis 目标，请刷新目录。");
        const auto address=addressTarget?resource:record.value("address").toString();
        const auto mbean=addressTarget?artemisAddressMBean(profile_.database,address):
            artemisQueueMBean(profile_.database,address,record.value("routingType").toString(),resource);
        if (operation==O::Subscribe) {
            const auto routes=artemisRequest({{"type","read"},{"mbean",mbean},{"attribute","RoutingTypes"}},cancel).toArray();
            if (routes.size()!=1 || routes.first().toString().compare("MULTICAST",Qt::CaseInsensitive)!=0)
                fail("临时订阅仅适用于只允许 MULTICAST 的现有地址。");
            // Refuse an exact queue-name conflict before subscribing by address.
            if (!artemisList(true,resource,1,2,cancel).value("data").toArray().isEmpty())
                fail("此地址与已有队列同名，请选择单独的组播地址。");
            result=native::artemisSubscribe(transport_,profile_,command,out.limits,qMin(timeout_,15000),cancel);
            return;
        }
        if (operation==O::Publish) {
            if (address.contains("::") || resource.contains("::")) fail("目标名称包含保留的 FQQN 分隔符。");
            if (cancel->load()) throw Interrupted{};
            const auto reply=artemisExec(mbean,"sendMessage(java.util.Map,int,java.lang.String,boolean,java.lang.String,java.lang.String,boolean)",
                {QJsonObject{},command.binary?4:3,command.body,command.durable,profile_.user,profile_.password,true},
                cancel,&result);
            if (result.executionUnknown) return;
            const auto id=reply.toString();
            if (id.isEmpty()) {
                result.executionUnknown=true;
                result.error="Artemis 未返回消息 ID，请先核对发布结果。";
                return;
            }
            result.affectedRows=1;
            result.columns=QStringList{"目标","消息 ID"};
            out.add({clip(resource),clip(id)});
            return;
        }
        if (operation==O::Consumers) {
            const auto data=QJsonDocument::fromJson(artemisExec(mbean,"listConsumersAsJSON",{},cancel).toString().toUtf8());
            if (!data.isArray()) fail("Artemis 消费者列表响应无效。");
            result.columns=QStringList{"消费者","会话","客户端","状态与统计"};
            for (const auto& value:data.array()) {
                if (cancel->load()) break;
                const auto record=value.toObject();
                if (!out.add({clip(record.value("consumerID").toVariant().toString()),
                    clip(record.value("sessionID").toVariant().toString()),clip(record.value("clientID").toString()),
                    documentText(out,record)})) break;
            }
            return;
        }
        const auto pageSize=command.count;
        const auto data=artemisExec(mbean,"browse(int,int,java.lang.String)",
            {command.page,pageSize,command.filter},cancel);
        if (!data.isArray()) fail("Artemis 消息列表响应无效。");
        result.columns=QStringList{"消息 ID","用户消息 ID","类型","时间戳","正文","详情"};
        const auto recordsPage=data.toArray();
        for (const auto& entry:recordsPage) {
            if (cancel->load()) break;
            const auto message=entry.toObject();
            const auto body=message.value("text").isString()?message.value("text"):message.value("body");
            const auto text=body.isArray()?QString::fromUtf8(QJsonDocument(body.toArray()).toJson(QJsonDocument::Compact)):
                body.toVariant().toString();
            if (!out.add({message.value("messageID").toVariant().toString(),clip(message.value("userID").toString()),
                message.value("type").toVariant().toString(),message.value("timestamp").toVariant().toString(),
                clip(text),documentText(out,message)})) break;
        }
        result.truncated|=recordsPage.size()>=pageSize;
    }

    QJsonObject sqsRequest(const QByteArray& operation,const QJsonObject& request,int wait,const Cancellation& cancel,
                           QueryResult* effect=nullptr) {
        const auto body=QJsonDocument(request).toJson(QJsonDocument::Compact);
        const auto headers=native::awsJsonHeaders(profile_,body,"sqs","AmazonSQS."+operation);
        native::HttpResponse response;
        try {
            response=transport_.request("POST","/",body,headers,cancel,qMax(timeout_,(wait+3)*1000));
        } catch (...) {
            if (!effect) throw;
            effect->executionUnknown=true;
            effect->error="SQS 请求状态未知，请先核对队列。";
            return {};
        }
        const auto document=QJsonDocument::fromJson(response.body);
        if (effect && (response.status>=500 || response.cancelled || (response.status==200 && !document.isObject()))) {
            effect->executionUnknown=true;
            effect->error="SQS 请求状态未知，请先核对队列。";
            return {};
        }
        if (response.cancelled) throw Interrupted{};
        if (response.status!=200 || !document.isObject())
            fail(QString("SQS 请求失败（HTTP %1），请检查队列及 IAM 权限。").arg(response.status));
        return document.object();
    }

    void sqsMessageOperation(const QJsonObject& input,native::Collector& out,const Cancellation& cancel) {
        using O=SqsMessageCommand::Operation;
        const auto operation=parseSqsMessageCommand(profile_,input,out.limits);
        auto& result=out.result;
        const auto url=operation.request.value("QueueUrl");
        const auto attributes=sqsRequest("GetQueueAttributes",{{"QueueUrl",url},{"AttributeNames",QJsonArray{"All"}}},0,cancel)
                                  .value("Attributes").toObject();
        const auto arn=attributes.value("QueueArn").toString();
        const auto name=operation.queue.path().section('/',-1);
        if (arn.isEmpty() || !arn.endsWith(":"+operation.queue.path().section('/',1,1)+":"+name))
            fail("SQS 未确认队列标识。");
        if (cancel->load()) throw Interrupted{};
        const auto clip=[&](const QString& text) {
            const auto limit=qMax(1,out.limits.maxCellBytes/int(sizeof(QChar)));
            result.cellTruncated|=text.size()>limit;
            return text.left(limit);
        };
        if (operation.operation==O::Publish) {
            const auto limits=attributes.value("MaximumMessageSize").toVariant().toInt();
            const auto body=operation.request.value("MessageBody").toString();
            if (limits>0 && body.toUtf8().size()>limits) fail("正文超过队列允许的最大消息大小。");
            if (name.endsWith(".fifo") && !operation.request.contains("MessageDeduplicationId") &&
                attributes.value("ContentBasedDeduplication").toString()!="true")
                fail("该 FIFO 队列需要 deduplicationId。");
            const auto response=sqsRequest("SendMessage",operation.request,0,cancel,&result);
            if (result.executionUnknown) return;
            const auto id=response.value("MessageId").toString();
            const auto md5=QCryptographicHash::hash(body.toUtf8(),QCryptographicHash::Md5).toHex();
            if (id.isEmpty() || response.value("MD5OfMessageBody").toString().toLatin1()!=md5) {
                result.executionUnknown=true;
                result.error="SQS 未返回可验证的发布确认，请核对目标队列。";
                return;
            }
            result.affectedRows=1;
            result.columns=QStringList{"队列","消息 ID","序号","正文 MD5"};
            out.add({clip(name),clip(id),clip(response.value("SequenceNumber").toString()),QString::fromLatin1(md5)});
            return;
        }
        // ReceiveMessage increments receive counts even with zero visibility.
        // Disallow a source queue with a redrive policy to avoid advancing it
        // towards an automated dead-letter transfer.
        if (!attributes.value("RedrivePolicy").toString().isEmpty())
            fail("队列启用了死信转移策略，预览会增加接收次数，可能触发转移。请使用专用检查队列。");
        const auto response=sqsRequest("ReceiveMessage",operation.request,operation.wait,cancel,&result);
        if (result.executionUnknown) return;
        const auto messages=response.value("Messages");
        if (!messages.isUndefined() && !messages.isArray()) fail("SQS 返回的消息列表格式无效。");
        result.columns=QStringList{"消息 ID","序号","消息组","接收次数","发送时间","正文","消息属性"};
        const auto rows=messages.toArray();
        for (const auto& entry:rows) {
            if (cancel->load()) break;
            const auto message=entry.toObject(), system=message.value("Attributes").toObject();
            const auto id=message.value("MessageId").toString();
            if (id.isEmpty()) fail("SQS 响应缺少消息 ID。");
            if (!operation.messageId.isEmpty() && id!=operation.messageId) continue;
            if (!out.add({clip(id),clip(system.value("SequenceNumber").toString()),clip(system.value("MessageGroupId").toString()),
                system.value("ApproximateReceiveCount").toString(),system.value("SentTimestamp").toString(),
                clip(message.value("Body").toString()),documentText(out,message.value("MessageAttributes").toObject())})) break;
        }
        result.truncated|=rows.size()>=operation.request.value("MaxNumberOfMessages").toInt();
    }

    QJsonObject pubSubRequest(const QByteArray& method,const QByteArray& path,const QJsonObject& request,int timeout,
                              const Cancellation& cancel,QueryResult* effect=nullptr) {
        auto headers=headers_;
        headers<<qMakePair(QByteArray("Content-Type"),QByteArray("application/json"));
        const auto body=method=="GET" || method=="DELETE"?QByteArray{}:QJsonDocument(request).toJson(QJsonDocument::Compact);
        native::HttpResponse response;
        try {
            response=transport_.request(method,path,body,headers,cancel,timeout);
        } catch (...) {
            if (!effect) throw;
            effect->executionUnknown=true;
            effect->error="Pub/Sub 请求状态未知，请先核对。";
            return {};
        }
        const auto document=QJsonDocument::fromJson(response.body);
        if (effect && (response.cancelled || response.status>=500 ||
            (response.status==200 && !document.isObject()))) {
            effect->executionUnknown=true;
            effect->error="Pub/Sub 请求状态未知，请先核对。";
            return {};
        }
        if (response.cancelled) throw Interrupted{};
        if (method=="DELETE" && (response.status==404 || response.status==204)) return {};
        if (response.status!=200 || !document.isObject())
            fail(QString("Pub/Sub 请求失败（HTTP %1），请检查资源与 IAM 权限。").arg(response.status));
        return document.object();
    }

    void pubSubOperation(const QJsonObject& input,native::Collector& out,const Cancellation& cancel) {
        using O=PubSubCommand::Operation;
        const auto operation=parsePubSubCommand(profile_,input,out.limits);
        auto& result=out.result;
        const auto target=QString::fromUtf8(QByteArray::fromPercentEncoding(operation.path.mid(4)));
        const auto clip=[&](const QString& value) {
            const auto limit=qMax(1,out.limits.maxCellBytes/int(sizeof(QChar)));
            result.cellTruncated|=value.size()>limit;
            return value.left(limit);
        };
        if (operation.operation==O::Publish) {
            const auto reply=pubSubRequest("POST",operation.path+":publish",operation.body,timeout_,cancel,&result);
            if (result.executionUnknown) return;
            const auto ids=reply.value("messageIds").toArray();
            if (ids.size()!=1 || ids.first().toString().isEmpty()) {
                result.executionUnknown=true;
                result.error="Pub/Sub 未返回消息 ID，请核对发布结果。";
                return;
            }
            result.affectedRows=1;
            result.columns=QStringList{"Topic","消息 ID"};
            out.add({clip(target),clip(ids.first().toString())});
            return;
        }
        auto subscription=operation.path;
        QString temporary;
        QString cleanupWarning;
        const auto cleanup=[&] {
            if (temporary.isEmpty()) return;
            // Remove only a subscription we confirmed creating with our unique label.
            try {
                const auto cleanupCancel=cancellation();
                const auto config=pubSubRequest("GET",subscription,{},qMin(timeout_,5000),cleanupCancel);
                if (config.value("name").toString()!=temporary ||
                    config.value("labels").toObject().value("quesail-preview").toString()!=temporary.section("quesail-preview-",-1))
                    fail("订阅标识已变化。");
                pubSubRequest("DELETE",subscription,{},qMin(timeout_,5000),cleanupCancel);
            } catch (...) {
                cleanupWarning="临时订阅未确认清除，将按配置自动过期。"+temporary;
            }
        };
        if (operation.ephemeral) {
            if (pubSubRequest("GET",operation.path,{},timeout_,cancel).value("name").toString()!=target)
                fail("Pub/Sub 未确认现有 Topic。");
            const auto label=QUuid::createUuid().toString(QUuid::Id128);
            const auto name="quesail-preview-"+label;
            subscription=pubSubResourcePath(profile_,name,false);
            const QJsonObject body{{"topic",target},{"ackDeadlineSeconds",10},{"messageRetentionDuration","600s"},
                {"expirationPolicy",QJsonObject{{"ttl","86400s"}}},
                {"labels",QJsonObject{{"quesail-preview",label}}}};
            const auto created=pubSubRequest("PUT",subscription,body,timeout_,cancel,&result);
            temporary=QString::fromUtf8(subscription.mid(4));
            if (result.executionUnknown) {
                result.error+=" 可能创建了临时订阅 "+temporary+"，它将在一天不活动后过期。";
                return;
            }
            if (created.value("name").toString()!=temporary || created.value("topic").toString()!=target ||
                created.value("labels").toObject().value("quesail-preview")!=label) {
                result.executionUnknown=true;
                result.error="临时订阅未确认，请核对 "+temporary+"。";
                return;
            }
        } else {
            const auto config=pubSubRequest("GET",subscription,{},timeout_,cancel);
            if (config.value("name").toString()!=target || config.value("detached").toBool() ||
                !config.value("pushConfig").toObject().value("pushEndpoint").toString().isEmpty() ||
                !config.value("bigqueryConfig").toObject().isEmpty() ||
                !config.value("cloudStorageConfig").toObject().isEmpty() ||
                !config.value("bigtableConfig").toObject().isEmpty())
                fail("请选择现有的 Pull 订阅。");
            if (!config.value("deadLetterPolicy").toObject().isEmpty() || config.value("enableMessageOrdering").toBool())
                fail("已启用死信或消息排序的订阅请通过 Topic 的独立临时订阅检查。");
        }

        result.columns=QStringList{"消息 ID","排序键","发布时间","投递次数","消息体","属性"};
        QJsonObject reply;
        if (!cancel->load())
            reply=pubSubRequest("POST",subscription+":pull",operation.body,(operation.seconds+1)*1000,cancel,&result);
        cleanup();
        if (!cleanupWarning.isEmpty()) result.error+=cleanupWarning;
        if (result.executionUnknown || cancel->load()) {
            result.cancelled=cancel->load() && result.error.isEmpty();
            return;
        }
        const auto values=reply.value("receivedMessages").toArray();
        for (const auto& value:values) {
            if (cancel->load()) break;
            const auto row=value.toObject(), message=row.value("message").toObject();
            const auto id=message.value("messageId").toString(), key=message.value("orderingKey").toString();
            if (id.isEmpty()) fail("Pub/Sub 响应缺少消息 ID。");
            if ((!operation.filterId.isEmpty() && operation.filterId!=id) ||
                (!operation.orderingKey.isEmpty() && operation.orderingKey!=key)) continue;
            const auto encoded=message.value("data");
            const auto bytes=QByteArray::fromBase64Encoding(encoded.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
            if ((!encoded.isUndefined() && !encoded.isString()) || !bytes) fail("Pub/Sub 消息体编码无效。");
            const auto size=qMin<qsizetype>(bytes.decoded.size(),out.limits.maxCellBytes);
            result.cellTruncated|=size<bytes.decoded.size();
            if (!out.add({clip(id),clip(key),clip(message.value("publishTime").toString()),
                row.value("deliveryAttempt").toInt(),bytes.decoded.left(size),
                documentText(out,message.value("attributes").toObject())})) break;
        }
        result.truncated|=values.size()>=operation.count;
    }

    void salesforceOperation(const QString& script,const QJsonObject& request,native::Collector& out,const Cancellation& cancel) {
        auto& result=out.result;
        const auto api=salesforceApiPath(version_);
        if (script.toUtf8().size()>16*1024) fail("Salesforce 命令超过长度上限。");
        const auto op=request.value("operation").toString();
        if (!request.isEmpty() && op.isEmpty()) fail("Salesforce JSON 命令需要 operation。");
        const auto read=[&](const QByteArray& path) {
            const auto response=transport_.request("GET",path,{},headers_,cancel,timeout_);
            if (response.cancelled) throw Interrupted{};
            const auto doc=QJsonDocument::fromJson(response.body);
            if (response.status!=200) {
                const auto errors=doc.array();
                const auto error=errors.isEmpty()?doc.object():errors.first().toObject();
                const auto message=error.value("message").toString().simplified().left(1024);
                const auto code=error.value("errorCode").toString().left(128);
                fail(QString("Salesforce HTTP %1").arg(response.status)+
                    (code.isEmpty()?QString{}:" · "+code)+(message.isEmpty()?QString{}:" · "+message));
            }
            if (!doc.isObject()) fail("Salesforce 未返回有效 JSON 对象。");
            return doc.object();
        };
        if (request.contains("tooling") && !request.value("tooling").isBool()) fail("tooling 须为布尔值。");
        const bool tooling=request.value("tooling").toBool();
        const auto appendObject=[&](const QJsonObject& entry) {
            auto attributes=entry;
            attributes.remove("attributes");
            const auto name=attributes.value("name").toString();
            return out.add({name,attributes.value("label").toString(),documentText(out,attributes)});
        };
        if (op=="objects" || op=="describe") {
            QJsonArray entries;
            result.columns=QStringList{"API 名称","标签","属性"};
            if (op=="objects") {
                const auto document=read(api+(tooling?"/tooling/sobjects/":"/sobjects/"));
                if (!document.value("sobjects").isArray()) fail("Salesforce 未返回对象目录。");
                entries=document.value("sobjects").toArray();
            } else {
                const auto object=request.value("object").toString();
                const auto document=read(salesforceDescribePath(api,object,tooling));
                if (document.value("name").toString()!=object || !document.value("fields").isArray())
                    fail("Salesforce 未确认对象及字段。");
                const auto field=request.value("field").toString();
                auto summary=document;
                summary.remove("fields");
                summary.remove("childRelationships");
                if (field.isEmpty()) entries.append(summary);
                for (const auto& item:document.value("fields").toArray())
                    if (field.isEmpty() || item.toObject().value("name").toString()==field) entries.append(item);
                if (entries.isEmpty()) fail("找不到指定字段。");
            }
            for (const auto& item:entries)
                if (cancel->load() || !appendObject(item.toObject())) break;
            return;
        }

        if (!op.isEmpty() && op!="query" && op!="queryAll" && op!="queryMore")
            fail("Salesforce 支持 SOQL SELECT 或对象浏览命令。");
        auto path=op=="queryMore"?salesforceNextPath(api,request.value("locator").toString(),tooling):
            salesforceQueryPath(api,op.isEmpty()?script:request.value("soql").toString(),tooling,op=="queryAll");
        QSet<QByteArray> visited;
        const int pageLimit=50;
        for (int page=0;page<pageLimit && !cancel->load();++page) {
            if (visited.contains(path)) fail("Salesforce 返回了重复查询页。");
            visited.insert(path);
            const auto reply=read(path);
            if (!reply.value("records").isArray() || !reply.value("done").isBool()) fail("Salesforce 查询结果格式无效。");
            const auto records=reply.value("records").toArray();
            if (result.columns.isEmpty() && !records.isEmpty()) {
                for (const auto& row:records) {
                    const auto fields=row.toObject().keys();
                    for (const auto& field:fields) {
                        if (field=="attributes" || result.columns.contains(field)) continue;
                        if (result.columns.size()>=512) fail("Salesforce 查询字段超过 512 列。");
                        result.columns<<field;
                    }
                }
            }
            for (const auto& row:records) {
                if (cancel->load()) break;
                if (!row.isObject()) fail("Salesforce 返回了无效记录。");
                const auto record=row.toObject();
                for (auto field=record.constBegin();field!=record.constEnd();++field)
                    if (field.key()!="attributes" && !result.columns.contains(field.key()))
                        fail("Salesforce 查询结果在分页时改变了字段，请缩小查询范围或显式选择字段。");
                QVector<QVariant> cells;
                cells.reserve(result.columns.size());
                for (const auto& name:result.columns) {
                    const auto value=record.value(name);
                    if (value.isNull() || value.isUndefined()) cells<<QVariant{};
                    else if (value.isDouble() || value.isBool()) cells<<value.toVariant();
                    else {
                        auto bytes=value.isObject()?QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact):
                            value.isArray()?QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact):value.toString().toUtf8();
                        if (bytes.size()>out.limits.maxCellBytes) {
                            bytes.truncate(out.limits.maxCellBytes);
                            result.cellTruncated=true;
                        }
                        cells<<QString::fromUtf8(bytes);
                    }
                }
                if (!out.add(std::move(cells))) break;
            }
            if (reply.value("done").toBool()) break;
            if (result.truncated || result.rows.size()>=out.limits.maxRows || page+1==pageLimit) {
                result.truncated=true;
                break;
            }
            path=salesforceNextPath(api,reply.value("nextRecordsUrl").toString(),tooling);
        }
        if (result.columns.isEmpty()) result.columns=QStringList{"记录"};
    }

    CatalogResult salesforceCatalog(const CatalogNode& parent,const Cancellation& cancel) {
        CatalogResult out;
        if (cancel->load()) { out.cancelled=true; return out; }
        if (parent.kind=="connection") {
            auto node=parent;
            node.kind="salesforceObjects";
            node.name="Salesforce 对象";
            node.expandable=true;
            out.nodes<<node;
            return out;
        }
        const bool root=parent.kind=="salesforceObjects";
        if (!root && parent.kind!="salesforceObject") return out;
        try {
            const auto api=salesforceApiPath(version_);
            const auto target=root?api+"/sobjects/":salesforceDescribePath(api,parent.object);
            const auto response=readJson(target,cancel).object();
            if (!root && response.value("name")!=parent.object) fail("Salesforce 未确认指定对象。");
            const auto array=response.value(root?"sobjects":"fields");
            if (!array.isArray()) fail("Salesforce 目录格式无效。");
            for (const auto& entry:array.toArray()) {
                if (cancel->load()) break;
                if (out.nodes.size()>=5000) { out.truncated=true; break; }
                const auto object=entry.toObject();
                const auto name=object.value("name").toString();
                if (name.isEmpty() || name.size()>255) continue;
                auto node=parent;
                node.kind=root?"salesforceObject":"salesforceField";
                if (root) {
                    node.object=name;
                    node.tableProperties["queryable"]=object.value("queryable").toBool();
                }
                node.name=name;
                node.detail=object.value(root?"label":"type").toString().left(256);
                node.expandable=root;
                out.nodes<<std::move(node);
            }
        } catch (const Interrupted&) {
            out.cancelled=true;
        } catch (const std::exception& error) {
            out.error=QString::fromUtf8(error.what());
        }
        out.cancelled|=cancel->load();
        return out;
    }

    void messageOperation(const QJsonObject &command, native::Collector &out, const Cancellation &cancel) {
        const auto op = command.value("operation").toString();
        const auto resource = command.value("resource").toString();
        const auto topic = command.value("topic").toString();
        const auto count = qMin(100, out.limits.maxRows);
        const auto token = command.value("pageToken").toString();
        if (token.size() > 4096) fail("分页令牌过长");
        QJsonArray items;
        QString next;
        QString idKey = "name";
        if (info_.kind==K::Sqs) {
            if (op!="queues") {
                sqsMessageOperation(command,out,cancel);
                return;
            }
            if (resource.isEmpty()) {
                QJsonObject request{{"MaxResults",count}};
                if (!token.isEmpty()) request["NextToken"]=token;
                const auto data=sqsRequest("ListQueues",request,0,cancel);
                for (const auto& url:data.value("QueueUrls").toArray())
                    items.append(QJsonObject{{"name",url}});
                next=data.value("NextToken").toString();
            } else {
                const auto url=sqsQueueUrl(profile_,resource).toString(QUrl::FullyEncoded);
                const auto data=sqsRequest("GetQueueAttributes",{{"QueueUrl",url},{"AttributeNames",QJsonArray{"All"}}},0,cancel);
                items.append(QJsonObject{{"name",url},{"attributes",data.value("Attributes")}});
            }
        } else if (info_.kind==K::PubSub) {
            if (op!="topics" && op!="subscriptions") {
                pubSubOperation(command,out,cancel);
                return;
            }
            auto path="/v1/projects/"+resourceId(profile_.database)+"/"+op.toLatin1();
            if (resource.isEmpty()) {
                path+="?pageSize="+QByteArray::number(count);
                if (!token.isEmpty()) path+="&pageToken="+QUrl::toPercentEncoding(token);
                const auto response=readJson(path,cancel).object();
                items=response.value(op).toArray();
                next=response.value("nextPageToken").toString();
            } else items.append(readJson(pubSubResourcePath(profile_,resource,op=="topics"),cancel).object());
        } else if (info_.kind==K::ServiceBus && (op=="peek" || op=="follow" || op=="publish")) {
            const auto request=serviceBusMessageCommand(profile_,command,out.limits);
            const bool topicTarget=request.value("Queue").toString().isEmpty();
            const auto parts=profile_.database.split('/');
            auto path="/subscriptions/"+resourceId(parts.value(0))+"/resourceGroups/"+resourceId(parts.value(1))+
                "/providers/Microsoft.ServiceBus/namespaces/"+resourceId(parts.value(2));
            if (topicTarget) {
                path+="/topics/"+resourceId(request.value("Topic").toString());
                const auto name=request.value("Subscription").toString();
                if (!name.isEmpty()) path+="/subscriptions/"+resourceId(name);
            } else path+="/queues/"+resourceId(request.value("Queue").toString());
            const auto target=readJson(path+"?api-version=2024-01-01",cancel).object();
            const auto name=topicTarget?(request.value("Subscription").toString().isEmpty()?
               request.value("Topic"):request.value("Subscription")):request.value("Queue");
            if (target.value("name")!=name) fail("Azure ARM 未确认指定的 Service Bus 资源。");
            out.result=serviceBusMessageResult(profile_,request,out.limits,cancel);
            return;
        } else if (info_.kind == K::ServiceBus &&
                   (op == "topics" || op == "queues" || (op == "subscriptions" && !topic.isEmpty()))) {
            const auto parts = profile_.database.split('/');
            auto path = "/subscriptions/" + resourceId(parts.value(0)) + "/resourceGroups/" + resourceId(parts.value(1)) +
                "/providers/Microsoft.ServiceBus/namespaces/" + resourceId(parts.value(2));
            if (op == "subscriptions") path += "/topics/" + resourceId(topic) + "/subscriptions";
            else path += "/" + op.toLatin1();
            if (!resource.isEmpty()) path += "/" + resourceId(resource.section('/', -1));
            path += "?api-version=2024-01-01";
            if (resource.isEmpty())
                path += "&$top=" + QByteArray::number(count) + "&$skip=" + QByteArray::number(qMax(0,command.value("offset").toInt()));
            const auto response = readJson(path,cancel).object();
            if (resource.isEmpty()) {
                items = response.value("value").toArray();
                if (!response.value("nextLink").toString().isEmpty())
                    next = QString::number(qint64(qMax(0, command.value("offset").toInt())) + items.size());
            } else items.append(response);
        } else if (info_.kind==K::Artemis) {
            artemisOperation(command,out,cancel);
            return;
        } else fail("此消息工作区支持资源列表和只读信息");
        out.result.columns = QStringList{"资源", "信息", "下一页"};
        for (int i = 0; i < items.size(); ++i) {
            if (i >= count) { out.result.truncated = true; break; }
            const auto entry = items.at(i).toObject();
            if (!out.add({entry.value(idKey).toString(), documentText(out, entry), next.left(out.limits.maxCellBytes / 2)})) break;
        }
        out.result.truncated |= !next.isEmpty();
    }

    void cosmosOperation(const QJsonObject &command, native::Collector &out, const Cancellation &cancel) {
        const auto op = command.value("operation").toString();
        const bool documents = op == "documents";
        QByteArray path = "/dbs", field = "Databases";
        if (op == "containers" || documents) {
            path += "/" + resourceId(command.value("database").toString()) + "/colls";
            field = "DocumentCollections";
        }
        if (documents) {
            path += "/" + resourceId(command.value("container").toString()) + "/docs";
            field = "Documents";
        }
        if (op != "databases" && op != "containers" && !documents)
            fail("支持 info、databases、containers 和 documents");
        const auto token = command.value("continuation").toString().toUtf8();
        if (token.size() > 8192 || token.contains('\r') || token.contains('\n') || token.contains('\0'))
            fail("Cosmos DB continuation token 格式无效");
        auto headers = headers_;
        headers << qMakePair(QByteArray("x-ms-version"), QByteArray("2018-12-31"));
        const auto date = QLocale::c().toString(QDateTime::currentDateTimeUtc(), "ddd, dd MMM yyyy HH:mm:ss 'GMT'").toLatin1();
        headers << qMakePair(QByteArray("x-ms-date"), date);
        headers << qMakePair(QByteArray("x-ms-max-item-count"), QByteArray::number(qMin(200, out.limits.maxRows)));
        if (!token.isEmpty()) headers << qMakePair(QByteArray("x-ms-continuation"), token);
        QByteArray body;
        if (documents) {
            headers << qMakePair(QByteArray("Content-Type"), QByteArray("application/query+json"));
            headers << qMakePair(QByteArray("x-ms-documentdb-isquery"), QByteArray("true"));
            const auto partitionKey = command.value("partitionKey");
            if (partitionKey.isArray())
                headers << qMakePair(QByteArray("x-ms-documentdb-partitionkey"), QJsonDocument(partitionKey.toArray()).toJson(QJsonDocument::Compact));
            else
                headers << qMakePair(QByteArray("x-ms-documentdb-query-enablecrosspartition"), QByteArray("true"));
            body = R"({"query":"SELECT * FROM c","parameters":[]})";
        }
        const auto response = transport_.request(documents ? "POST" : "GET", path, body, headers, cancel, timeout_);
        if (response.cancelled) throw Interrupted{};
        if (response.status == 429) fail("Cosmos DB 请求超过服务配额，请稍候重试");
        if (response.status != 200) fail(QString("Cosmos DB 返回 HTTP %1").arg(response.status));
        const auto items = QJsonDocument::fromJson(response.body).object().value(QString::fromLatin1(field));
        if (!items.isArray()) fail("Cosmos DB 资源响应无效");
        const auto next = QString::fromUtf8(response.header("x-ms-continuation"));
        out.result.columns = QStringList{"ID", "资源", "下一页令牌"};
        for (const auto &item : items.toArray()) {
            const auto entry = item.toObject();
            if (!out.add({entry.value("id").toString(), documentText(out, entry), next.left(out.limits.maxCellBytes / 2)}))
                break;
        }
        out.result.truncated |= !next.isEmpty();
    }

    QueryResult documentOperation(QJsonObject command,QueryLimits limits,const Cancellation& cancel) {
        const auto issue=[&](const QJsonObject& input) {
            const auto request=httpDocumentRequest(profile_,input);
            auto headers=headers_;
            headers.append(QPair<QByteArray,QByteArray>{"Cache-Control","no-store"});
            if (!request.body.isEmpty()) headers.append(QPair<QByteArray,QByteArray>{"Content-Type","application/json"});
            if (info_.kind==K::CosmosDb) {
                headers.append(QPair<QByteArray,QByteArray>{"x-ms-version","2018-12-31"});
                headers.append(QPair<QByteArray,QByteArray>{"x-ms-date",QLocale::c().toString(QDateTime::currentDateTimeUtc(),
                    "ddd, dd MMM yyyy HH:mm:ss 'GMT'").toLatin1()});
            }
            headers+=request.headers;
            const auto response=transport_.request(request.method,request.path,
                request.body.isEmpty()?QByteArray{}:QJsonDocument(request.body).toJson(QJsonDocument::Compact),
                headers,cancel,timeout_);
            if (response.cancelled || cancel->load()) throw Interrupted{};
            return decodeHttpDocumentResult(info_.kind,input,response.status,response.body,limits);
        };
        const auto operation=command.value("operation").toString();
        if (profile_.readOnly && operation!="readDocument") fail("只读连接不能修改文档。");
        if ((info_.kind==K::RavenDb || info_.kind==K::Couchbase) &&
            (operation=="deleteDocument" || operation=="replaceDocument")) {
            auto lookup=command;
            lookup["operation"]="readDocument";
            const auto version=issue(lookup).rows.value(0);
            if (version.value(2).toString()!=command.value("revision").toString())
                fail("文档已变化，请重新读取后编辑。");
            command["original"]=QJsonDocument::fromJson(version.value(1).toString().toUtf8()).object();
        }
        return issue(command);
    }

    void couchDbOperation(const QJsonObject& command,native::Collector& out,const Cancellation& cancel) {
        const auto operation=command.value("operation").toString();
        if (operation=="databases") {
            const auto databases=readJson("/_all_dbs",cancel);
            if (!databases.isArray()) fail("CouchDB 未返回数据库列表。");
            out.result.columns=QStringList{"数据库"};
            for (const auto& entry:databases.array())
                if (entry.isString() && !out.add({entry.toString()})) break;
            return;
        }
        if (operation!="documents") fail("支持 info、databases 和 documents。");
        const auto count=qMin(200,out.limits.maxRows);
        const auto offset=command.value("offset").toInt(-1);
        if (command.contains("offset") && offset<0) fail("分页偏移量不可为负数。");
        const auto records=readJson("/"+resourceId(command.value("database").toString())+
            "/_all_docs?include_docs=true&limit="+QByteArray::number(count+1)+
            "&skip="+QByteArray::number(qMax(0,offset)),cancel).object().value("rows");
        if (!records.isArray()) fail("CouchDB 未返回文档列表。");
        out.result.columns=QStringList{"文档 ID","文档"};
        for (const auto& entry:records.toArray()) {
            if (out.result.rows.size()>=count) {out.result.truncated=true;break;}
            const auto row=entry.toObject();
            if (!addDocument(out,row.value("id").toString(),row.value("doc").toObject())) break;
        }
    }

    void hbaseOperation(const QJsonObject& command,native::Collector& out,const Cancellation& cancel) {
        const auto operation=command.value("operation").toString();
        if (operation=="tables") {
            const auto tables=readJson("/",cancel).object().value("table");
            if (!tables.isArray() && !tables.isUndefined()) fail("HBase REST 未返回表目录。");
            out.result.columns=QStringList{"表"};
            for (const auto& table:tables.toArray())
                if (!out.add({table.toObject().value("name").toString()})) break;
            return;
        }
        const auto table=resourceId(command.value("table").toString());
        if (operation=="schema") {
            const auto schema=readJson("/"+table+"/schema",cancel).object();
            if (schema.value("name").toString().isEmpty()) fail("HBase REST 未返回表定义。");
            out.result.columns=QStringList{"表","结构"};
            addDocument(out,schema.value("name").toString(),schema);
            return;
        }
        if (operation!="rows") fail("支持 info、tables、schema 和 rows。");
        const auto rows=qMin(100,out.limits.maxRows);
        auto path="/"+table+"/*?limit="+QByteArray::number(rows);
        const auto start=command.value("startRow").toString();
        if (!start.isEmpty()) path+="&startrow="+QUrl::toPercentEncoding(start);
        const auto result=readJson(path,cancel).object().value("Row");
        if (!result.isArray() && !result.isUndefined()) fail("HBase REST 返回的行格式无效。");
        out.result.columns=QStringList{"行键（Base64）","单元格（JSON，值为 Base64）"};
        for (const auto& row:result.toArray()) {
            const auto entry=row.toObject();
            if (!addDocument(out,entry.value("key").toString(),entry)) break;
        }
        out.result.truncated|=result.toArray().size()>=rows;
    }

    QJsonObject ravenCollections(const Cancellation &cancel) {
        const auto data = readJson("/databases/" + resourceId(profile_.database) + "/collections/stats", cancel).object();
        if (!data.value("Collections").isObject()) fail("RavenDB 集合目录响应无效");
        return data.value("Collections").toObject();
    }

    void ravenOperation(const QJsonObject &command, native::Collector &out, const Cancellation &cancel) {
        const auto op = command.value("operation").toString();
        if (op == "collections") {
            const auto entries = ravenCollections(cancel);
            out.result.columns = QStringList{"集合", "文档数"};
            for (auto it = entries.constBegin(); it != entries.constEnd(); ++it)
                if (!out.add({it.key(), it.value().toVariant()})) break;
            return;
        }
        if (op != "documents") fail("支持 info、collections 和 documents");
        static const QRegularExpression collectionName("^[A-Za-z0-9_.-]{1,128}$");
        const auto collection = command.value("collection").toString();
        const auto offset = command.value("offset").toInt();
        if (offset < 0 || !collectionName.match(collection).hasMatch()) fail("请选择有效的集合和分页偏移量");
        const auto count = qMin(200, out.limits.maxRows);
        const auto data = readJson("/databases/" + resourceId(profile_.database) + "/queries", cancel,
            QJsonObject{{"Query", "from '" + collection + "' limit " + QString::number(offset) + ", " + QString::number(count + 1)}}).object();
        if (!data.value("Results").isArray()) fail("RavenDB 文档查询响应无效");
        const auto items = data.value("Results").toArray();
        out.result.columns = QStringList{"文档 ID", "文档"};
        for (int i = 0; i < items.size(); ++i) {
            if (i >= count) { out.result.truncated = true; break; }
            const auto entry = items.at(i).toObject();
            if (!addDocument(out, entry.value("@metadata").toObject().value("@id").toString(), entry)) break;
        }
    }

    QByteArray firestoreRoot() const {
        const auto project = profile_.database.section('/', 0, 0);
        auto database = profile_.database.section('/', 1, 1);
        if (database.isEmpty()) database = "(default)";
        return "/v1/projects/" + QUrl::toPercentEncoding(project) + "/databases/" +
               QUrl::toPercentEncoding(database) + "/documents";
    }

    QJsonObject firestoreCollections(int count, const QString &token, const Cancellation &cancel) {
        QJsonObject request{{"pageSize", count}};
        if (!token.isEmpty()) request.insert("pageToken", token);
        const auto doc = readJson(firestoreRoot() + ":listCollectionIds", cancel, request);
        if (!doc.isObject() || doc.object().contains("error")) fail("Firestore 集合目录响应无效");
        return doc.object();
    }

    void firestoreOperation(const QJsonObject &command, native::Collector &out, const Cancellation &cancel) {
        const auto operation = command.value("operation").toString();
        const auto token = command.value("pageToken").toString();
        if (token.size() > 4096) fail("Firestore 分页令牌过长");
        const auto count = qMin(200, out.limits.maxRows);
        QJsonObject response;
        bool collections = operation == "collections";
        if (collections) response = firestoreCollections(count, token, cancel);
        else if (operation == "documents") {
            const auto collection = command.value("collection").toString();
            if (collection.isEmpty() || collection == "." || collection == ".." || collection.contains('/') ||
                collection.contains(QChar(0)) || collection.toUtf8().size() > 1500)
                fail("请输入有效的 Firestore 顶层集合 ID");
            auto endpoint = firestoreRoot() + "/" + QUrl::toPercentEncoding(collection) + "?pageSize=" + QByteArray::number(count);
            if (!token.isEmpty()) endpoint += "&pageToken=" + QUrl::toPercentEncoding(token);
            const auto doc = readJson(endpoint, cancel);
            if (!doc.isObject() || doc.object().contains("error")) fail("Firestore 文档响应无效");
            response = doc.object();
        } else fail("支持 info、collections 和 documents");
        const auto next = response.value("nextPageToken").toString();
        const bool documents = !collections;
        out.result.columns = collections ? QStringList{"集合", "下一页令牌"} : QStringList{"文档", "字段", "下一页令牌"};
        const auto values = response.value(collections ? "collectionIds" : "documents").toArray();
        for (const auto &value : values) {
            const auto document = value.toObject();
            QVector<QVariant> row;
            if (documents) {
                row << document.value("name").toString().section('/', -1);
                row << documentText(out, document.value("fields").toObject());
            } else row << value.toString();
            row << next.left(out.limits.maxCellBytes / 2);
            if (!out.add(std::move(row))) break;
        }
        out.result.truncated |= !next.isEmpty();
    }

    QJsonArray couchbaseRead(const QString &sql, QJsonObject bindings, const Cancellation &cancel) {
        bindings.insert("statement", sql);
        bindings.insert("readonly", true);
        bindings.insert("timeout", QString::number(timeout_) + "ms");
        const auto result = readJson("/query/service", cancel, bindings).object();
        if (result.value("status").toString() != "success" || !result.value("results").isArray())
            fail("Couchbase 查询失败，请检查 SQL++ 服务和目录读取权限");
        return result.value("results").toArray();
    }

    void couchbaseOperation(const QJsonObject &command, native::Collector &out, const Cancellation &cancel) {
        const auto operation = command.value("operation").toString();
        const auto count = qMin(200, out.limits.maxRows);
        const auto offset = command.value("offset").toInt();
        if (offset < 0) fail("分页偏移量不可为负值");
        QJsonObject bindings{{"$limit", count + 1}, {"$offset", offset}};
        const auto bucket = command.value("bucket").toString();
        const auto scope = command.value("scope").toString();
        QString sql;
        if (operation == "buckets") {
            sql = "SELECT name FROM system:buckets ORDER BY name LIMIT $limit OFFSET $offset";
        } else if (operation == "scopes") {
            if (bucket.isEmpty()) fail("请选择 Couchbase bucket");
            bindings.insert("$bucket", bucket);
            sql = "SELECT s.name FROM system:all_scopes AS s WHERE s.`bucket` = $bucket ORDER BY s.name LIMIT $limit OFFSET $offset";
        } else if (operation == "collections") {
            if (bucket.isEmpty() || scope.isEmpty()) fail("请选择 Couchbase bucket 和 scope");
            bindings.insert("$bucket", bucket);
            bindings.insert("$scope", scope);
            sql = "SELECT k.name FROM system:all_keyspaces AS k WHERE k.`bucket` = $bucket AND k.`scope` = $scope "
                  "ORDER BY k.name LIMIT $limit OFFSET $offset";
        } else if (operation == "documents") {
            QStringList parts{bucket, scope, command.value("collection").toString()};
            static const QRegularExpression safeName("^[A-Za-z0-9_%.-]{1,251}$");
            for (auto &part : parts) {
                if (!safeName.match(part).hasMatch()) fail("请选择有效的 Couchbase bucket、scope 和 collection");
                part = "`" + part + "`";
            }
            sql = "SELECT META(doc).id AS id, doc AS document FROM " + parts.join('.') + " AS doc";
            const auto id = command.value("id").toString();
            if (!id.isEmpty()) {
                bindings.insert("$id", id);
                sql += " USE KEYS $id";
            }
            sql += " ORDER BY META(doc).id LIMIT $limit OFFSET $offset";
        } else fail("支持 info、buckets、scopes、collections 和 documents");
        const auto rows = couchbaseRead(sql, bindings, cancel);
        if (operation == "documents") out.result.columns = QStringList{"文档 ID", "文档"};
        else out.result.columns = QStringList{"名称"};
        for (int i = 0; i < rows.size(); ++i) {
            if (i >= count) { out.result.truncated = true; break; }
            const auto object = rows.at(i).toObject();
            const bool added = operation == "documents"
                ? addDocument(out, object.value("id").toString(), object.value("document").toObject())
                : out.add({object.value("name").toString()});
            if (!added) break;
        }
    }

    QJsonObject dynamoCall(const DynamoRequest& request,const Cancellation& cancel) {
        const auto payload=QJsonDocument(request.body).toJson(QJsonDocument::Compact);
        if (payload.size()>2*1024*1024) fail("DynamoDB 请求超过编辑器的提交上限。");
        const auto headers=native::awsJsonHeaders(profile_,payload,"dynamodb","DynamoDB_20120810."+request.action);
        const auto reply=transport_.request("POST","/",payload,headers,cancel,timeout_);
        if (reply.cancelled || cancel->load()) throw Interrupted{};
        const auto document=QJsonDocument::fromJson(reply.body);
        if (reply.status<200 || reply.status>=300) {
            auto error=document.object().value("__type").toString().section('#',-1);
            if (error=="ConditionalCheckFailedException") fail("DynamoDB 条件检查失败，项目已存在或其属性已变化。");
            if (error=="ResourceNotFoundException") fail("DynamoDB 表不存在或处于创建过程中。");
            if (!QRegularExpression(R"(\A[A-Za-z0-9_]{1,96}\z)").match(error).hasMatch()) error.clear();
            fail(QString("DynamoDB %1 返回 HTTP %2。%3").arg(QString::fromLatin1(request.action)).arg(reply.status).arg(error));
        }
        if (!document.isObject()) fail("DynamoDB 返回无效 JSON 响应。");
        return document.object();
    }

    QueryResult dynamoContinuation(const QString& table,const QString& field,const QJsonValue& cursor) {
        QueryResult result;
        result.columns= QStringList{"表","续读参数"};
        result.columnTypes= QStringList{"TEXT","JSON"};
        result.rows={{table,QString::fromUtf8(QJsonDocument(QJsonObject{{field,cursor}}).toJson(QJsonDocument::Compact))}};
        return result;
    }

    void dynamoOperation(const QJsonObject& command,native::Collector& out,const Cancellation& cancel) {
        const auto operation=command.value("operation").toString();
        if (profile_.readOnly && dynamoWrites(operation)) fail("只读 DynamoDB 连接不能写入。");
        const auto limit=qBound(1,out.limits.maxRows,5000);
        if (operation=="tables") {
            out.result.columns= QStringList{"表"};
            out.result.columnTypes= QStringList{"TEXT"};
            QSet<QString> cursors, names;
            auto next=command;
            const bool onePage=command.contains("limit") || command.contains("after");
            for (int page=0;page<50;++page) {
                const auto response=dynamoCall(dynamoRequest(next,limit,profile_.readOnly),cancel);
                if (!response.value("TableNames").isArray()) fail("DynamoDB 返回无效表目录。");
                for (const auto& item : response.value("TableNames").toArray()) {
                    const auto name=dynamoTableName(item.toString());
                    if (names.contains(name)) continue;
                    names.insert(name);
                    if (!out.add({name})) return;
                }
                const auto cursor=response.value("LastEvaluatedTableName").toString();
                if (cursor.isEmpty()) return;
                if (cursors.contains(cursor) || !response.value("LastEvaluatedTableName").isString())
                    fail("DynamoDB 返回了重复或无效的表目录游标。");
                cursors.insert(cursor);
                if (onePage || page==49 || out.result.rows.size()>=limit) {
                    out.result.moreResults<<dynamoContinuation({},"after",cursor);
                    out.result.truncated=!onePage;
                    return;
                }
                next["after"]=dynamoTableName(cursor);
                next["limit"]=qMin(100,limit-int(out.result.rows.size()));
            }
            return;
        }
        const auto name=command.value("table").toString();
        DynamoTable table;
        if (QStringList{"scan","query","getItem","insertItem","updateItem","deleteItem","updateTable","deleteTable"}.contains(operation)) {
            const auto description=dynamoCall({"DescribeTable",{{"TableName",dynamoTableName(name)}}},cancel);
            table=dynamoTable(name,description.value("Table").toObject());
        }
        const auto request=dynamoRequest(command,limit,profile_.readOnly,table);
        const auto response=dynamoCall(request,cancel);
        if (operation=="describe") {
            const auto definition=response.value("Table").toObject();
            const auto current=dynamoTable(name,definition);
            out.result.columns= QStringList{"表","标识","定义"};
            out.result.columnTypes= QStringList{"TEXT","TEXT","JSON"};
            out.add({current.name,current.identity,documentText(out,definition)});
            return;
        }
        if (operation=="createTable" || operation=="updateTable" || operation=="deleteTable") {
            const auto description=response.value("TableDescription").toObject();
            const auto status=description.value("TableStatus").toString();
            const auto arn=description.value("TableArn").toString();
            const auto identity=description.value("TableId").toString();
            if (description.value("TableName").toString()!=name || status.isEmpty() ||
                (!table.arn.isEmpty() && !arn.isEmpty() && table.arn!=arn) ||
                (!table.identity.isEmpty() && !identity.isEmpty() && table.identity.size()!=64 && table.identity!=identity))
                fail("DynamoDB 提交响应来自不同表或缺少状态，请重新读取目录。");
            out.result.columns= QStringList{"表","状态","标识"};
            out.result.columnTypes= QStringList{"TEXT","TEXT","TEXT"};
            out.add({name,status,identity.isEmpty() ? table.identity : identity});
            out.result.affectedRows=1;
            return;
        }
        if (operation=="insertItem" || operation=="deleteItem") {
            out.result.columns= QStringList{"表","状态"};
            out.result.columnTypes= QStringList{"TEXT","TEXT"};
            out.add({name,"已提交"});
            out.result.affectedRows=1;
            return;
        }
        out.result.columns= QStringList{"主键","文档","DynamoDB 属性值"};
        out.result.columnTypes= QStringList{"JSON","JSON","JSON"};
        const auto append=[&](const QJsonObject& document) {
            const auto key=table.keys.isEmpty() ? QJsonObject{} : dynamoKey(table,document,false);
            return out.add({documentText(out,key),documentText(out,dynamoDocument(document)),documentText(out,document)});
        };
        if (operation=="getItem" || operation=="updateItem") {
            const auto item=response.value(operation=="getItem" ? "Item" : "Attributes");
            if (item.isObject()) append(item.toObject());
            if (operation=="updateItem") {
                if (!item.isObject()) fail("更新请求已返回，DynamoDB 未提供变更后的项目。");
                out.result.affectedRows=1;
            }
            return;
        }
        if (!response.value("Items").isArray()) fail("DynamoDB 未返回项目数组。");
        for (const auto& item : response.value("Items").toArray()) {
            if (!item.isObject()) fail("DynamoDB 返回无效项目。");
            if (!append(item.toObject())) break;
        }
        const auto next=response.value("NextToken"), cursor=response.value("LastEvaluatedKey");
        if (next.isString() && !next.toString().isEmpty())
            out.result.moreResults<<dynamoContinuation(name,"next",next);
        if (operation!="partiql" && cursor.isObject() && !cursor.toObject().isEmpty())
            out.result.moreResults<<dynamoContinuation(name,"cursor",cursor);
    }

    MeiliTask readMeiliTask(quint32 uid, const Cancellation& cancel, int deadlineMs = 0) {
        const auto response=searchApiObject("GET","/tasks/"+QByteArray::number(uid),cancel,{},deadlineMs);
        const auto task=meiliTask(response,false);
        if (task.uid!=uid) fail("Meilisearch 返回其他任务的结果。");
        return task;
    }

    static void presentMeiliTask(native::Collector& out, const MeiliTask& task, const QString& note = {}) {
        const QString status=task.status=="succeeded" ? "已完成" : task.status=="failed" ? "失败" :
            task.status=="canceled" ? "已取消" : task.status=="processing" ? "处理中" : "已排队";
        out.result.columns=QStringList{"任务 UID","索引","状态","详情"};
        out.result.columnTypes=QStringList{"INTEGER","TEXT","TEXT","TEXT"};
        out.add({task.uid,task.index,status,note.isEmpty() ? task.reason : note});
        if (task.status=="succeeded" && task.changesIndex()) out.result.affectedRows=1;
    }

    void meiliOperation(const QJsonObject& command, native::Collector& out, const Cancellation& cancel) {
        const auto operation=command.value("operation").toString();
        const auto uid=command.value("index").toString();
        if (operation=="task") {
            presentMeiliTask(out,readMeiliTask(meiliTaskUid(command.value("taskUid")),cancel));
            return;
        }
        if (isSearchIndexChange(operation)) {
            const auto change=meiliIndexChange(profile_.readOnly,command);
            if (!change.identity.isEmpty()) {
                const auto definition=searchApiObject("GET",meiliIndexPath(uid),cancel);
                if (meiliIndexIdentity(uid,definition)!=change.identity) fail("索引身份已变化，请刷新目录后重新选择。");
            }
            auto task=meiliTask(searchApiObject(change.method,change.path,cancel,change.body),true);
            if (task.index!=uid || !task.changesIndex()) fail("Meilisearch 返回其他索引操作的任务。");
            QDeadlineTimer deadline(3500,Qt::PreciseTimer);
            QString note;
            while (task.pending() && !deadline.hasExpired() && !cancel->load()) {
                QThread::msleep(175);
                if (deadline.hasExpired()) break;
                try {
                    const auto current=readMeiliTask(task.uid,cancel,int(deadline.remainingTime()));
                    if (current.type!=task.type || current.index!=task.index) fail("Meilisearch 返回其他索引操作的任务。");
                    task=current;
                } catch (const std::exception& error) {
                    note=QString::fromUtf8(error.what());
                    break;
                }
            }
            if (task.pending()) {
                const auto follow=QString("使用 {\"operation\":\"task\",\"taskUid\":%1} 查询最终状态。").arg(task.uid);
                note=note.isEmpty() ? follow : note+" "+follow;
            } else if (task.status!="succeeded") {
                fail(QString("索引操作任务 %1 %2。%3").arg(task.uid).arg(task.status=="failed" ? "失败" : "已取消",task.reason));
            }
            presentMeiliTask(out,task,note);
            return;
        }
        if (operation=="indices") {
            int offset=command.value("offset").toInt(command.contains("offset") ? -1 : 0);
            if (offset<0 || offset>1000000) fail("索引列表分页偏移量无效。");
            out.result.columns=QStringList{"索引","属性"};
            for (;;) {
                const int count=qMin(200,out.limits.maxRows-int(out.result.rows.size()));
                const auto response=searchApiObject("GET","/indexes?offset="+QByteArray::number(offset)+
                    "&limit="+QByteArray::number(count),cancel);
                if (!response.value("results").isArray()) fail("Meilisearch 返回无效索引目录。");
                const auto indexes=response.value("results").toArray();
                for (const auto& item : indexes) {
                    auto definition=item.toObject();
                    const auto name=definition.value("uid").toString();
                    if (name.isEmpty()) fail("Meilisearch 索引目录缺少 UID。");
                    definition["uuid"]=meiliIndexIdentity(name,definition);
                    if (!addDocument(out,name,definition)) return;
                }
                offset+=indexes.size();
                const bool more=!indexes.isEmpty() && offset<response.value("total").toDouble(offset);
                if (!more) break;
                if (out.result.rows.size()>=out.limits.maxRows) { out.result.truncated=true; break; }
            }
            return;
        }
        const auto path=meiliIndexPath(uid);
        if (operation=="mapping") {
            const auto definition=searchApiObject("GET",path,cancel);
            if (definition.value("uid").toString()!=uid) fail("Meilisearch 返回其他索引的定义。");
            const auto settings=searchApiObject("GET",path+"/settings",cancel);
            out.result.columns=QStringList{"索引","定义"};
            addDocument(out,uid,{{"index",definition},{"settings",settings}});
            return;
        }
        if (operation!="search") fail("支持 info、indices、mapping、search 和 task。");
        int visibleRows=0;
        const auto body=meiliSearchBody(command,qMin(200,out.limits.maxRows),visibleRows);
        const auto response=searchApiObject("POST",path+"/search",cancel,body);
        if (!response.value("hits").isArray()) fail("Meilisearch 返回无效的文档数组。");
        const auto documents=response.value("hits").toArray();
        out.result.columns=QStringList{"文档 ID","结果"};
        out.result.columnTypes=QStringList{"TEXT","JSON"};
        out.result.truncated=visibleRows>0 && (documents.size()>visibleRows ||
            response.value("estimatedTotalHits").toDouble()>body.value("offset").toInt()+visibleRows);
        const auto idField=command.value("idField").toString("id");
        for (int i=0;i<documents.size() && i<visibleRows;++i) {
            const auto document=documents.at(i).toObject();
            if (!addDocument(out,document.value(idField).toVariant(),document)) break;
        }
        if (response.value("facetDistribution").isObject()) {
            native::Collector facets(out.limits);
            facets.result.columns=QStringList{"分面","结果"};
            facets.result.columnTypes=QStringList{"TEXT","JSON"};
            addDocument(facets,"facetDistribution",response.value("facetDistribution").toObject());
            if (response.value("facetStats").isObject()) addDocument(facets,"facetStats",response.value("facetStats").toObject());
            out.result.moreResults<<std::move(facets.result);
        }
    }

    void solrOperation(const QJsonObject& command, native::Collector& out, const Cancellation& cancel) {
        const auto operation=command.value("operation").toString();
        const auto name=command.value("index").toString();
        if (isSearchIndexChange(operation)) {
            const auto change=solrIndexChange(solrMode_,profile_.readOnly,command);
            if (!change.identity.isEmpty()) {
                const auto entries=solrIndexCatalog(solrMode_,searchApiObject("GET",solrIndexCatalogPath(solrMode_,name),cancel));
                if (solrIndexIdentity(solrMode_,name,entries.value(name).toObject())!=change.identity)
                    fail("Solr 对象身份已变化，请刷新目录后重新选择。");
            }
            if (!change.vacantCore.isEmpty()) {
                const auto state=searchApiObject("GET",solrIndexCatalogPath(solrMode_,change.vacantCore),cancel);
                const auto entries=solrIndexCatalog(solrMode_,state);
                if (!entries.value(change.vacantCore).toObject().isEmpty() ||
                    state.value("initFailures").toObject().contains(change.vacantCore))
                    fail("同名 Solr 核心已存在。");
            }
            verifySolrResponse(searchApiObject("GET",change.path,cancel));
            out.result.columns=QStringList{"索引","结果"};
            out.result.columnTypes=QStringList{"TEXT","TEXT"};
            out.add({name,"已确认"});
            return;
        }
        if (operation=="indices") {
            const auto entries=solrIndexCatalog(solrMode_,searchApiObject("GET",solrIndexCatalogPath(solrMode_),cancel));
            out.result.columns=QStringList{"名称","属性"};
            for (auto it=entries.constBegin();it!=entries.constEnd();++it) {
                const auto state=it.value().toObject();
                QJsonObject properties{{"uuid",solrIndexIdentity(solrMode_,it.key(),state)}};
                for (const auto& key : {"configName","health","replicationFactor","readOnly","schema","startTime","isLoaded"})
                    if (state.contains(key)) properties[key]=state.value(key);
                if (state.value("shards").isObject()) properties["shards"]=state.value("shards").toObject().size();
                if (!addDocument(out,it.key(),properties)) break;
            }
            return;
        }
        if (operation=="aliases" || (operation=="mapping" && command.value("alias").toBool())) {
            if (solrMode_!=SolrMode::Cloud) fail("仅 SolrCloud 支持集合别名。");
            const auto response=searchApiObject("GET","/solr/admin/collections?action=LISTALIASES&wt=json",cancel);
            verifySolrResponse(response);
            const auto aliases=response.value("aliases").toObject();
            const auto properties=response.value("properties").toObject();
            if (operation=="mapping" && !aliases.contains(name)) fail("集合别名已不存在，请刷新目录。");
            out.result.columns=QStringList{"别名","定义"};
            for (auto it=aliases.constBegin();it!=aliases.constEnd();++it) {
                if (operation=="mapping" && it.key()!=name) continue;
                if (!addDocument(out,it.key(),{{"collections",it.value()},{"properties",properties.value(it.key())}})) break;
            }
            return;
        }
        const auto path=solrResourcePath(name);
        if (operation=="mapping") {
            const auto response=searchApiObject("GET",path+"/schema?wt=json",cancel);
            verifySolrResponse(response);
            if (!response.value("schema").isObject()) fail("Solr 未返回 schema 对象。");
            out.result.columns=QStringList{"名称","Schema"};
            addDocument(out,name,response.value("schema").toObject());
            return;
        }
        if (operation!="search") fail("支持 info、indices、aliases、mapping 和 search。");
        int visibleRows=0;
        const auto body=solrSearchBody(command,qMin(200,out.limits.maxRows),visibleRows);
        const auto response=searchApiObject("POST",path+"/query?wt=json",cancel,body);
        verifySolrResponse(response);
        const auto result=response.value("response").toObject();
        if (!result.value("docs").isArray()) fail("Solr 未返回文档数组。");
        const auto documents=result.value("docs").toArray();
        out.result.columns=QStringList{"文档 ID","结果"};
        out.result.columnTypes=QStringList{"TEXT","JSON"};
        if (visibleRows>0 && result.value("numFound").toDouble()>body.value("offset").toInt()+visibleRows)
            out.result.truncated=true;
        const auto idField=command.value("idField").toString("id");
        for (int i=0;i<documents.size() && i<visibleRows;++i) {
            const auto document=documents.at(i).toObject();
            if (!addDocument(out,document.value(idField).toVariant(),document)) break;
        }
        if (response.value("facets").isObject()) {
            native::Collector facets(out.limits);
            facets.result.columns=QStringList{"分面","结果"};
            facets.result.columnTypes=QStringList{"TEXT","JSON"};
            addDocument(facets,"facets",response.value("facets").toObject());
            out.result.moreResults<<std::move(facets.result);
        }
    }

    void changeSearchIndex(const QJsonObject& command, native::Collector& out, const Cancellation& cancel) {
        const auto request = searchIndexChange(info_.kind, profile_.readOnly, command);
        if (!request.expectedUuid.isEmpty()) {
            const auto settings = readJson('/' + QUrl::toPercentEncoding(request.name) +
                "/_settings/index.uuid?flat_settings=true", cancel);
            if (searchIndexUuid(request.name, settings.object()) != request.expectedUuid)
                fail("索引身份已变化，请刷新目录后重新选择。");
        }
        auto headers = headers_;
        if (!request.body.isEmpty()) headers << qMakePair(QByteArray("Content-Type"),QByteArray("application/json"));
        const auto response = transport_.request(request.method, request.path, request.body, headers, cancel, timeout_);
        if (response.cancelled || cancel->load()) throw Interrupted{};
        const auto payload = QJsonDocument::fromJson(response.body).object();
        if (response.status < 200 || response.status >= 300) {
            const auto error = payload.value("error");
            auto reason = error.isObject() ? error.toObject().value("reason").toString() : error.toString();
            if (reason.isEmpty()) reason = QString("%1 返回 HTTP %2。").arg(info_.name).arg(response.status);
            fail(reason);
        }
        if (!payload.value("acknowledged").toBool())
            fail("服务端尚未确认索引变更，请刷新目录核对。");
        out.result.columns = QStringList{"索引","结果"};
        out.result.columnTypes = QStringList{"TEXT","TEXT"};
        out.add({request.name,"已确认"});
    }

    void searchOperation(const QJsonObject &command, native::Collector &out, const Cancellation &cancel) {
        const auto operation = command.value("operation").toString();
        if (isSearchIndexChange(operation)) {
            changeSearchIndex(command, out, cancel);
            return;
        }
        if (operation == "indices" || operation == "aliases") {
            const bool aliases = operation == "aliases";
            const auto result = readJson(aliases ? "/_cat/aliases?format=json&h=alias,index"
                                                    : "/_cat/indices?format=json&h=index,uuid,health,status,docs.count",
                                           cancel);
            if (!result.isArray()) fail("目录响应格式无效");
            out.result.columns = QStringList{aliases ? "别名" : "索引", "属性"};
            for (const auto &value : result.array()) {
                const auto object = value.toObject();
                if (!addDocument(out, object.value(aliases ? "alias" : "index").toString(), object)) break;
            }
            return;
        }

        const auto name = command.value("index").toString();
        static const QRegularExpression indexName(R"(^[\p{L}\p{N}_.-]{1,255}$)");
        if (name == "." || name == ".." || !indexName.match(name).hasMatch())
            fail("请选择一个具体的索引或别名");
        const auto path = "/" + QUrl::toPercentEncoding(name);
        if (operation == "mapping") {
            const auto doc = readJson(path + "/_mapping", cancel);
            if (!doc.isObject()) fail("字段映射响应格式无效");
            out.result.columns = QStringList{"索引", "字段映射"};
            const auto object = doc.object();
            for (auto it = object.constBegin(); it != object.constEnd(); ++it)
                if (!addDocument(out, it.key(), it.value().toObject())) break;
            return;
        }
        if (operation != "search") fail("支持 info、indices、aliases、mapping 和 search");
        const auto requested = command.value("body");
        if (!requested.isUndefined() && !requested.isObject()) fail("搜索 body 必须为 JSON 对象");
        const auto input = requested.toObject();
        QJsonObject query;
        for (const auto &key : {"query", "_source", "sort", "search_after"})
            if (input.contains(key)) query.insert(key, input.value(key));
        if (input.contains("search_after") && (!input.value("search_after").isArray() || !input.contains("sort")))
            fail("search_after 需要排序及上一页的排序值");
        const auto maximum = qMin(200, out.limits.maxRows);
        const auto size = input.value("size").toInt(maximum);
        const auto offset = input.value("from").toInt(0);
        if ((input.contains("size") && input.value("size").toInt(-1)<0) ||
            (input.contains("from") && input.value("from").toInt(-1)<0) || offset>10000 ||
            (offset>0 && input.contains("search_after")))
            fail("搜索分页参数无效。");
        const auto count = qMin(maximum,size);
        if (offset+count>10000) fail("深度分页请结合排序和 search_after。");
        if (offset>0) query["from"] = offset;
        query["size"] = count+(size>maximum && offset+count<10000 ? 1 : 0);
        if (!input.contains("size") && offset+count<10000) query["size"] = count+1;
        for (const auto& key : {"fields","highlight","aggs","aggregations","track_total_hits"})
            if (input.contains(key)) query.insert(key,input.value(key));
        if (!query.contains("track_total_hits")) query["track_total_hits"] = false;
        const auto result = readJson(path + "/_search", cancel, query);
        const auto payload = result.object();
        if (!payload.value("hits").toObject().value("hits").isArray()) fail("搜索响应格式无效");
        out.result.columns = QStringList{"文档 ID", "结果"};
        const auto hits = payload.value("hits").toObject().value("hits").toArray();
        for (int i = 0; i < hits.size(); ++i) {
            if (i >= count) {
                out.result.truncated = true;
                break;
            }
            const auto hit = hits.at(i).toObject();
            if (!addDocument(out, hit.value("_id").toString(), hit)) break;
        }
        out.result.truncated |= payload.value("timed_out").toBool() ||
                                payload.value("_shards").toObject().value("failed").toInt() > 0;
        const auto aggregations = payload.value("aggregations").toObject();
        if (!aggregations.isEmpty()) {
            auto remaining = out.limits;
            remaining.maxBytes -= out.result.cachedBytes;
            if (remaining.maxBytes<128) { out.result.truncated = true; return; }
            native::Collector aggregate(remaining);
            aggregate.result.columns = QStringList{"聚合","结果"};
            for (auto it=aggregations.constBegin(); it!=aggregations.constEnd(); ++it)
                if (!addDocument(aggregate,it.key(),it.value().toObject())) break;
            out.result.moreResults << std::move(aggregate.result);
        }
    }

    CatalogResult remoteSqliteCatalog(const CatalogNode& parent, const Cancellation& cancel) {
        CatalogResult out;
        if (cancel->load()) { out.cancelled = true; return out; }
        const auto folder = [&](const QString& kind, const QString& label) {
            auto node = parent;
            node.schema = "main";
            node.kind = kind;
            node.name = label;
            node.expandable = true;
            out.nodes << std::move(node);
        };
        if (parent.kind == "table" || parent.kind == "view") {
            folder("columns", "字段与主键");
            if (parent.kind == "table") folder("indexes", "索引");
            folder("triggers", "触发器");
            return out;
        }
        QString statement, kind;
        QVector<QVariant> parameters;
        const bool d1 = info_.kind == K::CloudflareD1;
        if (parent.kind == "tables" || parent.kind == "views") {
            kind = parent.kind == "tables" ? "table" : "view";
            statement = "SELECT name, CAST(rowid AS TEXT), '' FROM main.sqlite_schema "
                        "WHERE type=? AND name NOT GLOB 'sqlite_*' ORDER BY name";
            parameters << kind;
        } else if (parent.kind == "columns") {
            kind = "column";
            if (d1) statement = "PRAGMA main.table_xinfo("+quoteIdentifier(parent.object,info_.kind)+")";
            else {
                statement = "SELECT name, CAST(cid AS TEXT), type || CASE WHEN pk THEN ' · PRIMARY KEY' ELSE '' END "
                            "FROM pragma_table_xinfo(?, 'main') ORDER BY cid";
                parameters << parent.object;
            }
        } else if (parent.kind == "indexes") {
            kind = "index";
            if (d1) statement = "PRAGMA main.index_list("+quoteIdentifier(parent.object,info_.kind)+")";
            else {
                statement = "SELECT name, '', CASE WHEN [unique] THEN 'UNIQUE' ELSE '' END "
                            "FROM pragma_index_list(?, 'main') ORDER BY name";
                parameters << parent.object;
            }
        } else if (parent.kind == "triggers") {
            kind = "trigger";
            statement = "SELECT name, CAST(rowid AS TEXT), '' FROM main.sqlite_schema "
                        "WHERE type='trigger' AND tbl_name=? ORDER BY name";
            parameters << parent.object;
        } else return out;
        const auto result = executeBound(statement, parameters, {2000, 8*1024*1024, 16384}, cancel);
        out.error = result.error;
        out.cancelled = result.cancelled;
        out.truncated = result.truncated || result.cellTruncated;
        if (out.cancelled || !out.error.isEmpty()) return out;
        for (auto row : result.rows) {
            if (d1 && kind=="column" && row.size()>=6)
                row = {row[1],row[0].toString(),row[2].toString() + (row[5].toInt() ? " · PRIMARY KEY" : "")};
            if (d1 && kind=="index" && row.size()>=3)
                row = {row[1],QString{},row[2].toBool() ? QString("UNIQUE") : QString{}};
            if (row.size()!=3 || row[0].toString().isEmpty()) { out.truncated = true; continue; }
            auto node = parent;
            node.kind = kind;
            node.schema = "main";
            node.name = row[0].toString();
            node.key = row[1].toString();
            node.detail = row[2].toString();
            node.expandable = kind == "table" || kind == "view";
            if (node.expandable) node.object = node.name;
            out.nodes << std::move(node);
        }
        return out;
    }

    QString detect(const Cancellation &cancel) {
        if (info_.kind==K::Artemis) {
            return artemisRequest({{"type","read"},{"mbean",artemisBrokerMBean(profile_.database)},
                {"attribute","Version"}},cancel).toString();
        }
        if (isHttpMessageBrowser(info_.kind)) {
            native::Collector probe({1, 4096, 512});
            messageOperation(QJsonObject{{"operation", messageGroups().first().first}}, probe, cancel);
            return info_.key;
        }
        switch (info_.kind) {
        case K::CosmosDb: {
            native::Collector probe({1, 4096, 512});
            cosmosOperation(QJsonObject{{"operation","databases"}}, probe, cancel);
            return "CosmosDB";
        }
        case K::RavenDb:
            ravenCollections(cancel);
            return "RavenDB";
        case K::Firestore:
            firestoreCollections(1, {}, cancel);
            return "Firestore";
        case K::Couchbase: {
            const auto results = couchbaseRead("SELECT VERSION() AS release", {}, cancel);
            return results.isEmpty() ? QString{} : results.first().toObject().value("release").toString();
        }
        case K::OpenSearch: {
            const auto version = json("/", cancel).value("version").toObject();
            return version.value("distribution").toString() == "opensearch"
                ? version.value("number").toString() : QString{};
        }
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
        case K::Nacos:
            return detectNacos(cancel);
        default:
            return native::probeHttpService(profile_,transport_,headers_,cancel,timeout_);
        }
    }

public:
    explicit HttpServiceDatabase(const ConnectionProfile &profile)
        : info_(*httpServiceInfo(profile.driver)), profile_(profile), transport_(profile), user_(profile.user),
          timeout_(1000 * profile.advanced.connectTimeout) {
        if (info_.kind==K::Artemis) {
            QUrl origin;
            origin.setScheme(profile.tls?"https":"http");
            auto host=profile.host;
            if (host.startsWith('[') && host.endsWith(']')) host=host.mid(1,host.size()-2);
            origin.setHost(host);
            origin.setPort(profile.port);
            headers_<<qMakePair(QByteArray("Origin"),origin.toEncoded());
        }
        if (info_.kind == K::CosmosDb && !profile.password.isEmpty())
            headers_ << qMakePair(QByteArray("Authorization"), QUrl::toPercentEncoding("type=aad&ver=1.0&sig=" + profile.password));
        if (info_.auth == Auth::Basic && !user_.isEmpty())
            headers_ << qMakePair(QByteArray("Authorization"),native::HttpJsonTransport::basicAuth(user_,profile.password));
        if (info_.auth == Auth::BasicOrApiKey) {
            const auto authorization = searchServiceAuthorization(user_,profile.password);
            if (!authorization.isEmpty()) headers_ << qMakePair(QByteArray("Authorization"),authorization);
        }
        if (!profile.password.isEmpty()) {
            const auto password = profile.password.toUtf8();
            if (info_.auth == Auth::ApiKey) headers_ << qMakePair(QByteArray("api-key"),password);
            if ((info_.auth == Auth::Bearer && info_.kind != K::CosmosDb) || info_.auth == Auth::Influx)
                headers_ << qMakePair(QByteArray("Authorization"),(info_.auth == Auth::Influx ? "Token " : "Bearer ") + password);
            if (info_.auth == Auth::ChromaToken) headers_ << qMakePair(QByteArray("X-Chroma-Token"),password);
            if (info_.auth == Auth::ConsulToken) headers_ << qMakePair(QByteArray("X-Consul-Token"),password);
        }
        if (info_.kind==K::Solr) {
            const auto system=json("/solr/admin/info/system?wt=json",cancellation());
            solrMode_=quesail::solrMode(system);
            version_=system.value("lucene").toObject().value("solr-spec-version").toString();
        } else version_ = detect(cancellation());
        static const QRegularExpression release(R"(^[A-Za-z0-9][A-Za-z0-9._+\-]{0,127}$)");
        if (!release.match(version_).hasMatch()) fail(QString(info_.name) + " 未返回可识别的服务版本");
    }

    QStringList tables() override { return {}; }
    QString serverVersion() override { return version_; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QueryResult executeBound(const QString& sql, const QVector<QVariant>& parameters, QueryLimits limits,
                             const Cancellation& cancel) override {
        if (info_.kind==K::Nacos) {
            const auto command=QJsonDocument::fromJson(sql.toUtf8()).object();
            if (command.value("operation").toString().startsWith("account"))
                return nacosAccountQuery(command,parameters,limits,cancel);
            return Database::executeBound(sql,parameters,limits,cancel);
        }
        if (info_.kind==K::Consul) {
            QueryResult out;
            try {
                const auto command=QJsonDocument::fromJson(sql.toUtf8()).object();
                if (!parameters.isEmpty() || !isConsulAclMutation(command.value("operation").toString()))
                    fail("当前绑定接口仅用于 Consul ACL 编辑器。");
                return consulAclQuery(command,limits,cancel,true);
            } catch (const std::exception& error) {
                out.error=QString::fromUtf8(error.what());
                return out;
            }
        }
        if (info_.kind == K::Milvus || info_.kind == K::Weaviate) {
            QueryResult result;
            try {
                if (cancel->load()) throw Interrupted{};
                auto command = QJsonDocument::fromJson(sql.toUtf8()).object();
                const auto action = command.value("operation").toString();
                if (!action.startsWith("account") || command.contains("password") || command.contains("newPassword"))
                    fail("此接口只接受用户与权限工作区的参数绑定。");
                const int count = info_.kind == K::Milvus ?
                    (action == "accountCreateUser" ? 1 : action == "accountPassword" ? 2 : 0) : 0;
                if (parameters.size() != count) fail("Milvus 账号操作缺少密码参数。");
                if (count > 0) command["password"] = parameters.at(0).toString();
                if (count > 1) command["newPassword"] = parameters.at(1).toString();
                result = vectorQuery(command, limits, cancel);
                if (count && !result.error.isEmpty()) {
                    result.error = "Milvus 拒绝密码操作或请求失败，请核对当前权限、密码策略和目标账号。";
                }
            } catch (const Interrupted&) {
                result.cancelled = true;
            } catch (const std::exception& error) {
                result.error = QString::fromUtf8(error.what());
            }
            return result;
        }
        if (!usesRemoteSqliteDialect(info_.kind)) return Database::executeBound(sql, parameters, limits, cancel);
        QueryResult result;
        try {
            if (cancel->load()) throw Interrupted{};
            const auto seconds = qBound(1, profile_.advanced.readTimeout > 0 ?
                profile_.advanced.readTimeout : profile_.advanced.writeTimeout, 300);
            SqliteHttpRequest request;
            QueryResult (*decode)(const QByteArray&, QueryLimits, const Cancellation&);
            switch (info_.kind) {
            case K::Turso:
                request = tursoSqlRequest(sql, parameters, profile_.readOnly, definitionMode_);
                decode = decodeTursoResult;
                break;
            case K::CloudflareD1:
                request = cloudflareD1SqlRequest(profile_.database, sql, parameters, profile_.readOnly, definitionMode_);
                decode = decodeCloudflareD1Result;
                break;
            default:
                request = rqliteSqlRequest(sql, parameters, profile_.readOnly, seconds, definitionMode_);
                decode = decodeRqliteResult;
                break;
            }
            auto headers = headers_;
            headers << qMakePair(QByteArray("Content-Type"), QByteArray("application/json"));
            const auto body = transport_.request("POST", request.path, request.body, headers, cancel, 1000*seconds+2000);
            if (body.cancelled || cancel->load()) throw Interrupted{};
            if (body.status != 200) {
                const auto payload = QJsonDocument::fromJson(body.body).object();
                if (info_.kind == K::CloudflareD1 && payload.value("success")==false)
                    return decode(body.body, limits, cancel);
                fail(QString("%1 SQL 请求返回 HTTP %2").arg(info_.name).arg(body.status));
            }
            result = decode(body.body, limits, cancel);
        } catch (const Interrupted&) {
            result.cancelled = true;
        } catch (const std::exception& e) {
            result.error = QString::fromUtf8(e.what());
        }
        return result;
    }

    QueryResult execute(const QString &script,QueryLimits limits,const Cancellation &cancel) override {
        if (usesRemoteSqliteDialect(info_.kind) && !isSqliteHttpInfoCommand(script))
            return executeBound(script, {}, limits, cancel);
        native::Collector out(limits);
        try {
            if (cancel->load()) throw Interrupted{};
            if (info_.kind==K::Pulsar && script.size()>2*1024*1024) fail("Pulsar 命令超过长度上限。");
            const auto command = supportsVectorService(info_.kind) ? parseVectorServiceCommand(info_.kind,script.toUtf8()) :
                QJsonDocument::fromJson(script.toUtf8()).object();
            const auto operation=command.value("operation").toString();
            if ((info_.kind == K::Milvus || info_.kind == K::Weaviate) && operation.startsWith("account"))
                fail("请从用户与权限工作区操作。");
            if (supportsVectorService(info_.kind) && operation != "info") return vectorQuery(command, limits, cancel);
            if (info_.kind==K::Nacos) return nacosQuery(command,limits,cancel);
            if (info_.kind==K::Consul && operation.startsWith("acl")) return consulAclQuery(command,limits,cancel,false);
            if (info_.kind==K::Consul && operation!="info") return consulQuery(command,limits,cancel);
            if (info_.kind == K::InfluxDb && operation != "info") {
                if (version_.startsWith("1.") || version_.startsWith("v1."))
                    return timeSeriesQuery(native::influxQlV1Query(script, profile_.database), limits, cancel,
                                           native::decodeInfluxQlV1);
                if (profile_.readOnly) fail("应用只读连接无法执行任意 Flux。请使用仅授予读取权限的 InfluxDB API 令牌配置连接。");
                return timeSeriesQuery(native::influxFluxQuery(script, profile_.database), limits, cancel,
                                       native::decodeInfluxFlux);
            }
            if (info_.kind == K::InfluxDb3 && operation != "info")
                return timeSeriesQuery(native::influxV3Query(script, profile_.database, profile_.readOnly), limits,
                                       cancel, native::decodeInfluxV3);
            if (info_.kind == K::VictoriaMetrics && operation != "info")
                return timeSeriesQuery(native::victoriaMetricsQuery(script, profile_.database), limits,
                                       cancel, native::decodeVictoriaMetrics);
            if (isHttpDocumentOperation(operation)) return documentOperation(command,limits,cancel);
            if (info_.kind==K::CouchDb && operation!="info") {
                couchDbOperation(command,out,cancel);
                return std::move(out.result);
            }
            if (info_.kind==K::HBase && operation!="info") {
                hbaseOperation(command,out,cancel);
                return std::move(out.result);
            }
            if (info_.kind==K::Salesforce && operation!="info") {
                salesforceOperation(script,command,out,cancel);
                out.result.cancelled=cancel->load();
                return std::move(out.result);
            }
            if (info_.kind==K::Pulsar && operation!="info") {
                pulsarOperation(command,out,cancel);
                return std::move(out.result);
            }
            if (isHttpMessageBrowser(info_.kind) && command.value("operation").toString() != "info") {
                messageOperation(command, out, cancel);
                return std::move(out.result);
            }
            if (info_.kind == K::DynamoDb && command.value("operation").toString() != "info") {
                dynamoOperation(command,out,cancel);
                return std::move(out.result);
            }
            if (info_.kind == K::CosmosDb && command.value("operation").toString() != "info") {
                cosmosOperation(command, out, cancel);
                return std::move(out.result);
            }
            if (info_.kind == K::RavenDb && command.value("operation").toString() != "info") {
                ravenOperation(command, out, cancel);
                return std::move(out.result);
            }
            if (info_.kind == K::Firestore && command.value("operation").toString() != "info") {
                firestoreOperation(command, out, cancel);
                return std::move(out.result);
            }
            if (info_.kind == K::Couchbase && command.value("operation").toString() != "info") {
                couchbaseOperation(command, out, cancel);
                return std::move(out.result);
            }
            if (info_.kind == K::Solr && command.value("operation").toString() != "info") {
                solrOperation(command, out, cancel);
                return std::move(out.result);
            }
            if (info_.kind == K::Meilisearch && command.value("operation").toString() != "info") {
                meiliOperation(command, out, cancel);
                return std::move(out.result);
            }
            if (isSearchService(info_.kind) && command.value("operation").toString() != "info") {
                searchOperation(command, out, cancel);
                return std::move(out.result);
            }
            if (command.size() != 1 || command.value("operation").toString() != "info")
                fail("当前连接支持查看服务信息，使用 {\"operation\":\"info\"}");
            const auto version = detect(cancel);
            if (version != version_) fail(QString(info_.name) + " 返回的服务版本已变更，请重新连接");
            out.result.columns = QStringList{"服务","版本"};
            out.result.columnTypes = QStringList{"TEXT","TEXT"};
            out.add({QString(info_.name),version});
        } catch (const Interrupted &) {
            out.result.cancelled = true;
        } catch (const std::exception &error) {
            out.result.error = QString::fromUtf8(error.what());
        }
        return std::move(out.result);
    }
    CatalogResult nativeCatalog(const CatalogNode &parent,const Cancellation &cancel) override {
        if (info_.kind==K::Salesforce && parent.kind!="httpServiceInfo") {
            auto catalog=salesforceCatalog(parent,cancel);
            if (parent.kind=="connection" && !catalog.cancelled) {
                auto info=parent;
                info.kind="httpServiceInfo";
                info.name="服务信息";
                info.detail=version_;
                info.expandable=false;
                catalog.nodes.prepend(info);
            }
            return catalog;
        }
        CatalogResult out;
        out.cancelled = cancel->load();
        if (usesRemoteSqliteDialect(info_.kind) && parent.kind != "connection")
            return remoteSqliteCatalog(parent, cancel);
        if (supportsVectorService(info_.kind) && !out.cancelled && parent.kind != "connection")
            return vectorCatalog(parent, cancel);
        if (info_.kind==K::Nacos && !out.cancelled && parent.kind!="connection")
            return nacosCatalog(*this,profile_,parent,cancel);
        if (info_.kind==K::Consul && !out.cancelled && parent.kind!="connection") {
            if (parent.kind=="consulAcl" || !consulAclResource(parent).isEmpty())
                return consulAclCatalog(*this,parent,cancel);
            return consulKvCatalog(*this,parent,cancel);
        }
        if (!out.cancelled && parent.kind == "connection") {
            auto node = parent;
            node.kind = "httpServiceInfo";
            node.name = "服务信息";
            node.detail = version_;
            node.expandable = false;
            out.nodes << node;
            if (info_.kind==K::Nacos) {
                auto namespaces=parent;
                namespaces.kind="nacosNamespaces";
                namespaces.name="命名空间";
                namespaces.expandable=true;
                out.nodes << std::move(namespaces);
            }
            if (info_.kind==K::Consul) {
                auto keys=parent;
                keys.kind="consulKeys";
                keys.name="KV 键";
                keys.object=profile_.database;
                keys.expandable=true;
                out.nodes << keys;
                auto acl=parent;
                acl.kind="consulAcl";
                acl.name="访问控制 (ACL)";
                acl.expandable=true;
                out.nodes << acl;
            }
            if (supportsVectorService(info_.kind)) {
                node.kind = "vectorCollections";
                node.name = "集合";
                node.database = vectorProfileNamespace(profile_);
                node.detail.clear();
                node.expandable = true;
                out.nodes << node;
                if (vectorUsesDatabaseNamespace(info_.kind) || info_.kind == K::Qdrant ||
                    (info_.kind == K::Weaviate && QVersionNumber::fromString(version_) >= QVersionNumber(1,32))) {
                    node.kind = vectorUsesDatabaseNamespace(info_.kind) ? "vectorDatabases" : "vectorAliases";
                    node.name = vectorUsesDatabaseNamespace(info_.kind) ? "数据库" : "别名";
                    node.database.clear();
                    out.nodes << node;
                }
                if (info_.kind == K::ChromaDb) {
                    node.kind = "vectorTenant";
                    node.database = vectorProfileNamespace(profile_);
                    node.name = node.database.section('/',0,0);
                    node.expandable = false;
                    out.nodes << node;
                }
            }
            if (usesRemoteSqliteDialect(info_.kind)) {
                node.schema = "main";
                node.detail.clear();
                node.expandable = true;
                node.kind = "tables";
                node.name = "表";
                out.nodes << node;
                node.kind = "views";
                node.name = "视图";
                out.nodes << node;
            }
            if (info_.kind==K::Pulsar) {
                node.kind="pulsarTenants";
                node.name="Tenant";
                node.detail.clear();
                node.expandable=true;
                out.nodes<<node;
            }
            if (isHttpMessageBrowser(info_.kind)) {
                for (const auto &group : messageGroups()) {
                    node.kind = "messageGroup";
                    node.name = group.second;
                    node.key = group.first;
                    node.detail.clear();
                    node.expandable = true;
                    out.nodes << node;
                }
            }
            if (info_.kind==K::DynamoDb) {
                node.kind="dynamoTables";
                node.name="表";
                node.detail.clear();
                node.expandable=true;
                out.nodes<<node;
            }
            if (info_.kind == K::CosmosDb || info_.kind == K::RavenDb) {
                node.kind = info_.kind == K::CosmosDb ? "cosmosDatabases" : "ravenCollections";
                node.name = info_.kind == K::CosmosDb ? "数据库" : "集合";
                node.detail.clear();
                node.expandable = true;
                out.nodes << node;
            }
            if (info_.kind == K::Firestore) {
                node.kind = "firestoreCollections";
                node.name = "集合";
                node.detail.clear();
                node.expandable = true;
                out.nodes << node;
            }
            if (info_.kind==K::CouchDb || info_.kind==K::HBase) {
                node.kind=info_.kind==K::CouchDb?"couchdbDatabases":"hbaseTables";
                node.name=info_.kind==K::CouchDb?"数据库":"表";
                node.detail.clear();
                node.expandable=true;
                out.nodes<<node;
            }
            if (info_.kind == K::Couchbase) {
                node.kind = "couchbaseBuckets";
                node.name = "Buckets";
                node.detail.clear();
                node.expandable = true;
                out.nodes << node;
            }
            if (supportsSearchIndexManagement(info_.kind) && (info_.kind != K::Solr || solrMode_!=SolrMode::Unknown)) {
                node.kind="searchIndexes";
                node.name=info_.kind==K::Solr ? (solrMode_==SolrMode::Cloud ? "集合" : "核心") : "索引";
                node.detail=info_.kind==K::Solr ? (solrMode_==SolrMode::Cloud ? QString("solrcloud") : QString("std")) : QString{};
                node.expandable=true;
                out.nodes<<node;
                if (isSearchService(info_.kind) || solrMode_==SolrMode::Cloud) {
                    node.kind="searchAliases";
                    node.name="别名";
                    out.nodes<<node;
                }
            }
        }
        if (info_.kind==K::Pulsar && !out.cancelled && parent.kind!="connection")
            return pulsarCatalog(parent,cancel);
        if (!out.cancelled && (parent.kind == "messageGroup" || parent.kind == "serviceBusTopic")) {
            const auto entries = execute(previewSql(profile_, parent), {}, cancel);
            out.cancelled = entries.cancelled;
            out.error = entries.error;
            out.truncated = entries.truncated;
            for (const auto &row : entries.rows) {
                auto node = parent;
                node.object = row.value(0).toString();
                if (node.object.isEmpty()) continue;
                node.name=info_.kind==K::Artemis?node.object:node.object.section('/',-1);
                node.kind = "messageResource";
                if (info_.kind==K::Artemis) {
                    node.kind=parent.key=="queues"?"artemisQueue":"artemisAddress";
                    const auto metadata=QJsonDocument::fromJson(row.value(1).toString().toUtf8()).object();
                    node.schema=metadata.value("address").toString();
                    node.detail=metadata.value("routingType").toString();
                }
                if (info_.kind==K::Sqs) node.kind="sqsQueue";
                if (info_.kind==K::ServiceBus && parent.key=="queues") node.kind="serviceBusQueue";
                if (info_.kind==K::PubSub) node.kind=parent.key=="topics"?"pubSubTopic":"pubSubSubscription";
                node.expandable = false;
                if (info_.kind == K::ServiceBus && parent.key == "topics" && parent.kind == "messageGroup") {
                    node.kind = "serviceBusTopic";
                    node.expandable = true;
                } else if (parent.kind == "serviceBusTopic") {
                    node.kind = "serviceBusSubscription";
                    node.schema = parent.object;
                    node.key = "subscriptions";
                }
                out.nodes << node;
            }
        }
        if (!out.cancelled && (parent.kind == "cosmosDatabases" || parent.kind == "cosmosDatabase" ||
                              parent.kind == "ravenCollections" || parent.kind == "firestoreCollections")) {
            const auto entries = execute(previewSql(profile_, parent), {}, cancel);
            out.cancelled = entries.cancelled;
            out.error = entries.error;
            out.truncated = entries.truncated;
            for (const auto &row : entries.rows) {
                auto node = parent;
                node.name = node.object = row.value(0).toString();
                if (node.name.isEmpty()) continue;
                node.kind = "firestoreCollection";
                if (parent.kind == "ravenCollections") node.kind = "ravenCollection";
                else if (parent.kind == "cosmosDatabases") {
                    node.kind = "cosmosDatabase";
                    node.database = node.name;
                } else if (parent.kind == "cosmosDatabase") node.kind = "cosmosContainer";
                node.expandable = node.kind == "cosmosDatabase";
                out.nodes << std::move(node);
            }
        }
        if (!out.cancelled && (parent.kind=="couchdbDatabases" || parent.kind=="hbaseTables")) {
            const auto entries=execute(previewSql(profile_,parent),{10000,4*1024*1024,4096},cancel);
            out.cancelled=entries.cancelled;
            out.error=entries.error;
            out.truncated=entries.truncated || entries.cellTruncated;
            for (const auto& row:entries.rows) {
                auto node=parent;
                node.kind=parent.kind=="couchdbDatabases"?"couchdbDatabase":"hbaseTable";
                node.object=node.name=row.value(0).toString();
                node.expandable=false;
                if (!node.name.isEmpty()) out.nodes<<std::move(node);
            }
        }
        if (info_.kind == K::Couchbase && !out.cancelled &&
            (parent.kind == "couchbaseBuckets" || parent.kind == "couchbaseBucket" || parent.kind == "couchbaseScope")) {
            const auto entries = execute(previewSql(profile_, parent), {}, cancel);
            out.cancelled = entries.cancelled;
            out.error = entries.error;
            out.truncated = entries.truncated;
            for (const auto &row : entries.rows) {
                auto node = parent;
                node.name = row.value(0).toString();
                if (node.name.isEmpty()) continue;
                if (parent.kind == "couchbaseBuckets") {
                    node.kind = "couchbaseBucket";
                    node.database = node.name;
                } else if (parent.kind == "couchbaseBucket") {
                    node.kind = "couchbaseScope";
                    node.schema = node.name;
                } else {
                    node.kind = "couchbaseCollection";
                    node.object = node.name;
                }
                node.expandable = node.kind != "couchbaseCollection";
                out.nodes << std::move(node);
            }
        }
        if (info_.kind==K::DynamoDb && parent.kind=="dynamoTables" && !out.cancelled) {
            const auto entries=execute(R"({"operation":"tables"})",{5000,8*1024*1024,4096},cancel);
            out.cancelled=entries.cancelled;
            out.error=entries.error;
            out.truncated=entries.truncated || entries.cellTruncated;
            for (const auto& row : entries.rows) {
                auto node=parent;
                node.kind="dynamoTable";
                node.object=node.name=row.value(0).toString();
                node.expandable=false;
                out.nodes<<std::move(node);
            }
        }
        if (supportsSearchIndexManagement(info_.kind) && !out.cancelled &&
            (parent.kind == "searchIndexes" || parent.kind == "searchAliases")) {
            const bool aliases = parent.kind == "searchAliases";
            const auto command = aliases ? R"({"operation":"aliases"})" : R"({"operation":"indices"})";
            const auto entries = execute(QString::fromLatin1(command), {}, cancel);
            out.cancelled = entries.cancelled;
            out.error = entries.error;
            out.truncated = entries.truncated;
            QSet<QString> seen;
            for (const auto &row : entries.rows) {
                const auto name = row.value(0).toString();
                if (name.isEmpty() || seen.contains(name)) continue;
                seen.insert(name);
                auto node = parent;
                node.kind = aliases ? "searchAlias" : "searchIndex";
                node.name = node.object = name;
                node.expandable = false;
                if (!aliases) {
                    const auto definition=QJsonDocument::fromJson(row.value(1).toString().toUtf8()).object();
                    node.key=definition.value("uuid").toString();
                    if (info_.kind==K::Meilisearch) node.tableProperties["primaryKey"]=definition.value("primaryKey").toString();
                }
                out.nodes << std::move(node);
            }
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

bool usesTimeSeriesHttpQuery(DatabaseKind kind) {
    return kind == K::InfluxDb || kind == K::InfluxDb3 || kind == K::VictoriaMetrics;
}

void validateHttpService(const ConnectionProfile &profile) {
    const auto info = httpServiceInfo(profile.driver);
    if (!info) return;
    if (profile.host.isEmpty() || profile.port < 1 || profile.port > 65535)
        fail(QString(info->name) + " 需要 HTTP(S) 服务主机和端口");
    if (profile.password.size() > 4096 || profile.password.contains(QRegularExpression("[\\r\\n\\x00]")))
        fail("登录凭据格式无效");
    if ((info->auth == Auth::Basic && ((!profile.password.isEmpty() && profile.user.isEmpty()) || profile.user.contains(':'))) ||
        (info->auth == Auth::BasicOrApiKey && profile.user.contains(':')))
        fail("请填写有效的服务账号");
    if (info->auth == Auth::Influx && profile.user.contains(':')) fail("InfluxDB 账号不能包含冒号");
    if (info->auth == Auth::Nacos && !profile.password.isEmpty() && profile.user.isEmpty())
        fail("请填写 Nacos 账号");
    if (profile.driver == K::CloudflareD1) cloudflareD1DatabasePath(profile.database);
    if ((profile.driver == K::CloudflareD1 || profile.driver == K::Salesforce) && profile.password.isEmpty())
        fail("请填写服务 API 访问令牌");
    if (profile.driver == K::DynamoDb || profile.driver == K::Sqs) {
        const auto region = profile.database.isEmpty() ? QString("us-east-1") : profile.database;
        if (!QRegularExpression(R"(^[a-z0-9]+(?:-[a-z0-9]+)+$)").match(region).hasMatch() || region.size() > 64)
            fail("请填写有效的 AWS 区域");
        if (!QRegularExpression("^[A-Za-z0-9]{1,128}$").match(profile.user).hasMatch() || profile.password.isEmpty())
            fail("请填写 AWS Access Key ID 与 Secret Access Key");
    }
    const bool local = QHostAddress(profile.host).isLoopback() || profile.host.compare("localhost",Qt::CaseInsensitive) == 0;
    if (profile.driver == K::ServiceBus && ((!profile.tls && !local) || profile.password.isEmpty() || profile.database.split('/').size() != 3))
        fail("Service Bus 需要 HTTPS、Azure ARM 令牌及订阅 ID / 资源组 / 命名空间");
    if (profile.driver == K::PubSub && !QRegularExpression("^[a-z][a-z0-9-]{2,62}$").match(profile.database).hasMatch())
        fail("请填写有效的 Google Cloud Pub/Sub 项目 ID");
    if (profile.driver == K::PubSub && !local && profile.password.isEmpty())
        fail("Google Cloud Pub/Sub 云端连接需要 OAuth 访问令牌");
    if (profile.driver == K::CosmosDb && ((!profile.tls && !local) || profile.password.isEmpty()))
        fail("Cosmos DB 需要 HTTPS 和 Azure OAuth 访问令牌");
    if (profile.driver == K::RavenDb && profile.database.trimmed().isEmpty())
        fail("请输入要浏览的 RavenDB 数据库名称");
    if (profile.driver == K::RavenDb && profile.ssl.certificateFile.isEmpty() != profile.ssl.keyFile.isEmpty())
        fail("请同时选择 RavenDB 客户端证书及私钥");
    if (profile.driver == K::Firestore) {
        const auto parts = profile.database.split('/');
        static const QRegularExpression project("^[a-z][a-z0-9-]{2,62}$");
        static const QRegularExpression database(R"(^(\(default\)|[a-z0-9][a-z0-9-]{1,62})$)");
        if (parts.size() > 2 || !project.match(parts.first()).hasMatch() ||
            (parts.size() == 2 && !database.match(parts.last()).hasMatch()))
            fail("请填写 Firestore 项目 ID 或项目 ID / 数据库 ID");
        if (!local && profile.password.isEmpty()) fail("Firestore 云端连接需要 OAuth 访问令牌");
    }
    if (!profile.tls && !profile.ssh.enabled && !local && (!profile.user.isEmpty() || !profile.password.isEmpty()))
        fail("远程服务的凭据需要 HTTPS 或 SSH 隧道");
    if (profile.tls && ((profile.driver != K::RavenDb && (!profile.ssl.keyFile.isEmpty() || !profile.ssl.certificateFile.isEmpty())) ||
                        !profile.ssl.ciphers.isEmpty() || !profile.ssl.tlsVersions.isEmpty()))
        fail("此 HTTPS 连接使用服务器名称及 CA 验证");
}

std::unique_ptr<Database> connectHttpService(const ConnectionProfile &profile) {
    return std::make_unique<HttpServiceDatabase>(profile);
}
}
