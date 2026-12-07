#include "database_search_internal.hpp"
#include "navidog/document_commands.hpp"
#include "navidog/etcd_commands.hpp"
#include "navidog/consul_commands.hpp"
#include "navidog/nacos_commands.hpp"
#include "navidog/redis_commands.hpp"
#include "navidog/metadata_cache.hpp"
#include "navidog/vector_service.hpp"
#include "navidog/zookeeper_commands.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QVersionNumber>

namespace navidog::search_detail {
namespace {
bool valueMatches(const QJsonValue& value, const TextMatcher& matcher, QSet<QString>& fields,
                  DatabaseSearchSnippet& sample, int depth = 0) {
    if (depth>64) return false;
    bool found=false;
    if (value.isObject()) {
        const auto object=value.toObject();
        for (auto it=object.begin();it!=object.end();++it) {
            if (matcher.matches(it.key())) fields.insert(it.key());
            found=valueMatches(it.value(),matcher,fields,sample,depth+1)||found;
        }
    } else if (value.isArray()) {
        for (const auto& item:value.toArray()) found=valueMatches(item,matcher,fields,sample,depth+1)||found;
    } else if (!value.isNull() && !value.isUndefined()) {
        const auto text=value.isString()?value.toString():value.isBool()?(value.toBool()?QString("true"):QString("false")):
            QString::number(value.toDouble(),'g',17);
        found=matcher.matches(text);
        if (found && sample.text.isEmpty()) sample = matcher.snippet(text, "数据");
    }
    return found;
}
QString json(const QJsonObject& object) { return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)); }
QString jsonString(const QString& text) {
    const auto bytes=QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(bytes.mid(1,bytes.size()-2));
}
QString readableBytes(const QByteArray& value) {
    const auto text=QString::fromUtf8(value);
    return text.toUtf8()==value && !value.contains('\0') ? text : "0x"+QString::fromLatin1(value.toHex());
}
}

namespace {
DatabaseSearchResult etcdV2Objects(Database& service, const ConnectionProfile& profile,
                                  const DatabaseSearchRequest& request, const Cancellation& cancel,
                                  const DatabaseSearchHitSink& onHit) {
    DatabaseSearchResult out;
    ++out.refreshedScopes;
    const bool names=request.scope.testFlag(DatabaseSearchScope::ObjectNames);
    const bool data=request.scope.testFlag(DatabaseSearchScope::Data);
    const auto includes=[&](const QString& kind) { return request.objectKinds.isEmpty() || request.objectKinds.contains(kind); };
    const auto requestedRoot=request.schema.isEmpty() ? profile.database : request.schema;
    auto root=requestedRoot.isEmpty() ? QString("/") : requestedRoot;
    while (root.size()>1 && root.endsWith('/')) root.chop(1);
    QStringList pending{root};
    QSet<QString> seenDirectories{root};
    const TextMatcher matcher(request);
    qint64 bytes=0;
    int scanned=0;
    const auto warn=[&](const QString& message) {
        ++out.skipped;
        if (out.warnings.size()<10) out.warnings << message.left(500);
    };
    while (!pending.isEmpty() && !cancel->load() && scanned<20000) {
        const auto prefix=pending.takeLast();
        const auto batch=service.execute(json({{"operation",data ? "prefix" : "keys"},{"prefix",prefix}}),
                                         {2048,8*1024*1024,65536},cancel);
        if (batch.cancelled || cancel->load()) break;
        if (!batch.error.isEmpty()) { warn(batch.error); continue; }
        if (batch.truncated || batch.cellTruncated) warn("子目录或键值达到读取上限，搜索结果可能不完整。");
        for (const auto& row : batch.rows) {
            if (cancel->load() || scanned>=20000) break;
            ++scanned;
            const auto key=row.value(0).toString();
            const auto boundary=prefix=="/" ? prefix : prefix+'/';
            if (key.isEmpty() || (key!=prefix && !key.startsWith(boundary)) || key.toUtf8().size()>4096) continue;
            const bool directory=row.value(2).toBool();
            if (directory && !seenDirectories.contains(key)) {
                if (seenDirectories.size()<20000) {
                    seenDirectories.insert(key);
                    pending << key;
                } else if (out.warnings.isEmpty()) warn("搜索达到子目录上限，请缩小起始路径。");
            }
            CatalogNode node;
            node.kind=directory ? "etcdDirectory" : "etcdKey";
            if (!includes(node.kind)) continue;
            ++out.scanned;
            node.name=node.object=key;
            node.schema=directory ? key : key.left(key.lastIndexOf('/')+1);
            node.expandable=directory;
            const auto value=row.value(1).toString();
            const bool matchName=names && matcher.matches(key);
            const bool matchValue=data && !directory && matcher.matches(value);
            if (!matchName && !matchValue) continue;
            QStringList matched;
            if (matchName) matched << "名称";
            if (matchValue) matched << "键值";
            const auto excerpt=matchValue ? matcher.snippet(value,"键值") : DatabaseSearchSnippet{};
            bytes+=2LL*(key.size()+excerpt.text.size());
            if (out.hits.size()>=5000 || bytes>8*1024*1024) {
                warn("搜索结果达到显示上限，请缩小范围。");
                return out;
            }
            DatabaseSearchHit hit{node,matched.size(),previewSql(profile,node),{},matched.join("、"),excerpt.text};
            if (matchName) hit.nameHighlights=matcher.ranges(key);
            hit.matchPreview=excerpt;
            out.hits << hit;
            if (onHit) onHit(hit);
        }
    }
    if (scanned>=20000) warn("搜索达到扫描上限，请缩小起始路径。");
    return out;
}
}

