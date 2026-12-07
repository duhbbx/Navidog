#include "navidog/intersystems.hpp"
#include "navidog/materialize.hpp"
#include "navidog/questdb.hpp"
#include "navidog/risingwave.hpp"
#include "navidog/tdengine.hpp"
#include "navidog/iotdb.hpp"
#include "navidog/cnosdb.hpp"
#include "navidog/kwdb.hpp"
#include "navidog/bigquery.hpp"
#include "navidog/manticore.hpp"
#include "navidog/access.hpp"
#include "navidog/hive_catalog.hpp"
#include "navidog/transwarp_catalog.hpp"
#include "navidog/spark_catalog.hpp"
#include "navidog/impala_catalog.hpp"
#include "navidog/bulk_tables.hpp"
#include "ignite2_objects.hpp"
#include "dolt_catalog.hpp"
#include "navidog/tdsql_table.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/document_commands.hpp"
#include "navidog/snowflake_catalog.hpp"
#include "navidog/databricks_catalog.hpp"
#include "table_design_internal.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>

namespace navidog {
namespace {
using K = DatabaseKind;
using A = BulkTableAction;

bool mysql(K k) { return isMySqlFamily(k) || isAnalyticalMySql(k); }
bool pg(K k) { return usesPostgresCompatibleSql(k) && k != K::CockroachDb; }
bool oracle(K k) { return usesOracleSql(k) || k == K::Dameng; }
bool jdbc(K k) { return usesJdbcCatalog(k) || isManualJdbc(k) || k == K::Access; }
bool noForeignKeys(K k) {
    return isTrinoFamily(k) || isCqlFamily(k) || k==K::Phoenix || isStreamingSql(k) || k == K::ClickHouse || k == K::Ignite3 || k==K::Ignite2 || k == K::Tdengine || k==K::IoTDb ||
           k == K::Databend || k == K::CnosDb || k == K::BigQuery || k==K::Impala || (isHiveThrift(k) && k!=K::Hive) || k == K::Redis || k == K::Valkey || isMongoFamily(k);
}
bool sqlTableEngine(K k) {
    return k == K::SQLite || mysql(k) || usesPostgresCompatibleSql(k) || oracle(k) || jdbc(k) ||
           k == K::SQLServer || k == K::DuckDb || k == K::Firebird || k == K::Rqlite ||
           k == K::CloudflareD1 || k == K::Turso || k==K::Hive || noForeignKeys(k);
}
QString label(const CatalogNode& node) {
    const auto scope = node.schema.isEmpty() ? node.database : node.schema;
    return scope.isEmpty() ? node.object : scope + "." + node.object;
}
bool systemScope(const QString& scope, K driver) {
    const auto name = scope.toLower();
    if (name == "information_schema" || name == "sys" || name == "system" || name == "system_schema") return true;
    if (usesPostgresCompatibleSql(driver) && (name.startsWith("pg_") || name.startsWith("_timescaledb") || name == "crdb_internal")) return true;
    if (mysql(driver) && QStringList{"mysql","performance_schema","oceanbase","internal"}.contains(name)) return true;
    if (driver==K::GBase8a && QStringList{"gbase","gclusterdb","gctmpdb","performance_schema"}.contains(name)) return true;
    if (driver == K::TiDB && (name == "metrics_schema" || name == "inspection_schema")) return true;
    if (driver == K::PolarDbX && (name == "__cdc__" || name == "__meta_db__")) return true;
    if (driver == K::SQLServer && QStringList{"master","model","msdb","tempdb"}.contains(name)) return true;
    if (oracle(driver) && QStringList{"sysaux","xdb","outln","mdsys","ordsys","dbsnmp","dvsys","ctxsys","wmsys"}.contains(name)) return true;
    if (driver == K::Db2 && name.startsWith("sys")) return true;
    if (driver==K::Snowflake && (name=="snowflake" || name=="snowflake_sample_data")) return true;
    if (driver==K::DatabricksSql && name=="samples") return true;
    if (driver==K::Impala && name=="_impala_builtins") return true;
    if (isCqlFamily(driver) && name.startsWith("system")) return true;
    return isMongoFamily(driver) && QStringList{"admin","local","config"}.contains(name);
}
ConnectionProfile targetProfile(const ConnectionProfile& profile, const CatalogNode& scope) {
    auto target = usesSparkObjectDialect(profile.driver) ? scopeSparkCatalog(profile,scope.database)
        : scopeDatabase(profile,scope);
    if (profile.driver==K::Hive) target.database=scope.schema.isEmpty() ? profile.database : scope.schema;
    if (isFileDatabase(profile.driver) || (usesSchemaAtConnection(profile.driver) && profile.driver!=K::BigQuery) ||
        profile.driver==K::Rqlite || profile.driver==K::CloudflareD1 || profile.driver==K::Turso) target.database=profile.database;
    if (profile.driver==K::ManticoreSearch) target.database.clear();
    target.advanced.initialSql.clear();
    return target;
}
QString quote(const CatalogNode& node, K k) {
    if (k==K::ManticoreSearch) return manticoreTableName(node);
    if (k==K::Tdengine) return tdengineName(node);
    if (k==K::Access) return accessTableName(node);
    if (k==K::Snowflake) return snowflakeQualifiedName({},node);
    if (k==K::DatabricksSql) return databricksQualifiedName({},node);
    if (usesSparkObjectDialect(k)) return sparkQualifiedName({},node);
    if (k==K::Impala) return impalaQualifiedName({},node);
    QStringList parts;
    if (isTrinoFamily(k)) parts << node.database << node.schema;
    else if (mysql(k) || k==K::GBase8a || k == K::ClickHouse || isCqlFamily(k) || k == K::Tdengine) {
        if (!node.database.isEmpty()) parts << node.database;
        else if (!node.schema.isEmpty()) parts << node.schema;
    } else if (!node.schema.isEmpty()) parts << node.schema;
    parts << node.object;
    for (auto& part:parts) part=quoteIdentifier(part,k);
    return parts.join('.');
}
QString tableKey(const CatalogNode& node, K k) {
    if (k==K::Access) return node.object.toCaseFolded();
    if (k==K::Impala) return (node.database+QChar(0x1f)+node.object).toCaseFolded();
    if (isTrinoFamily(k) || k==K::Snowflake || k==K::DatabricksSql || usesSparkObjectDialect(k)) return node.database+QChar(0x1f)+node.schema+QChar(0x1f)+node.object;
    if (mysql(k) || k==K::GBase8a || k==K::ClickHouse || isCqlFamily(k))
        return (node.database.isEmpty()?node.schema:node.database) + QChar(0x1f) + node.object;
    if (k==K::SQLite || k==K::Rqlite || k==K::CloudflareD1 || k==K::Turso)
        return node.object.toCaseFolded();
    if (k==K::DuckDb) return (node.schema + QChar(0x1f) + node.object).toCaseFolded();
    return node.schema + QChar(0x1f) + node.object;
}
CatalogNode table(QString owner, QString name, K k) {
    CatalogNode out;
    out.kind = "table";
    if (mysql(k)) out.database = std::move(owner);
    else out.schema = std::move(owner);
    out.name = out.object = std::move(name);
    return out;
}
QueryResult run(Database& db, const QString& sql, const Cancellation& cancel) {
    if (cancel->load()) design::fail("操作已停止");
    auto result = db.execute(sql,{20000,12*1024*1024,65536},cancel);
    if (result.cancelled || cancel->load()) design::fail("操作已停止");
    if (!result.error.isEmpty()) design::fail(result.error);
    if (result.truncated || result.cellTruncated) design::fail("目录超过安全读取上限，请缩小操作范围");
    return result;
}
QString jsonValue(const QJsonValue& value) {
    const auto encoded=QJsonDocument(QJsonArray{value}).toJson(QJsonDocument::Compact);
    return QString::fromUtf8(encoded.mid(1,encoded.size()-2));
}
QString boolText(const QVariant& value) { return value.toString().toLower(); }
bool truth(const QVariant& value) {
    const auto text=boolText(value);
    return text=="true" || text=="t" || text=="1" || text=="yes";
}

QVector<CatalogNode> inventory(Database& db, const ConnectionProfile& p, CatalogNode scope, const Cancellation& cancel) {
    QVector<CatalogNode> out;
    const auto k=p.driver;
    if (isStreamingSql(k) || isInterSystems(k)) {
        if (scope.schema.isEmpty() || isSystemCatalogNode(k,scope)) design::fail("请选择用户 Schema。");
        auto folder=scope;
        folder.kind="tables";
        folder.object.clear();
        const auto catalog=loadCatalog(db,p,folder,cancel);
        if (catalog.cancelled || catalog.truncated || !catalog.error.isEmpty() || catalog.nodes.size()>2000)
            design::fail("用户表目录未完整读取。"+catalog.error);
        for (const auto& node : catalog.nodes) {
            if (scope.kind=="table" && scope.object!=node.object) continue;
            auto table=readTableDefinition(db,p,node,cancel,false);
            out<<std::move(table.node);
        }
        return out;
    }
    if (k==K::Ignite2) {
        if (scope.schema.isEmpty() || isSystemCatalogNode(k,scope)) design::fail("请选择 Ignite 2 用户 Schema。");
        const auto single=scope.kind=="table";
        auto folder=scope;
        folder.kind="tables";
        folder.object.clear();
        const auto catalog=loadCatalog(db,p,folder,cancel);
        if (catalog.cancelled || cancel->load()) design::fail("批量目录读取已停止。");
        if (!catalog.error.isEmpty()) design::fail(catalog.error);
        if (catalog.truncated || catalog.nodes.size()>2000) design::fail("Ignite 2 表目录超过批量维护上限。");
        for (auto table:catalog.nodes) {
            if (table.kind!="table" || (single && table.object!=scope.object)) continue;
            table.key=ignite2TableIdentity(db,table,cancel);
            if (table.key.isEmpty() || (single && !scope.key.isEmpty() && scope.key!=table.key))
                design::fail("Ignite 2 表与缓存的目录身份已变化。");
            out<<std::move(table);
        }
        return out;
    }
    if (k==K::KwDb) {
        if (isSystemCatalogNode(k,scope)) design::fail("请选择 KWDB 用户数据库。");
        QVector<CatalogNode> schemas;
        if (scope.kind=="database") {
            const auto listed=loadKwDbCatalog(db,p,scope,cancel);
            if (listed.cancelled || listed.truncated || !listed.error.isEmpty()) design::fail("KWDB Schema 目录未完整读取。");
            schemas=listed.nodes;
        } else schemas << scope;
        for (auto schema:schemas) {
            if (isSystemCatalogNode(k,schema) || schema.schema.isEmpty()) continue;
            schema.kind="tables";
            const auto listed=loadKwDbCatalog(db,p,schema,cancel);
            if (listed.cancelled || listed.truncated || !listed.error.isEmpty()) design::fail("KWDB 用户表目录未完整读取。");
            for (const auto& table:listed.nodes) {
                if (scope.kind=="table" && table.object!=scope.object) continue;
                const auto definition=readKwDbTable(db,p,table,cancel,true);
                if (definition.node.key.isEmpty() || definition.rawSql.isEmpty())
                    design::fail("KWDB 表目录标识或定义不可见。");
                auto node=definition.node;
                node.tableProperties["kwdbBulkDefinition"]=definition.rawSql;
                out << node;
                if (out.size()>2000) design::fail("KWDB 表目录超过批量维护上限。");
            }
        }
        return out;
    }
    if (k==K::CnosDb) {
        if (isSystemCatalogNode(k,scope)) design::fail("请选择 CnosDB 用户库");
        scope.kind="tables";
        const auto listed=loadCnosDbCatalog(db,p,scope,cancel);
        if (listed.cancelled || cancel->load()) design::fail("操作已停止");
        if (!listed.error.isEmpty()) design::fail(listed.error);
        if (listed.truncated || listed.nodes.size()>2000) design::fail("CnosDB 表目录超过批量维护上限");
        for (auto node:listed.nodes) {
            if (node.detail!="TSKV") continue;
            node.key=readCnosDbTable(db,p,node,cancel,true).rawSql;
            if (node.key.isEmpty()) design::fail("无法核对 CnosDB 表定义");
            out<<std::move(node);
        }
        return out;
    }
    if (k==K::IoTDb) {
        if (!p.iotdbTable || isSystemCatalogNode(k,scope)) design::fail("请选择 IoTDB 表模型的用户库");
        scope.kind="tables";
        const auto listed=loadIoTDbCatalog(db,p,scope,cancel);
        if (listed.cancelled || cancel->load()) design::fail("操作已停止");
        if (!listed.error.isEmpty()) design::fail(listed.error);
        if (listed.truncated || listed.nodes.size()>2000) design::fail("IoTDB 表目录超过批量维护上限");
        for (auto node:listed.nodes) {
            const auto definition=run(db,iotdbDefinitionSql(p,node),cancel);
            if (definition.rows.size()!=1 || definition.rows.front().isEmpty())
                design::fail("无法核对 IoTDB 表定义");
            node.key=definition.rows.front().constLast().toString();
            if (node.key.isEmpty()) design::fail("无法核对 IoTDB 表定义");
            out<<std::move(node);
        }
        return out;
    }
    if (k==K::Tdengine) {
        const auto add=[&](const QString& kind) {
            auto folder=scope;
            folder.kind=kind;
            const auto listed=loadCatalog(db,p,folder,cancel);
            if (listed.cancelled || cancel->load()) design::fail("操作已停止");
            if (!listed.error.isEmpty()) design::fail(listed.error);
            if (listed.truncated) design::fail("TDengine 表目录超过读取上限");
            for (const auto& node:listed.nodes) {
                const auto type=node.tableProperties.value("tdengineTableKind").toString();
                if ((type=="NORMAL_TABLE" || type=="CHILD_TABLE") && !isSystemCatalogNode(k,node))
                    out<<node;
            }
        };
        if (scope.kind=="database" || scope.kind=="tables") add("tables");
        if (scope.kind=="database" || scope.kind=="tdChildren") add("tdChildren");
        if (out.size()>2000) design::fail("TDengine 批量范围最多包含 2000 张物理表");
        return out;
    }
    if (k==K::BigQuery) {
        auto folder=scope;
        folder.kind="tables";
        if (folder.schema.isEmpty()) folder.schema=p.database.section('.',1,1);
        if (folder.schema.isEmpty()) design::fail("请先选择要维护的 BigQuery 数据集。");
        const auto listed=loadCatalog(db,p,folder,cancel);
        if (cancel->load() || listed.cancelled) design::fail("操作已停止");
        if (!listed.error.isEmpty()) design::fail(listed.error);
        if (listed.truncated) design::fail("BigQuery 未返回完整的表目录。");
        for (const auto& node : listed.nodes)
            if (node.detail=="TABLE" && (scope.kind!="table" || node.object==scope.object))
                out<<node;
        return out;
    }
    if (k==K::Access || k==K::ManticoreSearch) {
        const auto single=scope.kind=="table";
        auto folder=scope;
        folder.kind="tables";
        const auto catalog=k==K::Access ? loadAccessCatalog(db,folder,cancel) : loadManticoreCatalog(db,folder,cancel);
        if (cancel->load() || catalog.cancelled) design::fail("操作已停止");
        if (!catalog.error.isEmpty()) design::fail(catalog.error);
        if (catalog.truncated) design::fail("表目录未完整返回。");
        for (const auto& node : catalog.nodes)
            if ((k==K::Access ? accessLocalTable(node) : manticoreLocalRt(node)) &&
                (!single || (node.object==scope.object && (scope.key.isEmpty() || scope.key==node.key)))) out<<node;
        std::sort(out.begin(),out.end(),[](const auto& a,const auto& b){return a.object<b.object;});
        return out;
    }
    const bool single=scope.kind=="table" || scope.kind=="mongoCollection" || scope.kind=="cassandraTable";
    if (single) {
        const auto key=tableKey(scope,k);
        auto parent=scope;
        parent.kind=isMongoFamily(k) ? "database" : "tables";
        auto rows=inventory(db,p,parent,cancel);
        for (const auto& row:rows) if (tableKey(row,k)==key) return {row};
        return {};
    }
    if (systemScope(scope.schema,k) || systemScope(scope.database,k) ||
        (systemScope(scope.name,k) && scope.kind=="database"))
        design::fail("系统数据库或 Schema 不能执行批量维护");
    if (isRedisFamily(k)) {
        CatalogNode keyspace;
        keyspace.kind="redisKeys";
        keyspace.database=p.database.isEmpty()?"0":p.database;
        keyspace.name=keyspace.object="当前逻辑库";
        return {keyspace};
    }
    if (k==K::SQLite || k==K::Rqlite || k==K::CloudflareD1 || k==K::Turso) {
        for (const auto& row:run(db,"SELECT name FROM pragma_table_list WHERE schema='main' AND type='table' "
            "AND name NOT GLOB 'sqlite_*' ORDER BY name",cancel).rows) {
            auto node=table("main",row.value(0).toString(),k);
            node.database=scope.database;
            out<<node;
        }
        return out;
    }
    const auto read = [&](const CatalogNode& node) {
        const auto result=loadCatalog(db,p,node,cancel);
        if (result.cancelled || cancel->load()) design::fail("操作已停止");
        if (!result.error.isEmpty()) design::fail(result.error);
        if (result.truncated) design::fail("库目录未完整返回，请缩小到单个 Schema");
        return result.nodes;
    };
    if (isMongoFamily(k)) {
        for (const auto& node:read(scope))
            if (node.kind=="mongoCollection" && node.detail!="view" && !node.object.startsWith("system.")) out<<node;
        if (out.size()>2000) design::fail("范围内超过 2000 个集合，请缩小操作范围");
        std::sort(out.begin(),out.end(),[](const auto& a,const auto& b){return a.object<b.object;});
        return out;
    }
    if (scope.kind=="tables" || scope.kind=="cassandraTables" || scope.kind=="streamTables") {
        out=read(scope);
    } else {
        const auto add = [&](CatalogNode folder) {
            for (auto node:read(folder)) {
                if (node.database.isEmpty()) node.database=folder.database;
                if (node.schema.isEmpty()) node.schema=folder.schema;
                out<<std::move(node);
            }
        };
        for (auto node:read(scope)) {
            if (node.kind=="table" || node.kind=="cassandraTable") out<<node;
            if (node.kind=="tables" || node.kind=="cassandraTables") add(node);
            if (node.kind!="schema" || systemScope(node.schema,k)) continue;
            node.kind="tables";
            add(node);
        }
    }
    QSet<QString> seen;
    QVector<CatalogNode> tables;
    for (auto node:out) {
        if (node.kind!="table" && node.kind!="cassandraTable" && node.kind!="streamTable") continue;
        if (node.database.isEmpty()) node.database=scope.database;
        if (node.object.isEmpty() || systemScope(node.schema,k) || systemScope(node.database,k) ||
            ((k == K::Dolt || k==K::Doltgres || k == K::TdSql || k == K::GoldenDb || k == K::CustomMySql) && isSystemCatalogNode(k,node))) continue;
        auto key=tableKey(node,k);
        if (seen.contains(key)) continue;
        seen.insert(key);
        tables<<std::move(node);
    }
    if (tables.size()>2000) design::fail("范围内超过 2000 张表，请缩小操作范围");
    std::sort(tables.begin(),tables.end(),[&](const auto& a,const auto& b){return tableKey(a,k)<tableKey(b,k);});
    return tables;
}

QString foreignKeySql(K k) {
    if (k==K::SQLite || k==K::Rqlite || k==K::CloudflareD1 || k==K::Turso)
        return "SELECT 'main',s.name,'main',f.[table],'fk_'||f.id,'',1 FROM main.sqlite_schema s "
               "JOIN pragma_foreign_key_list(s.name,'main') f WHERE s.type='table' GROUP BY s.name,f.id,f.[table]";
    if (mysql(k)) return "SELECT DISTINCT table_schema,table_name,referenced_table_schema,referenced_table_name,"
        "constraint_name,'',0 FROM information_schema.key_column_usage WHERE referenced_table_name IS NOT NULL";
    if (k==K::KwDb) return "SELECT nc.nspname,c.relname,np.nspname,p.relname,f.conname,f.condef,0 "
        "FROM pg_constraint f JOIN pg_class c ON c.oid=f.conrelid JOIN pg_class p ON p.oid=f.confrelid "
        "JOIN pg_namespace nc ON nc.oid=c.relnamespace JOIN pg_namespace np ON np.oid=p.relnamespace WHERE f.contype='f'";
    if (usesPostgresCompatibleSql(k)) return "SELECT nc.nspname,c.relname,np.nspname,p.relname,f.conname,"
        "pg_get_constraintdef(f.oid),CASE WHEN f.condeferrable THEN 1 ELSE 0 END "
        "FROM pg_constraint f JOIN pg_class c ON c.oid=f.conrelid JOIN pg_class p ON p.oid=f.confrelid "
        "JOIN pg_namespace nc ON nc.oid=c.relnamespace JOIN pg_namespace np ON np.oid=p.relnamespace WHERE f.contype='f'";
    if (k==K::SQLServer) return "SELECT SCHEMA_NAME(c.schema_id),c.name,SCHEMA_NAME(p.schema_id),p.name,f.name,'',0,CASE WHEN f.is_disabled=1 THEN 0 ELSE 1 END,CASE WHEN f.is_not_trusted=1 THEN 0 ELSE 1 END "
        "FROM sys.foreign_keys f JOIN sys.tables c ON c.object_id=f.parent_object_id "
        "JOIN sys.tables p ON p.object_id=f.referenced_object_id";
    if (oracle(k)) return "SELECT f.owner,f.table_name,p.owner,p.table_name,f.constraint_name,'',"
        "CASE WHEN f.deferrable='DEFERRABLE' THEN 1 ELSE 0 END,CASE WHEN f.status='ENABLED' THEN 1 ELSE 0 END,"
        "CASE WHEN f.validated='VALIDATED' THEN 1 ELSE 0 END FROM all_constraints f "
        "JOIN all_constraints p ON p.owner=f.r_owner AND p.constraint_name=f.r_constraint_name WHERE f.constraint_type='R'";
    if (k==K::DuckDb) return "SELECT schema_name,table_name,schema_name,referenced_table,constraint_name,'',0 "
        "FROM duckdb_constraints() WHERE constraint_type='FOREIGN KEY' AND database_name=current_database()";
    if (k==K::Db2) return "SELECT RTRIM(tabschema),tabname,RTRIM(reftabschema),reftabname,constname,'',0 "
        "FROM syscat.references";
    if (k==K::Firebird) return "SELECT '',TRIM(f.rdb$relation_name),'',TRIM(p.rdb$relation_name),"
        "TRIM(f.rdb$constraint_name),'',0 FROM rdb$relation_constraints f JOIN rdb$ref_constraints r "
        "ON r.rdb$constraint_name=f.rdb$constraint_name JOIN rdb$relation_constraints p "
        "ON p.rdb$constraint_name=r.rdb$const_name_uq";
    return {};
}
QVector<BulkReference> references(Database& db,const ConnectionProfile& p,const QVector<CatalogNode>& targets,const Cancellation& cancel) {
    const auto k=p.driver;
    QVector<BulkReference> out;
    if (noForeignKeys(k) || k == K::TdSql || targets.isEmpty()) return out;
    const auto sql=foreignKeySql(k);
    if (usesHiveFieldDdl(k)) {
        QSet<QString> selectedSchemas,keys;
        for (const auto& node:targets) {
            keys.insert(tableKey(node,k));
            selectedSchemas.insert(node.schema);
        }
        for (const auto& name:selectedSchemas) {
            CatalogNode folder;
            folder.kind="tables";
            folder.schema=name;
            for (const auto& child:inventory(db,p,folder,cancel)) {
                const auto structure=usesTranswarpWarehouse(k) ? readTranswarpTable(db,p,child,cancel,true)
                                                    : readHiveTable(db,p,child,cancel,true);
                for (const auto& constraint:structure.objects) {
                    if (constraint.kind!=TableObjectKind::ForeignKey) continue;
                    if (!constraint.protectedReason.isEmpty()) design::fail(constraint.protectedReason);
                    auto parent=table(constraint.referenceSchema,constraint.referenceTable,k);
                    if (keys.contains(tableKey(parent,k)))
                        out<<BulkReference{child,parent,constraint.name,{},false,false,false};
                }
            }
        }
    } else if (!sql.isEmpty()) {
        QSet<QString> names;
        for (const auto& node:targets) names.insert(tableKey(node,k));
        for (const auto& row:run(db,sql,cancel).rows) {
            auto child=table(row.value(0).toString(),row.value(1).toString(),k);
            auto parent=table(row.value(2).toString(),row.value(3).toString(),k);
            if (!names.contains(tableKey(parent,k))) continue;
            BulkReference reference{child,parent,row.value(4).toString(),row.value(5).toString(),truth(row.value(6))};
            if (row.size()>8) {
                reference.enabled=truth(row.value(7));
                reference.validated=truth(row.value(8));
            }
            out<<std::move(reference);
        }
    } else if (jdbc(k)) {
        QSet<QString> seen;
        for (const auto& target:targets) {
            if (cancel->load()) design::fail("操作已停止");
            const auto res=db.jdbcMetadata(JdbcMetadata::ExportedKeys,target.schema,target.object,{20000,12*1024*1024,8192},cancel);
            if (!res.error.isEmpty()) design::fail(res.error);
            if (res.truncated || res.cellTruncated || res.cancelled) design::fail("外键目录未完整返回");
            const auto value=[&](const QVector<QVariant>& row,const QString& key) {
                for (int i=0;i<res.columns.size();++i) if (res.columns[i].compare(key,Qt::CaseInsensitive)==0) return row.value(i).toString();
                return QString{};
            };
            for (const auto& row:res.rows) {
                auto child=table(value(row,"FKTABLE_SCHEM"),value(row,"FKTABLE_NAME"),k);
                if (k==K::Snowflake || k==K::DatabricksSql || k==K::GBase8a)
                    child.database=value(row,"FKTABLE_CAT");
                if (k==K::GBase8a && child.database.isEmpty())
                    design::fail("驱动未返回外键所属数据库");
                const auto name=value(row,"FK_NAME");
                if (child.object.isEmpty()) design::fail("驱动未返回外键所属表");
                const auto key=tableKey(child,k)+QChar(0x1f)+tableKey(target,k)+QChar(0x1f)+name;
                if (seen.contains(key)) continue;
                seen.insert(key);
                out<<BulkReference{child,target,name,{},false};
            }
        }
    } else design::fail("此驱动未提供可核对的外键目录");
    std::sort(out.begin(),out.end(),[&](const auto& a,const auto& b) {
        return std::make_tuple(tableKey(a.child,k),tableKey(a.parent,k),a.name) <
               std::make_tuple(tableKey(b.child,k),tableKey(b.parent,k),b.name);
    });
    return out;
}
BulkTableInventory inspect(Database& db,const ConnectionProfile& profile,const CatalogNode& scope,const Cancellation& cancel) {
    BulkTableInventory out;
    out.tables=inventory(db,profile,scope,cancel);
    if (profile.driver==K::Tdengine || (profile.driver==K::KwDb && std::any_of(out.tables.cbegin(),out.tables.cend(),kwdbTimeSeries))) return out;
    if (isTrinoFamily(profile.driver)) {
        for (auto& node : out.tables)
            node.key=readTableDefinition(db,profile,node,cancel,true).rawSql;
        return out;
    }
    if (profile.driver==K::QuestDb) {
        for (auto& node:out.tables) node=readQuestDbTable(db,node,cancel,false).node;
        return out;
    }
    if (profile.driver==K::ManticoreSearch) {
        for (auto& node : out.tables) {
            const auto table=readManticoreTable(db,node,cancel,false);
            node=table.node;
            node.tableProperties["manticoreDefinition"]=table.rawSql;
            if (table.rawSql.isEmpty() || !manticoreLocalRt(node))
                out.blockers<<label(node)+" 缺少可核对的本地实时表定义。";
        }
        return out;
    }
    if (usesTranswarpWarehouse(profile.driver)) {
        for (auto& node:out.tables) {
            const auto definition=readTranswarpTable(db,profile,node,cancel,false);
            node=definition.node;
            node.tableProperties["transwarpTransactionType"]=transwarpTransactionType(profile.driver,definition);
            if (node.key.isEmpty()) out.blockers<<label(node)+" 缺少可核对的目录身份。";
        }
    } else if (profile.driver==K::Hive) {
        for (auto& node:out.tables) node=readHiveTable(db,profile,node,cancel,false).node;
    } else if (usesSparkObjectDialect(profile.driver)) {
        for (auto& node:out.tables) node=readSparkTable(db,profile,node,cancel,false).node;
    } else if (profile.driver==K::Impala) {
        for (auto& node:out.tables) {
            const auto table=readImpalaTable(db,profile,node,cancel,false);
            node=table.node;
            node.tableProperties["impalaStorageEngine"]=table.engine;
        }
    }
    out.references=references(db,profile,out.tables,cancel);
    if (pg(profile.driver) && !out.tables.isEmpty()) {
        QSet<QString> targets;
        for (const auto& node:out.tables) targets.insert(tableKey(node,profile.driver));
        for (const auto& row:run(db,"SELECT np.nspname,p.relname,nc.nspname,c.relname FROM pg_inherits i "
            "JOIN pg_class p ON p.oid=i.inhparent JOIN pg_class c ON c.oid=i.inhrelid "
            "JOIN pg_namespace np ON np.oid=p.relnamespace JOIN pg_namespace nc ON nc.oid=c.relnamespace "
            "WHERE p.relkind IN ('r','p')",cancel).rows) {
            auto parent=table(row.value(0).toString(),row.value(1).toString(),profile.driver);
            auto child=table(row.value(2).toString(),row.value(3).toString(),profile.driver);
            if (targets.contains(tableKey(parent,profile.driver)) && !targets.contains(tableKey(child,profile.driver)))
                out.blockers<<label(parent)+" 包含范围外分区或继承表 "+label(child);
        }
    }
    return out;
}
}

bool supportsBulkTables(DatabaseKind k,const QString& node) {
    if (isStreamingSql(k) || isInterSystems(k)) return node=="schema" || node=="tables" || node=="table";
    if (isTrinoFamily(k)) return node=="schema" || node=="tables" || node=="table";
    if (k==K::KwDb) return node=="database" || node=="schema" || node=="tables" || node=="table";
    if (k==K::IoTDb || k==K::CnosDb) return node=="database" || node=="tables";
    if (k==K::Tdengine) return node=="database" || node=="tables" || node=="tdChildren";
    if (k==K::ManticoreSearch || k==K::Access || k==K::QuestDb) return node=="tables" || node=="table";
    if (isRedisFamily(k)) return false;
    if (isMongoFamily(k)) return node=="database" || node=="mongoCollection";
    if (!sqlTableEngine(k) || (isCommandDatabase(k) && k!=K::Rqlite && k!=K::CloudflareD1 && k!=K::Turso)) return false;
    return node=="database" || node=="schema" || node=="tables" || node=="table" ||
           node=="cassandraTables" || node=="cassandraTable";
}
bool supportsBulkTruncate(DatabaseKind k) {
    return isInterSystems(k) || k==K::ManticoreSearch || k==K::QuestDb || mysql(k) || usesPostgresCompatibleSql(k) || oracle(k) || isCqlFamily(k) ||
        k==K::Db2 || k==K::H2 || k==K::H2Legacy || k==K::SQLServer || k==K::ClickHouse ||
        k==K::DuckDb || k==K::BigQuery || k==K::Databend || isHiveThrift(k) || usesTranswarpWarehouse(k) ||
        k==K::Impala || k==K::Exasol || k==K::GBase8a || k==K::Snowflake || k==K::DatabricksSql || k==K::Redshift;
}

BulkTableInventory inspectBulkTables(const ConnectionProfile& p,const CatalogNode& scope,const Cancellation& cancel) {
    if (p.readOnly || !supportsBulkTables(p.driver,scope.kind)) design::fail("此连接或对象不支持批量维护");
    const auto target=targetProfile(p,scope);
    auto db=connectDatabase(target);
    return inspect(*db,target,scope,cancel);
}

BulkTablePlan planBulkTables(const ConnectionProfile& p,const BulkTableInventory& in,A action) {
    const auto k=p.driver;
    BulkTablePlan out;
    out.action=action;
    out.blockers=in.blockers;
    if (p.readOnly) out.blockers<<"只读连接不能执行该操作";
    if (action==A::Truncate && !supportsBulkTruncate(k)) out.blockers<<"此数据库不支持 TRUNCATE";
    if (action==A::DeleteRows && isCqlFamily(k)) out.blockers<<"CQL 不允许无主键条件的 DELETE。请使用 TRUNCATE。";
    if (action==A::Drop && isRedisFamily(k)) out.blockers<<"Redis 逻辑库没有独立的表结构";
    if (in.tables.isEmpty()) {out.blockers<<"范围内没有可操作的表";return out;}

    QHash<QString,int> positions;
    QStringList qualified;
    for (int i=0;i<in.tables.size();++i) {
        const auto& node=in.tables[i];
        positions.insert(tableKey(node,k),i);
        if (k==K::BigQuery) {
            qualified<<bigQueryRelationName(p,node);
            if (node.key.isEmpty()) out.blockers<<label(node)+" 缺少可核对的 BigQuery 创建标识。";
            out.dependencyProof<<QStringList{label(node),node.key};
        } else qualified<<quote(node,k);
        out.tables<<label(node);
    }
    const auto add=[&](QString statement,QStringList affected={}) {
        out.statements<<std::move(statement);
        out.affected<<std::move(affected);
    };
    if (isInterSystems(k)) {
        if (action!=A::Drop) out.transaction="JDBC_TX";
        for (int i=0;i<in.tables.size();++i) {
            const auto& table=in.tables[i];
            const auto allowed=action==A::Drop?"interSystemsDdlAllowed":"interSystemsWritable";
            if (table.key.isEmpty() || !table.tableProperties.value(allowed).toBool() || isSystemCatalogNode(k,table)) {
                out.blockers<<label(table)+" 缺少可操作的本地表身份。";
                continue;
            }
            out.dependencyProof<<QStringList{label(table),table.key};
            const auto prefix=action==A::Drop?"DROP TABLE ":action==A::Truncate?"TRUNCATE TABLE ":"DELETE FROM ";
            add(prefix+qualified[i]+(action==A::Drop?" RESTRICT %DELDATA":""),{out.tables[i]});
        }
        out.notes<<(action==A::Drop?"按表确认删除，有依赖的表由服务器拒绝。":"在 JDBC 事务内清空所选表。");
        return out;
    }
    if (isStreamingSql(k)) {
        const bool rising=k==K::RisingWave;
        out.notes<<"按表逐条提交，已成功执行的表会保留结果。";
        if (rising && action==A::DeleteRows) out.beforeTransaction<<"SET RW_IMPLICIT_FLUSH = true";
        for (int i=0;i<in.tables.size();++i) {
            const auto& table=in.tables[i];
            if ((rising ? !table.key.toUInt() : !table.key.startsWith('u')) || isSystemCatalogNode(k,table)) {
                out.blockers<<label(table)+" 缺少用户表身份。";
                continue;
            }
            if (action==A::DeleteRows && (rising ? table.tableProperties.value("risingWaveAppendOnly").toBool() :
                !table.tableProperties.value("materializeWritable").toBool()))
                out.blockers<<label(table)+" 不支持清空数据。";
            out.dependencyProof<<QStringList{label(table),table.key};
            add(action==A::Drop && !rising ? materializeObjectSql(table,true) :
                QString(action==A::Drop ? "DROP TABLE " : "DELETE FROM ")+qualified[i],{out.tables[i]});
        }
        return out;
    }
    if (k==K::Ignite3 || k==K::Ignite2) {
        if (action==A::DeleteRows) out.transaction="JDBC_TX";
        for (int i=0;i<in.tables.size();++i) {
            const auto& table=in.tables[i];
            if (table.key.isEmpty() || table.schema.isEmpty() || isSystemCatalogNode(k,table)) {
                out.blockers<<label(table)+" 缺少可核对的 Ignite 用户表标识。";
                continue;
            }
            out.dependencyProof<<QStringList{label(table),table.key};
            add(QString(action==A::Drop ? "DROP TABLE " : "DELETE FROM ")+qualified[i],{out.tables[i]});
        }
        out.notes<<(action==A::Drop ? "Ignite 表 DDL 逐项提交，失败时列出已完成的表。" :
            "Ignite 在同一原生事务中清空所选表。");
        return out;
    }
    if (isRedisFamily(k)) {
        out.blockers<<"Redis 工作台已禁用清库命令";
        return out;
    }
    if (isMongoFamily(k)) {
        for (int i=0;i<in.tables.size();++i) {
            const auto name=jsonValue(in.tables[i].object);
            add(action==A::Drop ? "{\"drop\":"+name+"}" :
                "{\"delete\":"+name+",\"deletes\":[{\"q\":{},\"limit\":0}]}",{out.tables[i]});
        }
        out.notes<<"集合命令逐个提交，遇到错误会报告已完成的集合。";
        return out;
    }

    if (k==K::KwDb) {
        const bool timeSeries=std::any_of(in.tables.cbegin(),in.tables.cend(),kwdbTimeSeries);
        if (!timeSeries) out.transaction="BEGIN ISOLATION LEVEL SERIALIZABLE";
        else {
            for (int index=0;index<in.tables.size();++index) {
                const auto& node=in.tables.at(index);
                if (!kwdbTimeSeries(node) || node.key.isEmpty() || isSystemCatalogNode(k,node)) {
                    out.blockers<<label(node)+" 缺少可核对的 KWDB 时序表标识";
                    continue;
                }
                out.dependencyProof<<QStringList{node.database,node.schema,node.object,node.key,node.tableProperties.value("kwdbBulkDefinition").toString()};
                add(QString(action==A::Drop?"DROP TABLE ":"DELETE FROM ")+kwdbQualifiedName(node),{out.tables.at(index)});
            }
            out.notes<<"KWDB 时序表逐表提交，清空数据会保留标签。";
            return out;
        }
        for (const auto& node:in.tables)
            out.dependencyProof<<QStringList{node.database,node.schema,node.object,node.key,node.tableProperties.value("kwdbBulkDefinition").toString()};
    }
    if (k==K::CnosDb) {
        for (int index=0;index<in.tables.size();++index) {
            const auto& node=in.tables[index];
            if (node.detail!="TSKV" || node.key.isEmpty() || isSystemCatalogNode(k,node)) {
                out.blockers<<label(node)+" 缺少可核对的 CnosDB 时序表定义";
                continue;
            }
            out.dependencyProof<<QStringList{node.database,node.object,node.key};
            add(QString(action==A::Drop?"DROP TABLE ":"DELETE FROM ")+cnosDbName(node),{out.tables[index]});
        }
        out.notes<<"按时序表逐项提交，错误会显示已经完成的表。";
        return out;
    }

    if (k==K::IoTDb) {
        if (!p.iotdbTable) out.blockers<<"请选择 IoTDB 表模型";
        for (int index=0;index<in.tables.size();++index) {
            const auto& table=in.tables[index];
            if (table.key.isEmpty() || isSystemCatalogNode(k,table)) {
                out.blockers<<label(table)+" 缺少可核对的用户表定义";
                continue;
            }
            out.dependencyProof<<QStringList{table.database,table.object,table.key};
            add(QString(action==A::Drop?"DROP TABLE ":"DELETE FROM ")+iotdbObjectName(p,table),{out.tables[index]});
        }
        out.notes<<"按表提交，失败时显示已经完成的表。";
        return out;
    }

    if (k==K::Tdengine) {
        for (int i=0;i<in.tables.size();++i) {
            const auto& table=in.tables[i];
            if (table.key.isEmpty()) {
                out.blockers<<table.object+" 缺少 TDengine 表标识";
                continue;
            }
            out.dependencyProof<<QStringList{table.database,table.object,table.key};
            add(QString(action==A::Drop?"DROP TABLE ":"DELETE FROM ")+tdengineName(table),{out.tables[i]});
        }
        out.notes<<"适用于普通表和子表。按表提交，遇到错误会显示已完成项。";
        return out;
    }
    if (k==K::QuestDb) {
        for (int i=0;i<in.tables.size();++i) {
            const auto& table=in.tables[i];
            if (table.key.isEmpty()) {
                out.blockers << table.object + " 缺少可核对的 QuestDB 表标识";
                continue;
            }
            out.dependencyProof << QStringList{table.object,table.key};
            add(QString(action==A::Drop ? "DROP TABLE " : "TRUNCATE TABLE ") + questDbName(table), {out.tables[i]});
        }
        out.notes << "QuestDB 按表逐项执行，失败时显示已完成的表。";
        return out;
    }
    if (k==K::ManticoreSearch) {
        for (int i=0;i<in.tables.size();++i) {
            const auto& table=in.tables[i];
            const auto definition=table.tableProperties.value("manticoreDefinition").toString();
            if (definition.isEmpty() || !manticoreLocalRt(table)) {
                out.blockers<<label(table)+" 缺少可核对的本地实时表定义。";
                continue;
            }
            out.dependencyProof<<QStringList{table.object,definition};
            add(QString(action==A::Drop ? "DROP TABLE " : "TRUNCATE TABLE ")+qualified[i],{out.tables[i]});
        }
        out.notes<<"按表逐项执行，已完成的表不能由下一项失败自动回滚。";
        return out;
    }

    const int count=in.tables.size();
    QVector<QVector<int>> edges(count);
    QVector<int> incoming(count,0);
    QVector<const BulkReference*> internal;
    for (const auto& fk:in.references)
        out.dependencyProof<<QStringList{tableKey(fk.child,k),tableKey(fk.parent,k),fk.name,fk.definition,QString::number(fk.deferrable),QString::number(fk.enabled),QString::number(fk.validated)};
    if (k==K::Access) for (const auto& node : in.tables) {
        if (!accessLocalTable(node)) out.blockers<<"请选择可核对的 Access 本地表。";
        out.dependencyProof<<QStringList{node.object,node.key};
    }
    if (isTrinoFamily(k)) {
        out.notes << "由连接器逐表执行，已经完成的表不会随失败自动回滚。";
        for (const auto& node : in.tables) {
            if (node.key.isEmpty() || node.database.isEmpty() || node.schema.isEmpty() ||
                systemScope(node.database,k) || systemScope(node.schema,k))
                out.blockers << label(node)+" 缺少可核对的用户表定义。";
            out.dependencyProof << QStringList{node.database,node.schema,node.object,node.key};
        }
    }
    if (usesTranswarpWarehouse(k))
        for (const auto& node:in.tables)
            out.dependencyProof<<QStringList{tableKey(node,k),node.key,node.detail,node.tableProperties.value("transwarpTransactionType").toString()};
    for (const auto& fk:in.references) {
        const int parent=positions.value(tableKey(fk.parent,k),-1);
        if (parent<0) continue;
        const int child=positions.value(tableKey(fk.child,k),-1);
        if (child<0) {
            out.blockers<<QString("%1 的外键 %2 引用 %3。请将引用表纳入范围，或先处理该外键。")
                .arg(label(fk.child),fk.name,label(fk.parent));
            continue;
        }
        if (action==A::DeleteRows && !fk.enabled) continue;
        internal<<&fk;
        if (child!=parent) {edges[child]<<parent;++incoming[parent];}
    }
    QVector<int> order;
    for (int i=0;i<count;++i) if (!incoming[i]) order<<i;
    for (int i=0;i<order.size();++i)
        for (int parent:edges[order[i]]) if (--incoming[parent]==0) order<<parent;

    const bool cyclic=order.size()!=count;
    const bool sqlite=k==K::SQLite;
    const bool nativePg=pg(k) && k!=K::Doltgres;
    const bool sqlServer=k==K::SQLServer;
    const bool h2=k==K::H2 || k==K::H2Legacy;
    if (!internal.isEmpty()) {
        out.notes<<(action==A::Drop ? "目标表内的外键将随表一起删除。" : "清空后保留表结构和外键。");
        for (const auto* fk:internal) {
            if (out.notes.size()>=25) {out.notes<<"其余外键见 SQL 预览和执行顺序。";break;}
            out.notes<<QString("%1 → %2  (%3)").arg(label(fk->child),label(fk->parent),fk->name);
        }
    }
    if (cyclic) {
        out.notes<<"检测到循环外键。";
        for (int i=0;i<count;++i) if (incoming[i]>0) order<<i;
    }

    if ((h2 || k==K::Access) && action==A::DeleteRows) out.transaction="JDBC_TX";
    else if (sqlite) out.transaction="BEGIN IMMEDIATE";
    else if (sqlServer) out.transaction="BEGIN TRANSACTION";
    else if (nativePg || k==K::Doltgres || (k==K::DuckDb && internal.isEmpty())) out.transaction="BEGIN";
    else if (oracle(k) && action==A::DeleteRows) out.transaction="JDBC_TX";
    else if ((k==K::Dolt || k==K::GoldenDb) && action==A::DeleteRows) out.transaction="START TRANSACTION";
    else if (k==K::TdSql && action==A::DeleteRows) out.transaction="BEGIN";
    else if (usesTranswarpWarehouse(k) && action==A::DeleteRows) {
        out.transaction="BEGIN TRANSACTION";
        const auto mode=in.tables.front().tableProperties.value("transwarpTransactionType").toString();
        if (mode=="inceptor" || mode=="holodesk")
            out.beforeTransaction<<"SET transaction.type="+mode;
        if (std::any_of(in.tables.cbegin(),in.tables.cend(),[&](const auto& node) {
            return mode!=node.tableProperties.value("transwarpTransactionType").toString();
        })) out.blockers<<"批量 DELETE 需要同一种事务存储。请按 TORC 或 Holodesk 分开选择。";
    }
    else if (isMySqlFamily(k) && action==A::DeleteRows && k!=K::TiDB) {
        const bool innodb=std::all_of(in.tables.cbegin(),in.tables.cend(),[](const auto& node) {
            return node.tableProperties.value("ENGINE").toString().compare("InnoDB",Qt::CaseInsensitive)==0;
        });
        if (innodb) {
            out.transaction="START TRANSACTION";
            if (k == K::PolarDbX) out.beforeTransaction << "SET SESSION TRANSACTION_POLICY='TSO'";
        }
        else out.notes<<"范围包含非 InnoDB 表或引擎状态未知，逐表执行的改动可能无法回滚。";
    }
    if (p.http.enabled && (!out.transaction.isEmpty() || !out.beforeTransaction.isEmpty())) out.blockers<<"此操作需要独立的数据库会话，请使用直连或 SSH 隧道。";
    if ((k==K::Dolt || k==K::GoldenDb) && p.http.enabled)
        out.blockers<<"Dolt 批量操作需要直连或 SSH 会话。";
    if (k==K::DuckDb && !internal.isEmpty())
        out.notes<<"按依赖顺序逐表提交，以便 DuckDB 在处理父表时识别子表已清空。";
    if (k==K::Impala && action!=A::Drop) {
        for (const auto& node:in.tables) {
            const auto storage=node.tableProperties.value("impalaStorageEngine").toString();
            if (action==A::DeleteRows && !QStringList{"KUDU","ICEBERG"}.contains(storage))
                out.blockers<<label(node)+" 不支持 Impala 行级 DELETE。";
            if (action==A::Truncate && (storage=="KUDU" || node.detail=="EXTERNAL_TABLE"))
                out.blockers<<label(node)+" 不支持 Impala TRUNCATE。";
        }
    }
    if (usesSparkObjectDialect(k) && action!=A::Drop) {
        for (const auto& node:in.tables) {
            const auto provider=node.tableProperties.value("provider").toString().toUpper();
            if (action==A::DeleteRows && !QStringList{"DELTA","ICEBERG"}.contains(provider))
                out.blockers<<label(node)+" 需要支持行级删除的 Spark 存储提供方。";
            if (action==A::Truncate && node.detail.compare("MANAGED",Qt::CaseInsensitive)!=0 && provider!="DELTA")
                out.blockers<<label(node)+" 需要支持 TRUNCATE 的 Spark 托管表。";
        }
    }
    if (k==K::Hive && action!=A::Drop) {
        for (const auto& node:in.tables) {
            const auto& options=node.tableProperties;
            const bool acid=truth(options.value("transactional")) &&
                options.value("transactional_properties","default").toString()=="default";
            if (node.detail!="MANAGED_TABLE" || (action==A::DeleteRows && !acid))
                out.blockers<<label(node)+(action==A::DeleteRows ?
                    " 需要 Hive 托管完整 ACID 表才能使用 DELETE。" : " 需要 Hive 托管表才能使用 TRUNCATE。");
        }
    }
    if (usesTranswarpWarehouse(k) && action!=A::Drop) {
        for (const auto& node:in.tables) {
            if (action==A::DeleteRows && node.tableProperties.value("transwarpTransactionType").toString().isEmpty())
                out.blockers<<label(node)+" 需要托管事务表才能使用 DELETE。";
            if (action==A::Truncate && node.detail.compare("MANAGED_TABLE",Qt::CaseInsensitive)!=0)
                out.blockers<<label(node)+" 需要托管表才能使用 TRUNCATE。";
        }
    }
    if (out.transaction.isEmpty() && count>1)
        out.notes<<"数据库可能逐条提交，失败时将报告已执行的操作。";

    if (action==A::Drop) out.notes<<"删除表及其数据。若视图或其他对象依赖这些表，数据库可能拒绝删除，或使依赖对象不可用。";
    if (action==A::Drop && nativePg) {
        add("DROP TABLE "+qualified.join(", "),out.tables);
        return out;
    }
    if (action==A::Truncate && nativePg) {
        add("TRUNCATE TABLE "+qualified.join(", "),out.tables);
        out.notes<<"同时截断计划中的表，保留序列当前值。";
        return out;
    }
    if (action==A::Truncate) {
        out.notes<<"TRUNCATE 可能重置自增值，且通常不触发 DELETE 触发器。";
        if ((sqlServer || k==K::Db2) && !internal.isEmpty())
            out.blockers<<"当前表存在引用约束，服务器禁止 TRUNCATE。请选择 DELETE。";
    }

    if ((k==K::Rqlite || k==K::CloudflareD1 || k==K::Turso) && !internal.isEmpty())
        out.blockers<<"此远程 SQLite 驱动不能保证在同一会话处理外键，请使用支持事务的连接。";
    if (sqlite && action==A::Drop && !internal.isEmpty()) {
        out.beforeTransaction<<"PRAGMA foreign_keys=OFF";
        out.restore<<"PRAGMA foreign_keys=ON";
        out.notes<<"独立会话暂停外键检查，锁定库后重新核对依赖，再在事务中删除。";
    } else if (sqlite && action==A::DeleteRows && cyclic) {
        add("PRAGMA defer_foreign_keys=ON");
        out.notes<<"将外键检查延迟到提交。";
    } else if ((k == K::PolarDbX || k == K::Dolt || k==K::Doltgres) && (cyclic || (action==A::Truncate && !internal.isEmpty()))) {
        out.blockers << "此操作保留外键校验。请先处理循环外键，或使用按依赖排序的删除。";
    } else if (isMySqlFamily(k) && k!=K::TiDB && (cyclic || (action==A::Truncate && !internal.isEmpty()))) {
        if (p.http.enabled) out.blockers<<"循环引用需要独立会话设置，请使用直连或 SSH。";
        out.beforeTransaction<<"SET SESSION FOREIGN_KEY_CHECKS=0";
        out.restore<<"SET SESSION FOREIGN_KEY_CHECKS=1";
        out.notes<<"在独立会话中临时暂停外键检查，结束后恢复。执行期间请避免对相关表新增或修改外键。";
    } else if (nativePg && action==A::DeleteRows && cyclic) {
        for (const auto* fk:internal) {
            const auto source=positions.value(tableKey(fk->child,k));
            const auto target=positions.value(tableKey(fk->parent,k));
            if (!incoming[source] || !incoming[target] || fk->deferrable) continue;
            if (fk->name.isEmpty() || fk->definition.isEmpty()) {
                out.blockers<<"无法读取循环外键的完整定义，操作已阻止。";
                continue;
            }
            const auto command="ALTER TABLE "+qualified[source];
            const auto name=quoteIdentifier(fk->name,k);
            out.temporaryConstraints<<qMakePair(command+" DROP CONSTRAINT "+name,command+" ADD CONSTRAINT "+name+" "+fk->definition);
        }
        add("SET CONSTRAINTS ALL DEFERRED");
        out.notes<<"在同一事务内延迟外键检查，暂时移除并按原定义重建无法延迟的循环外键。";
    } else if (action==A::Drop && cyclic && (sqlServer || oracle(k) || h2 || k==K::Db2 || k==K::Firebird)) {
        for (const auto* fk:internal) {
            const auto source=positions.value(tableKey(fk->child,k));
            const auto target=positions.value(tableKey(fk->parent,k));
            if (!incoming[source] || !incoming[target]) continue;
            if (fk->name.isEmpty()) {out.blockers<<"驱动未返回循环外键名称。";continue;}
            add("ALTER TABLE "+qualified[source]+" DROP CONSTRAINT "+quoteIdentifier(fk->name,k));
        }
        out.notes<<"先删除目标表内的循环外键，再删除表。";
    } else if (action==A::DeleteRows && cyclic && sqlServer) {
        for (const auto* fk:internal) {
            const auto source=positions.value(tableKey(fk->child,k));
            const auto target=positions.value(tableKey(fk->parent,k));
            if (!incoming[source] || !incoming[target]) continue;
            const auto command="ALTER TABLE "+qualified[source];
            const auto name=quoteIdentifier(fk->name,k);
            out.temporaryConstraints<<qMakePair(command+" NOCHECK CONSTRAINT "+name,command+QString(fk->validated?" WITH CHECK CHECK CONSTRAINT ":" WITH NOCHECK CHECK CONSTRAINT ")+name);
        }
        out.notes<<"在同一事务内暂停相关外键，清空后重新验证并启用。";
    } else if (((action==A::DeleteRows && cyclic) || (action==A::Truncate && !internal.isEmpty())) && oracle(k)) {
        for (const auto* fk:internal) {
            const auto child=positions.value(tableKey(fk->child,k));
            const auto parent=positions.value(tableKey(fk->parent,k));
            if (!fk->enabled || (action==A::DeleteRows && (fk->deferrable || !incoming[child] || !incoming[parent]))) continue;
            const auto command="ALTER TABLE "+qualified[child];
            const auto name=quoteIdentifier(fk->name,k);
            out.sessionExternalConstraints<<qMakePair(command+" DISABLE NOVALIDATE CONSTRAINT "+name,
                command+QString(fk->validated?" ENABLE VALIDATE CONSTRAINT ":" ENABLE NOVALIDATE CONSTRAINT ")+name);
        }
        if (action==A::DeleteRows) add("SET CONSTRAINTS ALL DEFERRED");
        out.notes<<"可延迟的外键会推迟检查。需要暂停的外键会在操作后恢复原状态。";
    } else if (action==A::DeleteRows && cyclic && h2) {
        for (int i=0;i<count;++i) {
            if (!incoming[i]) continue;
            const auto command="ALTER TABLE "+qualified[i]+" SET REFERENTIAL_INTEGRITY ";
            out.sessionExternalConstraints<<qMakePair(command+"FALSE",command+"TRUE CHECK");
        }
        out.notes<<"仅暂停涉及循环的表的引用检查，提交后重新验证这些表。";
    } else if (cyclic) {
        out.blockers<<"此驱动无法在保留约束的同时自动处理这些循环外键。请先解除循环引用。";
    } else if (action==A::Truncate && !internal.isEmpty() && (oracle(k) || h2 || k==K::DuckDb)) {
        out.blockers<<"当前范围有外键引用。请选择 DELETE 以按依赖顺序清空。";
    }

    if (!out.sessionExternalConstraints.isEmpty()) {
        out.notes<<"外键设置会暂时影响其他会话。服务器可能单独提交设置，请在没有其他会话写入这些表时执行。";
        if (p.http.enabled) out.blockers<<"切换外键状态需要独立会话，请使用直连或 SSH。";
    }
    for (int i:order) {
        QString sql;
        if (action==A::Drop) sql="DROP TABLE "+qualified[i]+(k==K::Snowflake ? " RESTRICT" : "");
        else if (action==A::Truncate) sql="TRUNCATE TABLE "+qualified[i]+(k==K::Db2?" IMMEDIATE":"");
        else {
            sql="DELETE FROM "+QString(nativePg?"ONLY ":k==K::ArgoDb?"TABLE ":"")+qualified[i];
            if (k==K::BigQuery || isSpanner(k)) sql+=" WHERE TRUE";
            if (k==K::TdSql) sql+=" WHERE 1=1";
        }
        add(sql,{out.tables[i]});
    }
    return out;
}

BulkTableResult executeBulkTablePlan(const ConnectionProfile& p,const CatalogNode& scope,const BulkTablePlan& approved,const TaskContext& task) {
    BulkTableResult result;
    std::unique_ptr<Database> db;
    bool active=false, committing=false;
    QString current;
    QStringList restore, restoreExternal;
    try {
        if (!approved.blockers.isEmpty() || approved.statements.isEmpty() || p.readOnly ||
            !supportsBulkTables(p.driver,scope.kind)) design::fail("该批量操作没有可执行的确认计划");
        const auto target=targetProfile(p,scope);
        db=connectDatabase(target);
        if (p.driver == K::Dolt) prepareDoltWrite(*db,target.database,task.cancel);
        if (p.driver==K::Doltgres) prepareDoltgresWrite(*db,target.database,task.cancel);
        if (p.driver == K::TdSql && approved.action == A::DeleteRows && !tdSqlSupportsDistributedTransactions(*db))
            design::fail("批量清空需要提供分布式事务的 TDSQL MySQL 5.7 或以上版本。");
        auto verify=[&] {
            const auto fresh=planBulkTables(target,inspect(*db,target,scope,task.cancel),approved.action);
            if (fresh.statements!=approved.statements || fresh.tables!=approved.tables || fresh.notes!=approved.notes ||
                fresh.beforeTransaction!=approved.beforeTransaction || fresh.restore!=approved.restore ||
                fresh.temporaryConstraints!=approved.temporaryConstraints ||
                fresh.sessionExternalConstraints!=approved.sessionExternalConstraints || fresh.dependencyProof!=approved.dependencyProof ||
                fresh.transaction!=approved.transaction ||
                !fresh.blockers.isEmpty())
                design::fail("表目录或外键已变化，请刷新后重新确认。\n"+fresh.blockers.join('\n'));
        };
        verify();
        if (target.driver==K::Ignite2 && approved.action==A::DeleteRows) {
            for (const auto& table:inventory(*db,target,scope,task.cancel))
                if (!ignite2TransactionalTable(*db,table,task.cancel))
                    design::fail(label(table)+" 需要启用 Calcite SQL 事务和 TRANSACTIONAL 缓存。");
        }
        for (const auto& sql:approved.beforeTransaction) run(*db,sql,task.cancel);
        restore=approved.restore;
        for (const auto& rule:approved.sessionExternalConstraints) {
            restoreExternal.prepend(rule.second);
            run(*db,rule.first,task.cancel);
        }
        if (!approved.transaction.isEmpty()) {
            if (approved.transaction=="JDBC_TX") db->setAutoCommit(false);
            else run(*db,approved.transaction,task.cancel);
            active=true;
        }
        if (usesPostgresCatalogDdl(target.driver)) {
            // Lock exactly the reviewed objects before checking their dependency graph again.
            QStringList names;
            const auto tables=inventory(*db,target,scope,task.cancel);
            for (const auto& node:tables) {
                if (!approved.tables.contains(label(node))) design::fail("表目录已变化，请重新确认。");
                names<<"ONLY "+quote(node,target.driver);
            }
            if (!names.isEmpty()) run(*db,"LOCK TABLE "+names.join(", ")+" IN ACCESS EXCLUSIVE MODE",task.cancel);
        }
        if (target.driver==K::SQLite || pg(target.driver) || ((target.driver==K::Ignite3 || target.driver==K::Ignite2) && active) ||
            !approved.beforeTransaction.isEmpty()) verify();
        if (isInterSystems(target.driver) && active) {
            run(*db,"START TRANSACTION",task.cancel);
            for (const auto& node:inventory(*db,target,scope,task.cancel))
                run(*db,"LOCK TABLE "+quote(node,target.driver)+" IN EXCLUSIVE MODE WAIT 5",task.cancel);
            verify();
        }
        for (const auto& constraint:approved.temporaryConstraints) run(*db,constraint.first,task.cancel);
        const int total=approved.statements.size();
        for (int i=0;i<total;++i) {
            current=approved.statements[i];
            run(*db,current,task.cancel);
            if (approved.action==A::Drop && current.startsWith("ALTER TABLE "))
                result.constraintChanges<<current;
            current.clear();
            result.completed+=approved.affected.value(i);
            if (task.report) task.report({i+1,total,TaskUnit::Items,"正在执行已确认的语句"});
        }
        for (auto it=approved.temporaryConstraints.crbegin();it!=approved.temporaryConstraints.crend();++it)
            run(*db,it->second,task.cancel);
        if (active) {
            if (task.cancel->load()) design::fail("操作已停止");
            committing=true;
            if (approved.transaction=="JDBC_TX") {
                const auto committed=db->transaction(TransactionAction::Commit,cancellation());
                if (!committed.error.isEmpty()) design::fail(committed.error);
            } else run(*db,"COMMIT",cancellation());
            committing=active=false;
        }
    } catch (const std::exception& e) {
        result.cancelled=task.cancel->load();
        result.error=QString::fromUtf8(e.what());
        if (!current.isEmpty()) result.error+="\n执行语句："+current;
        result.uncertain=committing || (!active && result.cancelled && !current.isEmpty());
        if (active && db) {
            try {
                if (approved.transaction=="JDBC_TX") {
                    const auto rolled=db->transaction(TransactionAction::Rollback,cancellation());
                    if (!rolled.error.isEmpty()) design::fail(rolled.error);
                } else run(*db,"ROLLBACK",cancellation());
                result.rolledBack=!committing;
                if (result.rolledBack) {
                    result.completed.clear();
                    result.constraintChanges.clear();
                }
            } catch (const std::exception&) {
                result.uncertain=true;
                result.error+="\n无法确认回滚结果，请刷新后核对。";
            }
        }
    }
    for (const auto& sql:restoreExternal) {
        try {run(*db,sql,cancellation());}
        catch (const std::exception& e) {
            result.uncertain=true;
            result.error+="\n外键恢复失败，请核对并执行 "+sql+"\n"+QString::fromUtf8(e.what());
        }
    }
    for (const auto& sql:restore) {
        try {run(*db,sql,cancellation());}
        catch (const std::exception& e) {result.error+="\n恢复会话设置失败："+QString::fromUtf8(e.what());}
    }
    return result;
}
}
