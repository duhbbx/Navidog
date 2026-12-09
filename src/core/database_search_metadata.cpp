#include "quesail/kwdb.hpp"
#include "quesail/questdb.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/kylin_catalog.hpp"
#include "postgres_catalog_names.hpp"
#include "quesail/package_design.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/cql_indexes.hpp"
#include "quesail/vendor_routines.hpp"
#include "quesail/manticore.hpp"
#include "database_search_internal.hpp"
#include "ignite3_objects.hpp"
#include "ignite2_objects.hpp"
#include "table_design_internal.hpp"
#include <QHash>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>

namespace quesail::search_detail {
namespace {
using K = DatabaseKind;
QString lit(const QString& value, K kind) {
    if(usesTranswarpWarehouse(kind)){auto text=value;text.replace("\\","\\\\");text.replace("'","\\'");return "'"+text+"'";}
    return literal(value, kind);
}
}
MetadataSnapshot collectQuestDb(Database& db, const ConnectionProfile& profile, const Cancellation& cancel,
                                bool fields, bool indexes) {
    MetadataSnapshot snapshot;
    snapshot.driver = profile.driver;
    snapshot.profileId = profile.id;
    snapshot.database = profile.database;
    snapshot.identity = metadataIdentity(profile);
    snapshot.key = metadataKey(profile,profile.database,{});
    snapshot.refreshedMs = QDateTime::currentMSecsSinceEpoch();
    snapshot.serverVersion = db.serverVersion();
    snapshot.verified = true;
    snapshot.tablesComplete = snapshot.routinesComplete = snapshot.commentsRead = snapshot.commentsComplete =
        snapshot.definitionsRead = snapshot.definitionsComplete = true;
    snapshot.columnsComplete = fields;
    for (const auto kind : {"tables","views","materializedViews"}) {
        CatalogNode folder;
        folder.database = profile.database;
        folder.kind = kind;
        const auto relations = loadQuestDbCatalog(db,profile,folder,cancel);
        if (cancel->load() || relations.cancelled) throw std::runtime_error("QuestDB 对象搜索已停止");
        if (!relations.error.isEmpty()) throw std::runtime_error(relations.error.toStdString());
        snapshot.tablesComplete &= !relations.truncated;
        for (const auto& relation : relations.nodes) {
            MetadataObject record;
            record.kind = relation.kind;
            record.name = relation.name;
            record.database = profile.database;
            record.key = relation.kind + ':' + relation.name;
            record.type = relation.detail;
            if (fields || (indexes && relation.kind=="table")) try {
                const auto table = readQuestDbTable(db,relation,cancel,false);
                if (fields)
                    for (const auto& field:table.columns) {
                        MetadataColumn column;
                        column.name = field.name;
                        column.type = field.type;
                        column.nonNullKnown = !field.nullable;
                        column.ordinal = record.columns.size();
                        record.columns << column;
                    }
                if (indexes && relation.kind=="table")
                    for (const auto& index:table.objects) {
                        MetadataObject item;
                        item.kind = "index";
                        item.name = index.name;
                        item.database = profile.database;
                        item.packageName = relation.object;
                        item.type = index.method;
                        item.key = "index:" + relation.object + ':' + index.name;
                        snapshot.objects << item;
                    }
            } catch (const std::exception& error) {
                if (cancel->load()) throw;
                if (fields) snapshot.columnsComplete = false;
                if (indexes) snapshot.objectWarning = QString::fromUtf8(error.what()).left(512);
            }
            snapshot.objects << std::move(record);
        }
    }
    return snapshot;
}

MetadataSnapshot collectKwDb(Database& db,const ConnectionProfile& profile,const Cancellation& cancel,
                             bool fields,bool code,bool system) {
    MetadataSnapshot out;
    out.driver=profile.driver;
    out.profileId=profile.id;
    out.database=profile.database;
    out.identity=metadataIdentity(profile);
    out.key=metadataKey(profile,profile.database,{});
    out.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    out.serverVersion=db.serverVersion();
    out.verified=true;
    out.tablesComplete=out.routinesComplete=out.columnsComplete=true;
    out.definitionsRead=out.definitionsComplete=out.commentsRead=out.commentsComplete=true;
    CatalogNode database;
    database.kind="database";
    database.name=database.database=profile.database;
    const auto mode=kwdbDatabaseMode(db,profile.database,cancel);
    database.tableProperties["kwdbEngine"]=mode;
    const auto append = [&](const CatalogNode& node) {
        MetadataObject record;
        record.key=node.key;
        record.kind=node.kind;
        record.database=node.database;
        record.schema=node.schema;
        record.name=node.name;
        record.type=node.detail;
        record.comments=node.comment;
        if (node.kind=="trigger") record.packageName=node.tableProperties.value("triggerTable").toString();
        if (fields && (node.kind=="table" || isSourceRelation(node.kind))) try {
            const auto relation=readKwDbTable(db,profile,node,cancel,false);
            for (const auto& field:relation.columns) {
                MetadataColumn column;
                column.name=field.name;
                column.type=field.type;
                column.comments=field.comment;
                column.ordinal=record.columns.size();
                record.columns << column;
            }
        } catch (const std::exception&) {
            out.columnsComplete=false;
        }
        if (code && (isRoutineObject(node.kind) || node.kind=="trigger")) try {
            record.definition=readKwDbSource(db,profile,node,cancel).sql;
        } catch (const std::exception&) {
            out.definitionsComplete=false;
        }
        out.objects << std::move(record);
    };
    const auto catalog = [&](const CatalogNode& parent) {
        const auto listed = loadKwDbCatalog(db,profile,parent,cancel);
        if (listed.cancelled || cancel->load()) throw std::runtime_error("KWDB 搜索已停止。");
        if (!listed.error.isEmpty() || listed.truncated) {
            out.objectWarning=listed.error.left(512);
            if (parent.kind=="procedures" || parent.kind=="triggers" || parent.kind=="functions") out.routinesComplete=false;
            else out.tablesComplete=false;
        }
        return listed.nodes;
    };
    append(database);
    for (const auto& schema:catalog(database)) {
        if (schema.kind!="schema" || (!system && isSystemCatalogNode(profile.driver,schema))) continue;
        append(schema);
        for (const auto& folder:catalog(schema))
            for (const auto& node:catalog(folder)) {
                append(node);
                if (node.kind!="table") continue;
                auto indexes=node;
                indexes.kind="indexes";
                for (const auto& index:catalog(indexes)) {
                    auto scoped=index;
                    scoped.detail=node.object;
                    append(scoped);
                }
            }
    }
    auto functions=database;
    functions.kind="functions";
    for (const auto& routine:catalog(functions)) append(routine);
    return out;
}

MetadataSnapshot collectCnosDb(Database& db,const ConnectionProfile& profile,const Cancellation& cancel,bool fields) {
    MetadataSnapshot out;
    out.driver=profile.driver;
    out.profileId=profile.id;
    out.database=profile.database;
    out.identity=metadataIdentity(profile);
    out.key=metadataKey(profile,profile.database,{});
    out.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    out.serverVersion=db.serverVersion();
    out.verified=true;
    out.tablesComplete=out.routinesComplete=out.columnsComplete=true;
    out.definitionsRead=out.definitionsComplete=out.commentsRead=out.commentsComplete=true;
    if (profile.database.isEmpty()) return out;
    MetadataObject database;
    database.kind="database";
    database.database=database.name=profile.database;
    out.objects<<database;
    for (const auto& kind:{QString("tables"),QString("cnosStreams")}) {
        CatalogNode root;
        root.kind=kind;
        root.database=profile.database;
        const auto catalog=loadCnosDbCatalog(db,profile,root,cancel);
        if (catalog.cancelled || cancel->load()) throw std::runtime_error("CnosDB 搜索已停止");
        if (!catalog.error.isEmpty() || catalog.truncated) {
            out.tablesComplete=false;
            out.objectWarning=catalog.error.left(512);
        }
        for (const auto& entry:catalog.nodes) {
            MetadataObject object;
            object.kind=entry.kind;
            object.name=entry.name;
            object.database=entry.database;
            object.type=entry.detail;
            if (fields) {
                try {
                    const auto schema=readCnosDbTable(db,profile,entry,cancel,false);
                    for (const auto& field:schema.columns) {
                        MetadataColumn column;
                        column.name=field.name;
                        column.type=field.type;
                        column.ordinal=object.columns.size();
                        object.columns<<std::move(column);
                    }
                } catch (const std::exception& error) {
                    out.columnsComplete=false;
                    out.objectWarning=QString::fromUtf8(error.what()).left(512);
                }
            }
            out.objects<<std::move(object);
        }
    }
    return out;
}

MetadataSnapshot collectIoTDb(Database& db,const ConnectionProfile& profile,const Cancellation& cancel,bool fields) {
    MetadataSnapshot snapshot;
    snapshot.driver=profile.driver;
    snapshot.profileId=profile.id;
    snapshot.database=profile.database;
    snapshot.identity=metadataIdentity(profile);
    snapshot.key=metadataKey(profile,profile.database,{});
    snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    snapshot.serverVersion=db.serverVersion();
    snapshot.verified=true;
    snapshot.tablesComplete=snapshot.routinesComplete=snapshot.columnsComplete=true;
    snapshot.definitionsRead=snapshot.definitionsComplete=snapshot.commentsRead=snapshot.commentsComplete=true;
    if (!profile.database.isEmpty()) {
        MetadataObject database;
        database.kind="database";
        database.database=database.name=profile.database;
        snapshot.objects<<database;
    }
    QStringList folders{"functions"};
    if (!profile.iotdbTable) folders<<"triggers";
    if (!profile.database.isEmpty()) folders<<(profile.iotdbTable?"tables":"iotdbDevices")<<"views";
    for (const auto& kind:folders) {
        CatalogNode root;
        root.kind=kind;
        root.database=profile.database;
        const auto catalog=loadIoTDbCatalog(db,profile,root,cancel);
        if (catalog.cancelled || cancel->load()) throw std::runtime_error("IoTDB 搜索已停止");
        if (!catalog.error.isEmpty() || catalog.truncated) {
            if (kind=="functions" || kind=="triggers") snapshot.routinesComplete=false;
            else snapshot.tablesComplete=false;
            snapshot.objectWarning=catalog.error.left(512);
        }
        for (const auto& entry:catalog.nodes) {
            MetadataObject object;
            object.kind=entry.kind;
            object.name=entry.name;
            object.database=kind=="functions" || kind=="triggers"?QString{}:entry.database;
            object.comments=entry.comment;
            object.type=entry.tableProperties.value("iotdbAligned").toBool()?"ALIGNED":entry.detail;
            if (fields && (entry.kind=="table" || entry.kind=="view" || entry.kind=="iotdbDevice")) {
                try {
                    const auto schema=readIoTDbTable(db,profile,entry,cancel,false);
                    for (const auto& field:schema.columns) {
                        MetadataColumn column;
                        column.name=field.name;
                        column.type=field.type;
                        column.comments=field.comment;
                        column.ordinal=object.columns.size();
                        object.columns<<std::move(column);
                    }
                } catch (const std::exception& error) {
                    snapshot.columnsComplete=false;
                    snapshot.objectWarning=QString::fromUtf8(error.what()).left(512);
                }
            }
            snapshot.objects<<std::move(object);
        }
    }
    return snapshot;
}

MetadataSnapshot collectTdengine(Database& db,const ConnectionProfile& profile,const Cancellation& cancel,
                                  bool fields,bool code) {
    MetadataSnapshot result;
    result.driver=profile.driver;
    result.profileId=profile.id;
    result.database=profile.database;
    result.identity=metadataIdentity(profile);
    result.key=metadataKey(profile,profile.database,{});
    result.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    result.serverVersion=db.serverVersion();
    result.verified=true;
    result.tablesComplete=result.routinesComplete=result.commentsRead=result.commentsComplete=true;
    result.definitionsRead=result.definitionsComplete=true;
    result.columnsComplete=fields;
    if (profile.database.isEmpty()) return result;
    MetadataObject database;
    database.kind="database";
    database.database=database.name=profile.database;
    database.key="database:"+profile.database;
    result.objects<<database;
    for (const auto* folderKind:{"tdStables","tdChildren","tables","views","tdStreams","tdRsmas","functions"}) {
        CatalogNode folder;
        folder.kind=QString::fromLatin1(folderKind);
        folder.database=profile.database;
        const auto catalog=loadTdengineCatalog(db,profile,folder,cancel);
        if (catalog.cancelled || cancel->load()) throw std::runtime_error("TDengine 对象搜索已停止");
        if (!catalog.error.isEmpty()) {
            const bool required=folder.kind=="tdStables" || folder.kind=="tdChildren" || folder.kind=="tables";
            const auto error=catalog.error.toLower();
            const bool unavailable=error.contains("not supported") || error.contains("not available") ||
                (error.contains("syntax error") && (folder.kind=="tdRsmas" || folder.kind=="tdStreams" || folder.kind=="views"));
            if (required || !unavailable) {
                result.tablesComplete=false;
                result.objectWarning=catalog.error.left(512);
            }
            continue;
        }
        result.tablesComplete &= !catalog.truncated;
        for (const auto& node:catalog.nodes) {
            MetadataObject object;
            object.kind=node.kind;
            object.name=node.name;
            object.database=node.database;
            object.type=node.tableProperties.value("tdengineTableKind",node.detail).toString();
            object.key=node.kind+':'+node.name;
            object.comments=node.comment;
            if (fields && (node.kind=="table" || node.kind=="view")) {
                auto children=node;
                children.kind="columns";
                children.tableProperties["tdengineRelationKind"]=node.kind;
                const auto columns=loadTdengineCatalog(db,profile,children,cancel);
                if (columns.cancelled || cancel->load()) throw std::runtime_error("TDengine 字段搜索已停止");
                result.columnsComplete &= columns.error.isEmpty() && !columns.truncated;
                for (const auto& item:columns.nodes) {
                    MetadataColumn column;
                    column.name=item.name;
                    column.type=item.detail.section(" · ",0,0);
                    column.ordinal=object.columns.size();
                    object.columns<<column;
                }
            }
            if (code && node.kind=="tdStream") {
                const auto definition=db.execute("SELECT sql FROM information_schema.ins_streams WHERE db_name = "+
                    tdengineLiteral(node.database)+" AND stream_name = "+tdengineLiteral(node.name),
                    {2,1024*1024,65536},cancel);
                if (definition.cancelled || cancel->load()) throw std::runtime_error("TDengine 流定义搜索已停止");
                if (!definition.error.isEmpty() || definition.truncated || definition.cellTruncated ||
                    definition.rows.size()!=1) result.definitionsComplete=false;
                else object.definition=definition.rows.front().value(0).toString();
            }
            result.objects<<std::move(object);
        }
    }
    return result;
}

MetadataSnapshot collectManticore(Database& db,const ConnectionProfile& p,const Cancellation& cancel,bool fields,bool indexes,bool code,bool data) {
    MetadataSnapshot result;
    result.driver=p.driver;
    result.profileId=p.id;
    result.identity=metadataIdentity(p);
    result.key=metadataKey(p,{},{});
    result.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    result.serverVersion=db.serverVersion();
    result.verified=true;
    result.tablesComplete=result.routinesComplete=result.commentsRead=result.commentsComplete=result.definitionsRead=result.definitionsComplete=true;
    result.columnsComplete=fields;
    const auto append=[&](const CatalogNode& entry) {
        MetadataObject object;
        object.kind=entry.kind;
        object.name=entry.name;
        object.type=entry.detail;
        object.key=entry.kind+":"+entry.object+":"+entry.name;
        return object;
    };
    const auto list=[&](CatalogNode folder) {
        auto catalog=loadManticoreCatalog(db,folder,cancel);
        if (catalog.cancelled || cancel->load()) throw std::runtime_error("Manticore 对象搜索已停止。");
        return catalog;
    };
    CatalogNode folder;
    folder.kind="tables";
    const auto tables=list(folder);
    if (!tables.error.isEmpty()) throw std::runtime_error(tables.error.toStdString());
    for (const auto& table : tables.nodes) {
        auto object=append(table);
        auto scoped=table;
        if (fields) {
            scoped.kind="columns";
            const auto columns=list(scoped);
            if (!columns.error.isEmpty()) result.columnsComplete=false;
            for (const auto& column : columns.nodes) {
                MetadataColumn field;
                field.name=column.name;
                field.type=column.detail;
                field.hidden=column.tableProperties.value("manticoreUnstored").toBool();
                field.ordinal=int(object.columns.size());
                object.columns<<std::move(field);
            }
        }
        result.objects<<std::move(object);
        if (indexes && manticoreLocalRt(table)) {
            scoped.kind="indexes";
            const auto secondary=list(scoped);
            if (!secondary.error.isEmpty()) result.objectWarning="部分搜索表未返回二级索引。";
            for (const auto& index : secondary.nodes) {
                auto record=append(index);
                record.packageName=table.object;
                result.objects<<std::move(record);
            }
        }
    }
    for (const auto& kind : {"functions","materializedViews"}) {
        folder.kind=kind;
        const auto sources=list(folder);
        if (!sources.error.isEmpty()) {
            if (folder.kind=="functions") result.routinesComplete=false;
            continue;
        }
        for (const auto& node : sources.nodes) {
            auto object=append(node);
            if (node.kind=="function") object.packageName=node.tableProperties.value("library").toString();
            if (node.kind=="materializedView" && (code || data)) {
                try {
                    const auto view=readManticoreIngestionView(db,node,cancel);
                    if (code) object.definition=view.selectSql;
                    if (data) object.packageName=view.target;
                } catch(const std::exception&) {
                    if (cancel->load()) throw;
                    if (code) result.definitionsComplete=false;
                }
            }
            result.objects<<std::move(object);
        }
    }
    return result;
}

MetadataSnapshot collectIgnite(Database& db, const ConnectionProfile& profile, const QString& schema,
                              const Cancellation& cancel, bool fields, bool indexes) {
    MetadataSnapshot snapshot;
    snapshot.driver=profile.driver;
    snapshot.profileId=profile.id;
    snapshot.database=profile.database;
    snapshot.schema=schema;
    snapshot.identity=metadataIdentity(profile);
    snapshot.key=metadataKey(profile,profile.database,schema);
    snapshot.refreshedMs=QDateTime::currentMSecsSinceEpoch();
    snapshot.verified=true;
    snapshot.tablesComplete=snapshot.routinesComplete=snapshot.columnsComplete=true;
    snapshot.commentsComplete=snapshot.commentsRead=snapshot.definitionsRead=snapshot.definitionsComplete=true;
    if (schema.isEmpty()) return snapshot;
    const auto list=[&](const CatalogNode& folder) {
        auto result=loadCatalog(db,profile,folder,cancel);
        if (result.cancelled || cancel->load()) design::fail("Ignite 对象搜索已停止。");
        if (!result.error.isEmpty()) design::fail(result.error);
        return result;
    };
    const auto record=[&](const CatalogNode& node) {
        MetadataObject object;
        object.kind=node.kind;
        object.database=profile.database;
        object.schema=schema;
        object.name=node.name;
        object.type=node.detail;
        object.key=node.key;
        if (node.kind=="index") object.packageName=node.object;
        return object;
    };
    CatalogNode folder;
    folder.kind="connection";
    const auto schemas=list(folder);
    const auto found=std::find_if(schemas.nodes.cbegin(),schemas.nodes.cend(),[&](const auto& node) {return node.schema==schema;});
    if (found==schemas.nodes.cend()) return snapshot;
    snapshot.objects<<record(*found);
    folder.schema=schema;
    const auto old=profile.driver==K::Ignite2;
    QVector<CatalogNode> relations;
    const auto readFolder=[&](const QString& child) {
        folder.kind=child;
        const auto directory=list(folder);
        snapshot.tablesComplete&=!directory.truncated;
        relations+=directory.nodes;
    };
    if (!(schema=="SYSTEM" && !old) && !(schema=="SYS" && old)) readFolder("tables");
    if (schema=="SYSTEM" || old) readFolder("views");
    for (const auto& node:relations) {
        auto object=record(node);
        if (fields) {
            try {
                const auto definition=old ? readIgnite2Table(db,node,cancel,false) : readIgnite3Table(db,node,cancel,false);
                for (const auto& field:definition.columns) {
                    MetadataColumn column;
                    column.name=field.name;
                    column.type=field.type;
                    column.ordinal=object.columns.size();
                    column.nonNullKnown=node.kind=="table" && !field.nullable;
                    object.columns<<std::move(column);
                }
            } catch (const std::exception& error) {
                if (cancel->load()) throw;
                snapshot.columnsComplete=false;
                snapshot.objectWarning=QString::fromUtf8(error.what()).left(512);
            }
        }
        snapshot.objects<<std::move(object);
        if (indexes && node.kind=="table") {
            auto indexFolder=node;
            indexFolder.kind="indexes";
            const auto entries=list(indexFolder);
            snapshot.tablesComplete&=!entries.truncated;
            for (const auto& index:entries.nodes) snapshot.objects<<record(index);
        }
        if (snapshot.objects.size()>10000) {
            snapshot.tablesComplete=false;
            break;
        }
    }
    return snapshot;
}

MetadataSnapshot collect(Database& db, const ConnectionProfile& p, const QString& schema,
                         const Cancellation& cancel, bool includeSystemObjects) {
    if (isCqlFamily(p.driver)) {
        MetadataSnapshot out;
        out.driver=p.driver;
        out.database=p.database;
        out.schema=schema;
        out.profileId=p.id;
        out.identity=metadataIdentity(p);
        out.key=metadataKey(p,p.database,schema);
        out.serverVersion=db.serverVersion();
        out.refreshedMs=QDateTime::currentMSecsSinceEpoch();
        out.tablesComplete=out.columnsComplete=out.routinesComplete=true;
        out.commentsComplete=out.commentsRead=out.definitionsRead=out.definitionsComplete=true;
        MetadataObject keyspace;
        keyspace.kind="schema";
        keyspace.name=keyspace.schema=schema;
        keyspace.key="schema:"+schema;
        keyspace.database=p.database;
        out.objects << keyspace;
        for (const auto& collection:QStringList{"tables","views"}) {
            CatalogNode folder;
            folder.kind=collection;
            folder.schema=schema;
            const auto relations=loadCatalog(db,p,folder,cancel);
            if (cancel->load() || relations.cancelled) throw std::runtime_error("对象搜索已停止");
            if (!relations.error.isEmpty()) throw std::runtime_error(relations.error.toStdString());
            out.tablesComplete &= !relations.truncated;
            for (const auto& relation:relations.nodes) {
                MetadataObject object;
                object.kind=relation.kind;
                object.database=p.database;
                object.schema=schema;
                object.key=relation.kind+":"+schema+":"+relation.name;
                object.name=relation.name;
                object.type=relation.key;
                object.comments=relation.comment;
                if (relation.tableProperties.value("scyllaCdcLog").toBool())
                    object.definition="-- ScyllaDB CDC log";
                auto columns=relation;
                columns.kind="columns";
                const auto fields=loadCatalog(db,p,columns,cancel);
                if (fields.cancelled) throw std::runtime_error("对象搜索已停止");
                out.columnsComplete &= fields.error.isEmpty() && !fields.truncated;
                for (const auto& field:fields.nodes) {
                    MetadataColumn item;
                    item.name=field.name;
                    item.type=field.tableProperties.value("cqlColumnType").toString();
                    item.ordinal=int(object.columns.size());
                    object.columns << item;
                }
                out.objects << std::move(object);
                if (relation.kind!="table") continue;
                const auto indexes=loadCqlIndexes(db,relation,cancel);
                if (indexes.cancelled) throw std::runtime_error("对象搜索已停止");
                if (indexes.truncated || !indexes.error.isEmpty()) out.objectWarning="CQL 索引目录未完整返回。";
                for (const auto& index:indexes.nodes) {
                    MetadataObject item;
                    item.kind="index";
                    item.schema=schema;
                    item.database=p.database;
                    item.name=index.name;
                    item.type=index.detail;
                    item.packageName=relation.object;
                    item.key="index:"+schema+":"+index.name;
                    item.definition=QString::fromUtf8(QJsonDocument::fromVariant(index.tableProperties.value("options")).toJson(QJsonDocument::Compact));
                    out.objects << item;
                }
                if (out.objects.size()>20000) throw std::runtime_error("CQL 搜索目录过大，请缩小键空间。");
            }
        }
        return out;
    }
    if (p.driver==K::Kylin) return collectKylinMetadata(db,p,schema,cancel);
    if (p.driver==K::Hive) return collectHiveMetadata(db,p,schema,cancel,true);
    if (p.driver==K::Impala) return collectImpalaMetadata(db,p,cancel,true);
    if (p.driver==K::DatabricksSql) return collectDatabricksMetadata(db,p,schema,cancel,true);
    if (p.driver==K::Snowflake) return collectSnowflakeMetadata(db,p,schema,cancel,true);
    MetadataSnapshot out;
    const bool scopedPostgres = hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver);
    const PostgresCatalogNames names(p.driver);
    bool polarPackages=false;
    if (p.driver==K::PolarDbPostgres) {
        const auto capability=db.execute("SELECT to_regclass('all_source') IS NOT NULL",{1,8192,1024},cancel);
        polarPackages=capability.error.isEmpty() && !capability.cancelled && capability.rows.value(0).value(0).toBool();
    }
    const auto highGo = p.driver == K::HighGo ? highGoPackageCatalog(db, cancel) : std::nullopt;
    if(p.driver==K::GoldenDb && (schema.contains('\\') || p.database.contains('\\')))
        throw std::runtime_error("GoldenDB 程序包搜索暂不接受包含反斜杠的 Schema");
    if ((p.driver == K::DuckDb || isDistributedPostgres(p.driver)) && schema.isEmpty()) {
        const QString scope = p.driver == K::DuckDb && !includeSystemObjects
            ? " AND catalog_name=current_database()" : QString{};
        const QString userSchemas = includeSystemObjects ? QString{} :
            " AND schema_name NOT IN('information_schema','pg_catalog','crdb_internal')";
        const auto schemas = db.execute("SELECT DISTINCT schema_name FROM information_schema.schemata "
            "WHERE 1=1" + scope + userSchemas + " ORDER BY schema_name", {4096, 1024*1024, 4096}, cancel);
        if (!schemas.error.isEmpty()) throw std::runtime_error(schemas.error.toStdString());
        out.tablesComplete = out.columnsComplete = out.routinesComplete = true;
        for (const auto& row : schemas.rows) {
            if (cancel->load()) break;
            auto part = collectMetadata(db, p, row.value(0).toString(), cancel, true);
            out.tablesComplete &= part.tablesComplete;
            out.columnsComplete &= part.columnsComplete;
            out.objects += part.objects;
            if (out.objects.size() > 20000) throw std::runtime_error("搜索对象超过 20000 个，请缩小 Schema 范围");
        }
        out.tablesComplete &= !schemas.truncated && !schemas.cellTruncated;
    } else if(p.driver==K::GoldenDb) {
        // These wire profiles do not yet provide general metadata collection.
        // Their package catalogs below are independent and remain searchable.
        out.objectWarning="此连接当前仅收集程序包搜索目录，其他对象目录尚不完整";
    } else out = collectMetadata(db, p, schema, cancel, true, includeSystemObjects);
    out.driver = p.driver;
    out.profileId = p.id;
    out.identity = metadataIdentity(p);
    if (!scopedPostgres) out.database = p.database;
    out.schema = schema;
    out.key = metadataKey(p, p.database, schema);
    out.serverVersion = db.serverVersion();
    out.refreshedMs = QDateTime::currentMSecsSinceEpoch();
    out.definitionsRead = out.commentsRead = true;
    out.commentsComplete = true;
    if (usesExtendedCatalog(p.driver)) {
        out.definitionsComplete = true;
        out.routinesComplete = p.driver != K::DuckDb;
    }
    if (scopedPostgres) out.definitionsComplete = out.routinesComplete;
    if (isDistributedPostgres(p.driver)) {
        const QString userRoutines = includeSystemObjects ? QString{} :
            " WHERE routine_schema NOT IN('pg_catalog','information_schema')";
        const auto routines=db.execute("SELECT routine_schema,routine_name,LOWER(routine_type),routine_definition,specific_name "
            "FROM information_schema.routines" + userRoutines,
            {5000,2*1024*1024,65536},cancel);
        out.routinesComplete=routines.error.isEmpty()&&!routines.truncated&&!routines.cellTruncated&&!routines.cancelled;
        out.definitionsComplete &= out.routinesComplete;
        for(const auto& row:routines.rows) {
            MetadataObject object;object.database=p.database;object.schema=row.value(0).toString();
            object.name=row.value(1).toString();object.kind=row.value(2).toString();
            object.definition=row.value(3).toString();
            object.key=object.kind+":"+object.schema+":"+row.value(4).toString();out.objects<<std::move(object);
        }
    }
    const auto databaseForObjects=scopedPostgres ? out.database : p.database;
    const auto extraObjects = [&](const QString& sql) {
        if(cancel->load())return;
        try {
            const auto rows=db.execute(sql,{4096,2*1024*1024,65536},cancel);
            if(!rows.error.isEmpty()||rows.truncated||rows.cellTruncated)
                out.objectWarning="部分其他对象目录未完整返回";
            if(!rows.error.isEmpty())return;
            QSet<QString> keys;for(const auto& object:out.objects)keys.insert(object.key);
            for(const auto& row:rows.rows) {
                if(out.objects.size()>=20000){out.objectWarning="对象数量达到读取上限";break;}
                MetadataObject object;object.database=databaseForObjects;object.schema=row.value(0).toString();
                object.name=row.value(1).toString();object.kind=row.value(2).toString();
                if (object.kind == "package") {
                    if (usesTranswarpWarehouse(p.driver)) object.database = object.schema;
                }
                object.definition=row.value(3).toString();object.comments=row.value(4).toString();object.type=row.value(5).toString();
                object.key="search:"+object.kind+":"+object.schema+":"+object.type+":"+object.name;
                if(object.name.isEmpty()||keys.contains(object.key))continue;
                keys.insert(object.key);out.objects<<std::move(object);
            }
        }catch(const std::exception&){out.objectWarning="部分其他对象目录未完整返回";}
    };
    if(p.driver==K::DuckDb) {
        extraObjects("SELECT schema_name,index_name,'index',sql,comment,table_name FROM duckdb_indexes() WHERE database_name=current_database()");
        extraObjects("SELECT schema_name,constraint_name,'constraint',constraint_text,'',table_name FROM duckdb_constraints() WHERE database_name=current_database()");
    } else if(p.driver==K::ClickHouse) {
        extraObjects("SELECT '',name,'index',expr,'',table FROM system.data_skipping_indices WHERE database="+lit(p.database,p.driver));
    } else if(isAnalyticalMySql(p.driver)) {
        extraObjects("SELECT table_schema,index_name,'index',GROUP_CONCAT(column_name),'',table_name FROM information_schema.statistics WHERE table_schema="+
            lit(p.database,p.driver)+" GROUP BY table_schema,table_name,index_name");
    } else if(usesPostgresCompatibleSql(p.driver)&&(usesJdbcCatalog(p.driver)||isDistributedPostgres(p.driver))) {
        extraObjects("SELECT schemaname,indexname,'index',indexdef,'',tablename FROM " + names.object("indexes") +
            " WHERE LOWER(schemaname) NOT IN('" + names.schema + "','information_schema')" +
            (schema.isEmpty()?QString{}:" AND schemaname="+lit(schema,p.driver)));
        extraObjects("SELECT sequence_schema,sequence_name,'sequence','','','' FROM information_schema.sequences");
        if (scopedPostgres) {
            extraObjects(names.qualifyCatalogSql("SELECT n.nspname,t.tgname,'trigger',pg_catalog.pg_get_triggerdef(t.oid),"
                "pg_catalog.obj_description(t.oid,'pg_trigger'),c.relname FROM pg_catalog.pg_trigger t "
                "JOIN pg_catalog.pg_class c ON c.oid=t.tgrelid JOIN pg_catalog.pg_namespace n "
                "ON n.oid=c.relnamespace WHERE NOT t.tgisinternal") +
                (schema.isEmpty() ? QString{} : " AND n.nspname="+lit(schema,p.driver)));
        } else {
            extraObjects("SELECT trigger_schema,trigger_name,'trigger',action_statement,'',event_object_table FROM information_schema.triggers");
        }
    } else if(p.driver==K::H2) {
        extraObjects("SELECT INDEX_SCHEMA,INDEX_NAME,'index','','',TABLE_NAME FROM INFORMATION_SCHEMA.INDEXES");
        extraObjects("SELECT SEQUENCE_SCHEMA,SEQUENCE_NAME,'sequence','','','' FROM INFORMATION_SCHEMA.SEQUENCES");
        extraObjects("SELECT TRIGGER_SCHEMA,TRIGGER_NAME,'trigger',JAVA_CLASS,REMARKS,EVENT_OBJECT_TABLE FROM INFORMATION_SCHEMA.TRIGGERS");
    } else if(p.driver==K::Db2) {
        extraObjects("SELECT INDSCHEMA,INDNAME,'index',COLNAMES,REMARKS,TABNAME FROM SYSCAT.INDEXES");
        extraObjects("SELECT SEQSCHEMA,SEQNAME,'sequence','',REMARKS,'' FROM SYSCAT.SEQUENCES");
        extraObjects("SELECT TRIGSCHEMA,TRIGNAME,'trigger',TEXT,REMARKS,TABNAME FROM SYSCAT.TRIGGERS");
        extraObjects("SELECT MODULESCHEMA,MODULENAME,'package','','','' FROM SYSCAT.MODULES WHERE MODULETYPE='P'"+(schema.isEmpty()?QString{}:" AND MODULESCHEMA="+lit(schema,p.driver)));
    } else if(p.driver==K::Dameng) {
        extraObjects("SELECT owner,object_name,LOWER(object_type),'','','' FROM all_objects WHERE object_type IN('INDEX','SEQUENCE','TRIGGER','TYPE','SYNONYM','PACKAGE')");
    }
    if (usesTranswarpWarehouse(p.driver)) {
        CatalogNode folder;
        folder.schema=folder.database=schema.isEmpty() ? p.database : schema;
        const auto addNode=[&](const CatalogNode& node,const QString& source={}) {
            auto existing=std::find_if(out.objects.begin(),out.objects.end(),[&](const auto& object) {
                return object.kind==node.kind && object.schema==node.schema &&
                    object.name==node.name && object.type==node.key;
            });
            if (existing!=out.objects.end()) {
                if (!source.isEmpty()) existing->definition=source;
                return;
            }
            MetadataObject entry;
            entry.kind=node.kind;
            entry.name=node.name;
            entry.schema=entry.database=node.schema;
            entry.type=node.key;
            if (node.tableProperties.value("argoMaterializedV2").toBool()) entry.type="argoMaterializedV2";
            entry.definition=source;
            entry.key=metadataObjectFingerprint(entry.kind,entry.schema,entry.name+'\n'+entry.type);
            out.objects<<std::move(entry);
        };
        out.routinesComplete=out.definitionsComplete=true;
        for (const auto& group:{QString("functions"),QString("procedures"),QString("sequences"),QString("materializedViews")}) {
            if (cancel->load()) break;
            folder.kind=group;
            try {
                const auto catalog=loadCatalog(db,p,folder,cancel);
                if (!catalog.error.isEmpty() || catalog.truncated || catalog.cancelled)
                    throw std::runtime_error(catalog.error.toStdString());
                const auto routine=group=="functions" || group=="procedures";
                if (routine) {
                    const auto kind=group=="functions" ? "function" : "procedure";
                    out.objects.erase(std::remove_if(out.objects.begin(),out.objects.end(),[&](const auto& entry) {
                        return entry.kind==kind && (entry.schema==folder.schema || entry.schema.isEmpty());
                    }),out.objects.end());
                }
                for (auto node:catalog.nodes) {
                    if (out.objects.size()>=20000) throw std::runtime_error("目录达到读取上限");
                    if (node.kind=="materializedView")
                        out.objects.erase(std::remove_if(out.objects.begin(),out.objects.end(),[&](const auto& entry) {
                            return entry.kind=="view" && entry.schema==node.schema && entry.name==node.name;
                        }),out.objects.end());
                    if (routine) {
                        try { addNode(node,readVendorRoutine(db,p,node,cancel).sql); }
                        catch (const std::exception&) {
                            addNode(node);
                            out.definitionsComplete=false;
                        }
                    } else addNode(node);
                }
            } catch (const std::exception&) {
                out.objectWarning="原生对象目录未完整返回。";
                if (group=="functions" || group=="procedures")
                    out.routinesComplete=out.definitionsComplete=false;
            }
        }
        folder.kind="schema";
        folder.name=folder.schema;
        if (!folder.name.isEmpty()) addNode(folder);
    }
    if(usesTranswarpWarehouse(p.driver))
        extraObjects("SELECT database_name,package_name,'package',CONCAT(COALESCE(full_text,''),'\\n',COALESCE(package_body,'')),'','' FROM system.packages_v"+(schema.isEmpty()?QString{}:" WHERE LOWER(database_name)=LOWER("+lit(schema,p.driver)+")"));
    if(polarPackages || p.driver==K::GoldenDb) {
        const auto field=p.driver==K::PolarDbPostgres ? QString("schema_name") : QString("owner");
        const auto selected=schema.isEmpty() && p.driver==K::GoldenDb ? p.database : schema;
        extraObjects("SELECT DISTINCT " + field + ",name,'package','','','' FROM all_source WHERE type='PACKAGE'"+(selected.isEmpty()?QString{}:" AND " + field + "="+lit(selected,p.driver)));
    }
    if(p.driver==K::MariaDB) {
        extraObjects("SELECT h.routine_schema,h.routine_name,'package',CONCAT(COALESCE(h.routine_definition,''),CHAR(10),COALESCE(b.routine_definition,'')),h.routine_comment,'' FROM information_schema.routines h LEFT JOIN information_schema.routines b ON b.routine_schema=h.routine_schema AND b.routine_name=h.routine_name AND b.routine_type='PACKAGE BODY' WHERE h.routine_schema="+lit(p.database,p.driver)+" AND h.routine_type='PACKAGE'");
    } else if(p.driver==K::Firebird) {
        extraObjects("SELECT '',TRIM(TRAILING FROM RDB$PACKAGE_NAME),'package',COALESCE(RDB$PACKAGE_HEADER_SOURCE,'') || ASCII_CHAR(10) || COALESCE(RDB$PACKAGE_BODY_SOURCE,''),RDB$DESCRIPTION,'' FROM RDB$PACKAGES WHERE COALESCE(RDB$SYSTEM_FLAG,0)=0");
    } else if(p.driver==K::IvorySql && ivorySqlPackageMode(db,cancel)) {
        extraObjects("SELECT n.nspname,p.pkgname,'package',COALESCE(p.pkgsrc,'') || chr(10) || "
            "COALESCE(b.bodysrc,''),'','' FROM pg_catalog.pg_package p "
            "JOIN pg_catalog.pg_namespace n ON n.oid=p.pkgnamespace "
            "LEFT JOIN pg_catalog.pg_package_body b ON b.pkgoid=p.oid WHERE "
            "n.nspname NOT IN('pg_catalog','information_schema','sys')" +
            (schema.isEmpty()?QString{}:" AND n.nspname="+lit(schema,K::PostgreSQL)));
    } else if(p.driver==K::OpenTenBase) {
        extraObjects("SELECT n.nspname,p.pkgname,'package',COALESCE(p.pkgheadersrc,'') || chr(10) || COALESCE(p.pkgbodysrc,''),'','' FROM pg_catalog.pg_package p JOIN pg_catalog.pg_namespace n ON n.oid=p.pkgnamespace WHERE n.nspname NOT IN('pg_catalog','information_schema')"+(schema.isEmpty()?QString{}:" AND n.nspname="+lit(schema,p.driver)));
    } else if(p.driver==K::OpenGauss || p.driver==K::GaussDb || p.driver==K::Kingbase || p.driver==K::Vastbase || p.driver==K::GBase8c || (p.driver==K::MogDb && mogDbPackageMode(db,cancel))) {
        const bool kingbase=p.driver==K::Kingbase;
        extraObjects("SELECT n.nspname,p.pkgname,'package',COALESCE(p.pkgspecsrc,'') || chr(10) || COALESCE(p."+QString(kingbase?"pkgbodysrc":"pkgbodydeclsrc")+",'') || chr(10) || COALESCE(p."+QString(kingbase?"pkginitsrc":"pkgbodyinitsrc")+",''),'','' FROM "+QString(kingbase?"sys_catalog.sys_package":"pg_catalog.gs_package")+" p JOIN "+QString(kingbase?"sys_catalog.sys_namespace":"pg_catalog.pg_namespace")+" n ON n.oid=p.pkgnamespace WHERE n.nspname NOT IN('pg_catalog','information_schema','sys_catalog')"+(schema.isEmpty()?QString{}:" AND n.nspname="+lit(schema,p.driver)));
    } else if(p.driver==K::SunDb) {
        extraObjects("SELECT schema_name,object_name,'package','','','' FROM DICTIONARY_SCHEMA.ALL_OBJECTS WHERE object_type='PACKAGE'"+(schema.isEmpty()?QString{}:" AND schema_name="+lit(schema,p.driver)));
    } else if(highGo) {
        extraObjects("SELECT n.nspname,p.pkgname,'package',COALESCE(p.pkgsrc,' ') || chr(10) || COALESCE(b." +
            highGo->bodySource + ",' '),NULL,NULL FROM " + highGo->table + " p JOIN pg_catalog.pg_namespace n "
            "ON n.oid=p.pkgnamespace LEFT JOIN " + highGo->bodyTable + " b ON b.pkgoid=p.oid WHERE "
            "has_schema_privilege(n.oid,'USAGE')" + (schema.isEmpty() ? QString{} : " AND n.nspname=" + lit(schema,p.driver)));
    } else if(p.driver==K::Oscar) {
        extraObjects("SELECT owner,object_name,'package','','','' FROM all_objects WHERE object_type='PACKAGE'"+(schema.isEmpty()?QString{}:" AND owner="+lit(schema,p.driver)));
    } else if(p.driver==K::XuguDb) {
        extraObjects("SELECT s.SCHEMA_NAME,p.PACK_NAME,'package',COALESCE(TO_CHAR(p.SPEC),'') || CHR(10) || COALESCE(TO_CHAR(p.BODY),''),p.COMMENTS,'' FROM ALL_PACKAGES p JOIN ALL_SCHEMAS s ON s.DB_ID=p.DB_ID AND s.SCHEMA_ID=p.SCHEMA_ID WHERE p.DB_ID=CURRENT_DB_ID"+(schema.isEmpty()?QString{}:" AND s.SCHEMA_NAME="+lit(schema,p.driver)));
    } else if(p.driver==K::GBase8s) {
        extraObjects("SELECT TRIM(owner),procname,'package','','','' FROM sysprocedures WHERE isproc='p' AND type=1"+(schema.isEmpty()?QString{}:" AND owner="+lit(schema,p.driver)));
    } else if(p.driver==K::UxDb) {
        extraObjects("SELECT n.nspname,p.pkgname,'package',COALESCE(p.pkgspecsrc,'') || chr(10) || COALESCE(p.pkgbodysrc,''),'','' FROM ux_catalog.ux_pkg p JOIN ux_catalog.ux_namespace n ON n.oid=p.pkgnamespace WHERE LOWER(n.nspname) NOT IN('ux_catalog','information_schema')"+(schema.isEmpty()?QString{}:" AND n.nspname="+lit(schema,p.driver)));
    }
    QHash<QPair<QString,QString>, QVector<int>> byName;
    for (int i = 0; i < out.objects.size(); ++i) {
        const auto& object = out.objects[i];
        byName[{object.schema, object.name}] << i;
    }
    for (auto& object : out.objects) {
        if (object.kind != "table" || !object.definition.isEmpty()) continue;
        QStringList columns;
        for (const auto& column : object.columns)
            columns << "  " + quoteIdentifier(column.name,p.driver) + " " + column.type;
        if (columns.isEmpty()) continue;
        const auto prefix = isMySqlFamily(p.driver) || isAnalyticalMySql(p.driver) || p.driver==K::ClickHouse
            ? object.database : object.schema;
        object.definition = "-- 字段定义（目录信息）\nCREATE TABLE " +
            (prefix.isEmpty()?QString{}:quoteIdentifier(prefix,p.driver)+".") + quoteIdentifier(object.name,p.driver)+
            " (\n"+columns.join(",\n")+"\n);";
        if (object.definition.toUtf8().size()>65536) {object.definition.clear();out.definitionsComplete=false;}
    }