DatabaseSearchResult etcdObjects(Database& service, const ConnectionProfile& profile,
                                 const DatabaseSearchRequest& request, const Cancellation& cancel,
                                 const DatabaseSearchHitSink& onHit) {
    DatabaseSearchResult out;
    const bool names=request.scope.testFlag(DatabaseSearchScope::ObjectNames);
    const bool data=request.scope.testFlag(DatabaseSearchScope::Data);
    if (!names && !data) return out;
    if (profile.driver==DatabaseKind::EtcdV2) return etcdV2Objects(service,profile,request,cancel,onHit);
    if (!request.objectKinds.isEmpty() && !request.objectKinds.contains("etcdKey"))
        return out;
    ++out.refreshedScopes;
    const TextMatcher matcher(request);
    QJsonObject command{{"operation",data ? "prefix" : "keys"},{"prefix",profile.database}};
    QByteArray after;
    qint64 bytes=0;
    constexpr int maxScanned=20000;
    int pageSize=250;
    while (!cancel->load() && out.scanned<maxScanned) {
        const auto page=service.execute(json(command),{qMin(pageSize,maxScanned-out.scanned),4*1024*1024,65536},cancel);
        if (page.cancelled || cancel->load()) break;
        if (!page.error.isEmpty()) {
            if (data && pageSize>1 && page.error.contains("HTTP 响应超过 8 MiB")) {
                pageSize=qMax(1,pageSize/2);
                continue;
            }
            ++out.skipped;
            out.warnings << page.error.left(500);
            break;
        }
        if (page.cellTruncated && out.warnings.isEmpty()) {
            ++out.skipped;
            out.warnings << "部分值超过读取上限，内容搜索结果可能不完整。";
        }
        if (page.rows.isEmpty()) break;
        for (const auto& row : page.rows) {
            if (cancel->load()) break;
            const auto key=row.value(0).toByteArray();
            if (key.isEmpty() || key.size()>4096 || (!after.isEmpty() && key<=after)) {
                ++out.skipped;
                out.warnings << "etcd 分页返回了无效的键顺序，请重试。";
                return out;
            }
            after=key;
            ++out.scanned;
            CatalogNode node;
            node.kind="etcdKey";
            node.name=etcdKeyLabel(key);
            node.schema=profile.database;
            node.expandable=false;
            const auto selector=etcdKeySelector(key);
            node.object=selector.value("key").toString();
            node.key=selector.value("key_b64").toString();
            const auto ranges=names ? matcher.ranges(node.name) : SearchHighlightRanges{};
            const auto value=row.value(1);
            const auto text=value.userType()==QMetaType::QByteArray ? etcdKeyLabel(value.toByteArray()) : value.toString();
            const bool matchName=names && matcher.matches(node.name);
            const bool matchValue=data && matcher.matches(text);
            if (!matchName && !matchValue) continue;
            QStringList matched;
            if (matchName) matched << "键名称";
            if (matchValue) matched << "键值";
            const auto excerpt=matchValue ? matcher.snippet(text,"键值") : DatabaseSearchSnippet{};
            bytes+=2LL*(node.name.size()+excerpt.text.size()+node.key.size());
            if (out.hits.size()>=5000 || bytes>8*1024*1024) {
                ++out.skipped;
                out.warnings << "搜索结果达到显示上限，请缩小范围。";
                return out;
            }
            DatabaseSearchHit hit{node,matched.size(),previewSql(profile,node),{},matched.join("、"),excerpt.text};
            hit.nameHighlights=ranges;
            hit.matchPreview=excerpt;
            out.hits << hit;
            if (onHit) onHit(hit);
        }
        if (!page.truncated || cancel->load()) break;
        if (out.scanned>=maxScanned) {
            ++out.skipped;
            out.warnings << "搜索达到键扫描上限，请缩小连接配置中的键前缀。";
            break;
        }
        if (!command.contains("revision")) {
            const auto revision=page.rows.front().value(5).toLongLong();
            if (revision<1) {
                ++out.skipped;
                out.warnings << "etcd 未返回分页所需的读取 Revision。";
                break;
            }
            command["revision"]=QString::number(revision);
        }
        command["after_b64"]=QString::fromLatin1(after.toBase64());
    }
    return out;
}

