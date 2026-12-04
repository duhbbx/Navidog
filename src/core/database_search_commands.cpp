#include "database_search_internal.hpp"
#include "navidog/document_commands.hpp"
#include "navidog/redis_commands.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>

namespace navidog::search_detail {
namespace {
using K = DatabaseKind;
bool match(const QString& value, const DatabaseSearchRequest& r) {
    if (r.mode == DatabaseSearchMode::Exact) return value.compare(r.text,Qt::CaseInsensitive)==0;
    if (r.mode == DatabaseSearchMode::StartsWith) return value.startsWith(r.text,Qt::CaseInsensitive);
    return value.contains(r.text,Qt::CaseInsensitive);
}
bool valueMatches(const QJsonValue& value, const DatabaseSearchRequest& r, QSet<QString>& fields, int depth=0) {
    if (depth>64) return false;
    bool found=false;
    if (value.isObject()) {
        const auto object=value.toObject();
        for (auto it=object.begin();it!=object.end();++it) {
            if (match(it.key(),r)) fields.insert(it.key());
            found=valueMatches(it.value(),r,fields,depth+1)||found;
        }
    } else if (value.isArray()) {
        for (const auto& item:value.toArray()) found=valueMatches(item,r,fields,depth+1)||found;
    } else if (!value.isNull() && !value.isUndefined()) {
        const auto text=value.isString()?value.toString():value.isBool()?(value.toBool()?QString("true"):QString("false")):
            QString::number(value.toDouble(),'g',17);
        found=match(text,r);
    }
    return found;
}
QString json(const QJsonObject& object) { return QString::fromUtf8(QJsonDocument(object).toJson(QJsonDocument::Compact)); }
QString jsonString(const QString& text) {
    const auto bytes=QJsonDocument(QJsonArray{text}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(bytes.mid(1,bytes.size()-2));
}
}
DatabaseSearchResult commands(const ConnectionProfile& profile,const QString& selected,const DatabaseSearchRequest& request,
                             const Cancellation& cancel) {
    DatabaseSearchResult out;
    const bool all=request.scope==DatabaseSearchScope::All;
    const bool names=all||request.scope==DatabaseSearchScope::ObjectNames;
    const bool data=all||request.scope==DatabaseSearchScope::Data;
    const bool definitions=all||request.scope==DatabaseSearchScope::ObjectDefinitions;
    const bool comments=all||request.scope==DatabaseSearchScope::Comments;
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
    else if(profile.driver==K::MongoDb) {
        try {
            for(const auto& row:query(*discovery,mongoCatalogCommand("listDatabases")).rows)
                databases<<QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object()["name"].toString();
        } catch(const std::exception& e) { warn(QString::fromUtf8(e.what())); }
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
        target.database=database;
        try {
            auto db=connectDatabase(target);
            ++out.refreshedScopes;
            if(isRedisFamily(profile.driver)) {
                if(request.scope==DatabaseSearchScope::ObjectDefinitions||request.scope==DatabaseSearchScope::Comments)continue;
                const auto keys=db->redisKeys({20000,8*1024*1024,4096},cancel);
                if(!keys.error.isEmpty())throw std::runtime_error(keys.error.toStdString());
                if(keys.truncated||keys.cellTruncated)warn("Redis 键扫描达到上限，结果可能不完整");
                for(const auto& row:keys.rows) {
                    if(cancel->load())break;
                    ++out.scanned;
                    const auto key=row.value(0).toByteArray();
                    QStringList matched;
                    qint64 count=0;
                    if(names&&match(QString::fromUtf8(key),request)){++count;matched<<"键名称";}
                    if(data) {
                        const auto values=db->redisPreview(key,{100,1024*1024,65536},cancel);
                        if(!values.error.isEmpty()){warn(database+" · "+values.error);continue;}
                        if(values.truncated||values.cellTruncated)warn(database+" · Redis 值读取达到上限");
                        qint64 hits=0;
                        for(const auto& value:values.rows)if(match(value.value(1).toString(),request))++hits;
                        if(hits){count+=hits;matched<<"数据";}
                    }
                    if(!count)continue;
                    CatalogNode node;node.kind="redisKey";node.database=database;
                    node.name=node.object=QString::fromUtf8(key);node.key=QString::fromLatin1(key.toBase64());
                    const auto preview="TYPE "+quoteRedisArgument(key);
                    bytes+=2LL*(preview.size()+node.name.size());
                    if(out.hits.size()>=2000||bytes>8*1024*1024){warn("搜索结果达到显示上限");return out;}
                    out.hits.push_back({node,count,preview,{},matched.join("、"),{}});
                }
            } else {
                for(const auto& row:query(*db,"{\"listCollections\":1,\"authorizedCollections\":true}").rows) {
                    if(cancel->load())break;
                    const auto info=QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object();
                    const auto name=info["name"].toString();if(name.isEmpty())continue;
                    ++out.scanned;
                    qint64 count=0;QStringList matched;
                    if(names&&match(name,request)){++count;matched<<"集合名称";}
                    QString source=json(info);
                    if(definitions) {
                        try { for(const auto& index:query(*db,mongoCatalogCommand("listIndexes",name)).rows)
                            source+='\n'+index.value(0).toString(); }
                        catch(const std::exception& e){warn(database+" / "+name+" · "+QString::fromUtf8(e.what()));}
                        if(match(source,request)){++count;matched<<"定义";}
                    }
                    if(comments&&match(json(info["options"].toObject()),request)){++count;matched<<"注释 / 选项";}
                    QJsonArray ids;QSet<QString> fields;
                    if(data||names) {
                        // Bounded document scan; literal comparisons preserve %, _, and regex characters.
                        const auto docs=query(*db,"{\"find\":"+jsonString(name)+",\"limit\":2001,\"maxTimeMS\":10000}",2000);
                        qint64 records=0;
                        for(const auto& doc:docs.rows) {
                            const auto object=QJsonDocument::fromJson(doc.value(0).toString().toUtf8()).object();
                            if(valueMatches(object,request,fields)&&data) {
                                ++records;if(ids.size()<100&&object.contains("_id"))ids<<object["_id"];
                            }
                        }
                        if(names&&!fields.isEmpty()){count+=fields.size();matched<<"字段";}
                        if(records){count+=records;matched<<"数据";}
                    }
                    if(!count)continue;
                    CatalogNode node;node.kind="mongoCollection";node.database=database;node.name=node.object=name;
                    const auto preview=ids.isEmpty()?QString{}:"{\"find\":"+jsonString(name)+",\"filter\":"+
                        json(QJsonObject{{"_id",QJsonObject{{"$in",ids}}}})+",\"limit\":100}";
                    bytes+=2LL*(source.size()+preview.size()+name.size());
                    if(out.hits.size()>=2000||bytes>8*1024*1024){warn("搜索结果达到显示上限");return out;}
                    out.hits.push_back({node,count,preview,preview.isEmpty()?source:QString{},matched.join("、"),{}});
                }
            }
        } catch(const std::exception& e){if(!cancel->load())warn(database+" · "+QString::fromUtf8(e.what()));}
    }
    if(isRedisFamily(profile.driver)&&data)warn("Redis 值搜索每个键最多读取 100 项、每项 64 KiB；超出部分请使用命令查询");
    if(isRedisFamily(profile.driver)&&(request.scope==DatabaseSearchScope::ObjectDefinitions||request.scope==DatabaseSearchScope::Comments))
        warn("Redis 没有 SQL 对象定义或注释，可搜索键名称和数据");
    return out;
}
}