    // All queries are bounded and each optional catalog can fail independently.
    qint64 bytes = 0;
    const auto enrich = [&](const QString& sql, bool definition, bool lines = false, const QStringList& kinds = {},const QString& separator="\n") {
        if (sql.isEmpty() || cancel->load()) return;
        try {
            const auto result = db.execute(sql, {50000, 8*1024*1024, 65536}, cancel);
            bool complete = result.error.isEmpty() && !result.cancelled && !result.truncated && !result.cellTruncated;
            if (definition) out.definitionsComplete &= complete;
            else out.commentsComplete &= complete;
            if (!result.error.isEmpty() || result.cancelled) return;
            for (const auto& row : result.rows) {
                if (cancel->load()) break;
                auto content = row.value(3).toString();
                if(p.driver==K::GBase8s && definition)content.remove(QChar(0));
                if (content.isEmpty()) continue;
                for (const auto index : byName.value({row.value(0).toString(), row.value(1).toString()})) {
                    auto& object = out.objects[index];
                    if (!kinds.isEmpty() && !kinds.contains(object.kind)) continue;
                    const auto member = row.value(2).toString();
                    if (definition && !member.isEmpty() && member != object.kind && member != object.key) continue;
                    auto* dest = definition ? &object.definition : &object.comments;
                    if (!definition && !member.isEmpty()) {
                        const auto column = std::find_if(object.columns.begin(), object.columns.end(),
                            [&](const auto& item) { return item.name == member; });
                        if (column == object.columns.end()) continue;
                        dest = &column->comments;
                    }
                    const auto text = content;
                    const auto cost = 2LL * text.size();
                    if (dest->toUtf8().size()+text.toUtf8().size()+1 > 65536 || bytes+cost > 8*1024*1024) {
                        if (definition) out.definitionsComplete = false;
                        else out.commentsComplete = false;
                        continue;
                    }
                    bytes += cost;
                    if (!definition || lines) *dest += (dest->isEmpty() ? QString{} : separator) + text;
                    else *dest = text;
                }
            }
        } catch (const std::exception&) {
            if (definition) out.definitionsComplete = false;
            else out.commentsComplete = false;
        }
    };
    if(polarPackages || p.driver==K::GoldenDb) {
        const auto field=p.driver==K::PolarDbPostgres ? QString("schema_name") : QString("owner");
        const auto selected=schema.isEmpty() && p.driver==K::GoldenDb ? p.database : schema;
        enrich("SELECT " + field + ",name,'package',text FROM all_source WHERE type IN('PACKAGE','PACKAGE BODY')"+(selected.isEmpty()?QString{}:" AND " + field + "="+lit(selected,p.driver))+" ORDER BY " + field + ",name,type,line",true,true,{"package"});
    }
    const auto relationComments = [&](const QString& sql) { enrich(sql,false,false,{"table","view","materializedView"}); };
    const auto routineComments = [&](const QString& sql) { enrich(sql,false,false,{"function","procedure"}); };
    const auto database = lit(p.database, p.driver);
    const auto owner = schema.isEmpty() && usesOracleSql(p.driver) ? out.searchPath.value(0) : schema;
    if(p.driver==K::GBase8s)
        enrich("SELECT TRIM(p.owner),p.procname,'package',b.data FROM sysprocedures p JOIN sysprocbody b ON b.procid=p.procid WHERE p.isproc='p' AND p.type IN(1,2) AND b.datakey='T'"+(schema.isEmpty()?QString{}:" AND p.owner="+lit(schema,p.driver))+" ORDER BY p.owner,p.procname,p.type,b.seqno",true,true,{"package"},QString{});
    if (isMySqlFamily(p.driver) || isAnalyticalMySql(p.driver)) {
        // MySQL metadata uses database names as the owner; normalize the lookup.
        byName.clear();
        for (int i=0; i<out.objects.size(); ++i) byName[{p.database,out.objects[i].name}] << i;
        relationComments("SELECT table_schema,table_name,'',table_comment FROM information_schema.tables WHERE table_schema="+database);
        relationComments("SELECT table_schema,table_name,column_name,column_comment FROM information_schema.columns WHERE table_schema="+database);
        if (isMySqlFamily(p.driver))
            routineComments("SELECT routine_schema,routine_name,'',routine_comment FROM information_schema.routines WHERE routine_schema="+database);
        if (isMySqlFamily(p.driver)) {
            enrich("SELECT table_schema,table_name,'',CONCAT(column_name,' DEFAULT ',COALESCE(column_default,''),"
                "' GENERATED ',COALESCE(generation_expression,'')) FROM information_schema.columns WHERE table_schema="+database, true, true, {"table"});
            enrich("SELECT table_schema,index_name,'',index_comment FROM information_schema.statistics WHERE table_schema="+database,false,false,{"index"});
            enrich("SELECT event_schema,event_name,'',event_comment FROM information_schema.events WHERE event_schema="+database,false,false,{"event"});
            enrich("SELECT trigger_schema,trigger_name,'trigger',action_statement FROM information_schema.triggers WHERE trigger_schema="+database, true);
            enrich("SELECT event_schema,event_name,'event',event_definition FROM information_schema.events WHERE event_schema="+database, true);
        }
        if (isAnalyticalMySql(p.driver))
            enrich("SELECT table_schema,table_name,'view',view_definition FROM information_schema.views WHERE table_schema="+database, true);
    } else if (usesPostgresCompatibleSql(p.driver)) {
        const auto filter = schema.isEmpty() ? QString{} : " AND n.nspname="+lit(schema,p.driver);
        relationComments(names.qualifyCatalogSql(
            "SELECT n.nspname,c.relname,'',pg_catalog.obj_description(c.oid,'pg_class') FROM pg_catalog.pg_class c "
            "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE c.relkind IN('r','p','v','m')")+filter);
        relationComments(names.qualifyCatalogSql(
            "SELECT n.nspname,c.relname,a.attname,pg_catalog.col_description(c.oid,a.attnum) FROM pg_catalog.pg_class c "
            "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace JOIN pg_catalog.pg_attribute a ON a.attrelid=c.oid "
            "WHERE a.attnum>0 AND NOT a.attisdropped")+filter);
        if (scopedPostgres) {
            try {
                const auto routines=db.execute(
                    names.qualifyCatalogSql(
                        "SELECT n.nspname,p.prokind::text,p.oid::text,p.prosrc,pg_catalog.obj_description(p.oid,'pg_proc') "
                        "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
                        "WHERE p.prokind IN ('f','p')") +
                    " AND LOWER(n.nspname) NOT IN('" + names.schema + "','information_schema')" + filter,
                    {20000,8*1024*1024,65536},cancel);
                out.commentsComplete &= routines.error.isEmpty() && !routines.truncated && !routines.cellTruncated;
                out.definitionsComplete &= routines.error.isEmpty() && !routines.truncated && !routines.cellTruncated;
                QHash<QString,int> identities;
                for (int i=0;i<out.objects.size();++i)
                    if (out.objects[i].kind=="function" || out.objects[i].kind=="procedure")
                        identities.insert(out.objects[i].key,i);
                for (const auto& row:routines.rows) {
                    const QString kind=row.value(1).toString()=="p" ? "procedure" : "function";
                    const auto key=metadataObjectFingerprint(kind,row.value(0).toString(),row.value(2).toString());
                    const auto index=identities.value(key,-1);
                    if (index<0) continue;
                    out.objects[index].definition=row.value(3).toString();
                    out.objects[index].comments=row.value(4).toString();
                }
            } catch (const std::exception&) {
                if (cancel->load()) throw;
                out.commentsComplete=false;
                out.definitionsComplete=false;
            }
        } else {
            routineComments("SELECT n.nspname,p.proname,'',obj_description(p.oid,'pg_proc') FROM pg_proc p "
                "JOIN pg_namespace n ON n.oid=p.pronamespace WHERE n.nspname NOT IN('pg_catalog','information_schema')"+filter);
        }
        enrich(names.qualifyCatalogSql("SELECT n.nspname,c.relname,'',a.attname || ' DEFAULT ' || pg_catalog.pg_get_expr(d.adbin,d.adrelid) "
            "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace JOIN pg_catalog.pg_attribute a ON a.attrelid=c.oid "
            "JOIN pg_catalog.pg_attrdef d ON d.adrelid=c.oid AND d.adnum=a.attnum WHERE c.relkind IN('r','p')")+filter,true,true,{"table"});
        enrich(names.qualifyCatalogSql("SELECT n.nspname,c.relname,'',pg_catalog.obj_description(c.oid,'pg_class') FROM pg_catalog.pg_class c "
            "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE c.relkind IN('i','I','S')")+filter,false,false,{"index","sequence"});
        if (!scopedPostgres)
            enrich("SELECT schemaname,indexname,'index',indexdef FROM " + names.object("indexes") +
                " WHERE LOWER(schemaname) NOT IN('" + names.schema + "','information_schema')",true);
        if (!scopedPostgres)
            enrich("SELECT n.nspname,t.tgname,'trigger',pg_get_triggerdef(t.oid) FROM pg_trigger t "
            "JOIN pg_class c ON c.oid=t.tgrelid JOIN pg_namespace n ON n.oid=c.relnamespace WHERE NOT t.tgisinternal"+filter,true);
        if (usesJdbcCatalog(p.driver) || isDistributedPostgres(p.driver)) {
            enrich(names.qualifyCatalogSql("SELECT n.nspname,c.relname,CASE WHEN c.relkind='m' THEN 'materializedView' ELSE 'view' END,"
                "pg_catalog.pg_get_viewdef(c.oid,false) FROM pg_catalog.pg_class c "
                "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE c.relkind IN('v','m')")+filter,true);
            if (!scopedPostgres)
                enrich("SELECT n.nspname,p.proname,'',pg_get_functiondef(p.oid) FROM pg_proc p "
                "JOIN pg_namespace n ON n.oid=p.pronamespace WHERE n.nspname NOT IN('pg_catalog','information_schema')"+filter, true, false, {"function","procedure"});
        }
    } else if (p.driver==K::SunDb) {
        enrich("SELECT schema_name,name,'package',text FROM DICTIONARY_SCHEMA.ALL_SOURCE WHERE type IN('PACKAGE','PACKAGE BODY')"+(schema.isEmpty()?QString{}:" AND schema_name="+lit(schema,p.driver))+" ORDER BY schema_name,name,type,line",true,true);
    } else if (usesOraclePackages(p.driver) && p.driver!=K::Db2 && p.driver!=K::PolarDbPostgres && p.driver!=K::GoldenDb) {
        const auto filter = owner.isEmpty() ? QString{} : " WHERE owner="+lit(owner,p.driver);
        relationComments("SELECT owner,table_name,'',comments FROM all_tab_comments"+filter);
        relationComments("SELECT owner,table_name,column_name,comments FROM all_col_comments"+filter);
        const QString scriptTypes = p.driver==K::YashanDb ?
            ",'FUNCTION','UDF','PROCEDURE'" : QString{};
        enrich("SELECT owner,name,CASE WHEN type LIKE 'PACKAGE%' THEN 'package' WHEN type LIKE 'TYPE%' THEN 'type' "
            "WHEN type='UDF' THEN 'function' ELSE LOWER(type) END,text FROM all_source "
            "WHERE type IN('TRIGGER','PACKAGE','PACKAGE BODY','PACKAGEBODY','TYPE','TYPE BODY'"+scriptTypes+")"+
            (owner.isEmpty()?QString{}:" AND owner="+lit(owner,p.driver))+" ORDER BY owner,name,type"+(p.driver==K::YashanDb?QString{}:",line"),true,true);
    } else if (p.driver == K::SQLServer) {
        enrich("SELECT s.name,o.name,COALESCE(c.name,''),CONVERT(nvarchar(max),ep.value) "
            "FROM sys.extended_properties ep JOIN sys.objects o ON o.object_id=ep.major_id "
            "JOIN sys.schemas s ON s.schema_id=o.schema_id LEFT JOIN sys.columns c ON c.object_id=o.object_id "
            "AND c.column_id=ep.minor_id WHERE ep.class=1 AND ep.name=N'MS_Description'", false);
        enrich("SELECT s.name,o.name,'',c.name+' DEFAULT '+d.definition FROM sys.objects o "
            "JOIN sys.schemas s ON s.schema_id=o.schema_id JOIN sys.columns c ON c.object_id=o.object_id "
            "JOIN sys.default_constraints d ON d.object_id=c.default_object_id WHERE o.is_ms_shipped=0", true, true, {"table"});
    } else if (p.driver == K::SQLite) {
        // Include table/index/trigger SQL as searchable definitions, as well as views.
        const auto result = db.execute("SELECT type,name,tbl_name,sql FROM main.sqlite_schema "
            "WHERE name NOT GLOB 'sqlite_*' ORDER BY type,name", {20000,8*1024*1024,65536}, cancel);
        out.definitionsComplete &= result.error.isEmpty() && !result.truncated && !result.cellTruncated;
        for (const auto& row : result.rows) {
            const auto name = row.value(1).toString();
            const auto indexes = byName.value({"main",name});
            if (!indexes.isEmpty()) { out.objects[indexes.front()].definition=row.value(3).toString(); continue; }
            if (row.value(0).toString() != "index" && row.value(0).toString() != "trigger") continue;
            MetadataObject object;
            object.kind=row.value(0).toString(); object.name=name; object.schema="main";
            object.database=p.database; object.type=row.value(2).toString();
            object.definition=row.value(3).toString(); object.key=object.kind+":"+name;
            out.objects << std::move(object);
        }
    } else if (p.driver == K::DuckDb) {
        const auto filter = schema.isEmpty() ? QString{} : " AND schema_name="+lit(schema,p.driver);
        enrich("SELECT schema_name,table_name,'table',sql FROM duckdb_tables() WHERE database_name=current_database()"+filter, true);
        enrich("SELECT schema_name,view_name,'view',sql FROM duckdb_views() WHERE database_name=current_database()"+filter, true);
        relationComments("SELECT schema_name,table_name,'',comment FROM duckdb_tables() WHERE database_name=current_database()"+filter);
        relationComments("SELECT schema_name,view_name,'',comment FROM duckdb_views() WHERE database_name=current_database()"+filter);
        relationComments("SELECT schema_name,table_name,column_name,comment FROM duckdb_columns() WHERE database_name=current_database()"+filter);
    } else if (p.driver == K::ClickHouse) {
        relationComments("SELECT '',name,'',comment FROM system.tables WHERE database="+database);
        relationComments("SELECT '',table,name,comment FROM system.columns WHERE database="+database);
        enrich("SELECT '',name,'',create_table_query FROM system.tables WHERE database="+database, true);
    } else if (p.driver == K::H2) {
        out.definitionsComplete = true;
        relationComments("SELECT TABLE_SCHEMA,TABLE_NAME,'',REMARKS FROM INFORMATION_SCHEMA.TABLES");
        relationComments("SELECT TABLE_SCHEMA,TABLE_NAME,COLUMN_NAME,REMARKS FROM INFORMATION_SCHEMA.COLUMNS");
        routineComments("SELECT ROUTINE_SCHEMA,ROUTINE_NAME,'',REMARKS FROM INFORMATION_SCHEMA.ROUTINES");
        enrich("SELECT TABLE_SCHEMA,TABLE_NAME,'view',VIEW_DEFINITION FROM INFORMATION_SCHEMA.VIEWS", true);
        enrich("SELECT ROUTINE_SCHEMA,ROUTINE_NAME,'',ROUTINE_DEFINITION FROM INFORMATION_SCHEMA.ROUTINES", true, false, {"function","procedure"});
    } else if (p.driver == K::Db2) {
        out.definitionsComplete = true;
        relationComments("SELECT TABSCHEMA,TABNAME,'',REMARKS FROM SYSCAT.TABLES");
        relationComments("SELECT TABSCHEMA,TABNAME,COLNAME,REMARKS FROM SYSCAT.COLUMNS");
        routineComments("SELECT ROUTINESCHEMA,ROUTINENAME,'',REMARKS FROM SYSCAT.ROUTINES");
        enrich("SELECT VIEWSCHEMA,VIEWNAME,'view',TEXT FROM SYSCAT.VIEWS", true);
        enrich("SELECT \"SCHEMA\",NAME,'package',TEXT FROM SYSIBMADM.ALL_SOURCE WHERE TYPE IN('PACKAGE','PACKAGE BODY')"+(schema.isEmpty()?QString{}:" AND \"SCHEMA\"="+lit(schema,p.driver))+" ORDER BY \"SCHEMA\",NAME,TYPE",true,true);
        enrich("SELECT ROUTINESCHEMA,ROUTINENAME,'',TEXT FROM SYSCAT.ROUTINES", true, false, {"function","procedure"});
    }
    if (p.driver==K::DuckDb || p.driver==K::ClickHouse) {
        const auto sql = p.driver==K::DuckDb
            ? "SELECT schema_name,function_name,macro_definition,COALESCE(comment,description) FROM duckdb_functions() WHERE NOT internal "
              "AND database_name=current_database()"
            : "SELECT '',name,create_query,'' FROM system.functions WHERE origin='SQLUserDefined'";
        try {
            const auto result=db.execute(sql,{5000,2*1024*1024,65536},cancel);
            if(!result.error.isEmpty())out.routinesComplete=false;
            else {
                out.routinesComplete=!result.truncated&&!result.cellTruncated&&!result.cancelled;
                for(const auto& row:result.rows) {
                    MetadataObject object;object.kind="function";object.schema=row.value(0).toString();
                    object.database=p.database;object.name=row.value(1).toString();
                    object.definition=row.value(2).toString();object.comments=row.value(3).toString();
                    object.key="function:"+object.schema+":"+object.name;
                    out.objects<<std::move(object);
                }
            }
        }catch(const std::exception&){out.routinesComplete=false;}
    }
    if(cancel->load())throw std::runtime_error("搜索已停止");
    out.tablesComplete &= out.objectWarning.isEmpty();
    return out;
}
}