DatabaseSearchResult zooKeeperObjects(Database& service,const ConnectionProfile& profile,
                                      const DatabaseSearchRequest& request,const Cancellation& cancel,
                                      const DatabaseSearchHitSink& onHit) {
    DatabaseSearchResult out;
    const bool names=request.scope.testFlag(DatabaseSearchScope::ObjectNames);
    const bool data=request.scope.testFlag(DatabaseSearchScope::Data);
    if ((!names && !data) || (!request.objectKinds.isEmpty() && !request.objectKinds.contains("zooNode"))) return out;
    const auto root=request.schema.isEmpty() ? (profile.database.isEmpty() ? QString("/") : profile.database) : request.schema;
    if (!validZooKeeperPath(root)) {
        ++out.skipped;
        out.warnings << "起始节点路径无效。";
        return out;
    }
    ++out.refreshedScopes;
    const TextMatcher matcher(request);
    QStringList pending{root};
    QSet<QString> seen{root};
    qint64 bytes=0;
    const int scanLimit=data ? 5000 : 20000;
    const auto warn=[&](const QString& message) {
        ++out.skipped;
        if (out.warnings.size()<10) out.warnings << message.left(500);
    };
    while (!pending.isEmpty() && !cancel->load() && out.scanned<scanLimit) {
        const auto path=pending.takeLast();
        if (request.excludeSystemObjects && (path=="/zookeeper" || path.startsWith("/zookeeper/"))) continue;
        ++out.scanned;
        CatalogNode node;
        node.kind="zooNode";
        node.name=node.object=path;
        const auto preview=previewSql(profile,node);
        QStringList matched;
        if (names && matcher.matches(path)) matched << "名称";
        DatabaseSearchSnippet sample;
        bool readChildren=true;
        if (data) {
            const auto current=service.execute(preview,{1,256*1024,65536},cancel);
            if (current.cancelled || cancel->load()) break;
            if (!current.error.isEmpty()) warn(current.error);
            else {
                if (current.cellTruncated) warn("节点数据达到读取上限。");
                const auto first=current.rows.value(0);
                const auto raw=first.value(1).toByteArray();
                const auto text=readableBytes(raw);
                if (!first.value(1).isNull() && matcher.matches(text)) {
                    matched << "节点数据";
                    sample=matcher.snippet(text,"节点数据");
                }
                if (first.size()>3) readChildren=first.value(3).toInt()>0;
            }
        }
        if (!matched.isEmpty()) {
            bytes+=2LL*(path.size()+sample.text.size()+preview.size());
            if (out.hits.size()>=5000 || bytes>8*1024*1024) { warn("搜索结果达到显示上限。"); break; }
            DatabaseSearchHit hit{node,matched.size(),preview,{},matched.join("、"),sample.text};
            if (matched.contains("名称")) hit.nameHighlights=matcher.ranges(path);
            hit.matchPreview=sample;
            out.hits << hit;
            if (onHit) onHit(hit);
        }
        if (cancel->load() || !readChildren) continue;
        const auto children=service.execute(json({{"operation","children"},{"path",path}}),{2048,4*1024*1024,4096},cancel);
        if (children.cancelled || cancel->load()) break;
        if (!children.error.isEmpty()) { warn(children.error); continue; }
        if (children.truncated || children.cellTruncated) warn("子节点目录达到读取上限。");
        for (auto child=children.rows.crbegin(); child!=children.rows.crend(); ++child) {
            const auto name=child->value(0).toString();
            auto qualified=(path=="/" ? QString{} : path)+'/'+name;
            if (name.contains('/') || !validZooKeeperPath(qualified) || seen.contains(qualified)) continue;
            if (seen.size()>=scanLimit*2) {
                warn("目录候选数量达到搜索上限。");
                break;
            }
            seen.insert(qualified);
            pending << std::move(qualified);
        }
    }
    if (!pending.isEmpty() && !cancel->load() && out.scanned>=scanLimit) warn("搜索达到节点扫描上限。");
    return out;
}

DatabaseSearchResult consulObjects(Database& service,const ConnectionProfile& profile,
                                   const DatabaseSearchRequest& request,const Cancellation& cancel,
                                   const DatabaseSearchHitSink& onHit) {
    DatabaseSearchResult out;
    const bool names=request.scope.testFlag(DatabaseSearchScope::ObjectNames);
    const bool values=request.scope.testFlag(DatabaseSearchScope::Data);
    if ((!names && !values) || (!request.objectKinds.isEmpty() && !request.objectKinds.contains("consulKey"))) return out;
    const auto scope=request.schema.isEmpty() ? profile.database : request.schema;
    const auto warn=[&](const QString& message) {
        ++out.skipped;
        if (out.warnings.size()<10) out.warnings << message.left(500);
    };
    ++out.refreshedScopes;
    const auto keys=service.execute(json({{"operation","scanKeys"},{"prefix",scope}}),{20000,8*1024*1024,8192},cancel);
    if (keys.cancelled || cancel->load()) return out;
    if (!keys.error.isEmpty()) { warn(keys.error); return out; }
    if (keys.truncated || keys.cellTruncated) warn("目录达到读取上限或部分键不可见。");
    const TextMatcher match(request);
    qint64 bytes=0;
    for (const auto& record : keys.rows) {
        if (cancel->load()) break;
        if (out.scanned>=(values ? 2000 : 20000)) { warn("搜索达到读取上限，请缩小键前缀。"); break; }
        const auto key=record.value(0).toString();
        if (key.isEmpty() || !key.startsWith(scope)) continue;
        ++out.scanned;
        CatalogNode node;
        node.kind="consulKey";
        node.name=node.object=key;
        node.expandable=false;
        const auto preview=previewSql(profile,node);
        QStringList matched;
        if (names && match.matches(key)) matched << "名称";
        DatabaseSearchSnippet sample;
        if (values) {
            const auto result=service.execute(preview,{1,256*1024,65536},cancel);
            if (result.cancelled || cancel->load()) break;
            if (!result.error.isEmpty()) warn(result.error);
            else {
                if (result.cellTruncated) warn("键值达到读取上限。");
                const auto value=result.rows.value(0).value(1);
                const auto text=readableBytes(value.toByteArray());
                if (!value.isNull() && match.matches(text)) {
                    matched << "键值";
                    sample=match.snippet(text,"键值");
                }
            }
        }
        if (matched.isEmpty()) continue;
        bytes+=2LL*(preview.size()+sample.text.size()+key.size());
        if (out.hits.size()>=5000 || bytes>8*1024*1024) { warn("搜索结果达到显示上限。"); break; }
        DatabaseSearchHit hit{node,matched.size(),preview,{},matched.join("、"),sample.text};
        if (matched.contains("名称")) hit.nameHighlights=match.ranges(key);
        hit.matchPreview=sample;
        out.hits << hit;
        if (onHit) onHit(hit);
    }
    return out;
}

DatabaseSearchResult nacosObjects(Database& service,const ConnectionProfile& profile,const QString& selected,
                                   const DatabaseSearchRequest& request,const Cancellation& cancel,
                                   const DatabaseSearchHitSink& onHit) {
    DatabaseSearchResult out;
    const bool names=request.scope.testFlag(DatabaseSearchScope::ObjectNames);
    const bool comments=request.scope.testFlag(DatabaseSearchScope::Comments);
    const bool data=request.scope.testFlag(DatabaseSearchScope::Data);
    const bool configs=request.objectKinds.isEmpty() || request.objectKinds.contains("nacosConfig");
    const bool namespaceHits=request.objectKinds.isEmpty() || request.objectKinds.contains("nacosNamespace");
    if ((!names && !comments && !data) || (!configs && !namespaceHits)) return out;
    const TextMatcher match(request);
    const auto warn=[&](const QString& error) {
        ++out.skipped;
        if (out.warnings.size()<10) out.warnings << error.left(500);
    };
    const auto run=[&](const QJsonObject& command,QueryLimits limits) {
        return service.execute(json(command),limits,cancel);
    };
    QVector<QVector<QVariant>> namespaces;
    const auto scope=selected.isEmpty() ? profile.database : selected;
    if (scope.isEmpty()) {
        const auto listed=run({{"operation","namespaces"}},{500,2*1024*1024,16384});
        if (listed.cancelled || cancel->load()) return out;
        if (!listed.error.isEmpty()) { warn(listed.error); return out; }
        if (listed.truncated || listed.cellTruncated) warn("命名空间范围达到读取上限。");
        namespaces=listed.rows;
    } else {
        namespaces << QVector<QVariant>{scope,scope};
        if (comments && namespaceHits) {
            const auto detail=run({{"operation","namespace"},{"namespaceId",scope}},{1,256*1024,65536});
            if (!detail.cancelled && detail.error.isEmpty() && !detail.rows.isEmpty()) namespaces=detail.rows;
        }
    }
    qint64 bytes=0;
    int opened=0;
    const auto publish=[&](const CatalogNode& node,const QStringList& matched,const DatabaseSearchSnippet& preview) {
        if (matched.isEmpty()) return true;
        const auto script=previewSql(profile,node);
        bytes+=2LL*(script.size()+preview.text.size()+node.name.size()+node.database.size());
        if (out.hits.size()>=5000 || bytes>8*1024*1024) { warn("搜索结果达到显示上限。"); return false; }
        DatabaseSearchHit hit{node,matched.size(),script,{},matched.join("、"),preview.text};
        if (matched.contains("名称")) hit.nameHighlights=match.ranges(node.name);
        hit.matchPreview=preview;
        out.hits << hit;
        if (onHit) onHit(hit);
        return true;
    };
    for (const auto& row : namespaces) {
        if (cancel->load()) break;
        const auto namespaceId=row.value(0).toString();
        if (namespaceId.isEmpty()) continue;
        if (namespaceHits && (names || comments)) {
            CatalogNode node;
            node.kind="nacosNamespace";
            node.name=row.value(1).toString();
            node.database=node.object=namespaceId;
            ++out.scanned;
            QStringList matched;
            DatabaseSearchSnippet sample;
            if (names && (match.matches(node.name) || match.matches(namespaceId))) matched << "名称";
            if (comments && match.matches(row.value(2).toString())) {
                matched << "注释";
                sample=match.snippet(row.value(2).toString(),"注释");
            }
            if (!publish(node,matched,sample)) return out;
        }
        if (!configs) continue;
        ++out.refreshedScopes;
        int page=1;
        QSet<QString> seen;
        while (page && !cancel->load()) {
            const auto listed=run({{"operation","configs"},{"namespaceId",namespaceId},{"pageNo",page},{"pageSize",200}},
                                {200,2*1024*1024,16384});
            if (listed.cancelled || cancel->load()) return out;
            if (!listed.error.isEmpty()) { warn(listed.error); break; }
            if (listed.truncated || listed.cellTruncated) warn("配置列表达到读取上限。");
            for (const auto& config : listed.rows) {
                if (cancel->load()) return out;
                if (out.scanned>=20000 || opened>=2000) { warn("搜索达到读取上限，请缩小命名空间。"); return out; }
                CatalogNode node;
                node.kind="nacosConfig";
                node.name=node.object=config.value(0).toString();
                node.schema=config.value(1).toString();
                node.database=namespaceId;
                const auto identity=node.schema+QChar(0)+node.object;
                if (node.name.isEmpty() || node.schema.isEmpty() || seen.contains(identity)) continue;
                seen.insert(identity);
                ++out.scanned;
                QStringList matched;
                DatabaseSearchSnippet sample;
                if (names && match.matches(node.name)) matched << "名称";
                if (comments || data) {
                    ++opened;
                    const auto detail=run(nacosNodeCommand(node),{1,1024*1024,262144});
                    if (detail.cancelled || cancel->load()) return out;
                    if (!detail.error.isEmpty()) warn(detail.error);
                    else if (!detail.rows.isEmpty()) {
                        const auto row=detail.rows.first();
                        const auto description=QJsonDocument::fromJson(row.value(8).toString().toUtf8()).object().value("desc").toString();
                        if (comments && match.matches(description)) {
                            matched << "注释";
                            sample=match.snippet(description,"注释");
                        }
                        const auto content=row.value(3).toString();
                        if (data && match.matches(content)) {
                            matched << "数据";
                            if (sample.text.isEmpty()) sample=match.snippet(content,"数据");
                        }
                        if (detail.cellTruncated) warn("配置内容达到读取上限。");
                    }
                }
                if (!publish(node,matched,sample)) return out;
            }
            if (listed.nativeNextPage && (page>=100 || listed.rows.isEmpty())) {
                warn("配置分页达到读取上限。");
                break;
            }
            page=listed.nativeNextPage;
        }
    }
    return out;
}

DatabaseSearchResult vectorObjects(const ConnectionProfile& profile, const QString& selected,
                                   const DatabaseSearchRequest& request, const QString& cachePath,
                                   bool canRefresh, const Cancellation& cancel, const DatabaseSearchHitSink& onHit) {
    DatabaseSearchResult out;
    const bool names = request.scope.testFlag(DatabaseSearchScope::ObjectNames);
    const bool comments = request.scope.testFlag(DatabaseSearchScope::Comments);
    if (!names && !comments) return out;
    const auto includes = [&](const QString& kind) {
        return request.objectKinds.isEmpty() || request.objectKinds.contains(kind);
    };
    const bool fields = includes("vectorField");
    const bool indexes = includes("vectorIndex");
    const bool propertyIndexes = profile.driver == DatabaseKind::Weaviate && includes("vectorPropertyIndex");
    const bool partitions = profile.driver == DatabaseKind::Milvus && includes("vectorPartition");
    const bool tenants = profile.driver == DatabaseKind::Weaviate && includes("vectorTenant");
    const bool collections = includes("vectorCollection");
    const bool aliases = (profile.driver == DatabaseKind::Qdrant || profile.driver == DatabaseKind::Weaviate) &&
        includes("vectorAlias");
    const bool namespaced = vectorUsesDatabaseNamespace(profile.driver);
    const bool chroma = profile.driver == DatabaseKind::ChromaDb;
    const bool collectionChildren = collections || fields || indexes || propertyIndexes || partitions || tenants;
    const bool needsChildren = collectionChildren || aliases;
    const QString cacheScope = QString(chroma ? "navidog-chroma-search-v1" : "navidog-vector-search") + (fields ? "-fields" : "") +
        (indexes ? "-indexes" : "") + (propertyIndexes ? "-property-indexes" : "") +
        (partitions ? "-partitions" : "") + (tenants ? "-tenants" : "") +
        (aliases ? "-aliases" : "") +
        (comments ? "-comments" : "");
    const auto warn = [&](const QString& message) {
        ++out.skipped;
        if (out.warnings.size() < 10) out.warnings << message.left(500);
    };
    std::unique_ptr<MetadataStore> cache;
    if (!cachePath.isEmpty()) try {
        cache = std::make_unique<MetadataStore>(cachePath);
    } catch (const std::exception&) { warn("向量对象缓存暂不可用。"); }
    const auto identity = metadataIdentity(profile);
    const TextMatcher matcher(request);
    qint64 bytes = 0;
    const auto match = [&](const CatalogNode& node) {
        if (!includes(node.kind) || (request.excludeSystemObjects && node.kind=="vectorPartition" && node.key=="_default"))
            return;
        ++out.scanned;
        const auto nameRanges = names ? matcher.ranges(node.name) : SearchHighlightRanges{};
        const bool hitComment = comments && matcher.matches(node.comment);
        if (nameRanges.isEmpty() && !hitComment && (!names || !matcher.matches(node.name))) return;
        QStringList matched;
        if (!nameRanges.isEmpty() || (names && matcher.matches(node.name))) matched << "名称";
        if (hitComment) matched << "注释";
        const auto sample = hitComment ? matcher.snippet(node.comment, "注释") : DatabaseSearchSnippet{};
        DatabaseSearchHit hit{node, matched.size(), previewSql(profile,node), {}, matched.join("、"), sample.text};
        hit.nameHighlights = nameRanges;
        hit.matchPreview = sample;
        bytes += 2LL * (node.name.size() + node.comment.size() + node.database.size() + node.object.size());
        out.hits << hit;
        if (onHit) onHit(hit);
    };
    const auto limitReached = [&] { return out.hits.size() >= 5000 || out.scanned >= 20000 || bytes >= 8 * 1024 * 1024; };
    auto target = profile;
    target.readOnly = true;
    target.advanced.initialSql.clear();
    target.advanced.connectTimeout = qBound(1, target.advanced.connectTimeout, 5);
    target.advanced.readTimeout = qBound(1, target.advanced.readTimeout > 0 ? target.advanced.readTimeout : 10, 15);
    std::unique_ptr<Database> service;
    const auto connection = [&]() -> Database& {
        if (!service) service = connectDatabase(target);
        return *service;
    };
    QStringList databases;
    QHash<QString,CatalogNode> databaseNodes;
    bool databaseListRead = false;
    if (!namespaced) databases << QString{};
    else if (!selected.isEmpty()) databases << selected;
    else if (canRefresh) try {
        CatalogNode root;
        root.kind = "vectorDatabases";
        const auto catalog = loadCatalog(connection(), target, root, cancel);
        if (!catalog.error.isEmpty()) throw std::runtime_error(catalog.error.toStdString());
        databaseListRead = !catalog.cancelled;
        if (catalog.truncated) warn("数据库目录达到读取上限。");
        for (const auto& node : catalog.nodes) {
            databases << node.database;
            if (chroma) databaseNodes.insert(node.database,node);
        }
    } catch (const std::exception& error) { warn(QString::fromUtf8(error.what())); }
    if (databases.isEmpty() && !databaseListRead && !cancel->load()) {
        if (cache) try {
            for (const auto& scope : cache->searchScopes(profile))
                if (scope.second == cacheScope) databases << scope.first;
        } catch (const std::exception&) { warn("向量对象缓存暂不可用。"); }
        const auto fallback = vectorProfileNamespace(profile);
        if (canRefresh || databases.isEmpty()) databases << fallback;
    }
    databases.removeDuplicates();
    for (const auto& name : databases) {
        if (cancel->load() || limitReached()) break;
        auto database = databaseNodes.value(name);
        database.kind = namespaced ? "vectorDatabase" : "vectorCollections";
        database.database = name;
        database.name = chroma ? name.section('/',-1) : name;
        if (namespaced) match(database);
        if (!needsChildren || limitReached()) continue;
        const auto key = metadataKey(profile, name, cacheScope);
        qint64 generation = -1;
        if (cache) try {
            generation = cache->generation(profile.id);
            const auto snapshot = cache->load(key);
            const auto now = QDateTime::currentMSecsSinceEpoch();
            if (!request.refreshVectorCatalog && snapshot && snapshot->identity == identity && !snapshot->invalidated && snapshot->tablesComplete &&
                snapshot->refreshedMs >= now - MetadataSnapshot::ttlMs && snapshot->refreshedMs <= now) {
                ++out.cachedScopes;
                for (const auto& object : snapshot->objects) {
                    if (cancel->load() || limitReached()) break;
                    CatalogNode node = database;
                    node.kind = object.kind;
                    node.name = object.name;
                    node.comment = object.comments;
                    node.object = node.kind == "vectorCollection" ? node.name : object.type;
                    node.expandable = node.kind == "vectorCollection";
                    if (profile.driver==DatabaseKind::Weaviate && node.kind=="vectorCollection") {
                        node.tableProperties["vectorTenants"] = object.type=="multiTenant";
                        node.tableProperties["vectorAliasesEnabled"] = QVersionNumber::fromString(snapshot->serverVersion) >= QVersionNumber(1,32);
                    }
                    if (profile.driver==DatabaseKind::Weaviate && (node.kind=="vectorCollection" || node.kind=="vectorField"))
                        node.tableProperties["vectorPropertyIndexes"] = QVersionNumber::fromString(snapshot->serverVersion) >= QVersionNumber(1,41);
                    if (!node.expandable) node.key = node.name;
                    if (chroma) {
                        if (node.kind == "vectorCollection") node.key = object.definition;
                        node.tableProperties["vectorCollectionId"] = object.definition;
                    }
                    match(node);
                }
                continue;
            }
        } catch (const std::exception&) { warn("无法读取向量对象缓存。"); }
        if (!canRefresh) { warn("请打开连接以刷新向量对象目录。"); continue; }
        try {
            auto& db = connection();
            MetadataSnapshot snapshot;
            snapshot.key = key;
            snapshot.profileId = profile.id;
            snapshot.identity = identity;
            snapshot.database = name;
            snapshot.schema = cacheScope;
            snapshot.driver = profile.driver;
            snapshot.serverVersion = db.serverVersion();
            snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
            snapshot.definitionsRead = true;
            snapshot.commentsRead = comments;
            bool complete = true;
            const auto list = [&](const CatalogNode& parent) {
                auto result = loadCatalog(db,target,parent,cancel);
                if (!result.error.isEmpty()) { complete = false; warn(result.error); }
                else if (result.truncated) { complete = false; warn("向量对象目录达到读取上限。"); }
                return result.nodes;
            };
            const auto record = [&](const CatalogNode& node) {
                MetadataObject object;
                object.key = metadataObjectFingerprint(node.kind, node.object, node.name);
                object.kind = node.kind;
                object.database = node.database;
                object.name = node.name;
                if (profile.driver==DatabaseKind::Weaviate && node.kind=="vectorCollection")
                    object.type = node.tableProperties.value("vectorTenants").toBool() ? "multiTenant" : "collection";
                else object.type = node.object;
                if (chroma) object.definition = node.tableProperties.value("vectorCollectionId").toString();
                object.comments = node.comment;
                snapshot.objects << std::move(object);
                match(node);
            };
            if (aliases && (profile.driver!=DatabaseKind::Weaviate || QVersionNumber::fromString(db.serverVersion()) >= QVersionNumber(1,32))) {
                CatalogNode root;
                root.kind = "vectorAliases";
                for (const auto& alias : list(root)) {
                    if (cancel->load() || limitReached()) { complete = false; break; }
                    record(alias);
                }
            }
            const auto collectionNodes = collectionChildren ? list(database) : QVector<CatalogNode>{};
            for (auto collection : collectionNodes) {
                if (cancel->load() || limitReached() || snapshot.objects.size() >= 20000) { complete = false; break; }
                if (comments && collections && profile.driver!=DatabaseKind::Weaviate && !chroma) {
                    const auto properties = db.execute(definitionSql(profile,collection),{512,2*1024*1024,65536},cancel);
                    if (!properties.error.isEmpty() || properties.truncated || properties.cellTruncated) {
                        complete = false;
                        warn(properties.error.isEmpty() ? QString("集合属性已截断。") : properties.error);
                    } else {
                        for (const auto& row : properties.rows) {
                            if (row.value(0).toString()=="description") collection.comment=row.value(1).toString();
                            if (profile.driver==DatabaseKind::Qdrant && row.value(0).toString()=="config")
                                collection.comment=QJsonDocument::fromJson(row.value(1).toString().toUtf8()).object()
                                    .value("metadata").toObject().value("description").toString();
                        }
                    }
                }
                record(collection);
                if (!fields && !indexes && !propertyIndexes && !partitions && !tenants) continue;
                for (const auto& folder : list(collection)) {
                    if (cancel->load() || limitReached()) { complete = false; break; }
                    if ((fields && folder.kind=="vectorFields") || (indexes && folder.kind=="vectorIndexes") ||
                        (partitions && folder.kind=="vectorPartitions") || (tenants && folder.kind=="vectorTenants") ||
                        (propertyIndexes && folder.kind=="vectorPropertyIndexes")) {
                        for (const auto& child : list(folder)) {
                            if (cancel->load() || limitReached() || snapshot.objects.size() >= 20000) { complete = false; break; }
                            record(child);
                        }
                    }
                }
            }
            ++out.refreshedScopes;
            if (cache && generation >= 0 && complete && !cancel->load()) {
                snapshot.tablesComplete = true;
                snapshot.commentsComplete = comments;
                try { cache->replace(snapshot, generation); }
                catch (const std::exception&) { warn("向量对象缓存已变更或达到写入上限。"); }
            }
        } catch (const std::exception& error) { warn(QString::fromUtf8(error.what())); }
    }
    if (limitReached()) warn("向量对象搜索达到处理上限，请缩小范围。");
    return out;
}

DatabaseSearchResult commands(const ConnectionProfile& profile,const QString& selected,const DatabaseSearchRequest& request,
                             const Cancellation& cancel, const DatabaseSearchHitSink& onHit) {
    DatabaseSearchResult out;
    const bool names = request.scope.testFlag(DatabaseSearchScope::ObjectNames);
    const bool data = request.scope.testFlag(DatabaseSearchScope::Data);
    const bool comments = request.scope.testFlag(DatabaseSearchScope::Comments);
    const bool inferFields = names && request.inferDocumentFields;
    const bool redis = isRedisFamily(profile.driver);
    const bool collections=!redis && (request.objectKinds.isEmpty() || request.objectKinds.contains("mongoCollection"));
    const bool indexes=isMongoFamily(profile.driver) && request.objectKinds.contains("index") && names;
    if (!(redis ? request.objectKinds.isEmpty() || request.objectKinds.contains("redisKey") : collections || indexes))
        return out;
    if (!names && !data && (redis || !comments)) {
        if (redis) out.warnings << "Redis 没有 SQL 对象定义或注释，可搜索键名称和数据";
        return out;
    }
    const TextMatcher matcher(request);
    auto target=profile; target.advanced.initialSql.clear();
    const auto warn=[&](const QString& text) { ++out.skipped; if(out.warnings.size()<10)out.warnings<<text.left(500); };
    const auto query=[&](Database& db,const QString& text,int rows=2000) {
        auto result=db.execute(text,{rows,8*1024*1024,65536},cancel);
        if(!result.error.isEmpty())throw std::runtime_error(result.error.toStdString());
        if(result.truncated||result.cellTruncated)warn("搜索读取达到上限，结果可能不完整，请缩小范围");
        return result;
    };
    QStringList databases;
    std::unique_ptr<Database> discovery;
    if(selected.isEmpty())discovery=connectDatabase(target);
    if(!selected.isEmpty())databases<<selected;
    else if(isMongoFamily(profile.driver)) {
        try {
            for(const auto& row:query(*discovery,mongoCatalogCommand("listDatabases")).rows)
                databases<<QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object()["name"].toString();
        } catch(const std::exception& e) { warn(QString::fromUtf8(e.what())); }
    } else if (profile.driver==DatabaseKind::Valkey) {
        const auto catalog=discovery->nativeCatalog({},cancel);
        if (!catalog.error.isEmpty()) warn(catalog.error);
        if (catalog.truncated) warn("Valkey 逻辑库目录达到读取上限。");
        for (const auto& node:catalog.nodes) {
            if (node.kind!="redisDatabase") continue;
            const auto count=node.tableProperties.value("REDIS_KEY_COUNT");
            if (!count.isValid() || count.toLongLong()>0) databases<<node.database;
        }
    } else {
        databases<<(profile.database.isEmpty()?QString("0"):profile.database);
        try {
            const auto info=query(*discovery,"INFO KEYSPACE");
            const QRegularExpression dbPattern("(?:^|\\n)db([0-9]+):");
            for(const auto& row:info.rows)for(const auto& cell:row) {
                auto matches=dbPattern.globalMatch(cell.toString());
                while(matches.hasNext())databases<<matches.next().captured(1);
            }
        } catch(const std::exception& e) { warn("无法读取其他 Redis 数据库："+QString::fromUtf8(e.what())); }
    }
    if(databases.isEmpty()&&!profile.database.isEmpty())databases<<profile.database;
    databases.removeDuplicates();
    discovery.reset();
    qint64 bytes=0;
    for(const auto& database:databases) {
        if(cancel->load())break;
        if (request.excludeSystemObjects && isSystemDatabase(profile.driver, database)) continue;
        target.database=database;
        try {
            auto db=connectDatabase(target);
            ++out.refreshedScopes;
            if (redis) {
                const auto matchKey=[&](const QByteArray& key) {
                    ++out.scanned;
                    QStringList matched;
                    qint64 count=0;
                    const auto decoded=QString::fromUtf8(key);
                    const auto keyName=decoded.toUtf8()==key && !decoded.contains(QChar(0))
                        ? decoded : quoteRedisArgument(key);
                    const auto nameHighlights = names ? matcher.ranges(keyName) : SearchHighlightRanges{};
                    DatabaseSearchSnippet matchPreview;
                    if (!nameHighlights.isEmpty()) { ++count; matched << "键名称"; }
                    if(data) {
                        const auto values=db->redisPreview(key,{100,1024*1024,65536},cancel);
                        if (!values.error.isEmpty()) {
                            warn(database + " · " + values.error);
                        } else {
                            if (values.truncated || values.cellTruncated) warn(database + " · Redis 值读取达到上限");
                            const int valueColumn = values.redisType == "string" || values.redisType == "set" ||
                                                    values.redisType == "zset" ? 0 : 1;
                            qint64 hits = 0;
                            for (const auto& row : values.rows) {
                                if (row.size() <= valueColumn || row[valueColumn].isNull()) continue;
                                const auto text = row[valueColumn].toString();
                                if (!matcher.matches(text)) continue;
                                ++hits;
                                if (matchPreview.text.isEmpty()) matchPreview = matcher.snippet(text, "键值");
                            }
                            if (hits) {
                                count += hits;
                                matched << "数据";
                            }
                        }
                    }
                    if(!count) return true;
                    CatalogNode node;node.kind="redisKey";node.database=database;
                    node.name=node.object=keyName;node.key=QString::fromLatin1(key.toBase64());
                    const auto preview="TYPE "+quoteRedisArgument(key);
                    bytes+=2LL*(preview.size()+node.name.size()+matchPreview.text.size()) +
                        qsizetype(sizeof(QPair<int, int>)) * (nameHighlights.size()+matchPreview.highlights.size());
                    if(out.hits.size()>=2000||bytes>8*1024*1024){warn("搜索结果达到显示上限");return false;}
                    out.hits.push_back({node,count,preview,{},matched.join("、"),{},{},nameHighlights,matchPreview});
                    if (onHit) onHit(out.hits.back());
                    return true;
                };
                RedisScanRequest scan;
                QSet<QByteArray> seen;
                qint64 keyBytes=0;
                bool complete=false;
                bool ignoredKeys=false;
                for (int index=0;index<256 && !cancel->load();++index) {
                    const auto page=db->redisScan(scan,{4096,8*1024*1024,8192},cancel);
                    if (page.cancelled || cancel->load()) break;
                    if (!page.error.isEmpty()) throw std::runtime_error(page.error.toStdString());
                    ignoredKeys|=page.truncated || page.cellTruncated;
                    bool hitBudget=false;
                    for (const auto& row:page.rows) {
                        if (cancel->load()) break;
                        const auto key=row.value(0).toByteArray();
                        if (seen.contains(key)) continue;
                        keyBytes+=key.size()+64;
                        if (seen.size()>=20000 || keyBytes>8*1024*1024) {
                            hitBudget=true;
                            break;
                        }
                        seen.insert(key);
                        if (!matchKey(key)) return out;
                    }
                    if (hitBudget) break;
                    scan.cursor=page.redisNextCursor;
                    if (scan.cursor.isEmpty() || scan.cursor=="0") { complete=true; break; }
                }
                if ((!complete || ignoredKeys) && !cancel->load())
                    warn(database+" · Redis 键扫描达到上限，可缩小范围或在键浏览器中继续扫描。");
            } else {
                for(const auto& row:query(*db,"{\"listCollections\":1,\"authorizedCollections\":true}").rows) {
                    if(cancel->load())break;
                    const auto info=QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object();
                    const auto name=info["name"].toString();if(name.isEmpty())continue;
                    if (request.excludeSystemObjects && name.startsWith("system.")) continue;
                    CatalogNode node;node.kind="mongoCollection";node.database=database;node.name=node.object=name;
                    node.detail=info.value("type").toString();
                    if (indexes && node.detail!="view") {
                        try {
                            for (const auto& indexRow:query(*db,mongoCatalogCommand("listIndexes",name),1000).rows) {
                                if (cancel->load()) break;
                                const auto spec=QJsonDocument::fromJson(indexRow.value(0).toString().toUtf8()).object();
                                const auto index=mongoIndexNode(node,spec);
                                if (index.name.isEmpty()) continue;
                                ++out.scanned;
                                const auto highlights=matcher.ranges(index.name);
                                if (highlights.isEmpty()) continue;
                                const auto command=mongoCatalogCommand("listIndexes",name);
                                bytes+=2LL*(index.name.size()+name.size()+command.size());
                                if (out.hits.size()>=2000 || bytes>8*1024*1024) {
                                    warn("搜索结果达到显示上限");
                                    return out;
                                }
                                out.hits.push_back({index,1,command,{},"索引名称",{},{},highlights,{}});
                                if (onHit) onHit(out.hits.back());
                            }
                        } catch (const std::exception& error) {
                            if (!cancel->load()) warn(database+"."+name+" · "+QString::fromUtf8(error.what()));
                        }
                    }
                    if (!collections) continue;
                    ++out.scanned;
                    qint64 count=0;QStringList matched;
                    const auto nameHighlights = names ? matcher.ranges(name) : SearchHighlightRanges{};
                    DatabaseSearchSnippet matchPreview;
                    if (!nameHighlights.isEmpty()) { ++count; matched << "集合名称"; }
                    const auto source = json(info);
                    if (comments) {
                        auto options = matcher.snippet(json(info["options"].toObject()), "集合选项");
                        if (!options.text.isEmpty()) {
                            ++count; matched << "注释 / 选项";
                            if (matchPreview.text.isEmpty()) matchPreview = std::move(options);
                        }
                    }
                    QJsonArray ids;QSet<QString> fields;
                    DatabaseSearchSnippet dataPreview;
                    if(data||inferFields) {
                        // Bounded document scan; literal comparisons preserve %, _, and regex characters.
                        const auto docs=query(*db,"{\"find\":"+jsonString(name)+",\"limit\":2001,\"maxTimeMS\":10000}",2000);
                        qint64 records=0;
                        for(const auto& doc:docs.rows) {
                            const auto object=QJsonDocument::fromJson(doc.value(0).toString().toUtf8()).object();
                            if(valueMatches(object,matcher,fields,dataPreview)&&data) {
                                ++records;if(ids.size()<100&&object.contains("_id"))ids<<object["_id"];
                            }
                        }
                        if (inferFields && !fields.isEmpty()) {
                            count += fields.size(); matched << "字段";
                            if (matchPreview.text.isEmpty()) {
                                auto fieldNames = fields.values();
                                fieldNames.sort();
                                matchPreview = matcher.snippet(fieldNames.front(), "字段");
                            }
                        }
                        if (records) {
                            count += records; matched << "数据";
                            if (matchPreview.text.isEmpty()) matchPreview = std::move(dataPreview);
                        }
                    }
                    if(!count)continue;
                    const auto preview=ids.isEmpty()?QString{}:"{\"find\":"+jsonString(name)+",\"filter\":"+
                        json(QJsonObject{{"_id",QJsonObject{{"$in",ids}}}})+",\"limit\":100}";
                    bytes+=2LL*(source.size()+preview.size()+name.size()+matchPreview.text.size()) +
                        qsizetype(sizeof(QPair<int, int>)) * (nameHighlights.size()+matchPreview.highlights.size());
                    if(out.hits.size()>=2000||bytes>8*1024*1024){warn("搜索结果达到显示上限");return out;}
                    out.hits.push_back({node,count,preview,preview.isEmpty()?source:QString{},matched.join("、"),{},{},
                                        nameHighlights,matchPreview});
                    if (onHit) onHit(out.hits.back());
                }
            }
        } catch(const std::exception& e){if(!cancel->load())warn(database+" · "+QString::fromUtf8(e.what()));}
    }
    if (redis && data) warn("Redis 值搜索每个键最多读取 100 项、每项 64 KiB；超出部分请使用命令查询");
    return out;
}
}
