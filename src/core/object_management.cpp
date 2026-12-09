#include "quesail/intersystems.hpp"
#include "quesail/materialize.hpp"
#include "h2_objects.hpp"
#include "hsql_objects.hpp"
#include "derby_objects.hpp"
#include "quesail/redshift_catalog.hpp"
#include "quesail/informix.hpp"
#include "quesail/oscar.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/kwdb.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/iotdb.hpp"
#include "teradata_source.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/kylin_catalog.hpp"
#include "postgres_catalog_names.hpp"
#include "quesail/postgres_routine.hpp"
#include "quesail/postgres_materialized_view.hpp"
#include "quesail/timescale_design.hpp"
#include "quesail/cockroach_materialized_view.hpp"
#include <QScopeGuard>
#include "quesail/database_tools.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/goldendb.hpp"
#include "quesail/cql_indexes.hpp"
#include "quesail/cql_views.hpp"
#include "quesail/sqlserver_indexed_views.hpp"
#include "quesail/sqlserver_view_rename.hpp"
#include "quesail/sqlite_view_rename.hpp"
#include "quesail/sqlserver_dependency_drop.hpp"
#include "quesail/db2_materialized_query.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/standard_routines.hpp"
#include "quesail/databend_routines.hpp"
#include "quesail/ivorysql_identifiers.hpp"
#include "quesail/package_members.hpp"
#include "quesail/package_design.hpp"
#include "quesail/vendor_routines.hpp"
#include "quesail/iris_sources.hpp"
#include "quesail/redshift_routines.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/object_management.hpp"
#include "ignite3_objects.hpp"
#include "ignite2_objects.hpp"
#include "jdbc_catalog.hpp"
#include "quesail/tablespaces.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/view_design.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "dolt_catalog.hpp"
#include "quesail/source_design.hpp"
#include "quesail/table_design.hpp"
#include "quesail/manticore.hpp"
#include "quesail/access.hpp"
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QIODevice>
#include <QSet>
#include <QUuid>
#include <QVersionNumber>
#include <algorithm>

namespace quesail {
namespace {
using K = DatabaseKind;
using Change = CatalogObjectChange;

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

bool routine(const QString& kind) { return kind == "function" || kind == "procedure"; }
bool tableChild(const QString& kind) {
    return kind == "column" || kind == "index" || kind == "primaryKey" ||
           kind == "foreignKey" || kind == "check" || kind == "trigger";
}
bool tableMetadataSupported(K kind) {
    if (isStreamingSql(kind)) return true;
    if (kind==K::Ignite3 || kind==K::Ignite2) return true;
    if (kind==K::Dremio || isTrinoFamily(kind) || usesInformixObjectCatalog(kind) || kind==K::SunDb || kind==K::Oscar || kind==K::KwDb || kind==K::Firebird) return true;
    return kind==K::QuestDb || kind==K::Tdengine || kind==K::IoTDb || kind==K::CnosDb || hasAnalyticalJdbcWorkbench(kind) || hasOlapWorkbench(kind) || kind == K::SQLite || kind == K::SQLServer || kind==K::Databend || kind==K::BigQuery || kind==K::Snowflake || kind==K::DatabricksSql || kind==K::Hive || usesTranswarpWarehouse(kind) || usesSparkObjectDialect(kind) || kind==K::Impala || usesOracleSql(kind) ||
           isMySqlFamily(kind) || usesNativePostgres(kind) || usesGaussJdbc(kind) || usesSchemaOnlyJdbc(kind) || kind == K::DuckDb || usesJdbcCatalog(kind);
}

QString literal(QString value, K driver) {
    if (isMySqlFamily(driver))
        return value.isEmpty() ? QString("''") :
            "CONVERT(X'" + QString::fromLatin1(value.toUtf8().toHex()) + "' USING utf8mb4)";
    if (usesNativePostgres(driver)) value.replace("\\", "\\\\");
    value.replace("'", "''");
    return (usesNativePostgres(driver) ? "E'" : driver == K::SQLServer ? "N'" : "'") + value + "'";
}

QueryResult read(Database& db, const QString& sql, const Cancellation& token, int rows = 250) {
    if (token->load()) fail("已停止");
    QueryLimits limits;
    limits.maxRows = rows;
    limits.maxCellBytes = 1024 * 1024;
    limits.maxBytes = 4 * 1024 * 1024;
    auto result = db.execute(sql, limits, token);
    if (result.cancelled) fail("已停止");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("目录信息超过读取上限");
    return result;
}

QString keyword(const QString& kind) {
    if (kind=="streamSource") return "SOURCE";
    if (kind=="streamSink") return "SINK";
    return isPackageObject(kind) ? packageKeyword(kind) : kind == "materializedView" ? "MATERIALIZED VIEW" : kind.toUpper();
}

void add(QVector<QPair<QString, QString>>& properties, const QString& name, const QString& value) {
    properties.push_back(qMakePair(name, value));
}
void addRow(CatalogObjectDetails& details, const QueryResult& rows) {
    if (rows.rows.size() != 1) return;
    const auto& row = rows.rows.front();
    for (int i = 0; i < row.size() && i < rows.columns.size(); ++i)
        add(details.properties, rows.columns[i], row[i].toString());
}

CatalogObjectDetails readMongoCollectionDetails(Database& db, const ConnectionProfile& profile,
                                                const CatalogNode& node, const Cancellation& cancel) {
    if (node.database.isEmpty() || profile.database != node.database || node.object.isEmpty())
        fail("请选择数据库下的集合或索引。");
    CatalogObjectDetails details;
    const bool index = node.kind == "index";
    const auto name = index ? node.name : node.object;
    const auto command = mongoCatalogCommand(index ? "listIndexes" : "collectionInfo", index ? node.object : name);
    const auto rows = read(db, command, cancel, index ? 128 : 2);
    for (const auto& row : rows.rows) {
        const auto document = row.value(0).toString();
        const auto object = QJsonDocument::fromJson(document.toUtf8()).object();
        if (object.value("name").toString() != name) continue;
        auto& properties = details.properties;
        const auto type = object.value("type").toString();
        const auto options = object.value("options").toObject();
        add(properties, "名称", name);
        add(properties, "对象类型", index ? "索引" : type == "view" ? "视图" : type == "timeseries" ? "时序集合" : "集合");
        add(properties, "数据库", node.database);
        add(properties, "连接", profile.name);
        if (index) {
            add(properties, "所属集合", node.object);
            add(properties, "唯一", object.value("unique").toBool(name == "_id_") ? "是" : "否");
            add(properties, "稀疏", object.value("sparse").toBool() ? "是" : "否");
            add(properties, "隐藏", object.value("hidden").toBool() ? "是" : "否");
        } else if (type == "view") {
            add(properties, "源集合", options.value("viewOn").toString());
            add(properties, "管道阶段数", QString::number(options.value("pipeline").toArray().size()));
        } else {
            add(properties, "固定大小集合", options.value("capped").toBool() ? "是" : "否");
            add(properties, "文档验证", options.contains("validator") ? "已设置" : "未设置");
        }
        details.sql = document;
        return details;
    }
    fail("目录中已找不到此对象，请刷新后重新选择。");
}

bool isCqlRelation(K kind, const CatalogNode& node) {
    return isCqlFamily(kind) && (node.kind == "table" || node.kind == "view");
}

QString cqlRelationQualifiedName(const ConnectionProfile& profile, const CatalogNode& node) {
    if (node.schema.isEmpty() || node.object.isEmpty() || node.schema.contains(QChar(0)) || node.object.contains(QChar(0)))
        fail("请选择带有键空间的有效对象。");
    return quoteIdentifier(node.schema, profile.driver) + "." + quoteIdentifier(node.object, profile.driver);
}

CatalogObjectDetails readCqlRelationDetails(Database& db, const ConnectionProfile& profile,
                                            const CatalogNode& node, const Cancellation& cancel) {
    CatalogObjectDetails details;
    const bool view = node.kind == "view";
    const auto& name = node.object;
    auto& props = details.properties;
    add(props, "名称", name);
    add(props, "对象类型", node.tableProperties.value("scyllaCdcLog").toBool() ? "CDC 日志" : view ? "物化视图" : "表");
    add(props, "连接", profile.name);
    add(props, "键空间", node.schema);
    const auto entry = readCqlRelationMetadata(db, node, cancel);
    details.settings = {{"comment", entry.value("comment").toString()},
                        {"ttl", entry.value("default_time_to_live").toInt(-1)},
                        {"gcGraceSeconds", entry.value("gc_grace_seconds").toInt(-1)}};
    const QVector<QPair<QString, QString>> labels{
        {"id", "对象 ID"}, {"base_table_name", "源表"}, {"where_clause", "筛选条件"},
        {"include_all_columns", "包含全部字段"}, {"comment", "注释"}, {"default_time_to_live", "默认 TTL（秒）"},
        {"gc_grace_seconds", "墓碑保留期（秒）"}, {"compaction", "压缩合并策略"},
        {"compression", "数据压缩"}, {"caching", "缓存"},
    };
    for (const auto& [key, label] : labels) {
        const auto value = entry.value(key);
        if (value.isObject())
            add(props, label, QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact)));
        else if (value.isBool())
            add(props, label, value.toBool() ? "是" : "否");
        else
            add(props, label, value.toVariant().toString());
    }

    try {
        const auto schemaIdentifier = quoteIdentifier(node.schema, profile.driver);
        const auto objectIdentifier = quoteIdentifier(name, profile.driver);
        const auto description = read(db, (view ? "DESCRIBE MATERIALIZED VIEW " : "DESCRIBE TABLE ") +
                                      cqlRelationQualifiedName(profile, node), cancel, 1000);
        const auto statement = description.columns.indexOf("create_statement");
        const auto keyspace = description.columns.indexOf("keyspace_name");
        const auto object = description.columns.indexOf("name");
        if (statement < 0 || keyspace < 0 || object < 0 || description.rows.isEmpty())
            fail("服务器没有返回可识别的定义。");
        for (const auto& row : description.rows) {
            const auto describedSchema = row.value(keyspace).toString();
            const auto describedName = row.value(object).toString();
            if ((describedSchema == node.schema || describedSchema == schemaIdentifier) &&
                (describedName == name || describedName == objectIdentifier)) {
                details.sql = row.value(statement).toString();
                break;
            }
        }
        if (details.sql.trimmed().isEmpty()) fail("服务器没有返回此对象的完整定义。");
    } catch (const std::exception& e) {
        if (cancel->load()) throw;
        details.warning = "未能读取服务端定义，可通过“查看定义 / 结构”浏览字段。\n" + QString::fromUtf8(e.what());
    }
    return details;
}

QString oraclePredicate(const ConnectionProfile& profile, const CatalogNode& node, const QString& nameField,
                        const QString& typeField) {
    const auto name = isPackageMember(node)?node.tableProperties.value("packageName").toString():tableChild(node.kind) ? node.name : node.object;
    return QString(profile.driver==K::Db2 && isPackageObject(node.kind) ? " object_schema=" : profile.driver==K::SunDb && isPackageObject(node.kind) ? " schema_name=" : " owner=") + literal(profile.driver==K::GoldenDb && node.schema.isEmpty() ? node.database : node.schema, profile.driver) + " AND " + nameField + "=" +
           literal(name, profile.driver) + " AND " + typeField + "=" + literal(isPackageMember(node)?QString("PACKAGE BODY"):keyword(node.kind), profile.driver);
}
QString compileMessages(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                        const Cancellation& cancel) {
    if(profile.driver==K::Dameng || profile.driver==K::HighGo || profile.driver==K::SunDb || profile.driver==K::YashanDb || profile.driver==K::Oscar || profile.driver==K::Db2)return {};
    const auto result = read(db, "SELECT attribute,line,position,text FROM all_errors WHERE" +
        oraclePredicate(profile, node, "name", "type") + " ORDER BY sequence", cancel);
    QStringList messages;
    for (const auto& row : result.rows)
        messages << QString("%1 %2:%3  %4").arg(row[0].toString(), row[1].toString(), row[2].toString(), row[3].toString().trimmed());
    return messages.join('\n');
}

QueryResult readPolarDbXViewSchedule(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.database.isEmpty() || node.object.isEmpty()) fail("请选择物化视图所在的数据库。");
    const auto result = db.executeBound(
        "SELECT SCHEDULE_ID,STATE,SCHEDULE_EXPR,NEXT_FIRETIME FROM information_schema.SCHEDULE_JOBS "
        "WHERE TABLE_SCHEMA=? AND TABLE_NAME=? AND JOB_TYPE='REFRESH_MATERIALIZED_VIEW'",
        {node.database,node.object},{100,65536,4096},cancel);
    if (result.cancelled || cancel->load()) fail("已停止");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("物化视图任务目录未完整返回。");
    return result;
}

void verifyMaterializedViewIdentity(Database& db, const ConnectionProfile& profile,
                                    const CatalogNode& node, const Cancellation& cancel) {
    if (node.kind != "materializedView") return;
    if (profile.driver == K::GoldenDb) {
        verifyGoldenDbMaterializedView(db,node,cancel);
        return;
    }
    if (profile.driver == K::PolarDbX) {
        readPolarDbXMaterializedViewDefinition(db,profile,node,cancel);
        return;
    }
    if (usesStandardMySqlDialect(profile.driver) || profile.driver == K::OceanBase || profile.driver == K::PolarDbMySql) {
        readSourceDefinition(db,profile,node,cancel);
        if (profile.driver == K::PolarDbMySql && !node.key.isEmpty()) {
            const auto found = db.executeBound(
                "SELECT ID FROM mysql.view_materialized_info WHERE BINARY TABLE_SCHEMA=? AND BINARY TABLE_NAME=? "
                "AND IS_DROPPED=0",{node.database,node.object},{2,8192,1024},cancel);
            if (found.cancelled || cancel->load()) fail("已停止");
            if (!found.error.isEmpty()) fail(found.error);
            if (found.truncated || found.cellTruncated || found.rows.size()!=1 ||
                found.rows.front().value(0).toString()!=node.key)
                fail("物化视图已变化，请刷新目录后重新选择。");
        }
        return;
    }
    if (usesOracleSql(profile.driver) && !node.key.isEmpty()) {
        const auto sql = profile.driver == K::OceanBaseOracle
            ? "SELECT object_id FROM sys.all_objects WHERE owner=? AND object_name=? "
              "AND object_type='MATERIALIZED VIEW' AND subobject_name IS NULL"
            : "SELECT object_id FROM all_objects WHERE owner=:1 AND object_name=:2 "
              "AND object_type='MATERIALIZED VIEW' AND subobject_name IS NULL";
        const auto rows = db.executeBound(sql, {node.schema, node.object},
            {2,4096,1024}, cancel);
        if (rows.cancelled || cancel->load()) fail("已停止");
        if (!rows.error.isEmpty()) fail(rows.error);
        if (rows.rows.size() != 1 || rows.truncated || rows.cellTruncated ||
            rows.rows.front().value(0).toString() != node.key) fail("物化视图已变化，请刷新目录后重新选择");
        return;
    }
    if (profile.driver == K::Dameng) {
        const auto rows = db.executeBound("SELECT object_id FROM sys.all_objects WHERE owner=? AND object_name=? "
            "AND object_type='MATERIALIZED VIEW'", {node.schema,node.object}, {2,4096,1024}, cancel);
        if (rows.cancelled || cancel->load()) fail("已停止");
        if (!rows.error.isEmpty()) fail(rows.error);
        if (rows.rows.size() != 1 || rows.truncated || rows.cellTruncated ||
            (!node.key.isEmpty() && rows.rows.front().value(0).toString() != node.key))
            fail("物化视图已变化，请刷新目录后重新选择");
        return;
    }
    if (profile.driver == K::ClickHouse) {
        if (!hasClickHouseMaterializedViewIdentity(node)) fail("请刷新目录并选择具有 UUID 的物化视图");
        readClickHouseViewIdentity(db, profile, node, cancel);
        return;
    }
    if (profile.driver==K::Cloudberry) {
        const auto rows=db.executeBound("SELECT c.oid::text FROM pg_catalog.pg_class c "
            "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=$1 AND c.relname=$2 "
            "AND c.relkind='m' AND NOT COALESCE((pg_catalog.to_jsonb(c)->>'relisdynamic')::bool,false)",
            {node.schema,node.object},{2,8192,1024},cancel);
        if (rows.cancelled || cancel->load()) fail("已停止");
        if (!rows.error.isEmpty()) fail(rows.error);
        if (rows.rows.size()!=1 || rows.truncated || rows.cellTruncated ||
            (!node.key.isEmpty() && rows.rows.front().value(0).toString()!=node.key))
            fail("请刷新目录并重新选择 Cloudberry 物化视图。");
        return;
    }
    if (node.key.isEmpty() || (!usesNativePostgres(profile.driver) && !usesPostgresJdbcBindings(profile.driver)))
        return;
    const auto row = read(db, PostgresCatalogNames(profile.driver).qualifyCatalogSql("SELECT c.oid::text FROM pg_catalog.pg_class c "
        "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE c.relkind='m' AND n.nspname=") +
        literal(node.schema, profile.driver) + " AND c.relname=" + literal(node.object, profile.driver), cancel, 2);
    if (row.rows.size() != 1 || row.rows.front().value(0).toString() != node.key)
        fail("物化视图已变化，请刷新目录后重新选择");
}

void verifyRoutineIdentity(Database& db, const ConnectionProfile& original, const CatalogNode& node,
                           const Cancellation& cancel) {
    if(isPackageMember(node)){readPackageMember(db,original,node,cancel);return;}
    auto profile=original;if(routine(node.kind))profile.driver=routineSqlKind(profile.driver);
    if(isInterSystems(original.driver) && routine(node.kind) && node.key.contains("||")) {
        const auto row=read(db,"SELECT CLASSNAME,METHOD_OR_QUERY_NAME FROM INFORMATION_SCHEMA.ROUTINES WHERE ROUTINE_SCHEMA="+
            literal(node.schema,profile.driver)+" AND ROUTINE_NAME="+literal(node.object,profile.driver),cancel,2);
        if(row.rows.size()!=1 || row.rows[0][0].toString()+"||"+row.rows[0][1].toString()!=node.key)fail("例程所属类或成员已变化，请刷新后重新选择");return;
    }
    if(original.driver==K::Doltgres && routine(node.kind)) {
        const auto d=readSourceDefinition(db,original,node,cancel);if(d.node.detail!=node.detail)fail("例程参数签名已变化，请刷新后重新选择");return;
    }
    if(usesVendorRoutines(profile.driver) && routine(node.kind)){const auto d=readVendorRoutine(db,profile,node,cancel);if((profile.driver==K::Informix || profile.driver==K::GBase8s) && d.creationContext["owner"].toString()!=d.creationContext["sessionUser"].toString())fail("请以例程所属用户连接后修改");return;}
    if(profile.driver==K::Redshift && routine(node.kind)) {
        const auto d=readRedshiftRoutine(db,original,node,cancel);
        if(node.detail!=d.node.detail)fail("例程参数签名已变化，请刷新后重新选择");return;
    }
    if(profile.driver==K::Databend && routine(node.kind)){readDatabendRoutine(db,original,node,cancel);return;}
    if(usesStandardRoutines(profile.driver) && routine(node.kind)){readStandardRoutine(db,profile,node,cancel);return;}
    if(profile.driver==K::Db2 && routine(node.kind)) {
        readRoutineDefinition(db,original,node,cancel);return;
    }
    if (usesRenamedPostgresCatalog(original.driver) && routine(node.kind)) {
        readRoutineDefinition(db,original,node,cancel);
        return;
    }
    if (!usesNativePostgres(profile.driver) || !routine(node.kind)) return;
    const auto identity = read(db, "SELECT pg_get_function_identity_arguments(p.oid) FROM pg_proc p "
        "JOIN pg_namespace n ON n.oid=p.pronamespace WHERE p.oid=" + literal(node.key, profile.driver) +
        "::oid AND n.nspname=" + literal(node.schema, profile.driver) +
        " AND p.proname=" + literal(node.object, profile.driver) +
        postgresRoutineKindFilter(original.driver, node.kind == "procedure"), cancel, 2);
    if (identity.rows.size() != 1 || identity.rows[0][0].toString() != node.detail)
        fail("例程签名已变化，请刷新后重新选择");
}

bool constraint(const QString& kind) { return kind=="primaryKey" || kind=="foreignKey" || kind=="check"; }

enum class RenameMethod {
    Unsupported, Sequence, Db2, SqlServerView, SqliteView, SqlServerColumn, SqlServerIndex, Column,
    MySqlIndex, Index, Constraint, OracleTrigger, TableTrigger, OracleView,
    QualifiedTable, QualifiedObject, AlterObject, IvorySqlRoutine
};

struct ObjectRename {
    K dialect;
    RenameMethod method;
};

ObjectRename objectRename(K driver, const QString& kind) {
    using M = RenameMethod;
    if (driver==K::Materialize && (materializeSourceKind(kind) || kind=="index")) return {driver,M::AlterObject};
    if (driver==K::RisingWave && (isSourceRelation(kind) || kind=="streamSource" || kind=="streamSink"))
        return {driver,M::AlterObject};
    if (driver==K::KwDb && (kind=="view" || kind=="materializedView" || kind=="trigger"))
        return {driver,M::AlterObject};
    if (driver==K::Exasol && (kind=="view" || kind=="function")) return {driver,M::QualifiedObject};
    if (driver==K::Doltgres && (kind=="view" || kind=="index" || kind=="trigger"))
        return {driver,M::Unsupported};
    if (routine(kind)) {
        if (driver == K::Doltgres) return {driver, M::Unsupported};
        if (driver == K::IvorySql) return {K::IvorySql, M::IvorySqlRoutine};
        driver = routineSqlKind(driver);
    } else if (kind == "view") {
        driver = viewSqlKind(driver);
    }
    if (kind == "view" && driver == K::SQLite) return {driver, M::SqliteView};
    if (kind == "sequence") return {driver, supportsSequenceRename(driver) ? M::Sequence : M::Unsupported};
    if (driver == K::Db2 && (kind == "table" || kind == "index")) return {driver, M::Db2};
    if (driver == K::SQLServer) {
        if (kind == "view") return {driver, M::SqlServerView};
        if (kind == "column") return {driver, M::SqlServerColumn};
        if (kind == "index") return {driver, M::SqlServerIndex};
    }
    if (kind == "view" || kind == "materializedView") {
        if (driver == K::ClickHouse || driver == K::OceanBase || (kind == "view" &&
            (usesStandardMySqlDialect(driver) || driver == K::MariaDB || driver == K::TiDB || driver == K::PolarDbMySql ||
             driver == K::PolarDbXStandard || driver == K::GreatSql || driver == K::Dolt || driver == K::GoldenDb)))
            return {driver, M::QualifiedTable};
        if ((kind == "view" && usesOracleSql(driver)) ||
            (kind == "materializedView" && driver == K::OceanBaseOracle))
            return {driver, M::OracleView};
        if (usesNativePostgres(driver) || usesGaussJdbc(driver) ||
            (kind == "view" && (driver == K::Vertica || isH2Family(driver) || driver==K::HsqlDb || driver == K::DuckDb || usesPostgresCompatibleSql(driver))))
            return {driver, M::AlterObject};
    }
    if (kind == "column") {
        if (usesNativePostgres(driver) || driver == K::Oracle || driver == K::SQLite || driver == K::Dolt) return {driver, M::Column};
    }
    if (kind == "index") {
        if (isMySqlFamily(driver) && driver != K::Dolt) return {driver, M::MySqlIndex};
        if (usesNativePostgres(driver) || driver == K::Oracle) return {driver, M::Index};
    }
    if (kind == "trigger") {
        if (usesNativePostgres(driver)) return {driver, M::TableTrigger};
        if (driver == K::Oracle) return {driver, M::OracleTrigger};
    }
    if (constraint(kind) && (usesNativePostgres(driver) || driver == K::Oracle)) return {driver, M::Constraint};
    if (routine(kind) && usesNativePostgres(driver)) return {driver, M::AlterObject};
    return {driver, M::Unsupported};
}

bool canRenameNode(const ObjectRename& strategy, const CatalogNode& node) {
    using M = RenameMethod;
    if (strategy.method == M::Unsupported || isPackageMember(node)) return false;
    if (strategy.method == M::Db2) {
        const bool table = node.kind == "table";
        auto scope = node;
        if (!table) scope.schema = node.tableProperties.value("db2IndexRenameSchema").toString();
        return !scope.schema.isEmpty() && !node.schema.isEmpty() &&
            !isSystemCatalogNode(strategy.dialect, node) && !isSystemCatalogNode(strategy.dialect, scope) &&
            node.tableProperties.value(table ? "db2TableRenameIdentity" : "db2IndexRenameIdentity").toList().size() == 3;
    }
    if (strategy.method == M::SqliteView) return canRenameSqliteView(node);
    if (strategy.method == M::SqlServerView)
        return QRegularExpression("^[1-9][0-9]{0,9}$").match(node.key).hasMatch();
    if (strategy.dialect == K::ClickHouse) {
        if (isSystemCatalogNode(strategy.dialect, node) || QUuid(node.key).isNull()) return false;
        if (node.kind == "view") return !node.database.isEmpty() && (node.detail.isEmpty() || node.detail == "View");
    }
    return true;
}

QString db2RenameSql(const CatalogNode& node, const QString& newName) {
    const bool index = node.kind == "index";
    const auto name = index ? node.name : node.object;
    const auto schema = index ? node.tableProperties.value("db2IndexRenameSchema").toString() : node.schema;
    const auto identity = node.tableProperties.value(index ? "db2IndexRenameIdentity" : "db2TableRenameIdentity").toList();
    auto scope = node;
    scope.schema = schema;
    if (node.schema.isEmpty() || schema.isEmpty() || name.isEmpty() || node.object.isEmpty() ||
        identity.size() != 3 || isSystemCatalogNode(K::Db2, node) || isSystemCatalogNode(K::Db2, scope))
        fail("请刷新目录并选择带有对象标识的 Db2 用户表或索引。");
    if (newName.trimmed().isEmpty() || newName == name || newName.toUtf8().size() > 128 ||
        std::any_of(newName.cbegin(),newName.cend(),[](QChar c) { return c.unicode() < 32 || c.unicode() == 127; }))
        fail("请输入不同的有效名称，最长 128 字节。");
    return (index ? "RENAME INDEX " : "RENAME TABLE ") + quoteIdentifier(schema,K::Db2) + "." +
        quoteIdentifier(name,K::Db2) + " TO " + quoteIdentifier(newName,K::Db2);
}

CatalogObjectChangeResult renameDb2Object(const ConnectionProfile& profile, const CatalogNode& node,
                                         const QString& newName, const Cancellation& cancel) {
    CatalogObjectChangeResult result;
    bool committing = false;
    try {
        const auto sql = catalogObjectChangeSql(profile, node, Change::Rename, newName);
        auto target = scopeDatabase(profile, node);
        target.advanced.initialSql.clear();
        auto db = connectDatabase(target);
        const auto checked = [&](const QueryResult& query) {
            if (query.cancelled || cancel->load()) fail("已停止");
            if (!query.error.isEmpty()) fail(query.error);
            if (query.truncated || query.cellTruncated) fail("Db2 目录结果超出读取上限。");
            return query.rows;
        };
        const auto tableIdentity = [&](const QString& name) {
            const auto row = checked(db->executeBound(
                "SELECT TABLEID,TBSPACEID,CHAR(CREATE_TIME) FROM SYSCAT.TABLES "
                "WHERE TABSCHEMA=? AND TABNAME=? AND TYPE='T'",
                {node.schema,name}, {2,4096,1024}, cancel)).value(0);
            return QVariantList(row.cbegin(),row.cend());
        };
        const auto indexIdentity = [&](const QString& name) {
            const auto row = checked(db->executeBound(
                "SELECT IID,INDEX_OBJECTID,CHAR(CREATE_TIME) FROM SYSCAT.INDEXES "
                "WHERE TABSCHEMA=? AND TABNAME=? AND INDSCHEMA=? AND INDNAME=? AND SYSTEM_REQUIRED=0",
                {node.schema,node.object,node.tableProperties.value("db2IndexRenameSchema"),name},
                {2,4096,1024}, cancel)).value(0);
            return QVariantList(row.cbegin(),row.cend());
        };
        const auto requireNoAliases = [&] {
            const auto aliases = checked(db->executeBound(
                "SELECT TABNAME FROM SYSCAT.TABLES WHERE TYPE='A' AND BASE_TABSCHEMA=? AND BASE_TABNAME=? "
                "FETCH FIRST 1 ROW ONLY", {node.schema,node.object}, {2,4096,1024}, cancel));
            if (!aliases.isEmpty()) fail("此表仍有 Db2 别名引用。请先处理别名以免引用失效。");
        };
        checked(db->transaction(TransactionAction::Begin, cancel));
        const auto rollback = qScopeGuard([&] {
            if (!result.applied && db->healthy()) {
                try { db->transaction(TransactionAction::Rollback, cancellation()); }
                catch (const std::exception&) {}
            }
        });
        const auto table = quoteIdentifier(node.schema,K::Db2) + "." + quoteIdentifier(node.object,K::Db2);
        read(*db,"LOCK TABLE " + table + " IN EXCLUSIVE MODE",cancel);
        const auto expectedTable = node.tableProperties.value("db2TableRenameIdentity").toList();
        const auto expectedIndex = node.tableProperties.value("db2IndexRenameIdentity").toList();
        const bool index = node.kind == "index";
        if (expectedTable.size() != 3 || tableIdentity(node.object) != expectedTable ||
            (index && (expectedIndex.size() != 3 || indexIdentity(node.name) != expectedIndex)))
            fail("对象已变化，请刷新目录后重新选择。");
        if (!index) requireNoAliases();
        read(*db, sql, cancel);
        if (index ? indexIdentity(newName) != expectedIndex : tableIdentity(newName) != expectedTable)
            fail("重命名后的对象标识与原对象不一致，已停止提交。");
        if (!index) requireNoAliases();
        committing = true;
        checked(db->transaction(TransactionAction::Commit, cancel));
        result.applied = true;
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        result.error = QString::fromUtf8(error.what());
        if (committing) result.error += "\n请刷新目录核对提交后的对象名称。";
    }
    return result;
}

QString renameSql(const ConnectionProfile& original, const CatalogNode& node, const QString& newName) {
    using M = RenameMethod;
    const auto strategy = objectRename(original.driver, node.kind);
    if (strategy.method == M::Unsupported) fail("此对象不支持重命名");
    if (!canRenameNode(strategy, node)) fail("请选择可重命名的用户对象并刷新目录。");
    auto profile = original;
    profile.driver = strategy.dialect;
    const auto driver = profile.driver;
    if (strategy.method == M::Sequence) return sequenceRenameSql(profile, node, newName);
    if (strategy.method == M::Db2) return db2RenameSql(node, newName);
    if (strategy.method == M::SqliteView) return sqliteViewRenamePreview(node, newName);
    if (strategy.method == M::SqlServerView) fail("SQL Server 视图重命名需要在事务中同步更新服务端定义。");

    const auto oldName = tableChild(node.kind) ? node.name : node.object;
    const bool pgNameLimit = usesNativePostgres(driver) || driver == K::OpenGauss || driver==K::RisingWave;
    const int size = pgNameLimit || driver == K::Oracle ? newName.toUtf8().size() : newName.size();
    const int maximum = pgNameLimit ? 63 : driver == K::Oracle &&
        (profile.version == DatabaseVersion::Oracle11 || profile.detectedVersion == DatabaseVersion::Oracle11) ? 30 :
        isMySqlFamily(driver) ? 64 : 128;
    if (newName.trimmed().isEmpty() || size > maximum || newName == oldName ||
        std::any_of(newName.cbegin(), newName.cend(), [](QChar ch) { return ch.unicode() < 32 || ch.unicode() == 127; }))
        fail(QString("请输入不同的有效名称，长度上限为 %1").arg(maximum));
    const auto quote = [&](const QString& value) { return quoteIdentifier(value, driver); };
    const auto replacement = quote(newName);
    auto tableNode = node;
    if (strategy.method == M::TableTrigger && supportsCrossDatabaseTriggers(driver)) tableNode.object = node.key;
    const auto table = tableQualifiedName(profile, tableNode);
    auto childTarget = node;
    childTarget.object = oldName;
    const auto qualified = tableQualifiedName(profile, childTarget);
    switch (strategy.method) {
    case M::SqlServerColumn:
    case M::SqlServerIndex:
        return "EXEC sys.sp_rename " + literal(table + "." + quote(oldName), driver) + ", " +
            literal(newName, driver) + (strategy.method == M::SqlServerColumn ? ", 'COLUMN'" : ", 'INDEX'");
    case M::Column:
        return "ALTER TABLE " + table + " RENAME COLUMN " + quote(oldName) + " TO " + replacement;
    case M::MySqlIndex:
        return "ALTER TABLE " + table + " RENAME INDEX " + quote(oldName) + " TO " + replacement;
    case M::Index:
        return "ALTER INDEX " + qualified + " RENAME TO " + replacement;
    case M::Constraint:
        return "ALTER TABLE " + table + " RENAME CONSTRAINT " + quote(oldName) + " TO " + replacement;
    case M::OracleTrigger:
        return "ALTER TRIGGER " + qualified + " RENAME TO " + replacement;
    case M::TableTrigger:
        return "ALTER TRIGGER " + quote(oldName) + " ON " + table + " RENAME TO " + replacement;
    case M::OracleView:
        return "RENAME " + quote(oldName) + " TO " + replacement;
    case M::QualifiedObject: {
        auto target=node;
        target.object=newName;
        return "RENAME "+keyword(node.kind)+" "+table+" TO "+tableQualifiedName(profile,target);
    }
    case M::QualifiedTable: {
        auto target = node;
        target.object = newName;
        return "RENAME TABLE " + table + " TO " + tableQualifiedName(profile, target);
    }
    case M::IvorySqlRoutine: {
        auto sql = sourceDropSql(original, node);
        sql.replace(0, 4, "ALTER");
        return sql + " RENAME TO " + replacement;
    }
    case M::AlterObject: {
        const auto signature = routine(node.kind) ? sourceDropSql(profile, node).mid(6 + node.kind.size()) : table;
        return "ALTER " + keyword(node.kind) + " " + signature + " RENAME TO " + replacement;
    }
    default:
        fail("此对象不支持重命名");
    }
}

void checkBatch(const QVector<CatalogNode>& nodes) {
    if (nodes.size()<2 || nodes.size()>128) fail("请选择同一目录的 2–128 个对象");
    const auto& first = nodes.front();
    QSet<QPair<QString,QString>> objects;
    for (const auto& node : nodes) {
        const auto identity = qMakePair(node.object, node.key);
        if (node.database!=first.database || node.schema!=first.schema || node.kind!=first.kind ||
            node.object.isEmpty() || objects.contains(identity))
            fail("批量操作必须使用同一目录中不同的对象");
        objects.insert(identity);
    }
}

void describeTable(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                   const Cancellation& cancel, CatalogObjectDetails& details) {
    auto table = node;
    table.kind = "table";
    table.name = table.object;
    if ((profile.driver==K::Ignite3 && (node.kind=="index" || node.kind=="primaryKey")) ||
        (isInterSystems(profile.driver) && tableChild(node.kind)))
        table.key.clear();
    if (node.kind == "table" && isMySqlFamily(profile.driver)) {
        try {
            const auto result = read(db, definitionSql(profile, table), cancel, 2);
            if (result.rows.size() == 1)
                details.sql = result.rows.front().value(1).toString();
        } catch (const std::exception& error) {
            if (cancel->load()) throw;
            details.warning = "未能读取服务器原始 DDL：" + QString::fromUtf8(error.what());
        }
    }
    const auto definition = readTableDefinition(db, profile, table, cancel, node.kind != "column");
    auto& fields = details.properties;
    if (node.kind=="table" && profile.driver==K::Ignite3) {
        add(fields,"表标识",definition.node.key);
        add(fields,"分布区",definition.node.tableProperties.value("ignite3Zone").toString());
        add(fields,"存储配置",definition.node.tableProperties.value("ignite3StorageProfile").toString());
        add(fields,"主键类型",definition.node.tableProperties.value("ignite3PrimaryMethod").toString());
        details.sql=ignite3CreateTable(definition)+";";
        for (const auto& index:definition.objects) {
            if (index.enabled) details.sql+="\n\n"+ignite3IndexSql(definition.node,index)+";";
        }
        details.warning="结构按系统目录生成。Ignite 3.1 SQL 目录未公开字段默认表达式。";
    }
    if (node.kind=="table" && profile.driver==K::Ignite2) {
        add(fields,"缓存名称",definition.node.tableProperties.value("ignite2CacheName").toString());
        add(fields,"缓存模式",definition.node.tableProperties.value("ignite2CacheMode").toString());
        add(fields,"缓存原子性",definition.node.tableProperties.value("ignite2Atomicity").toString());
        add(fields,"数据区域",definition.node.tableProperties.value("ignite2DataRegion").toString());
        add(fields,"Affinity 字段",definition.node.tableProperties.value("ignite2Affinity").toString());
        details.warning="SQL 按目录中的字段、主键与索引生成。集群缓存模板和数据区域配置需在服务端保留。";
        try {
            details.sql=ignite2CreateTable(definition)+";";
            for (const auto& index:definition.objects)
                if (index.protectedReason.isEmpty()) details.sql+="\n\n"+ignite2IndexSql(definition.node,index)+";";
        } catch (const std::exception& error) {
            if (cancel->load()) throw;
            details.warning+="\n"+QString::fromUtf8(error.what());
        }
    }
    if (node.kind=="table" && isInterSystems(profile.driver)) {
        add(fields,"投影类",definition.node.tableProperties.value("interSystemsClass").toString());
        add(fields,"所有者",definition.node.tableProperties.value("interSystemsOwner").toString());
        add(fields,"允许 SQL DDL",definition.node.tableProperties.value("interSystemsDdlAllowed").toBool()?"是":"否");
        try {
            details.sql=profile.driver==K::Iris ? interSystemsNativeDdl(db,table.schema,table.object,cancel) :
                interSystemsTableDdl(profile,definition,table);
        } catch (const std::exception& error) {
            if (cancel->load()) throw;
            details.warning=QString::fromUtf8(error.what());
        }
    }
    if (node.kind=="table" && profile.driver==K::Derby) {
        add(fields,"表标识",definition.node.key);
        try {
            details.sql=derbyTableStructure(db,profile,table,cancel).join(";\n\n")+";";
        } catch (const std::exception& error) {
            if (cancel->load()) throw;
            details.warning="无法读取可重放的 Derby 表结构："+QString::fromUtf8(error.what());
        }
    }
    if (node.kind == "table" && profile.driver==K::HsqlDb) {
        add(fields,"存储类型",definition.engine);
        add(fields,"只读",definition.node.tableProperties.value("hsqlReadOnly").toBool()?"是":"否");
        add(fields,"表空间使用量",definition.node.tableProperties.value("hsqlUsedSpace").toString());
        add(fields,"表空间分配量",definition.node.tableProperties.value("hsqlAllocatedSpace").toString());
        try {
            details.sql=readHsqlStructure(db,table,cancel).join(";\n\n")+";";
        } catch (const std::exception& error) {
            if (cancel->load()) throw;
            details.warning="无法读取原生结构脚本："+QString::fromUtf8(error.what());
        }
    }
    if (node.kind == "table") {
        add(fields, "字段数", QString::number(definition.columns.size()));
        if (profile.driver==K::Tdengine) {
            add(fields,"表类别",definition.engine);
            add(fields,"所属超级表",definition.node.tableProperties.value("tdengineStable").toString());
        }
        if (profile.driver==K::QuestDb) {
            add(fields, "分区粒度", definition.engine);
            add(fields, "写入模式", definition.rowFormat);
        }
        add(fields, "主键", definition.primaryKeyName);
        add(fields, "字符集", definition.charset);
        auto storage = definition.tablespace;
        if ((usesStandardMySqlDialect(profile.driver) || profile.driver == K::PolarDbMySql || profile.driver == K::PolarDbXStandard ||
             profile.driver == K::GreatSql || (profile.driver == K::MariaDB && storage.isEmpty())) &&
            storage.isEmpty() && definition.engine.compare("InnoDB", Qt::CaseInsensitive) == 0) {
            try {
                const auto actual = profile.driver == K::MariaDB
                    ? readMariaDbTableTablespace(db, node, cancel)
                    : readMySqlTableTablespace(db, node, cancel);
                if (!actual.isEmpty()) storage = actual;
            } catch (const std::exception& error) {
                if (cancel->load()) throw;
                const auto message = QString::fromUtf8(error.what());
                if (!message.contains("PROCESS", Qt::CaseInsensitive))
                    details.warning = "无法读取 InnoDB 表空间。" + message;
            }
        }
        add(fields, "表空间", storage);
        if (profile.driver==K::Cloudberry) {
            add(fields,"分布方式",definition.cloudberryDistribution);
            add(fields,"访问方法",definition.engine);
        }
        if (storage.isEmpty() && (profile.driver==K::PolarDbPostgres || profile.driver==K::IvorySql)) {
            const auto actual=read(db,"SELECT s.spcname FROM pg_catalog.pg_class c "
                "JOIN pg_catalog.pg_database d ON d.datname=pg_catalog.current_database() "
                "JOIN pg_catalog.pg_tablespace s ON s.oid=COALESCE(NULLIF(c.reltablespace,0),d.dattablespace) "
                "WHERE c.oid="+literal(profile.driver==K::IvorySql ? ivorySqlCatalogRelationName(table) : tableQualifiedName(profile,table),profile.driver)+"::regclass",cancel,1);
            add(fields,"表空间",actual.rows.value(0).value(0).toString());
        }
        QStringList timescalePartition;
        if (profile.driver == K::TimescaleDb) {
            const auto hyper=readTimescaleHypertable(db,table,cancel);
            if (hyper.exists) {
                add(fields,"时序对象","超表");
                add(fields,"分块数",QString::number(hyper.chunks));
                add(fields,"分块存储",hyper.compressed?QString("启用列存储"):QString("行存储"));
                add(fields,"附加表空间",hyper.tablespaces.join("，"));
                for (const auto& dimension:hyper.dimensions)
                    add(fields,"分区键 "+dimension.column,dimension.partitions?QString::number(dimension.partitions)+" 个分区":dimension.interval);
                timescalePartition=timescalePartitionSql(table,hyper.dimensions,hyper.extensionSchema);
            }
        }
        for (const auto& field : catalogTableFields()) {
            auto value = catalogTableValue(field, node.tableProperties.value(field.key), true);
            if (qstrcmp(field.key, "TABLE_COMMENT") == 0 && !definition.comment.isEmpty())
                value = definition.comment;
            else if (qstrcmp(field.key, "ENGINE") == 0 && !definition.engine.isEmpty())
                value = definition.engine;
            else if (qstrcmp(field.key, "TABLE_COLLATION") == 0 && !definition.collation.isEmpty())
                value = definition.collation;
            add(fields, QString::fromUtf8(field.label), value);
        }
        if (details.sql.isEmpty()) details.sql = definition.rawSql;
        if (details.sql.isEmpty()) {
            if (profile.driver == K::Firebird &&
                definition.node.tableProperties.value("firebirdRelationType", -1).toInt() != 0) {
                details.warning = "此表使用特殊存储，完整定义可使用 Firebird 原生工具读取。";
                if (!timescalePartition.isEmpty() && !details.sql.isEmpty()) {
            if (!details.sql.trimmed().endsWith(';')) details.sql += ';';
            details.sql += "\n\n" + timescalePartition.join(";\n") + ';';
        }
        return;
            }
            try {
                details.sql = createTableSql(profile, definition);
                add(fields, "SQL 来源", "根据目录中的表结构生成");
            } catch (const std::exception& error) {
                if (profile.driver != K::Firebird || cancel->load()) throw;
                details.warning = "此表包含需由 Firebird 原生工具导出的定义。" + QString::fromUtf8(error.what());
            }
        }
        return;
    }
    if (node.kind == "column") {
        const auto field = std::find_if(definition.columns.cbegin(), definition.columns.cend(),
                                        [&](const auto& item) { return item.name == node.name; });
        if (field == definition.columns.cend()) fail("字段已变化，请刷新导航树");
        add(fields, "数据类型", field->type);
        add(fields, "可空", field->nullable ? "是" : "否");
        add(fields, "默认值", field->defaultExpression);
        add(fields, "生成表达式", field->generatedExpression);
        add(fields, "排序规则", field->collation);
        add(fields, "注释", field->comment);
        if (field->primaryKey) add(fields, "主键顺序", QString::number(field->primaryKey));
        return;
    }
    if (node.kind == "primaryKey") {
        QVector<const TableColumn*> columns;
        for (const auto& column : definition.columns)
            if (column.primaryKey) columns << &column;
        std::stable_sort(columns.begin(), columns.end(), [](const auto* a, const auto* b) {
            return a->primaryKey < b->primaryKey;
        });
        QStringList names;
        for (const auto* column : columns) names << column->name;
        add(fields, "字段", names.join(", "));
        if (profile.driver==K::Dremio)
            add(fields,"约束类型","Iceberg 查询规划提示，不校验数据唯一性");
        return;
    }
    const auto object = std::find_if(definition.objects.cbegin(), definition.objects.cend(), [&](const auto& item) {
        return tableObjectKindKey(item.kind) == node.kind && item.name == node.name;
    });
    if (object == definition.objects.cend()) fail("表对象已变化，请刷新导航树");
    add(fields, "字段", formatIdentifierList(object->columns, profile.driver));
    add(fields, "方法", object->method);
    add(fields, "表达式", object->expression);
    add(fields, "筛选条件", object->predicate);
    add(fields, "注释", object->comment);
    if (object->kind == TableObjectKind::Index) {
        add(fields, "唯一", object->unique ? "是" : "否");
        add(fields, "表空间", object->tablespace);
        if (object->constraint) add(fields, "类型", "唯一约束");
    }
    if (object->kind == TableObjectKind::Trigger || object->kind == TableObjectKind::Check ||
        object->kind == TableObjectKind::ForeignKey)
        add(fields, "启用", object->enabled ? "是" : "否");
    if (object->kind == TableObjectKind::ForeignKey) {
        if (profile.driver==K::Cloudberry) add(fields,"约束执行","仅作为目录声明");
        add(fields, "引用表", object->referenceSchema.isEmpty() ? object->referenceTable :
            object->referenceSchema + "." + object->referenceTable);
        add(fields, "引用字段", formatIdentifierList(object->referenceColumns, profile.driver));
        add(fields, "删除规则", object->onDelete);
        add(fields, "更新规则", object->onUpdate);
    }
    details.sql = object->sql;
    if (details.sql.isEmpty()) {
        TableDefinition target;
        target.node = table;
        target.objects << *object;
        const bool constraint = object->constraint || object->kind == TableObjectKind::ForeignKey ||
                                object->kind == TableObjectKind::Check;
        if (constraint && profile.driver == K::Dameng) {
            const auto result = read(db, "SELECT SYS.DBMS_METADATA.GET_DDL('CONSTRAINT'," +
                literal(object->name, profile.driver) + "," + literal(table.schema, profile.driver) +
                ") FROM SYS.SYSDUAL", cancel, 1);
            details.sql = result.rows.value(0).value(0).toString();
        } else if (constraint && profile.driver == K::SQLite) {
            details.sql = tableConstraints(profile, target).join(";\n");
        } else {
            TableDefinition existing;
            existing.exists = true;
            details.sql = tableObjectCreates(profile, existing, target).join(";\n");
        }
    }
}
}

QString catalogObjectTypeName(const QString& kind) {
    if (kind == "tablespace" || kind == "tablespaces") return "表空间";
    static const QHash<QString, QString> names{
        {"tdRsma", "物化聚合"}, {"tdStream", "流"}, {"streamSource","流式来源"}, {"streamSink","流式输出"},
        {"table", "表"}, {"view", "视图"}, {"materializedView", "物化视图"}, {"function", "函数"},
        {"procedure", "存储过程"}, {"column", "字段"}, {"trigger", "触发器"}, {"index", "索引"},
        {"primaryKey", "主键"}, {"foreignKey", "外键"}, {"check", "检查约束"}, {"schema", "Schema"},
        {"database", "数据库"}, {"sequence", "序列"}, {"package", "包"}, {"packageSpec", "包头"}, {"packageBody", "包体"},
        {"builtin", "函数"}, {"mongoCollection", "集合"}, {"accessSavedQuery","保存查询"},
        {"kylinLogicalView","逻辑视图"},{"kylinInternalTable","内部表"},{"kylinAccess","项目权限"},
        {"kylinUser","用户"},{"kylinGroup","用户组"},
    };
    return names.value(kind, kind);
}
bool supportsObjectProperties(K driver, const QString& kind) {
    if (isGenericJdbc(driver))
        return QStringList{"schema","table","view","materializedView","column","primaryKey","index",
            "foreignKey","function","procedure"}.contains(kind);
    if (driver==K::Materialize) return materializeSourceKind(kind) ||
        QStringList{"table","database","schema","builtin","column","index"}.contains(kind);
    if (driver==K::Ignite3 || driver==K::Ignite2)
        return QStringList{"schema","table","view","column","primaryKey","index"}.contains(kind);
    if (driver==K::SapHana) return QStringList{"schema","table","view","column","index","primaryKey","foreignKey","check",
        "function","procedure","sequence","trigger"}.contains(kind);
    if (driver==K::Neo4j) return kind=="database";
    if (driver==K::IoTDb && kind=="iotdbDevice") return true;
    if (driver==K::CnosDb && kind=="cnosStream") return true;
    if (driver==K::Access)
        return QStringList{"table","view","accessSavedQuery","column","index","primaryKey","foreignKey","check"}.contains(kind);
    if (driver==K::ManticoreSearch)
        return QStringList{"table","column","index","function","materializedView"}.contains(kind);
    if (usesRemoteSqliteDialect(driver) && QStringList{"table","view","index","trigger"}.contains(kind)) return true;
    if (driver==K::Kylin)
        return QStringList{"database","schema","table","view","column","kylinLogicalView","kylinInternalTable",
            "kylinUser","kylinGroup","kylinAccess"}.contains(kind);
    if (driver == K::Db2 && kind == "materializedView") return true;
    if (kind == "tablespace")
        return tablespaceFamily(driver) != TablespaceFamily::Unsupported;
    if(kind=="materializedView" && supportsMaterializedViewRefresh(driver))return true;
    return ((driver==K::SQLite || driver==K::PrestoSql) && kind=="builtin") || supportsSourceDesign(driver, kind) || (routine(kind) && usesJdbcDriver(driver)) ||
           (isTrinoFamily(driver) && kind == "materializedView") ||
           ((tableMetadataSupported(driver) || driver == K::Firebird || driver == K::ClickHouse) && kind == "table") ||
           (tableMetadataSupported(driver) && tableChild(kind)) ||
           (isMongoFamily(driver) && (kind == "database" || kind == "mongoCollection" || kind == "index")) || (isCqlFamily(driver) && (kind == "index" || kind == "table" || kind == "view")) ||
           (!isCommandDatabase(driver) && driver != K::Unknown && (kind == "database" || kind == "schema"));
}
bool supportsObjectCascade(K driver, const QString& kind) {
    if (isInterSystems(driver)) return kind=="table" || kind=="view" || (driver==K::Iris && kind=="schema");
    if (driver==K::Materialize) return kind=="database" || kind=="schema" || kind=="table" || kind=="streamSource" || isSourceRelation(kind);
    if (driver==K::RisingWave) return kind=="schema" || kind=="table" || kind=="function" || isSourceRelation(kind);
    if (driver==K::Ignite3) return kind=="schema";
    if (driver==K::Trino) return kind=="schema";
    if (driver==K::IoTDb || driver==K::CnosDb || driver==K::Teradata || driver==K::GBase8a || driver==K::ClickHouse || driver==K::Databend || hasOlapWorkbench(driver)) return kind=="database";
    if (driver==K::Phoenix) return kind=="table" || kind=="view";
    if (driver==K::SapHana || driver==K::Vertica || driver==K::Exasol) return kind=="schema" || kind=="table";
    if (driver==K::Neo4j) return kind=="database";
    if (driver==K::BigQuery) return kind=="schema";
    if (driver==K::Hive || usesTranswarpWarehouse(driver) || usesSparkObjectDialect(driver)) return kind=="schema";
    if (driver==K::Impala) return kind=="database";
    if (driver==K::Snowflake || driver==K::DatabricksSql) return kind=="database" || kind=="schema" || kind=="table";
    if (driver==K::Doltgres) return kind=="sequence" && supportsSequenceCascade(driver);
    if(routine(kind))driver=routineSqlKind(driver);
    if(kind=="view")driver=viewSqlKind(driver);
    if(kind=="sequence")return supportsSequenceCascade(driver);
    if (driver == K::Oracle) return kind == "table" || kind == "view" || kind == "schema";
    if (driver == K::OceanBaseOracle || driver == K::YashanDb) return kind == "table";
    if (driver == K::Dameng) return kind == "schema" || kind == "view" || kind == "table";
    if (driver == K::SQLServer) return kind == "database" || kind == "table" || kind == "schema";
    if (usesPostgresJdbcBindings(driver)) return QStringList{"schema","table","view","materializedView","function","procedure"}.contains(kind);
    if (usesTypedPgwireValues(driver) && kind == "database") return driver!=K::HighGo && !usesGaussWireCatalog(driver) && !usesPostgresCoordinator(driver);
    if (driver == K::DuckDb) return kind=="schema" || kind=="view" || kind=="table";
    if (isH2Family(driver) || driver==K::HsqlDb) return kind=="schema" || kind=="table" || kind=="view";
    if (driver==K::Db2) return kind=="schema";
    return usesNativePostgres(driver) && (routine(kind) || kind == "table" || kind == "view" ||
        (kind == "materializedView" && supportsSourceDesign(driver, kind)) || kind == "schema");
}
bool supportsObjectCompile(K driver, const QString& kind) {
    if (isH2Family(driver)) return kind=="view";
    if (driver==K::Trino) return kind=="function";
    if (usesInformixObjectCatalog(driver)) return routine(kind) || (driver==K::GBase8s && isPackageObject(kind));
    if (driver==K::Firebird) return routine(kind) || kind=="trigger" || isPackageObject(kind);
    if (driver==K::Redshift) return routine(kind);
    if (driver==K::Teradata) return kind=="procedure";
    if (usesTranswarpWarehouse(driver)) return routine(kind) || isPackageObject(kind);
    if (driver == K::Db2) return routine(kind) || kind == "trigger" || kind == "view" || isPackageObject(kind);
    if (driver==K::Doltgres) return routine(kind) || kind=="trigger";
    if (driver==K::IvorySql && kind=="view") return true;
    if ((driver == K::SQLServer || driver==K::YugabyteDb || usesPostgresJdbcBindings(driver) || usesPostgresCatalogDdl(driver)) && (routine(kind) || kind=="trigger")) return true;
    if (driver==K::XuguDb) return routine(kind) || kind=="trigger" || kind=="view" || isPackageObject(kind);
    if(driver==K::Oscar && kind=="trigger")return false;
    if (driver == K::GoldenDb && (routine(kind) || kind=="trigger")) return true;
    if((driver==K::SunDb || driver==K::Oscar || driver==K::XuguDb) && routine(kind))return true;
    if(isPackageObject(kind))return supportsPackageCompile(driver);
    if(isInterSystems(driver) && (routine(kind) || kind=="trigger"))return true;
    if(driver==K::SapHana && kind=="procedure")return true;
    if (driver == K::Dameng && (kind == "view" || kind == "materializedView")) return true;
    if (driver == K::OceanBase && kind == "view") return true;
    if(routine(kind))driver=routineSqlKind(driver);
    if(kind=="trigger" && usesOracleTriggers(driver))return true;
    return usesOracleSql(driver) && (routine(kind) || kind == "view" ||
        (kind == "materializedView" && driver == K::Oracle) || kind == "trigger");
}
bool supportsObjectRename(K driver, const QString& kind) {
    return (driver==K::IoTDb && kind=="view") || objectRename(driver, kind).method != RenameMethod::Unsupported;
}
bool supportsObjectRename(K driver, const CatalogNode& node) {
    return (driver==K::IoTDb && node.kind=="view" && !isSystemCatalogNode(driver,node)) ||
        canRenameNode(objectRename(driver, node.kind), node);
}

QVector<CatalogObjectChange> materializedViewSettings(K driver, const CatalogNode& node) {
    if (hasOlapWorkbench(driver)) return {Change::SetMaterializedViewRefreshMode};
    if (driver==K::ArgoDb && node.tableProperties.value("argoMaterializedV2").toBool())
        return {Change::SetMaterializedViewRefreshMode};
    if (usesTranswarpWarehouse(driver)) return {Change::SetMaterializedViewRewrite, Change::SetMaterializedViewRefreshMode};
    if (driver==K::Redshift) return node.tableProperties.value("redshiftSubtype").toString()=="ICEBERG MATERIALIZED VIEW"
        ? QVector<Change>{} : QVector<Change>{Change::SetMaterializedViewRefreshMode,Change::SetMaterializedViewRefreshInterval};
    if (driver==K::Hive || driver==K::Oscar) return {Change::SetMaterializedViewRewrite};
    if (driver == K::TimescaleDb && node.tableProperties.value("timescaleContinuous").toBool())
        return {Change::SetContinuousAggregateMode,Change::SetMaterializedViewOwner,Change::SetMaterializedViewComment};
    if (driver == K::CockroachDb)
        return {Change::SetMaterializedViewOwner,Change::SetMaterializedViewComment};
    if (driver==K::YugabyteDb)
        return {Change::SetMaterializedViewTablespace,Change::SetMaterializedViewComment};
    if (usesSchemaOnlyJdbc(driver))
        return {Change::SetMaterializedViewRefreshMethod, Change::SetMaterializedViewRefreshMode,
                Change::SetMaterializedViewRewrite};
    if (driver == K::OceanBaseOracle)
        return {Change::SetMaterializedViewParallel, Change::SetMaterializedViewNestedRefresh};
    if (driver == K::OceanBase)
        return {Change::SetMaterializedViewParallel, Change::SetMaterializedViewNestedRefresh};
    if (driver == K::PolarDbMySql)
        return {Change::SetMaterializedViewTaskState};
    if (driver == K::PolarDbX)
        return {Change::CreateMaterializedViewSchedule,Change::SetMaterializedViewTaskState};
    if (driver == K::GreatSql)
        return {Change::SetMaterializedViewComment};
    if (driver == K::GoldenDb)
        return {Change::SetMaterializedViewRefreshMethod,Change::SetMaterializedViewRefreshMode};
    if (driver == K::Oracle)
        return {Change::SetMaterializedViewRefreshMethod, Change::SetMaterializedViewRefreshMode,
                Change::SetMaterializedViewRewrite, Change::SetMaterializedViewLogging,
                Change::SetMaterializedViewParallel, Change::SetMaterializedViewComment};
    if (usesGaussJdbc(driver))
        return {Change::SetMaterializedViewOwner, Change::SetMaterializedViewComment};
    if (usesPostgresCatalogDdl(driver))
        return {Change::SetMaterializedViewOwner, Change::SetMaterializedViewTablespace,
                Change::SetMaterializedViewComment};
    return {};
}

QString materializedViewSettingName(Change option) {
    switch (option) {
    case Change::SetContinuousAggregateMode: return "实时聚合";
    case Change::SetMaterializedViewOwner: return "所有者";
    case Change::SetMaterializedViewTablespace: return "表空间";
    case Change::SetMaterializedViewComment: return "注释";
    case Change::SetMaterializedViewRefreshMethod: return "刷新方式";
    case Change::SetMaterializedViewRefreshMode: return "刷新时机";
    case Change::SetMaterializedViewRefreshInterval: return "自动刷新间隔（秒）";
    case Change::SetMaterializedViewRewrite: return "查询重写";
    case Change::SetMaterializedViewLogging: return "日志模式";
    case Change::SetMaterializedViewParallel: return "查询并行度";
    case Change::SetMaterializedViewNestedRefresh: return "嵌套视图刷新策略";
    case Change::SetMaterializedViewTaskState: return "定时刷新任务";
    case Change::CreateMaterializedViewSchedule: return "创建定时刷新任务";
    default: return {};
    }
}

QString materializedViewSettingKey(Change option) {
    switch (option) {
    case Change::SetContinuousAggregateMode: return "timescaleAggregateMode";
    case Change::SetMaterializedViewOwner: return "owner";
    case Change::SetMaterializedViewTablespace: return "tablespace";
    case Change::SetMaterializedViewComment: return "comment";
    case Change::SetMaterializedViewRefreshMethod: return "refreshMethod";
    case Change::SetMaterializedViewRefreshMode: return "refreshMode";
    case Change::SetMaterializedViewRefreshInterval: return "refreshInterval";
    case Change::SetMaterializedViewRewrite: return "rewrite";
    case Change::SetMaterializedViewLogging: return "logging";
    case Change::SetMaterializedViewParallel: return "parallel";
    case Change::SetMaterializedViewNestedRefresh: return "nestedRefresh";
    case Change::SetMaterializedViewTaskState: return "taskState";
    case Change::CreateMaterializedViewSchedule: return "schedule";
    default: return {};
    }
}

bool supportsObjectBatchDrop(K driver, const QString& kind) {
    if (driver==K::ManticoreSearch || driver==K::Access) return kind=="table";
    if (driver==K::OpenTenBase && kind=="packageBody") return false;
    if(kind=="packageBody" && !supportsPackageBodyDrop(driver))return false;
    return supportsSourceDesign(driver,kind) || (kind=="table" &&
        (tableMetadataSupported(driver) || isAnalyticalMySql(driver)));
}
bool supportsObjectBatchSql(K driver, const QString& kind, std::optional<StatementTemplate> statement) {
    if (driver==K::QuestDb && statement==StatementTemplate::Delete) return false;
    if (driver==K::ClickHouse && kind=="table") return true;
    if (driver==K::ManticoreSearch || driver==K::Access)
        return kind=="table" && (!statement || *statement==StatementTemplate::Select);
    if (driver==K::Kylin) return statement==StatementTemplate::Select && (kind=="table" || kind=="view");
    if (!statement) return supportsSourceDesign(driver,kind) || (kind=="table" && tableMetadataSupported(driver));
    if (kind=="table" && tableMetadataSupported(driver)) return true;
    return isSourceRelation(kind) && *statement==StatementTemplate::Select;
}
QString catalogObjectChangeSql(const ConnectionProfile& original, const CatalogNode& node, Change change,
                               const QString& newName) {
    if (isGenericJdbc(original.driver) && supportsSourceDesign(original.driver,node) && change==Change::Drop) {
        if (original.readOnly || original.http.enabled) fail("此连接不允许删除对象。");
        return sourceDropSql(original,node);
    }
    if (original.driver==K::Materialize && (materializeSourceKind(node.kind) || node.kind=="index" || node.kind=="table")) {
        if (original.readOnly || original.http.enabled || isSystemCatalogNode(original.driver,node))
            fail("请选择可写的 Materialize 用户对象。");
        if (change==Change::Rename) return materializeObjectSql(node,false,newName);
        if (change==Change::Drop || (change==Change::DropCascade && supportsObjectCascade(original.driver,node.kind)))
            return materializeObjectSql(node,true,{},change==Change::DropCascade);
    }
    if (original.driver==K::RisingWave && (supportsSourceDesign(original.driver,node.kind))) {
        if (original.readOnly || original.http.enabled || isSystemCatalogNode(original.driver,node))
            fail("请选择可写的 RisingWave 用户对象。");
        if (change==Change::Drop || (change==Change::DropCascade && supportsObjectCascade(original.driver,node.kind))) {
            if (node.kind=="function" && !node.tableProperties.contains("risingWaveArgs")) {
                if (!node.key.toUInt() || node.schema.isEmpty() || node.object.isEmpty())
                    fail("请刷新 RisingWave 目录后重新选择函数。");
                return "-- 提交前将按照目录身份核对函数签名并生成 DROP FUNCTION";
            }
            return risingWaveSourceDrop(node,change==Change::DropCascade);
        }
    }
    if (original.driver==K::KwDb && change==Change::Rename &&
        (node.kind=="view" || node.kind=="materializedView" || node.kind=="trigger")) {
        if (original.readOnly || isSystemCatalogNode(original.driver,node) || newName.trimmed().isEmpty() ||
            newName.contains(QChar::Null)) fail("请选择可写 KWDB 用户对象并填写新名称。");
        const auto target=quoteIdentifier(newName,original.driver);
        if (node.kind=="trigger") {
            auto table=node;
            table.object=node.tableProperties.value("triggerTable").toString();
            if (table.object.isEmpty()) fail("请选择带所属表的 KWDB 触发器。");
            return "ALTER TRIGGER "+quoteIdentifier(node.object,original.driver)+" ON "+kwdbQualifiedName(table)+" RENAME TO "+target;
        }
        return QString(node.kind=="materializedView" ? "ALTER MATERIALIZED VIEW " : "ALTER VIEW ")+
            kwdbQualifiedName(node)+" RENAME TO "+target;
    }
    if (original.driver==K::IoTDb) {
        if (original.readOnly || isSystemCatalogNode(original.driver,node)) fail("此 IoTDB 对象仅供查看");
        if (node.kind=="database" && change==Change::DropCascade)
            return dropNamespaceSql(original,NamespaceKind::Database,node.database,true);
        if (node.kind=="view" && change==Change::Rename) {
            const auto target=original.iotdbTable?quoteIdentifier(newName,original.driver):iotdbPath(newName);
            if (newName.trimmed().isEmpty() || newName.contains(QChar::Null) ||
                (!original.iotdbTable && !target.startsWith(iotdbPath(node.database)+'.')))
                fail("请输入同一 IoTDB 数据库中的新视图名");
            return "ALTER VIEW "+iotdbObjectName(original,node)+" RENAME TO "+target;
        }
        if (node.kind=="trigger" && (change==Change::EnableTrigger || change==Change::DisableTrigger)) {
            const auto sql=iotdbSourceDrop(original,node);
            const auto name=sql.mid(QString("DROP TRIGGER ").size());
            return iotdbSourceStatement(original,node,
                QString(change==Change::EnableTrigger?"START TRIGGER ":"STOP TRIGGER ")+name,true);
        }
        if (change==Change::Drop && supportsSourceDesign(original.driver,node.kind))
            return iotdbSourceDrop(original,node);
    }
    if (original.driver==K::Access) {
        if (!original.readOnly && accessLocalTable(node) && change==Change::Drop)
            return "DROP TABLE "+accessTableName(node);
        fail("Access 文件连接只批量删除已确认的本地表。");
    }
    if (original.driver==K::ManticoreSearch) {
        if (!original.readOnly && node.kind=="table" && manticoreLocalRt(node) && change==Change::Drop)
            return "DROP TABLE "+manticoreTableName(node);
        fail("当前 Manticore 对象不支持此项批量修改。");
    }
    auto profile=original;if(routine(node.kind))profile.driver=routineSqlKind(profile.driver);if(node.kind=="view")profile.driver=viewSqlKind(profile.driver);
    if (profile.driver==K::Impala && change==Change::DropCascade && node.kind=="database")
        return dropNamespaceSql(profile,NamespaceKind::Database,node.database,true);
    if (usesSparkObjectDialect(profile.driver) && change==Change::DropCascade && node.kind=="schema")
        return dropNamespaceSql(scopeSparkCatalog(profile,node.database),NamespaceKind::Schema,node.schema,true);
    if ((profile.driver==K::Hive || usesTranswarpWarehouse(profile.driver)) && change==Change::DropCascade && node.kind=="schema")
        return dropNamespaceSql(profile,NamespaceKind::Schema,node.schema,true);
    if (profile.driver==K::DatabricksSql && change==Change::DropCascade) {
        if (node.kind=="database" || node.kind=="schema") {
            auto scoped=profile;
            scoped.database=node.database;
            return dropNamespaceSql(scoped,node.kind=="database" ? NamespaceKind::Database : NamespaceKind::Schema,
                node.kind=="database" ? node.database : node.schema,true);
        }
        if (node.kind=="table" && !profile.readOnly && !isSystemCatalogNode(K::DatabricksSql,node))
            return "DROP TABLE "+databricksQualifiedName(profile,node);
    }
    if (profile.driver==K::Snowflake && change==Change::DropCascade) {
        if (node.kind=="database" || node.kind=="schema") {
            if (node.kind=="schema") profile.database=node.database;
            return dropNamespaceSql(profile,node.kind=="schema" ? NamespaceKind::Schema : NamespaceKind::Database,
                                    node.kind=="schema" ? node.schema : node.database,true);
        }
        if (node.kind=="table" && !profile.readOnly && !isSystemCatalogNode(K::Snowflake,node))
            return "DROP TABLE "+snowflakeQualifiedName(profile,node)+" CASCADE";
    }
    if ((profile.driver==K::SQLServer || usesTypedPgwireValues(profile.driver)) && node.kind=="database" && change==Change::DropCascade)
        return dropNamespaceSql(profile,NamespaceKind::Database,node.database,true);
    if (profile.driver==K::SQLServer && change==Change::DropCascade)
        return sqlServerCascadePreview(profile,node);
    if(node.kind=="sequence") {
        if(change==Change::Rename)return renameSql(original,node,newName);
        if(change==Change::Drop || change==Change::DropCascade)return sequenceDropSql(profile,node,change==Change::DropCascade);
        fail("序列不支持所选操作");
    }
    if(node.kind=="view" && original.driver==K::ClickHouse && !node.detail.isEmpty() && node.detail!="View")fail("此对象不是普通视图，请使用专用 SQL 管理");
    if(change==Change::RefreshMaterializedView)return materializedViewRefreshSql(profile,node);
    const auto kind = profile.driver;
    const auto name = tableChild(node.kind) ? node.name : node.object;
    if (name.isEmpty() || name.contains(QChar(0))) fail("请选择有效的数据库对象");
    if (profile.readOnly || profile.http.enabled) fail("此操作需要可写的直连或 SSH 连接");
    if (isCqlRelation(original.driver, node)) {
        if (change != Change::Drop) fail("此对象不支持所选操作。");
        if (isSystemKeyspace(node.schema)) fail("此菜单只操作用户键空间。");
        if (node.tableProperties.value("indexStorageView").toBool()) fail("索引内部视图请通过索引管理。");
        if (node.tableProperties.value("scyllaCdcLog").toBool()) fail("ScyllaDB CDC 日志由源表管理。");
        if (QUuid(node.key).isNull()) fail("请刷新目录并选择具有对象标识的表或物化视图。");
        return (node.kind == "view" ? "DROP MATERIALIZED VIEW " : "DROP TABLE ") + cqlRelationQualifiedName(original, node);
    }
    if (kind == K::ClickHouse && node.kind == "materializedView") {
        if (isSystemCatalogNode(kind, node)) fail("此菜单只操作用户对象");
        if (!hasClickHouseMaterializedViewIdentity(node)) fail("请刷新目录并选择具有 UUID 的物化视图");
    }
    if ((usesOracleSql(kind) || usesSchemaOnlyJdbc(kind) || usesNativePostgres(kind) || usesGaussJdbc(kind) || kind == K::SQLServer) && node.schema.isEmpty())
        fail("请刷新导航树并重新选择带有 Schema 的对象");
    const auto schema = node.schema.toLower();
    const auto db = node.database.isEmpty() ? profile.database.toLower() : node.database.toLower();
    auto scopeNode = node;
    scopeNode.database = db;
    if (((usesOracleSql(kind) || usesSchemaOnlyJdbc(kind) || kind == K::TiDB || kind == K::PolarDbX || kind == K::Dolt || kind == K::TdSql) &&
         isSystemCatalogNode(kind, scopeNode)) ||
        ((kind == K::TimescaleDb || kind == K::CockroachDb) && isSystemCatalogNode(kind,scopeNode)) ||
        ((usesNativePostgres(kind) || usesPostgresJdbcBindings(kind)) &&
            (schema.startsWith("pg_") || schema == "information_schema")) ||
        (isMySqlFamily(kind) && QStringList{"mysql","sys","information_schema","performance_schema","oceanbase"}.contains(db)) ||
        (kind == K::SQLServer && (schema == "sys" || schema == "information_schema")))
        fail("此菜单只操作用户对象");
    if (!materializedViewSettingKey(change).isEmpty()) {
        if (node.kind != "materializedView" || !materializedViewSettings(kind,node).contains(change))
            fail("此物化视图不支持所选设置");
        const auto name = viewQualifiedName(profile, node);
        const auto prefix = (kind==K::ArgoDb && node.tableProperties.value("argoMaterializedV2").toBool()
            ? QString("ALTER VIEW ") : QString("ALTER MATERIALIZED VIEW ")) + name;
        const auto value = newName.trimmed();
        if (hasOlapWorkbench(kind) && change==Change::SetMaterializedViewRefreshMode) {
            if (value!="ON DEMAND" && value!="ON COMMIT") fail("请选择手动刷新或提交时刷新。");
            if (kind==K::StarRocks) return prefix+(value=="ON COMMIT"?" REFRESH ASYNC":" REFRESH MANUAL");
            return prefix+(value=="ON COMMIT"?" REFRESH AUTO ON COMMIT":" REFRESH AUTO ON MANUAL");
        }
        if (change == Change::SetContinuousAggregateMode) {
            if (value!="true" && value!="false") fail("请选择连续聚合的数据模式。");
            return prefix + " SET (timescaledb.materialized_only = " + value + ")";
        }
        if (change == Change::CreateMaterializedViewSchedule) {
            const auto fields = value.simplified().split(' ');
            if (value.size()>128 || fields.size()<6 || fields.size()>7 ||
                !QRegularExpression("^[0-9A-Za-z?*/# ,-]+$").match(value).hasMatch())
                fail("请输入包含 6 或 7 个字段的 Quartz Cron 表达式。");
            return "CREATE SCHEDULE FOR REFRESH_MATERIALIZED_VIEW ON " + name + " CRON '" + fields.join(' ') + "'";
        }
        if (change == Change::SetMaterializedViewTaskState) {
            if (kind == K::PolarDbX) {
                bool valid = false;
                const auto id = value.section(':',1).toLongLong(&valid);
                const auto action = value.section(':',0,0);
                if (valid && id>0 && (action=="PAUSE" || action=="CONTINUE"))
                    return action + " SCHEDULE " + QString::number(id);
            } else if (value == "STOP" || value == "RESTART") {
                return value + " MATERIALIZED VIEW TASK FOR TABLE " + name;
            }
        }
        if (change == Change::SetMaterializedViewComment) {
            if (kind == K::GreatSql) {
                if (newName.size() > 2048 || newName.contains(QChar(0)))
                    fail("GreatSQL 表注释应在 2048 字符内。");
                auto escaped = newName;
                escaped.replace("\\", "\\\\");
                escaped.replace("'", "''");
                return "ALTER TABLE " + name + " COMMENT='" + escaped + "'";
            }
            if (newName.size() > 4096 || newName.contains(QChar(0)))
                fail("物化视图注释应在 4096 字符内");
            return QString(kind==K::CockroachDb ? "COMMENT ON TABLE " : "COMMENT ON MATERIALIZED VIEW ") + name + " IS " +
                (newName.isEmpty() && kind != K::Oracle ? QString("NULL") : literal(newName, kind));
        }
        if (change == Change::SetMaterializedViewOwner || change == Change::SetMaterializedViewTablespace) {
            if (value.isEmpty() || value.toUtf8().size() > 63 ||
                std::any_of(value.cbegin(), value.cend(), [](QChar c) { return c.unicode() < 32; }))
                fail("请输入有效的名称，长度上限为 63 字节");
            return prefix + (change == Change::SetMaterializedViewOwner ? " OWNER TO " : " SET TABLESPACE ") +
                quoteIdentifier(value, kind);
        }
        if (change == Change::SetMaterializedViewRefreshMethod) {
            if (value == "COMPLETE" || value == "FORCE" || (value == "FAST" && kind != K::YashanDb))
                return prefix + " REFRESH " + value;
            if (usesSchemaOnlyJdbc(kind) && value == "NEVER") return prefix + " NEVER REFRESH";
        }
        if (kind==K::Redshift && change==Change::SetMaterializedViewRefreshInterval) {
            if (!node.tableProperties.contains("refreshInterval"))
                fail("当前物化视图未报告可编辑的自动刷新间隔。");
            if (value.compare("DEFAULT",Qt::CaseInsensitive)==0) return prefix+" AUTO REFRESH YES";
            bool numeric=false;
            const auto seconds=value.toInt(&numeric);
            if (!numeric || seconds<60 || seconds>86400)
                fail("请输入 60 到 86400 秒，或输入 DEFAULT 使用服务器默认间隔。");
            return prefix+" AUTO REFRESH YES INTERVAL "+QString::number(seconds);
        }
        if (kind==K::Redshift && change==Change::SetMaterializedViewRefreshMode) {
            if (!QStringList{"YES","NO"}.contains(value)) fail("请选择 Redshift 自动刷新状态。");
            return prefix+" AUTO REFRESH "+value;
        }
        if (change==Change::SetMaterializedViewRefreshMode && usesTranswarpWarehouse(kind)) {
            if (!QStringList{"IMMEDIATE","DEFERRED"}.contains(value)) fail("请选择物化视图更新模式。");
            return prefix+" REFRESH "+value;
        }
        if (change == Change::SetMaterializedViewRefreshMode && QStringList{"COMMIT", "DEMAND"}.contains(value))
            return prefix + " REFRESH ON " + value;
        if (change==Change::SetMaterializedViewRewrite && (kind==K::Hive || usesTranswarpWarehouse(kind)) &&
            QStringList{"Y","N","ENABLE","DISABLE"}.contains(value))
            return prefix+(value=="Y" || value=="ENABLE" ? " ENABLE REWRITE" : " DISABLE REWRITE");
        if (kind==K::Oscar && change==Change::SetMaterializedViewRewrite) {
            if (node.schema.isEmpty() || isSystemCatalogNode(kind,node))
                fail("请选择神通用户 Schema 中的物化视图。");
            if (value!="N") fail("神通现有物化视图支持禁用查询重写。启用需要在创建时指定。");
        }
        if (change == Change::SetMaterializedViewRewrite && (value == "Y" || value == "N"))
            return prefix + (value == "Y" ? " ENABLE QUERY REWRITE" : " DISABLE QUERY REWRITE");
        if (change == Change::SetMaterializedViewLogging) {
            const auto mode = value.toUpper();
            if (mode == "LOGGING" || mode == "NOLOGGING") return prefix + ' ' + mode;
        }
        if (change == Change::SetMaterializedViewNestedRefresh &&
            QStringList{"INDIVIDUAL", "INCONSISTENT", "CONSISTENT"}.contains(value))
            return prefix + " REFRESH " + value;
        if (change == Change::SetMaterializedViewParallel) {
            if (value == "DEFAULT" && !isOceanBase(kind)) return prefix + " PARALLEL";
            static const QRegularExpression positive("^[1-9][0-9]{0,8}$");
            if (positive.match(value).hasMatch())
                return prefix + (value == "1" ? QString(" NOPARALLEL") : " PARALLEL " + value);
            fail(isOceanBase(kind) ? "请输入正整数，1 表示关闭并行。" :
                "请输入正整数、1（关闭并行）或 DEFAULT。");
        }
        fail("请选择数据库支持的设置值");
    }
    if(change==Change::EnableTrigger || change==Change::DisableTrigger){SourceDefinition d;d.node=node;d.creationContext={{"tableSchema",node.schema}};return triggerStateSql(profile,d,change==Change::EnableTrigger);}
    if (change == Change::Rename) return renameSql(original, node, newName);
    if (change == Change::Compile) {
        if (original.driver==K::Redshift && routine(node.kind))
            return "-- 在独立事务中验证当前 Redshift 例程定义并回滚";
        if (original.driver==K::GBase8s && (isPackageObject(node.kind) || isPackageMember(node)))
            return packageCompileSql(original,isPackageMember(node)?packageMemberBody(node):node);
        if (usesInformixObjectCatalog(original.driver)) {
            const auto specific=node.tableProperties.value("informixSpecificName").toString();
            if (!routine(node.kind) || node.schema.isEmpty() || specific.isEmpty())
                fail("编译需要从 Informix 目录确认例程的 SPECIFIC 名称。");
            return "UPDATE STATISTICS FOR SPECIFIC "+node.kind.toUpper()+" "+
                quoteIdentifier(node.schema,original.driver)+"."+quoteIdentifier(specific,original.driver);
        }
        if (original.driver==K::Firebird) {
            if (!supportsObjectCompile(K::Firebird,node.kind) || isSystemCatalogNode(K::Firebird,node) ||
                original.readOnly || original.http.enabled || node.object.trimmed().isEmpty() || node.object.contains(QChar::Null))
                fail("请选择可写连接中的 Firebird 用户例程、包或触发器。");
            if (isPackageMember(node)) return packageCompileSql(original,packageMemberBody(node));
            if (isPackageObject(node.kind)) return packageCompileSql(original,node);
            return "-- 从目录读取并原位重新编译 Firebird "+catalogObjectTypeName(node.kind)+" "+quoteIdentifier(node.object,K::Firebird);
        }
        if (original.driver==K::Teradata) {
            if (node.kind!="procedure" || isSystemCatalogNode(original.driver,node))
                fail("请选择 Teradata 用户 SQL 存储过程。");
            return "ALTER PROCEDURE "+analyticalJdbcName(original,node)+" LANGUAGE SQL COMPILE WITH SPL, WARNING";
        }
        if (original.driver == K::Db2) {
            const auto target = isPackageMember(node) ? packageMemberBody(node) : node;
            if (original.readOnly || original.http.enabled || isSystemCatalogNode(K::Db2,target) ||
                target.schema.isEmpty() || target.object.isEmpty() || target.schema.contains(QChar(0)) ||
                target.object.contains(QChar(0)) || target.schema.toUtf8().size()>128 ||
                target.object.toUtf8().size()>128)
                fail("请选择可写连接中的 Db2 用户对象。");
            if (target.kind=="packageBody" && !isPackageMember(node))
                return "-- 用目录中保存的源码和原始编译环境重新编译 Db2 包体";
            if (isPackageObject(target.kind)) return packageCompileSql(original,target);
            if (!supportsObjectCompile(K::Db2,target.kind)) fail("此对象不支持 Db2 重验证。");
            const auto specific = routine(target.kind);
            if (specific && (target.key.isEmpty() || target.key.contains(QChar(0)) ||
                target.key.toUtf8().size()>128))
                fail("Db2 例程重验证需要精确的 SPECIFIC NAME，请刷新目录。");
            return "CALL SYSPROC.ADMIN_REVALIDATE_DB_OBJECTS(" +
                literal(specific ? QString("SPECIFIC") : target.kind.toUpper(),K::Db2) + ", " +
                literal(target.schema,K::Db2) + ", " + literal(specific ? target.key : target.object,K::Db2) + ")";
        }
        if (usesTranswarpWarehouse(original.driver) && supportsObjectCompile(original.driver,node.kind))
            return "-- 使用目录中保存的源码重新编译 "+node.name;
        if(isPackageMember(node))return packageCompileSql(original,packageMemberBody(node));
        if(!supportsObjectCompile(original.driver,node.kind))fail("此对象不支持独立编译");
        if (isPackageObject(node.kind)) return packageCompileSql(original,node);
        if (isH2Family(original.driver) && node.kind=="view")
            return "ALTER VIEW "+viewQualifiedName(original,node)+" RECOMPILE";
        if (original.driver==K::IvorySql && node.kind=="view")
            return "ALTER VIEW "+viewQualifiedName(original,node)+" COMPILE";
        if (usesPostgresCatalogDdl(original.driver) || original.driver==K::YugabyteDb || original.driver==K::Doltgres || usesPostgresJdbcBindings(original.driver)) return postgresRoutineValidationPreview(original,node);
        if (original.driver == K::SQLServer)
            return "EXEC sys.sp_recompile @objname=" + literal(
                quoteIdentifier(node.schema,K::SQLServer) + "." + quoteIdentifier(node.object,K::SQLServer),K::SQLServer);
        if (original.driver == K::GoldenDb && (routine(node.kind) || node.kind=="trigger")) {
            const auto owner = node.schema.isEmpty() ? node.database : node.schema;
            if (owner.isEmpty() || owner.contains(QChar(0)))
                fail("请选择具体 GoldenDB 用户数据库中的对象。");
            return "ALTER " + keyword(node.kind) + " " + quoteIdentifier(owner,K::Oracle) + "." +
                   quoteIdentifier(node.object,K::Oracle) + " COMPILE";
        }
        if (original.driver == K::OceanBase && node.kind == "view")
            return "ALTER VIEW " + viewQualifiedName(original,node) + " COMPILE";
        if (isInterSystems(original.driver)) return "-- 通过 InterSystems 源码 API 编译所属的类";
        if (original.driver==K::XuguDb && (node.kind=="trigger" || node.kind=="view"))
            return "ALTER "+node.kind.toUpper()+" "+quoteIdentifier(node.schema,original.driver)+"."+
                quoteIdentifier(node.object,original.driver)+" RECOMPILE";
        if(routine(node.kind) && (original.driver==K::SapHana || original.driver==K::SunDb || original.driver==K::Oscar || original.driver==K::XuguDb))return vendorRoutineCompileSql(original,node);
        if(routine(node.kind) && usesGaussRoutines(original.driver))
            return "ALTER "+node.kind.toUpper()+" "+tableQualifiedName(profile,node)+" COMPILE";
        if (isPackageObject(node.kind) && original.driver == K::GoldenDb) return packageCompileSql(original,node);
        if (!supportsObjectCompile(kind, node.kind) || node.schema.isEmpty()) fail("此对象不支持独立编译");
        if(isPackageObject(node.kind))return packageCompileSql(profile,node);
        auto target = node;
        target.object = name;
        return "ALTER " + keyword(node.kind) + " " + tableQualifiedName(profile, target) + " COMPILE" +
               ((routine(node.kind) || node.kind == "trigger") && usesOracleSql(original.driver) ? " REUSE SETTINGS" : "");
    }
    const bool cascade = change == Change::DropCascade;
    if (cascade && !supportsObjectCascade(kind, node.kind)) fail("此对象不支持级联删除");
    QString sql;
    if (isInterSystems(kind) && node.kind=="view") {
        if (original.readOnly || original.http.enabled || isSystemCatalogNode(kind,node))
            fail("请选择可写命名空间中的用户视图。");
        return "DROP VIEW "+interSystemsRelationName(node,kind)+(cascade?" CASCADE":" RESTRICT");
    }
    if ((isH2Family(kind) || kind==K::HsqlDb) && cascade && node.kind=="view") return "DROP VIEW "+tableQualifiedName(profile,node)+" CASCADE";
    if (node.kind == "table") sql = "DROP TABLE " + tableQualifiedName(profile, node);
    else if (supportsSourceDesign(kind, node.kind)) sql = sourceDropSql(original, node);
    else fail("此对象不支持删除");
    if (cascade) sql += (usesOracleSql(kind) || kind == K::YashanDb || kind==K::Exasol) ? " CASCADE CONSTRAINTS" : " CASCADE";
    return sql;
}

namespace {
CatalogObjectDetails genericJdbcObjectDetails(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                                               const Cancellation& cancel) {
    CatalogObjectDetails out;
    try {
        add(out.properties,"名称",node.name.isEmpty()?node.object:node.name);
        add(out.properties,"对象类型",node.kind);
        add(out.properties,"Catalog",node.database);
        add(out.properties,"Schema",node.schema);
        const auto names=readGenericJdbcNames(db,cancel);
        if (node.database!=names.catalog) fail("JDBC 会话的 Catalog 已变化，请刷新目录。");
        if (node.kind=="schema") {
            add(out.properties,"数据库产品",names.product);
            add(out.properties,"当前 Schema",names.currentSchema);
            add(out.properties,"可串行化事务",names.serializable?"支持":"未报告");
            return out;
        }
        if (routine(node.kind)) {
            auto folder=node;
            folder.kind=node.kind=="function"?"functions":"procedures";
            folder.object.clear();
            folder.key.clear();
            const auto routines=loadJdbcCatalog(db,profile,folder,cancel);
            if (routines.truncated || routines.cancelled) fail("JDBC 例程目录未完整返回。");
            const auto found=std::find_if(routines.nodes.cbegin(),routines.nodes.cend(),[&](const auto& entry) {
                return entry.kind==node.kind && entry.object==node.object && entry.key==node.key;
            });
            if (found==routines.nodes.cend()) fail("JDBC 例程已变化，请刷新目录。");
            add(out.properties,"例程标识",found->key);
            add(out.properties,"注释",found->comment);
            if (node.key.isEmpty()) return out;
            auto parameters=*found;
            parameters.kind="parameters";
            const auto directory=loadJdbcCatalog(db,profile,parameters,cancel);
            if (directory.cancelled || directory.truncated) fail("JDBC 例程参数未完整返回。");
            for (const auto& parameter:directory.nodes)
                add(out.properties,parameter.name,parameter.detail);
            return out;
        }
        auto relation=node;
        const bool child=tableChild(node.kind);
        if (child) relation.kind=node.tableProperties.value("jdbcRelationKind","table").toString();
        const auto table=readGenericJdbcTable(db,relation,cancel);
        if (!child) {
            add(out.properties,"表类型",table.node.detail);
            add(out.properties,"注释",table.comment);
            add(out.properties,"字段数",QString::number(table.columns.size()));
            add(out.properties,"主键",table.primaryKeyName);
            for (const auto& field:table.columns) add(out.properties,field.name,field.type);
            return out;
        }
        if (node.kind=="column") {
            const auto found=std::find_if(table.columns.cbegin(),table.columns.cend(),[&](const auto& field) {
                return field.name==node.name;
            });
            if (found==table.columns.cend()) fail("JDBC 字段已变化，请刷新目录。");
            add(out.properties,"数据类型",found->type);
            add(out.properties,"可空",found->nullable?"是":"否");
            add(out.properties,"默认值",found->defaultExpression);
            add(out.properties,"注释",found->comment);
            return out;
        }
        auto folder=relation;
        folder.kind=node.kind+"s";
        const auto directory=loadJdbcCatalog(db,profile,folder,cancel);
        if (directory.cancelled || directory.truncated) fail("JDBC 表对象目录未完整返回。");
        const auto found=std::find_if(directory.nodes.cbegin(),directory.nodes.cend(),[&](const auto& entry) {
            return entry.kind==node.kind && entry.name==node.name;
        });
        if (found==directory.nodes.cend()) fail("JDBC 表对象已变化，请刷新目录。");
        add(out.properties,"关联字段",found->detail);
        for (auto it=found->tableProperties.cbegin();it!=found->tableProperties.cend();++it)
            add(out.properties,it.key(),it.value().toString());
    } catch (const std::exception& error) {
        out.cancelled=cancel->load();
        if (!out.cancelled) out.error=QString::fromUtf8(error.what());
    }
    return out;
}
}

CatalogObjectDetails readCatalogObjectDetails(Database& db, const ConnectionProfile& original,
                                              const CatalogNode& node, const Cancellation& cancel) {
    if (isGenericJdbc(original.driver)) return genericJdbcObjectDetails(db,original,node,cancel);
    if (original.driver==K::Materialize) {
        CatalogObjectDetails details;
        try {
            add(details.properties,"名称",node.name.isEmpty()?node.object:node.name);
            add(details.properties,"数据库",node.database);
            add(details.properties,"Schema",node.schema);
            if (node.kind=="database" || node.kind=="schema") {
                const auto rows=read(db,definitionSql(original,node),cancel,2);
                if (rows.rows.size()!=1) fail("Materialize 命名空间已变化。");
                add(details.properties,"所有者",rows.rows.front().value(1).toString());
            } else if (node.kind=="builtin") {
                const auto rows=read(db,"SELECT name,argument_type_ids::text,return_type_id"
                    " FROM mz_catalog.mz_functions WHERE id="+literal(node.key,original.driver),cancel,2);
                if (rows.rows.size()!=1) fail("Materialize 函数已变化。");
                add(details.properties,"参数类型 ID",rows.rows.front().value(1).toString());
                add(details.properties,"返回类型 ID",rows.rows.front().value(2).toString());
            } else if (materializeSourceKind(node.kind)) {
                const auto source=readMaterializeSource(db,node,cancel);
                details.sql=source.sql;
                add(details.properties,"目录 ID",source.node.key);
            } else if (node.kind=="index") {
                auto index=node;
                index.object=index.name;
                const auto rows=read(db,materializeDefinitionSql(index),cancel,2);
                if (rows.rows.size()!=1) fail("Materialize 索引已变化。");
                details.sql=rows.rows.front().value(1).toString();
                add(details.properties,"目录 ID",rows.rows.front().value(0).toString());
            } else {
                auto parent=node;
                parent.kind=node.kind=="column" ? node.tableProperties.value("materializeParentKind",node.tableProperties.value("parentKind","table")).toString() : node.kind;
                const auto table=readMaterializeTable(db,original,parent,cancel,true);
                details.sql=table.rawSql;
                add(details.properties,"目录 ID",table.node.key);
                if (node.kind=="column") for (const auto& field : table.columns) {
                    if (field.name!=node.name) continue;
                    add(details.properties,"类型",field.type);
                    add(details.properties,"默认值",field.defaultExpression);
                    add(details.properties,"注释",field.comment);
                    break;
                }
            }
        } catch (const std::exception& e) {
            details.cancelled=cancel->load();
            if (!details.cancelled) details.error=QString::fromUtf8(e.what());
        }
        return details;
    }
    if (original.driver==K::RisingWave) {
        CatalogObjectDetails details;
        try {
            add(details.properties,"名称",node.name.isEmpty()?node.object:node.name);
            add(details.properties,"数据库",node.database);
            add(details.properties,"Schema",node.schema);
            if (node.kind=="schema" || node.kind=="database") {
                const auto rows=read(db,definitionSql(original,node),cancel,2);
                if (rows.rows.size()!=1) fail("RisingWave 命名空间已变化。");
                add(details.properties,"所有者",rows.rows.front().value(1).toString());
            } else if (isRoutineObject(node.kind) || node.kind=="streamSource" || node.kind=="streamSink") {
                const auto source=readRisingWaveSource(db,node,cancel);
                details.sql=source.sql;
                details.warning=source.creationContext.value("readOnlyReason").toString();
            } else {
                auto relation=node;
                if (tableChild(node.kind)) {
                    relation.kind=node.tableProperties.value("risingWaveParentKind",
                        node.tableProperties.value("parentKind","table")).toString();
                    if (node.kind=="index" || node.kind=="primaryKey") relation.key.clear();
                }
                const auto table=readRisingWaveTable(db,original,relation,cancel,true);
                if (node.kind=="column") {
                    const auto field=std::find_if(table.columns.cbegin(),table.columns.cend(),[&](const auto& current) {
                        return current.name==node.name;
                    });
                    if (field==table.columns.cend()) fail("RisingWave 字段已变化。");
                    add(details.properties,"字段类型",field->type);
                    add(details.properties,"默认值",field->defaultExpression);
                    add(details.properties,"注释",field->comment);
                } else if (node.kind=="index") {
                    const auto index=std::find_if(table.objects.cbegin(),table.objects.cend(),[&](const auto& current) {
                        return current.name==node.name;
                    });
                    if (index==table.objects.cend()) fail("RisingWave 索引已变化。");
                    add(details.properties,"索引字段",index->columns.join(", "));
                    details.sql=index->sql;
                } else if (node.kind=="primaryKey") {
                    QStringList keys;
                    for (const auto column : primaryKeyColumns(table)) keys<<table.columns[column].name;
                    add(details.properties,"主键字段",keys.join(", "));
                } else {
                    add(details.properties,"字段数",QString::number(table.columns.size()));
                    add(details.properties,"注释",table.comment);
                    details.sql=table.rawSql;
                }
            }
        } catch (const std::exception& error) {
            details.cancelled=cancel->load();
            if (!details.cancelled) details.warning=QString::fromUtf8(error.what());
        }
        return details;
    }
    if (original.driver==K::CnosDb) {
        CatalogObjectDetails details;
        try {
            add(details.properties,"名称",node.name.isEmpty()?node.object:node.name);
            add(details.properties,"数据库",node.database);
            if (node.kind=="database") {
                const auto result=read(db,cnosDbDefinitionSql(node),cancel,2);
                if (!result.rows.isEmpty()) addRow(details,result);
            } else {
                const auto schema=readCnosDbTable(db,original,node,cancel,node.kind!="column");
                add(details.properties,"表引擎",schema.engine);
                if (node.kind=="column") {
                    const auto field=std::find_if(schema.columns.cbegin(),schema.columns.cend(),[&](const auto& item) {
                        return item.name==node.name;
                    });
                    if (field==schema.columns.cend()) fail("CnosDB 字段已变化，请刷新目录");
                    add(details.properties,"字段类型",field->type);
                    add(details.properties,"字段类别",field->attributes);
                    add(details.properties,"编码",field->collation);
                } else {
                    add(details.properties,"字段数",QString::number(schema.columns.size()));
                    details.sql=schema.rawSql;
                }
            }
        } catch (const std::exception& error) {
            if (!cancel->load()) details.warning=QString::fromUtf8(error.what());
        }
        return details;
    }
    if (original.driver==K::IoTDb) {
        CatalogObjectDetails details;
        try {
            add(details.properties,"名称",node.name.isEmpty()?node.object:node.name);
            add(details.properties,"数据库",node.database);
            add(details.properties,"模型",original.iotdbTable?"表模型":"树模型");
            if (node.kind=="database") {
                const auto data=read(db,iotdbDefinitionSql(original,node),cancel,2);
                if (!data.rows.isEmpty()) addRow(details,data);
                if (original.iotdbTable) details.sql=data.rows.value(0).value(1).toString();
            } else if (node.kind=="table" || node.kind=="iotdbDevice" || node.kind=="column") {
                auto relation=node;
                if (node.kind=="column") relation.kind=node.tableProperties.value("iotdbRelation",
                    original.iotdbTable?"table":"iotdbDevice").toString();
                const auto schema=readIoTDbTable(db,original,relation,cancel,node.kind!="column");
                if (node.kind=="column") {
                    const auto field=std::find_if(schema.columns.cbegin(),schema.columns.cend(),[&](const auto& current) {
                        return current.name==node.name;
                    });
                    if (field==schema.columns.cend()) fail("IoTDB 字段已变化，请刷新目录");
                    add(details.properties,"字段类型",field->type);
                    add(details.properties,"字段类别",field->attributes);
                    add(details.properties,"注释",field->comment);
                } else {
                    add(details.properties,"字段数",QString::number(schema.columns.size()));
                    add(details.properties,"注释",schema.comment);
                    if (!original.iotdbTable)
                        add(details.properties,"对齐测点",schema.node.tableProperties.value("iotdbAligned").toBool()?"是":"否");
                    details.sql=schema.rawSql;
                }
            } else if (supportsSourceDesign(original.driver,node.kind))
                details.sql=readIoTDbSource(db,original,node,cancel).sql;
        } catch (const std::exception& error) {
            if (!cancel->load()) details.warning=QString::fromUtf8(error.what());
        }
        return details;
    }
    if (node.kind == "tablespace")
        return readTablespaceDetails(db, original, node, cancel);
    if (original.driver==K::BigQuery && !isRoutineObject(node.kind)) {
        CatalogObjectDetails details;
        try {
            add(details.properties,"名称",node.name.isEmpty()?node.object:node.name);
            add(details.properties,"项目",original.database.section('.',0,0));
            add(details.properties,"数据集",node.schema);
            add(details.properties,"对象类型",node.kind=="schema" ? "数据集" : catalogObjectTypeName(node.kind));
            if (node.kind=="schema") {
                const auto metadata=readBigQueryMetadata(db,node,cancel);
                add(details.properties,"位置",metadata.detail);
                add(details.properties,"说明",metadata.comment);
                add(details.properties,"标识",metadata.tableProperties.value("id").toString());
                add(details.properties,"默认排序规则",metadata.tableProperties.value("defaultCollation").toString());
            } else {
                auto tableNode=node;
                if (tableChild(node.kind)) tableNode.kind="table";
                const auto table=readBigQueryTable(db,original,tableNode,cancel,true);
                add(details.properties,"表格类型",table.node.detail);
                if (!tableChild(node.kind)) {
                    add(details.properties,"说明",table.comment);
                    add(details.properties,"行数",table.node.tableProperties.value("numRows").toString());
                    add(details.properties,"逻辑字节数",table.node.tableProperties.value("numBytes").toString());
                    details.sql=table.rawSql;
                } else if (node.kind=="column") {
                    const auto found=std::find_if(table.columns.cbegin(),table.columns.cend(),[&](const auto& column){return column.name==node.name;});
                    if (found==table.columns.cend()) fail("BigQuery 字段已变化，请刷新目录。");
                    add(details.properties,"字段类型",found->type);
                    add(details.properties,"可为空",found->nullable ? "是" : "否");
                    add(details.properties,"默认值",found->defaultExpression);
                    add(details.properties,"说明",found->comment);
                } else if (node.kind=="primaryKey") {
                    QStringList columns;
                    for (const auto field : primaryKeyColumns(table)) columns<<table.columns[field].name;
                    add(details.properties,"字段",columns.join(", "));
                    add(details.properties,"约束执行","NOT ENFORCED");
                } else {
                    const auto found=std::find_if(table.objects.cbegin(),table.objects.cend(),[&](const auto& object) {
                        return object.name==node.name && (node.detail.isEmpty() || object.method.isEmpty() || object.method==node.detail);
                    });
                    if (found==table.objects.cend()) fail("BigQuery 索引或约束已变化，请刷新目录。");
                    if (found->kind==TableObjectKind::Index) {
                        add(details.properties,"索引类型",found->method);
                        add(details.properties,"字段",found->expression);
                        details.sql=found->sql;
                    } else {
                        add(details.properties,"字段",found->columns.join(", "));
                        add(details.properties,"引用表",found->referenceSchema+"."+found->referenceTable);
                        add(details.properties,"引用字段",found->referenceColumns.join(", "));
                        add(details.properties,"约束执行","NOT ENFORCED");
                    }
                }
            }
        } catch (const std::exception& error) {
            details.warning=QString::fromUtf8(error.what());
            details.incompleteDefinition=true;
        }
        return details;
    }
    if (original.driver==K::Access) {
        CatalogObjectDetails details;
        try {
            add(details.properties,"名称",node.name.isEmpty() ? node.object : node.name);
            add(details.properties,"对象类型",catalogObjectTypeName(node.kind));
            if (node.kind=="view" || node.kind=="accessSavedQuery") {
                details.sql=accessSavedQuery(db,node,cancel);
                add(details.properties,"Access 查询类型",node.detail);
                return details;
            }
            auto scope=node;
            scope.kind="table";
            if (node.kind!="table") scope.key.clear();
            const auto table=readAccessTable(db,scope,cancel,true);
            add(details.properties,"所属表",table.node.object);
            if (node.kind=="table") {
                details.sql=table.rawSql;
                add(details.properties,"表类型",table.node.detail);
                add(details.properties,"注释",table.comment);
                add(details.properties,"字段数量",QString::number(table.columns.size()));
                if (details.sql.isEmpty()) details.warning="此表包含 UCanAccess 无法重建的文件属性或字段类型。";
            } else if (node.kind=="column" || node.kind=="primaryKey") {
                for (const auto& column : table.columns) {
                    if (node.kind=="primaryKey") {
                        if (column.primaryKey) add(details.properties,QString::number(column.primaryKey),column.name);
                    } else if (column.name==node.name) {
                        add(details.properties,"类型",column.type);
                        add(details.properties,"默认值",column.defaultExpression);
                        add(details.properties,"注释",column.comment);
                    }
                }
            } else {
                for (const auto& item : table.objects) {
                    if (item.name!=node.name || tableObjectKindKey(item.kind)!=node.kind) continue;
                    add(details.properties,"字段",item.columns.join(", "));
                    add(details.properties,"引用表",item.referenceTable);
                    add(details.properties,"引用字段",item.referenceColumns.join(", "));
                    add(details.properties,"表达式",item.expression);
                    add(details.properties,"注释",item.comment);
                }
            }
        } catch(const std::exception& error) {
            details.cancelled=cancel->load();
            if (!details.cancelled) details.error=QString::fromUtf8(error.what());
        }
        return details;
    }
    if (original.driver==K::ManticoreSearch) {
        CatalogObjectDetails details;
        auto& properties=details.properties;
        add(properties,"名称",node.name.isEmpty() ? node.object : node.name);
        add(properties,"对象类型",catalogObjectTypeName(node.kind));
        try {
            if (node.kind=="table") {
                const auto table=readManticoreTable(db,node,cancel,false);
                add(properties,"类型",table.node.tableProperties.value("manticoreType").toString());
                add(properties,"字段数量",QString::number(table.columns.size()));
                details.sql=table.rawSql;
                const auto status=db.execute("SHOW TABLE "+manticoreTableName(node)+" STATUS",{500,1048576,32768},cancel);
                if (status.cancelled || cancel->load()) { details.cancelled=true; return details; }
                if (status.error.isEmpty() && !status.truncated && !status.cellTruncated) {
                    for (const auto& row : status.rows) add(properties,row.value(0).toString(),row.value(1).toString());
                } else details.warning=status.error.isEmpty() ? "表状态超过读取上限。" : status.error;
            } else if (node.kind=="function") {
                const auto result=read(db,manticorePreview(node,true),cancel,5000);
                const auto found=std::find_if(result.rows.cbegin(),result.rows.cend(),[&](const auto& row) {
                    return row.value(0).toString().compare("udf",Qt::CaseInsensitive)==0 && row.value(1).toString()==node.object;
                });
                if (found==result.rows.cend()) fail("Manticore 未返回当前函数，请刷新目录。");
                const auto library=found->value(2).toString();
                const auto type=found->value(4).toString().toUpper();
                add(properties,"函数库",library);
                add(properties,"当前使用量",found->value(3).toString());
                add(properties,"返回类型",type);
                if (!library.isEmpty() && QStringList{"INT","BIGINT","FLOAT","STRING"}.contains(type))
                    details.sql="CREATE FUNCTION "+manticoreName(node.object)+" RETURNS "+type+
                        " SONAME "+manticoreText(library)+";";
                details.warning="函数实现由服务器端插件库提供。";
            } else if (node.kind=="materializedView") {
                const auto view=readManticoreIngestionView(db,node,cancel);
                details.sql=view.definition;
                add(properties,"写入目标表",view.target);
                add(properties,"暂停消费",view.suspended ? "是" : "否");
            } else if (node.kind=="column" || node.kind=="index") {
                const auto result=read(db,manticorePreview(node,true),cancel,5000);
                const auto found=std::find_if(result.rows.cbegin(),result.rows.cend(),[&](const auto& row) {
                    return row.value(0).toString()==node.name;
                });
                if (found==result.rows.cend()) fail("Manticore 未返回当前字段或二级索引，请刷新目录。");
                add(properties,"所属表",node.object);
                for (qsizetype i=1;i<result.columns.size();++i)
                    add(properties,result.columns[i],found->value(i).toString());
            } else fail("当前 Manticore 对象没有属性页。");
        } catch(const std::exception& error) {
            details.cancelled=cancel->load();
            if (!details.cancelled) details.error=QString::fromUtf8(error.what());
        }
        return details;
    }
    if (usesRemoteSqliteDialect(original.driver) &&
        QStringList{"table","view","index","trigger"}.contains(node.kind)) {
        CatalogObjectDetails details;
        const auto name = node.kind=="table" || node.kind=="view" ? node.object : node.name;
        try {
            const auto definition = db.executeBound(
                "SELECT name,tbl_name,CAST(rowid AS TEXT),sql FROM main.sqlite_schema WHERE type=? AND name=?",
                {node.kind,name}, {2,1024*1024,512*1024},cancel);
            if (definition.cancelled || cancel->load()) { details.cancelled = true; return details; }
            if (!definition.error.isEmpty()) fail(definition.error);
            if (definition.truncated || definition.cellTruncated || definition.rows.size()!=1)
                fail("SQLite 目录对象已变化或定义不完整。");
            const auto& row = definition.rows.front();
            if ((!node.key.isEmpty() && row.value(2).toString()!=node.key) ||
                ((node.kind=="index" || node.kind=="trigger") && row.value(1).toString()!=node.object))
                fail("SQLite 目录对象已变化，请刷新后重试。");
            details.properties = {{"名称",name},{"所属对象",row.value(1).toString()},
                                  {"对象类型",catalogObjectTypeName(node.kind)},{"Schema","main"}};
            details.sql = row.value(3).toString();
            if (details.sql.isEmpty()) details.warning = "此索引由表约束自动生成。";
        } catch (const std::exception& error) {
            details.error = QString::fromUtf8(error.what());
        }
        return details;
    }
    if (isCqlFamily(original.driver)) {
        if (node.kind == "index") return readCqlIndexDetails(db, node, cancel);
        if (node.kind == "table" || node.kind == "view") {
            try {
                return readCqlRelationDetails(db, original, node, cancel);
            } catch (const std::exception& e) {
                CatalogObjectDetails details;
                details.cancelled = cancel->load();
                if (!details.cancelled) details.error = QString::fromUtf8(e.what());
                return details;
            }
        }
    }
    auto profile=original;if(routine(node.kind))profile.driver=routineSqlKind(profile.driver);if(node.kind=="view")profile.driver=viewSqlKind(profile.driver);
    CatalogObjectDetails details;
    auto& props = details.properties;
    if (isCqlFamily(profile.driver) && node.kind == "schema") {
        add(props, "名称", node.schema);
        add(props, "对象类型", "键空间");
        add(props, "连接", profile.name);
        try {
            const auto settings = readKeyspaceSettings(db, node.schema, cancel);
            add(props, "写入提交日志", settings.durableWrites ? "是" : "否");
            add(props, "复制策略", settings.replication.value("class").toString());
            for (auto it = settings.replication.constBegin(); it != settings.replication.constEnd(); ++it) {
                if (it.key() != "class")
                    add(props, it.key(), it.value().isArray()
                        ? QString::fromUtf8(QJsonDocument(it.value().toArray()).toJson(QJsonDocument::Compact))
                        : it.value().toVariant().toString());
            }
        } catch (const std::exception& e) {
            details.cancelled = cancel->load();
            if (!details.cancelled) details.error = QString::fromUtf8(e.what());
        }
        return details;
    }
    const auto database = node.database.isEmpty() ? profile.database : node.database;
    const auto schema = node.schema.isEmpty() && profile.driver == K::SQLite ? QString("main") :
        node.schema.isEmpty() && isMySqlFamily(profile.driver) ? database : node.schema;
    add(props, "名称", tableChild(node.kind) || node.kind == "database" || node.kind == "schema" ||
        (profile.driver==K::Kylin && node.object.isEmpty()) ? node.name : node.object);
    add(props, "对象类型", catalogObjectTypeName(node.kind));
    add(props, "连接", profile.name);
    add(props, "数据库", database.isEmpty() ? "—" : database);
    add(props, "Schema", schema.isEmpty() ? "—" : schema);
    if (profile.driver==K::Ignite2 && node.kind=="schema") {
        try {
            const auto row=db.executeBound("SELECT PREDEFINED FROM SYS.SCHEMAS WHERE SCHEMA_NAME=?",
                {schema},{2,8192,512},cancel);
            if (row.cancelled || cancel->load()) { details.cancelled=true; return details; }
            if (!row.error.isEmpty()) fail(row.error);
            if (row.rows.size()!=1 || row.truncated || row.cellTruncated)
                fail("Ignite 2 Schema 目录返回不完整。");
            add(props,"预配置 Schema",row.rows.front().value(0).toBool()?"是":"否");
        } catch (const std::exception& error) {
            details.cancelled=cancel->load();
            if (!details.cancelled) details.error=QString::fromUtf8(error.what());
        }
        return details;
    }
    if (profile.driver==K::Ignite3 &&
        (node.kind=="schema" || node.kind=="view" || (node.kind=="column" && schema=="SYSTEM"))) {
        try {
            if (node.kind=="schema") {
                const auto entry=db.executeBound("SELECT SCHEMA_ID,SCHEMA_NAME FROM SYSTEM.SCHEMAS WHERE SCHEMA_NAME=?",
                    {schema},{2,8192,2048},cancel);
                if (entry.cancelled || cancel->load()) { details.cancelled=true; return details; }
                if (!entry.error.isEmpty()) fail(entry.error);
                const auto id=entry.rows.value(0).value(0).toString();
                if (entry.rows.size()!=1 || entry.truncated || entry.cellTruncated ||
                    (!node.key.isEmpty() && node.key!=id)) fail("Ignite 3 Schema 身份已经变化。");
                add(props,"Schema 标识",id);
            } else {
                auto view=node;
                view.kind="view";
                const auto definition=readIgnite3Table(db,view,cancel,false);
                add(props,"视图标识",definition.node.key);
                add(props,"视图类型",definition.node.detail);
                if (node.kind=="view") add(props,"字段数",QString::number(definition.columns.size()));
                else {
                    const auto column=std::find_if(definition.columns.cbegin(),definition.columns.cend(),[&](const auto& field) {
                        return field.name==node.name;
                    });
                    if (column==definition.columns.cend()) fail("Ignite 3 系统视图字段已变化。");
                    add(props,"字段类型",column->type);
                    add(props,"允许 NULL",column->nullable?"是":"否");
                }
            }
        } catch (const std::exception& error) {
            details.cancelled=cancel->load();
            if (!details.cancelled) details.error=QString::fromUtf8(error.what());
        }
        return details;
    }
    if (profile.driver==K::Kylin) {
        if (node.kind=="table" || node.kind=="view" || node.kind=="column") {
            auto relation=node;
            if (node.kind=="column") relation.kind="table";
            const auto table=readKylinTable(db,profile,relation,cancel);
            add(props,"字段数",QString::number(table.columns.size()));
            if (node.kind=="column") {
                for (const auto& column:table.columns) if (column.name==node.name) {
                    add(props,"字段类型",column.type);
                    add(props,"允许 NULL",column.nullable ? "是" : "否");
                    add(props,"注释",column.comment);
                }
            }
            details.sql=kylinTableDescription(table);
        } else {
            for (auto i=node.tableProperties.cbegin();i!=node.tableProperties.cend();++i) {
                if (i.key().contains("password",Qt::CaseInsensitive) || i.key().contains("secret",Qt::CaseInsensitive)) continue;
                if (i.value().canConvert<QString>()) add(props,i.key(),i.value().toString());
            }
            if (node.kind=="kylinLogicalView") details.sql=node.tableProperties.value("created_sql").toString();
        }
        return details;
    }
    if (tableChild(node.kind)) add(props, "所属表", node.kind=="trigger" && supportsSourceDesign(profile.driver,"trigger")?node.key:node.object);
    if (routine(node.kind) && usesNativePostgres(profile.driver)) add(props, "参数签名", "(" + node.detail + ")");
    try {
        if (profile.driver==K::Impala) {
            if (node.kind=="database") {
                const auto properties=read(db,"DESCRIBE DATABASE EXTENDED "+impalaQualifiedName(profile,node),cancel,2000);
                for (const auto& row:properties.rows)
                    for (int i=0;i<properties.columns.size();++i) add(props,properties.columns[i],row.value(i).toString());
                return details;
            }
            if (node.kind=="table" || node.kind=="view") {
                const auto table=readImpalaTable(db,profile,node,cancel,true);
                for (auto property=table.node.tableProperties.cbegin();property!=table.node.tableProperties.cend();++property)
                    if (property.value().userType()!=QMetaType::QStringList) add(props,property.key(),property.value().toString());
                details.sql=table.rawSql;
                return details;
            }
        }
        if (usesTranswarpWarehouse(profile.driver) && isSourceRelation(node.kind)) {
            const auto table=readTranswarpTable(db,profile,node,cancel,true);
            for (auto property=table.node.tableProperties.cbegin();property!=table.node.tableProperties.cend();++property)
                if (property.value().userType()!=QMetaType::QStringList) add(props,property.key(),property.value().toString());
            if (node.kind=="materializedView") {
                const auto mode=table.node.tableProperties.value("refresh mode",
                    table.node.tableProperties.value("refresh type")).toString().toUpper();
                if (QStringList{"IMMEDIATE","DEFERRED"}.contains(mode)) details.settings["refreshMode"]=mode;
                const auto rewrite=table.node.tableProperties.value("rewrite enabled").toString().toUpper();
                if (QStringList{"YES","TRUE","NO","FALSE"}.contains(rewrite))
                    details.settings["rewrite"]=(rewrite=="YES" || rewrite=="TRUE") ? "Y" : "N";
            }
            details.sql=table.rawSql;
            return details;
        }
        if (usesSparkObjectDialect(profile.driver)) {
            if (node.kind=="database") {
                add(props,"Catalog",node.database);
                const auto schemas=loadSparkCatalog(db,profile,node,cancel);
                if (!schemas.error.isEmpty()) fail(schemas.error);
                add(props,"Schema 数量",QString::number(schemas.nodes.size()));
                return details;
            }
            if (node.kind=="schema") {
                const auto rows=read(db,"DESCRIBE NAMESPACE EXTENDED "+sparkNamespaceSql(profile,node),cancel,2000);
                for (const auto& row:rows.rows) add(props,row.value(0).toString(),row.value(1).toString());
                return details;
            }
            if (node.kind=="table" || node.kind=="view") {
                const auto table=readSparkTable(db,profile,node,cancel,true);
                for (auto property=table.node.tableProperties.cbegin();property!=table.node.tableProperties.cend();++property)
                    if (property.value().userType()!=QMetaType::QStringList) add(props,property.key(),property.value().toString());
                details.sql=table.rawSql;
                return details;
            }
        }
        if ((profile.driver==K::Hive || usesTranswarpWarehouse(profile.driver)) && node.kind=="schema") {
            const auto rows=read(db,"DESCRIBE DATABASE EXTENDED "+quoteIdentifier(node.schema,profile.driver),cancel,2);
            if (rows.rows.size()!=1) fail("Hive 未返回唯一的 Schema 属性。");
            for (int i=0;i<rows.columns.size();++i) add(props,rows.columns[i],rows.rows.front().value(i).toString());
            return details;
        }
        if (profile.driver==K::Hive && QStringList{"table","view","materializedView"}.contains(node.kind)) {
            const auto table=readHiveTable(db,profile,node,cancel,true);
            for (auto property=table.node.tableProperties.cbegin();property!=table.node.tableProperties.cend();++property)
                if (property.value().userType()!=QMetaType::QStringList) add(props,property.key(),property.value().toString());
            details.sql=table.rawSql;
            if (node.kind=="materializedView")
                details.settings["rewrite"]=QStringList{"YES","TRUE"}.contains(
                    table.node.tableProperties.value("rewrite enabled").toString().toUpper()) ? "Y" : "N";
            return details;
        }
        if (profile.driver==K::DatabricksSql &&
            QStringList{"database","schema","table","view","materializedView"}.contains(node.kind)) {
            const auto exact=readDatabricksObject(db,profile,node,cancel);
            add(props,"类型",exact.detail);
            add(props,"注释",exact.comment);
            for (auto it=exact.tableProperties.cbegin();it!=exact.tableProperties.cend();++it)
                add(props,it.key(),it.value().toString());
            if (node.kind!="database" && node.kind!="schema")
                details.sql=read(db,databricksDefinitionSql(profile,exact),cancel,1).rows.value(0).value(0).toString();
            return details;
        }
        if (profile.driver==K::Snowflake &&
            QStringList{"database","schema","table","view","materializedView"}.contains(node.kind)) {
            const auto exact=readSnowflakeObject(db,profile,node,cancel);
            add(props,"类型",exact.detail);
            add(props,"注释",exact.comment);
            for (const auto& [field,label]:{std::pair{"owner","所有者"},{"created_on","创建时间"},
                 {"retention_time","保留天数"},{"cluster_by","聚簇键"},{"rows","行数"},{"bytes","字节数"},
                 {"is_secure","安全视图"},{"is_managed_access","集中授权"},{"origin","来源"}})
                add(props,label,exact.tableProperties.value(field).toString());
            if (node.kind!="database" && node.kind!="schema")
                details.sql=read(db,snowflakeDefinitionSql(profile,exact),cancel,1).rows.value(0).value(0).toString();
            return details;
        }
        if (profile.driver==K::GBase8a && node.kind=="materializedView") {
            const auto definition=readGbaseMaterializedView(db,profile,node,cancel);
            details.sql=definition.sql;
            add(props,"虚拟集群",definition.node.tableProperties.value("gbaseMaterializedClusterId").toString());
            add(props,"刷新方式",definition.node.tableProperties.value("gbaseMaterializedRefreshMode").toString());
            add(props,"刷新时机",definition.node.tableProperties.value("gbaseMaterializedRefreshTime").toString());
            details.warning=definition.creationContext.value("readOnlyReason").toString();
            return details;
        }
        if (profile.driver==K::Redshift && isSourceRelation(node.kind)) {
            const auto definition=readRedshiftView(db,profile,node,cancel);
            details.sql=definition.sql;
            add(props,"视图类型",definition.node.tableProperties.value("redshiftSubtype").toString());
            add(props,"所有者",definition.node.tableProperties.value("redshiftOwner").toString());
            add(props,"注释",definition.node.comment);
            for (const auto& key:{"refreshMode","refreshInterval"})
                if (definition.node.tableProperties.contains(key))
                    details.settings[key]=definition.node.tableProperties.value(key);
            details.warning=definition.creationContext.value("readOnlyReason").toString();
            return details;
        }
        if (profile.driver == K::CockroachDb && node.kind == "materializedView") {
            const auto definition=readCockroachMaterializedView(db,profile,node,cancel);
            const auto& context=definition.creationContext;
            add(props,"所有者",context.value("owner").toString());
            add(props,"注释",context.value("comment").toString());
            details.settings={{"owner",context.value("owner").toString()},
                              {"comment",context.value("comment").toString()}};
            details.sql=definition.sql;
            return details;
        }
        if (profile.driver == K::TimescaleDb && node.kind == "materializedView") {
            if (const auto aggregate=readTimescaleContinuousAggregate(db,node,cancel)) {
                const auto context=aggregate->creationContext;
                const auto mode=context.value("timescaleMaterializedOnly").toBool();
                const auto owner=context.value("timescaleOwner").toString();
                add(props,"类型","连续聚合");
                add(props,"数据源",context.value("timescaleSource").toString());
                add(props,"物化超表",context.value("timescaleMaterialization").toString());
                add(props,"所有者",owner);
                add(props,"聚合模式",mode?QString("仅已物化数据"):QString("实时聚合"));
                details.settings={{"timescaleAggregateMode",mode?QString("true"):QString("false")},{"owner",owner}};
                details.sql=aggregate->sql;
                details.warning=context.value("readOnlyReason").toString();
                return details;
            }
            if (node.tableProperties.value("timescaleContinuous").toBool()) fail("连续聚合已变化，请刷新目录。");
        }
        if (profile.driver == K::Db2 && node.kind == "materializedView")
            return readDb2Mqt(db, profile, node, cancel);
        if (isMongoFamily(profile.driver) && (node.kind == "mongoCollection" || node.kind == "index"))
            return readMongoCollectionDetails(db, profile, node, cancel);
        if (profile.driver == K::ClickHouse && node.kind == "table") {
            const auto properties = db.executeBound(
                "SELECT engine,comment,total_rows,total_bytes,partition_key,sorting_key,primary_key,sampling_key,"
                "toString(metadata_modification_time) FROM system.tables "
                "WHERE database={ndg_b1:String} AND name={ndg_b2:String} AND NOT is_temporary",
                {database, node.object}, {2, 32768, 8192}, cancel);
            if (properties.cancelled || cancel->load()) fail("操作已停止。");
            if (!properties.error.isEmpty()) fail(properties.error);
            if (properties.rows.size() != 1 || properties.truncated || properties.cellTruncated)
                fail("未能完整读取该 ClickHouse 表的属性。");
            const QStringList names{"引擎", "注释", "目录行数", "存储大小（字节）", "分区键", "排序键",
                                    "主键", "采样键", "元数据更新时间"};
            const auto& values = properties.rows.front();
            for (int i = 0; i < names.size(); ++i) add(props, names[i], values.value(i).toString());
            try {
                const auto sql = read(db, definitionSql(profile, node) +
                    " SETTINGS format_display_secrets_in_show_and_select=0", cancel, 2);
                if (sql.rows.size() == 1 && !sql.truncated && !sql.cellTruncated)
                    details.sql = sql.rows.front().value(0).toString();
                if (details.sql.isEmpty()) details.warning = "未能读取完整建表语句。";
            } catch (const std::exception& error) {
                if (cancel->load()) throw;
                details.warning = "未能读取建表语句。" + QString::fromUtf8(error.what());
            }
            return details;
        }
        if(profile.driver==K::ClickHouse && node.kind=="view" && !node.detail.isEmpty() && node.detail!="View") {
            add(props,"引擎",node.detail);
            const auto result=read(db,definitionSql(profile,node),cancel,2);
            if(result.rows.size()!=1 || result.rows[0].value(0).toString().trimmed().isEmpty())fail("未能读取完整视图定义");
            details.sql=result.rows[0][0].toString();return details;
        }
        if(isPackageObject(node.kind)) {
            const auto d=readPackageDefinition(db,profile,node,cancel);
            details.sql=packageScript(db,profile,node,cancel);
            if(d.creationContext["wrapped"].toBool())add(props,"源码形式","Oracle WRAPPED 编码");
            if(d.creationContext.contains("validBody"))add(props,"包体有效",d.creationContext["validBody"].toString()=="1"?"是":"否");
            if(profile.driver==K::XuguDb){
                add(props,"包有效",d.creationContext["valid"].toBool()?"是":"否");
                add(props,"全部成员有效",d.creationContext["allOk"].toBool()?"是":"否");
                add(props,"创建时间",d.creationContext["created"].toString());
                add(props,"注释",d.creationContext["comments"].toString());
                details.warning="包体编译重新应用当前包体定义；虚谷仅支持整包删除。";
            }
            if(usesOraclePackages(profile.driver) && profile.driver!=K::Oscar && profile.driver!=K::PolarDbPostgres && profile.driver!=K::GoldenDb){
                try {
                    auto statusNode=node;
                    if(profile.driver==K::Db2)statusNode.kind="package";
                    addRow(details,read(db,"SELECT status AS \"状态\", created AS \"创建时间\", last_ddl_time AS \"最近 DDL\" FROM "+QString(profile.driver==K::Db2?"SYSIBMADM.ALL_OBJECTS":profile.driver==K::SunDb?"DICTIONARY_SCHEMA.ALL_OBJECTS":"all_objects")+" WHERE"+oraclePredicate(profile,statusNode,"object_name","object_type")+(profile.driver==K::Dameng || profile.driver==K::Db2?QString{}:QString(" AND subobject_name IS NULL")),cancel,2));
                    details.warning=compileMessages(db,profile,node,cancel);
                    if(node.kind=="package"){auto body=node;body.kind="packageBody";const auto messages=compileMessages(db,profile,body,cancel);if(!messages.isEmpty())details.warning+='\n'+messages;}
                }catch(const std::exception& e){if(cancel->load())throw;details.warning=QString::fromUtf8(e.what());}
            }
            if(d.creationContext.contains("packageSecurityDefiner"))add(props,"权限模式",d.creationContext["packageSecurityDefiner"].toBool()?"AUTHID DEFINER":"AUTHID CURRENT_USER");
            if(profile.driver==K::Db2){add(props,"编译 Schema",d.creationContext["db2Qualifier"].toString());add(props,"编译 PATH",d.creationContext["db2Path"].toString());if(d.creationContext["readOnlyDefinition"].toBool())details.warning=d.creationContext["readOnlyReason"].toString();}
            if (profile.driver == K::IvorySql) {
                const auto context = d.creationContext;
                add(props, "Edition", d.sql.startsWith("CREATE OR REPLACE EDITIONABLE ") ? "EDITIONABLE" : "NONEDITIONABLE");
                if (!context.value("accesssource").toString().isEmpty())
                    add(props, "访问限制", "ACCESSIBLE BY");
                if (context.value("readOnlyDefinition").toBool())
                    details.warning = context.value("readOnlyReason").toString();
            }
            add(props,"拥有者",d.creationContext["packageSourceOwner"].toString());
            if(usesTranswarpWarehouse(profile.driver)){add(props,"拥有者",d.creationContext["transwarp_owner_name"].toString());add(props,"拥有者类型",d.creationContext["transwarp_owner_type"].toString());add(props,"创建时间",d.creationContext["transwarp_create_time"].toString());}
            add(props,"SQL 模式",d.sqlMode);
            return details;
        }
        if(isPackageMember(node)){
            const auto d=readPackageMember(db,original,node,cancel);details.sql=d.sql;add(props,"所属包",node.tableProperties.value("packageName").toString());
            for(const auto& arg:d.parameters)add(props,arg.name,arg.detail);
            details.warning="当前定义和编译操作作用于完整包体；成员增删通过完整包规范和包体完成。";return details;
        }
        if (profile.driver==K::PrestoSql && node.kind=="builtin") {
            if (!node.tableProperties.contains("returnType")) fail("请刷新内置函数目录后选择重载。");
            add(props,"参数类型",node.key);
            add(props,"返回类型",node.tableProperties.value("returnType").toString());
            add(props,"函数类型",node.tableProperties.value("functionType").toString());
            add(props,"确定性",node.tableProperties.value("deterministic").toBool()?"是":"否");
            add(props,"说明",node.tableProperties.value("description").toString());
            details.sql=node.tableProperties.value("invocationSql").toString();
            return details;
        }
        if(profile.driver==K::SQLite && node.kind=="builtin") {
            const auto values=node.tableProperties;
            if(!values.contains("argumentCount") || !values.contains("functionType") || !values.contains("encoding") || !values.contains("builtin"))fail("请刷新函数目录后查看具体签名");
            const auto rows=read(db,"SELECT name AS \"名称\",narg AS \"参数数量\",builtin AS \"内置\",type AS \"种类\",enc AS \"编码\",flags AS \"标志\" FROM pragma_function_list WHERE name="+
                literal(node.object,profile.driver)+" AND narg="+QString::number(values["argumentCount"].toInt())+" AND builtin="+QString::number(values["builtin"].toInt())+
                " AND type="+literal(values["functionType"].toString(),profile.driver)+" AND enc="+literal(values["encoding"].toString(),profile.driver),cancel,2);
            if(rows.rows.size()!=1)fail("函数注册信息已变化，请刷新目录");addRow(details,rows);
            details.warning="此函数由 SQLite 或当前连接的扩展注册，仅提供属性。SQLite 不提供持久化 CREATE FUNCTION、存储过程或独立编译。";return details;
        }
        const bool teradataExternal=profile.driver==K::Teradata && node.tableProperties.value("teradataRoutineMetadataOnly").toBool();
        if(routine(node.kind) && usesJdbcDriver(profile.driver) && (!supportsSourceDesign(profile.driver,node.kind) || teradataExternal)) {
            const auto scope=teradataExternal && node.schema.isEmpty()?node.database:node.schema;
            const auto rows=db.jdbcMetadata(node.kind=="function"?JdbcMetadata::Functions:JdbcMetadata::Procedures,
                scope,node.object,{1000,4*1024*1024,32768},cancel);
            if(!rows.error.isEmpty())fail(rows.error);
            if(rows.cancelled || cancel->load()){details.cancelled=true;return details;}
            if(rows.truncated || rows.cellTruncated)fail("例程目录读取不完整");
            auto columns=rows.columns;for(auto& column:columns)column=column.toUpper();
            const auto nameColumn=columns.indexOf(node.kind=="function"?"FUNCTION_NAME":"PROCEDURE_NAME");
            const auto specificColumn=columns.indexOf("SPECIFIC_NAME");
            QueryResult selected;selected.columns=rows.columns;
            for(const auto& row:rows.rows)if(row.value(nameColumn).toString()==node.object &&
                (node.key.isEmpty() || row.value(specificColumn).toString()==node.key))selected.rows<<row;
            if(selected.rows.size()!=1)fail("目录未能唯一定位例程，请刷新后选择具体重载");
            addRow(details,selected);
            auto args=node;args.kind="parameters";args.tableProperties["routineKind"]=node.kind;
            const auto parameters=loadCatalog(db,original,args,cancel);
            if(!parameters.error.isEmpty() || parameters.truncated)fail("参数目录读取不完整："+parameters.error);
            for(const auto& arg:parameters.nodes)add(props,arg.name,arg.detail);
            details.warning="此连接提供例程元数据。完整源码编辑需要数据库专用定义适配器。";
            return details;
        }
        if(routine(node.kind) && original.driver==K::Dameng) {
            const auto d=readSourceDefinition(db,original,node,cancel);details.sql=d.sql;
            addRow(details,read(db,"SELECT status AS \"状态\",created AS \"创建时间\",last_ddl_time AS \"最近 DDL\" FROM all_objects WHERE"+oraclePredicate(profile,node,"object_name","object_type"),cancel,2));
            for(const auto& arg:d.parameters)add(props,arg.name,arg.detail);
            details.warning=routineDesignHint(original.driver);return details;
        }
        if(routine(node.kind) && hasSpecializedRoutineDesign(profile.driver)) {
            const auto d=readRoutineDefinition(db,profile,node,cancel);details.sql=d.sql;
            if(!node.key.isEmpty() && profile.driver==K::Db2)add(props,"SPECIFIC NAME",node.key);
            else if(!node.key.isEmpty() && (profile.driver==K::SapHana || profile.driver==K::Redshift))add(props,"对象 ID",node.key);
            if(profile.driver==K::HsqlDb)add(props,"SPECIFIC NAME",d.node.key);
            else if(profile.driver==K::Derby || profile.driver==K::Informix || profile.driver==K::GBase8s || profile.driver==K::XuguDb || (profile.driver==K::Databend && node.kind=="procedure"))add(props,"对象 ID",d.node.key);
            const QMap<QString,QString> labels{{"className","所属类"},{"memberName","类成员"},{"owner","所有者"},{"language","语言"},{"status","状态"},
                {"qualifier","创建 Schema"},{"path","SQL PATH"},{"created","创建时间"},{"altered","最近 DDL"},{"security","SQL SECURITY"},{"defaultSchema","默认 Schema"},{"signature","参数类型签名"},{"scope","作用域"},{"specificName","特定名称"},{"comment","注释"}};
            for(auto it=labels.cbegin();it!=labels.cend();++it)add(props,it.value(),d.creationContext[it.key()].toString());
            for(const auto& arg:d.parameters)add(props,arg.name,arg.detail);
            details.warning=d.creationContext["readOnlyDefinition"].toBool()?d.creationContext["readOnlyReason"].toString():routineDesignHint(profile.driver);return details;
        }
        if(node.kind=="sequence") {
            const auto d=readSequenceDefinition(db,profile,node,cancel);details.sql=d.sql;
            for(const auto& value:d.creationContext["properties"].toArray()){const auto prop=value.toObject();add(props,prop["name"].toString(),prop["value"].toString());}
            details.warning=supportsSequenceAlter(profile.driver)?"属性读取不消耗序列值；修改使用 ALTER，不删除重建序列。":"属性读取不消耗序列值。此连接提供序列新建、查看和删除操作。";
            return details;
        }
        if(node.kind=="trigger" && (supportsCrossDatabaseTriggers(profile.driver) || profile.driver==K::GreatSql || profile.driver==K::GoldenDb)){
            const auto d=profile.driver==K::GreatSql || profile.driver==K::GoldenDb ? readSourceDefinition(db,profile,node,cancel)
                                                    : readTriggerDefinition(db,profile,node,cancel);
            details.sql=d.sql;
            const QMap<QString,QString> labels{{"className","所属类"},{"memberName","类成员"},{"table","所属表"},{"tableSchema","表 Schema"},{"state","激活模式"},{"timing","触发时机"},{"event","触发事件"},{"functionName","触发函数"},{"functionSchema","函数 Schema"}};
            for(auto it=labels.cbegin();it!=labels.cend();++it)add(props,it.value(),d.creationContext[it.key()].toString());
            if(supportsTriggerState(profile.driver) && d.creationContext.contains("enabled"))
                add(props,"启用",d.creationContext["enabled"].toBool()?"是":"否");
            if(usesOracleTriggers(profile.driver))details.warning=compileMessages(db,profile,node,cancel);
            if(d.creationContext["readOnlyDefinition"].toBool())details.warning=d.creationContext["readOnlyReason"].toString();
            details.incompleteDefinition=d.creationContext.contains("whenInternal");
            return details;
        }
        if (supportsObjectCompile(profile.driver, node.kind) && profile.driver != K::OceanBase &&
            !usesTypedPgwireValues(profile.driver) && !isInterSystems(profile.driver) && profile.driver!=K::SQLServer && !usesGaussJdbc(profile.driver)) {
            addRow(details, read(db, "SELECT status AS \"状态\", created AS \"创建时间\", "
                "last_ddl_time AS \"最近 DDL\" FROM all_objects WHERE" +
                oraclePredicate(profile, node, "object_name", "object_type") + " AND subobject_name IS NULL", cancel, 2));
            details.warning = compileMessages(db, profile, node, cancel);
        }
        if(node.kind=="trigger" && profile.driver==K::Teradata) {
            const auto d=readSourceDefinition(db,profile,node,cancel);
            details.sql=d.sql;
            add(props,"表所在数据库",d.node.tableProperties.value("teradataSubjectDatabase").toString());
            add(props,"所属表",d.node.key);
            return details;
        }
        if (node.kind=="trigger" && isInterSystems(profile.driver)) {
            const auto definition=readSourceDefinition(db,profile,node,cancel);
            details.sql=definition.sql;
            add(props,"所属表",definition.node.key);
            add(props,"投影类",definition.creationContext.value("className").toString());
            return details;
        }
        if(node.kind=="trigger" && supportsSourceDesign(profile.driver,"trigger")){
            addRow(details,read(db,"SELECT EVENT_OBJECT_TABLE,ACTION_TIMING,EVENT_MANIPULATION,ACTION_ORDER,DEFINER,SQL_MODE,COLLATION_CONNECTION,CREATED FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA="+literal(database,profile.driver)+" AND TRIGGER_NAME="+literal(node.object,profile.driver),cancel,2));
            const auto definition=readSourceDefinition(db,profile,node,cancel);details.sql=definition.sql;return details;
        }
        if ((tableMetadataSupported(profile.driver) && (node.kind == "table" || tableChild(node.kind))) ||
            (profile.driver == K::Firebird && node.kind == "table")) {
            describeTable(db, profile, node, cancel, details);
            if (profile.driver==K::YugabyteDb && node.kind=="table" && !isSystemCatalogNode(profile.driver,node)) {
                const auto table=literal(tableQualifiedName(profile,node),profile.driver)+"::regclass";
                const auto physical=read(db,"SELECT c.relpersistence='p' AND c.relkind='r' "
                    "FROM pg_catalog.pg_class c WHERE c.oid="+table,cancel,1);
                if (physical.rows.value(0).value(0).toBool())
                    addRow(details,read(db,"SELECT num_tablets AS \"Tablet 数\", "
                        "num_hash_key_columns AS \"哈希键字段数\", is_colocated AS \"共置\", "
                        "NULLIF(tablegroup_oid::text,'0') AS \"共置组 OID\" FROM pg_catalog.yb_table_properties("+
                        table+")",cancel,1));
            }
            return details;
        }
        if (isMongoFamily(profile.driver) && node.kind == "database") {
            const auto stats = read(db, "{\"dbStats\":1}", cancel, 2);
            if (stats.rows.size() != 1 || stats.cellTruncated) fail("无法完整读取数据库统计信息");
            const auto values = QJsonDocument::fromJson(stats.rows.front().value(0).toString().toUtf8()).object();
            if (values.value("db").toString() != node.database) fail("数据库统计信息与当前对象不匹配");
            for (const auto& field : QVector<QPair<QString, QString>>{
                     {"collections", "集合"}, {"views", "视图"}, {"objects", "文档"}, {"indexes", "索引"},
                     {"dataSize", "数据大小（字节）"}, {"storageSize", "存储大小（字节）"}, {"indexSize", "索引大小（字节）"}}) {
                if (values.contains(field.first)) add(props, field.second, values.value(field.first).toVariant().toString());
            }
            return details;
        }
        if (node.kind == "database" || node.kind == "schema") {
            if (isInterSystems(profile.driver) && node.kind=="database") {
                const auto catalog=loadInterSystemsNamespaces(profile,cancel);
                if (catalog.cancelled || cancel->load()) fail("操作已停止。");
                const auto found=std::find_if(catalog.nodes.cbegin(),catalog.nodes.cend(),[&](const auto& ns) {
                    return ns.database.compare(database,Qt::CaseInsensitive)==0;
                });
                if (found==catalog.nodes.cend() || !found->tableProperties.contains("interSystemsGlobals")) {
                    details.warning=catalog.error.isEmpty()?QString("当前账号无法读取实例的命名空间配置。"):catalog.error;
                    return details;
                }
                add(props,"默认全局存储",found->tableProperties.value("interSystemsGlobals").toString());
                add(props,"默认例程存储",found->tableProperties.value("interSystemsRoutines").toString());
                add(props,"临时全局存储",found->tableProperties.value("interSystemsTempGlobals").toString());
                return details;
            }
            if (profile.driver != K::SQLite) addRow(details, read(db, definitionSql(profile, node), cancel, 2));
            if (node.kind == "database" && supportsDatabaseTablespaceMove(profile.driver) &&
                (profile.driver != K::OceanBase || supportsOceanBaseMySqlDefaultTablespace(db.serverVersion()))) {
                const auto storage = readDatabaseTablespaceSettings(db, profile, node, cancel);
                details.settings = storage.settings;
                if (storage.error.isEmpty()) add(props, "默认表空间", storage.settings.value("databaseDefault").toString().isEmpty() ? QString("继承租户设置") : storage.settings.value("databaseDefault").toString());
                else details.warning = storage.error;
                details.cancelled = storage.cancelled;
            }
            return details;
        }
        if (isTrinoFamily(profile.driver) && node.kind == "materializedView") {
            const auto definition = read(db, definitionSql(profile, node), cancel, 1);
            if (definition.truncated || definition.cellTruncated || definition.rows.size() != 1)
                fail("未能完整读取物化视图定义");
            details.sql = definition.rows.front().value(0).toString();
            return details;
        }
        if (usesNativePostgres(profile.driver) && routine(node.kind)) {
            addRow(details, read(db, "SELECT pg_get_userbyid(p.proowner) AS \"所有者\",l.lanname AS \"语言\", "
                "obj_description(p.oid,'pg_proc') AS \"注释\" FROM pg_proc p JOIN pg_language l ON l.oid=p.prolang "
                "JOIN pg_namespace n ON n.oid=p.pronamespace WHERE p.oid=" + literal(node.key, profile.driver) +
                "::oid AND n.nspname=" + literal(node.schema, profile.driver) +
                " AND p.proname=" + literal(node.object, profile.driver), cancel, 2));
        }
        if (isMySqlFamily(profile.driver) && node.kind != "materializedView") {
            const auto name = literal(node.object, profile.driver);
            const auto databaseName = literal(database, profile.driver);
            if (routine(node.kind)) {
                addRow(details, read(db, "SELECT DEFINER, SECURITY_TYPE, IS_DETERMINISTIC, SQL_DATA_ACCESS, "
                    "CREATED, LAST_ALTERED, ROUTINE_COMMENT FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA=" +
                    databaseName + " AND ROUTINE_NAME=" + name + " AND ROUTINE_TYPE=" +
                    literal(keyword(node.kind), profile.driver), cancel, 2));
            } else {
                addRow(details, read(db, "SELECT DEFINER, SECURITY_TYPE, IS_UPDATABLE, CHECK_OPTION "
                    "FROM information_schema.VIEWS WHERE TABLE_SCHEMA=" + databaseName + " AND TABLE_NAME=" +
                    name, cancel, 2));
            }
        } else if (profile.driver == K::SQLServer) {
            addRow(details, read(db, "SELECT o.type_desc, o.create_date, o.modify_date, m.uses_ansi_nulls, "
                "m.uses_quoted_identifier, m.is_schema_bound FROM sys.objects o "
                "LEFT JOIN sys.sql_modules m ON m.object_id=o.object_id WHERE o.object_id=OBJECT_ID(" +
                literal(tableQualifiedName(profile, node), profile.driver) + ")", cancel, 2));
            if (node.kind == "view") {
                const auto info = readSqlServerIndexedView(db, node, cancel);
                add(props, "索引视图", info.indexed ? "是" : "否");
                for (const auto& index : info.indexes) add(props, index.first, index.second);
            }
        } else if (node.kind == "materializedView" && profile.driver == K::GreatSql) {
            const auto metadata = read(db,
                "SELECT CASE m.BUILD_CLAUSE WHEN 1 THEN 'IMMEDIATE' ELSE 'DEFERRED' END AS 构建方式, "
                "CASE m.FLUSH_MODE WHEN 1 THEN 'FAST' ELSE 'COMPLETE' END AS 刷新方式, "
                "m.LAST_UPDATED AS 最近更新时间, t.TABLE_COMMENT AS 注释 "
                "FROM information_schema.MATERIALIZED_VIEWS m JOIN information_schema.TABLES t "
                "ON t.TABLE_SCHEMA=m.VIEW_SCHEMA AND t.TABLE_NAME=m.VIEW_NAME WHERE BINARY m.VIEW_SCHEMA=" +
                literal(database,profile.driver) + " AND BINARY m.VIEW_NAME=" + literal(node.object,profile.driver),cancel,2);
            addRow(details,metadata);
            if (metadata.rows.size()==1) details.settings["comment"] = metadata.rows.front().value(3).toString();
        } else if (node.kind == "materializedView" && profile.driver == K::PolarDbX) {
            try {
                const auto jobs = readPolarDbXViewSchedule(db,node,cancel);
                details.settings["scheduleVisible"] = true;
                if (!jobs.rows.isEmpty()) add(props,"定时刷新任务数",QString::number(jobs.rows.size()));
                if (jobs.rows.size()==1) {
                    const auto& job = jobs.rows.front();
                    const auto id = job.value(0).toString();
                    const auto state = job.value(1).toString();
                    details.settings["scheduleId"] = id;
                    details.settings["taskState"] = (state.compare("ENABLED",Qt::CaseInsensitive)==0
                        ? QString("CONTINUE:") : QString("PAUSE:")) + id;
                    add(props,"定时刷新状态",state);
                    add(props,"刷新计划",job.value(2).toString());
                    add(props,"下次刷新",job.value(3).toString());
                } else if (jobs.rows.size()>1) {
                    details.settings["multipleSchedules"] = true;
                }
            } catch (const std::exception& error) {
                if (cancel->load()) throw;
                details.warning = QString::fromUtf8(error.what());
            }
        } else if (node.kind == "materializedView" && profile.driver == K::PolarDbMySql) {
            QueryResult result;
            try {
                result = db.executeBound(
                    "SELECT REFRESH_STRATEGY,REFRESH_CONDITION,IS_STOPPED,LAST_END_TIME "
                    "FROM mysql.view_materialized_info WHERE BINARY TABLE_SCHEMA=? AND BINARY TABLE_NAME=? "
                    "AND IS_DROPPED=0",{node.database,node.object},{2,8192,1024},cancel);
            } catch (const std::exception& error) {
                result.error = QString::fromUtf8(error.what());
            }
            if (result.cancelled || cancel->load()) fail("已停止");
            if (!result.error.isEmpty()) details.warning = result.error;
            if (result.error.isEmpty() && !result.truncated && !result.cellTruncated && result.rows.size()==1) {
                const auto& row = result.rows.front();
                const auto stopped = row.value(2).toBool();
                details.settings["taskState"] = stopped ? "STOP" : "RESTART";
                add(props,"刷新方式",row.value(0).toString());
                add(props,"刷新时机",row.value(1).toString());
                add(props,"定时刷新任务",stopped ? "已暂停" : "已启用");
                add(props,"最近完成刷新",row.value(3).toString());
            }
        } else if (node.kind == "materializedView" && (usesNativePostgres(profile.driver) || usesPostgresJdbcBindings(profile.driver))) {
            const auto metadata = read(db, PostgresCatalogNames(profile.driver).qualifyCatalogSql(
                "SELECT pg_catalog.pg_get_userbyid(c.relowner), COALESCE(t.spcname,dsp.spcname), "
                "pg_catalog.obj_description(c.oid,'pg_class') FROM pg_catalog.pg_class c "
                "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
                "JOIN pg_catalog.pg_database d ON d.datname=current_database() "
                "LEFT JOIN pg_catalog.pg_tablespace t ON t.oid=c.reltablespace "
                "LEFT JOIN pg_catalog.pg_tablespace dsp ON dsp.oid=d.dattablespace "
                "WHERE c.relkind='m' AND n.nspname=") + literal(node.schema, profile.driver) +
                " AND c.relname=" + literal(node.object, profile.driver), cancel, 2);
            if (metadata.rows.size() == 1) {
                const auto& row = metadata.rows.front();
                details.settings = {{"owner", row.value(0)}, {"tablespace", row.value(1)}, {"comment", row.value(2)}};
                add(props, "所有者", row.value(0).toString());
                add(props, "表空间", row.value(1).toString());
                add(props, "注释", row.value(2).toString());
            }
        } else if (node.kind == "materializedView" && profile.driver == K::ClickHouse) {
            add(props, "物化方式", node.detail);
            add(props, "注释", node.comment);
            if (node.tableProperties["scheduledRefresh"].toBool()) {
                const auto metadata = db.executeBound(
                    "SELECT status, toString(last_success_time), toString(next_refresh_time), exception "
                    "FROM system.view_refreshes WHERE database={ndg_b1:String} AND view={ndg_b2:String}",
                    {database, node.object}, {2, 4 * 1024 * 1024, 16384}, cancel);
                if (!metadata.error.isEmpty()) details.warning = metadata.error;
                if (metadata.rows.size() == 1) {
                    const auto& row = metadata.rows.front();
                    add(props, "刷新状态", row.value(0).toString());
                    add(props, "最近成功刷新", row.value(1).toString());
                    add(props, "下次刷新", row.value(2).toString());
                    if (!row.value(3).toString().isEmpty()) details.warning = row.value(3).toString();
                }
            }
        } else if (node.kind == "materializedView" && profile.driver == K::GoldenDb) {
            const auto metadata = db.executeBound("SELECT refresh_method,refresh_mode FROM all_mviews "
                "WHERE owner=? AND mview_name=?",{node.database,node.object},{2,8192,2048},cancel);
            if (metadata.cancelled || cancel->load()) fail("操作已停止。");
            if (metadata.error.isEmpty() && !metadata.truncated && !metadata.cellTruncated && metadata.rows.size()==1) {
                const auto& row = metadata.rows.front();
                details.settings = {{"refreshMethod",row.value(0)},{"refreshMode",row.value(1)}};
                add(props,"刷新方式",row.value(0).toString());
                add(props,"刷新时机",row.value(1).toString());
            }
        } else if (node.kind == "materializedView" && profile.driver == K::YashanDb) {
            const auto metadata = db.executeBound("SELECT refresh_method,refresh_mode,rewrite_enabled,"
                "refresh_start_date,refresh_next_date,build_mode FROM SYS.ALL_MVIEWS WHERE owner=? AND mview_name=?",
                {node.schema,node.object}, {2,32768,8192}, cancel);
            if (metadata.cancelled || cancel->load()) fail("已停止");
            if (metadata.rows.size() == 1 && metadata.error.isEmpty() && !metadata.truncated && !metadata.cellTruncated) {
                const auto& row = metadata.rows.front();
                details.settings = {{"refreshMethod", row.value(0)}, {"refreshMode", row.value(1)}, {"rewrite", row.value(2)}};
                add(props, "刷新方式", row.value(0).toString());
                add(props, "刷新时机", row.value(1).toString());
                add(props, "查询重写", row.value(2).toString());
                add(props, "首次刷新", row.value(3).toString());
                add(props, "刷新间隔", row.value(4).toString());
                add(props, "构建方式", row.value(5).toString());
            }
        } else if (node.kind == "materializedView" && profile.driver == K::Dameng) {
            const auto metadata = db.executeBound("SELECT m.refresh_method,m.refresh_mode,m.staleness,"
                "m.last_refresh_date,m.rewrite_enabled FROM sys.user_mviews m WHERE SF_GET_SCHEMA_NAME_BY_ID(m.schid)=? AND m.mview_name=?",
                {node.schema,node.object}, {2,8192,1024}, cancel);
            if (metadata.cancelled || cancel->load()) fail("已停止");
            if (metadata.rows.size() == 1 && metadata.error.isEmpty() && !metadata.cellTruncated && !metadata.truncated) {
                const auto& row = metadata.rows.front();
                details.settings = {{"refreshMethod", row.value(0)}, {"refreshMode", row.value(1)},
                    {"rewriteEnabled",row.value(4)}};
                add(props, "查询重写", row.value(4).toString());
                add(props, "刷新方式", row.value(0).toString());
                add(props, "刷新时机", row.value(1).toString());
                add(props, "数据状态", row.value(2).toString());
                add(props, "最近刷新", row.value(3).toString());
            }
        } else if (node.kind == "materializedView" && profile.driver == K::OceanBaseOracle) {
            const auto metadata = read(db, "SELECT m.refresh_method,m.refresh_mode,m.rewrite_enabled,m.staleness,"
                "m.last_refresh_date,TRIM(t.degree) FROM sys.all_mviews m LEFT JOIN sys.all_tables t "
                "ON t.owner=m.owner AND t.table_name=m.container_name WHERE m.owner=" +
                literal(node.schema, profile.driver) + " AND m.mview_name=" + literal(node.object, profile.driver), cancel, 2);
            if (metadata.rows.size() == 1) {
                const auto& row = metadata.rows.front();
                details.settings.insert("parallel", row.value(5));
                add(props, "刷新方式", row.value(0).toString());
                add(props, "刷新时机", row.value(1).toString());
                add(props, "查询重写", row.value(2).toString());
                add(props, "数据状态", row.value(3).toString());
                add(props, "最近刷新", row.value(4).toString());
                add(props, "查询并行度", row.value(5).toString());
            }
        } else if (node.kind == "materializedView" && profile.driver == K::Oracle) {
            const auto metadata = read(db, "SELECT m.REFRESH_METHOD,m.REFRESH_MODE,m.REWRITE_ENABLED,m.STALENESS,"
                "m.LAST_REFRESH_DATE,CASE t.logging WHEN 'YES' THEN 'LOGGING' WHEN 'NO' THEN 'NOLOGGING' END,"
                "TRIM(t.degree),c.comments FROM all_mviews m "
                "LEFT JOIN all_tables t ON t.owner=m.owner AND t.table_name=m.container_name "
                "LEFT JOIN all_mview_comments c ON c.owner=m.owner AND c.mview_name=m.mview_name WHERE m.owner=" +
                literal(node.schema, profile.driver) + " AND m.mview_name=" + literal(node.object, profile.driver), cancel, 2);
            if (metadata.rows.size() == 1) {
                const auto& row = metadata.rows.front();
                details.settings = {{"refreshMethod", row.value(0)}, {"refreshMode", row.value(1)}, {"rewrite", row.value(2)},
                    {"logging", row.value(5)}, {"parallel", row.value(6)}, {"comment", row.value(7)}};
                add(props, "刷新方式", row.value(0).toString());
                add(props, "刷新时机", row.value(1).toString());
                add(props, "查询重写", row.value(2).toString());
                add(props, "数据状态", row.value(3).toString());
                add(props, "最近刷新", row.value(4).toString());
                add(props, "日志模式", row.value(5).toString());
                add(props, "并行度", row.value(6).toString());
                add(props, "注释", row.value(7).toString());
            }
        } else if (usesNativePostgres(profile.driver) && isSourceRelation(node.kind)) {
            addRow(details, read(db, "SELECT pg_get_userbyid(c.relowner) AS \"所有者\", "
                "obj_description(c.oid,'pg_class') AS \"注释\", "
                "CASE WHEN c.relkind='m' THEN c.relispopulated::text END AS \"已填充\" "
                "FROM pg_class c JOIN pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=" +
                literal(node.schema, profile.driver) + " AND c.relname=" + literal(node.object, profile.driver), cancel, 2));
        }
        const auto definition = readSourceDefinition(db, original, node, cancel);
        details.sql = isPackageObject(node.kind)?packageScript(db,original,node,cancel):definition.sql;
        if ((usesPostgresCatalogDdl(original.driver) || original.driver==K::YugabyteDb) && node.kind=="materializedView" &&
            definition.creationContext.contains("pgMatOid")) {
            details.sql=postgresMaterializedViewScript(definition);
            details.warning=definition.creationContext.value("readOnlyReason").toString();
            if (definition.creationContext.value("polarRefreshMode").toString()=="incremental")
                add(props,"增量刷新基线",definition.creationContext.value("polarIncrementalValid").toBool()?"有效":"待完整刷新");
        }
        if (original.driver==K::SQLServer && node.kind=="view") {
            const auto scripts=definition.creationContext.value("sqlServerViewIndexes").toArray();
            if (!scripts.isEmpty()) {
                details.sql = "SET ANSI_NULLS, ANSI_PADDING, ANSI_WARNINGS, ARITHABORT, "
                    "CONCAT_NULL_YIELDS_NULL, QUOTED_IDENTIFIER ON;\nSET NUMERIC_ROUNDABORT OFF;\nGO\n\n" +
                    details.sql;
                for (const auto& statement : scripts) details.sql+="\nGO\n\n"+statement.toString();
            }
            details.warning=definition.creationContext.value("readOnlyReason").toString();
        }
        if (node.kind == "materializedView") {
            if (profile.driver == K::Oracle || profile.driver == K::GoldenDb) {
                details.incompleteDefinition = definition.creationContext.value("queryOnly").toBool();
                add(props, "SQL 来源", details.incompleteDefinition ? "查询正文" : "原生完整定义");
                if (details.incompleteDefinition) {
                    if (!details.warning.isEmpty()) details.warning += '\n';
                    details.warning += definition.creationContext.value("definitionNotice").toString();
                }
            } else if (usesNativePostgres(profile.driver) || usesPostgresJdbcBindings(profile.driver)) {
                add(props, "SQL 来源", "根据目录中的查询定义生成");
            }
        }
        if (usesGaussCatalog(profile.driver) && definition.creationContext.contains("incremental"))
            add(props, "刷新类型", definition.creationContext["incremental"].toBool() ? "增量" : "全量");
        if (profile.driver==K::Cloudberry && node.kind=="materializedView") {
            add(props,"刷新类型",definition.creationContext["cloudberryIncremental"].toBool() ? "增量" : "全量");
            add(props,"分布方式",definition.creationContext["cloudberryDistribution"].toString());
        }
        add(props, "SQL 模式", definition.sqlMode);
        if (routine(node.kind)) {
            for (const auto& parameter : definition.parameters) add(props, parameter.name, parameter.detail);
        }
    } catch (const std::exception& error) {
        details.cancelled = cancel->load();
        if (!details.cancelled) {
            if (!details.warning.isEmpty()) details.warning += '\n';
            details.warning += QString::fromUtf8(error.what());
        }
    }
    return details;
}

void prepareDamengCascade(Database& db, const Cancellation& cancel) {
    const auto enabled = [&](const QString& statement) {
        const auto state = read(db, statement, cancel, 1);
        return state.rows.size() == 1 && state.rows.front().value(0).toInt() == 1;
    };
    const QString scope = "SELECT SYS.SF_GET_SESSION_PARA_VALUE('DROP_CASCADE_VIEW') FROM SYS.SYSDUAL";
    if (enabled(scope)) return;
    // This DDL session is isolated. Keep the instance and other sessions unchanged.
    read(db, "SELECT SYS.SF_SET_SESSION_PARA_VALUE('DROP_CASCADE_VIEW', 1) FROM SYS.SYSDUAL", cancel, 1);
    if (!enabled(scope)) fail("无法启用当前达梦会话的级联视图删除。");
}

CatalogObjectChangeResult revalidateDb2Object(Database& db, const ConnectionProfile& profile,
                                             const CatalogNode& input, const Cancellation& cancel) {
    CatalogObjectChangeResult result;
    try {
        if (profile.driver != K::Db2) fail("Db2 重验证需要 Db2 会话。");
        const auto node = isPackageMember(input) ? packageMemberBody(input) : input;
        const auto command = catalogObjectChangeSql(profile,node,Change::Compile);
        const auto schema = literal(node.schema,K::Db2);
        const auto name = literal(node.object,K::Db2);
        const bool module = isPackageObject(node.kind);
        const bool specific = routine(node.kind);
        const bool trigger = node.kind == "trigger";
        QString identitySql;
        if (module)
            identitySql = "SELECT 'Y',MODULEID,CREATE_TIME FROM SYSCAT.MODULES WHERE MODULETYPE='P' "
                "AND MODULESCHEMA=" + schema + " AND MODULENAME=" + name;
        else if (specific)
            identitySql = "SELECT VALID,CREATE_TIME FROM SYSCAT.ROUTINES WHERE ROUTINEMODULEID IS NULL "
                "AND ROUTINESCHEMA=" + schema + " AND ROUTINENAME=" + name + " AND SPECIFICNAME=" + literal(node.key,K::Db2) +
                (node.kind == "function" ? " AND ROUTINETYPE='F'" : " AND ROUTINETYPE='P'");
        else if (trigger)
            identitySql = "SELECT VALID,CREATE_TIME,TABSCHEMA,TABNAME FROM SYSCAT.TRIGGERS WHERE TRIGSCHEMA=" +
                schema + " AND TRIGNAME=" + name + (node.key.isEmpty() ? QString{} : " AND TABNAME=" + literal(node.key,K::Db2));
        else
            identitySql = "SELECT v.VALID,t.CREATE_TIME FROM SYSCAT.VIEWS v JOIN SYSCAT.TABLES t "
                "ON v.VIEWSCHEMA=t.TABSCHEMA AND v.VIEWNAME=t.TABNAME WHERE t.TYPE='V' AND v.VIEWSCHEMA=" +
                schema + " AND v.VIEWNAME=" + name;
        const auto identity = [&](const Cancellation& token) {
            const auto rows = read(db,identitySql,token,2).rows;
            if (rows.size()!=1) fail("Db2 对象已变化或目录中不可见，请刷新目录。");
            return rows.front();
        };
        const auto before = identity(cancel);
        const auto valid = before.value(0).toString().trimmed();
        if (valid == "X") fail("Db2 将此对象标记为不可运行。请在定义编辑器核对并重新保存源码。");
        if (valid.isEmpty()) fail("此 Db2 对象的实现由外部程序管理。");
        const auto called = db.execute(command,{16,131072,8192},cancel);
        if (called.cancelled || cancel->load()) { result.cancelled = true; return result; }
        result.error = called.error;
        const auto after = identity(cancel);
        if (before.mid(1) != after.mid(1)) fail("Db2 对象在重验证期间已变化，请刷新目录核对。");
        const QString invalid = module ? "OBJECTMODULENAME=" + name :
            "OBJECTMODULENAME IS NULL AND OBJECTNAME=" + (specific ? literal(node.key,K::Db2) : name) +
            " AND OBJECTTYPE=" + literal(specific ? QString("F") : trigger ? QString("B") : QString("V"),K::Db2);
        const auto failures = read(db,"SELECT OBJECTNAME,SQLSTATE,LINENUMBER,ERRORMESSAGE FROM SYSCAT.INVALIDOBJECTS "
            "WHERE OBJECTSCHEMA=" + schema + " AND " + invalid +
            " ORDER BY OBJECTNAME,LINENUMBER FETCH FIRST 25 ROWS ONLY",cancel,25).rows;
        QStringList diagnostics;
        for (const auto& row : failures)
            diagnostics << QString("%1 · %2 · 行 %3 · %4").arg(row.value(0).toString(),row.value(1).toString(),
                row.value(2).toString(),row.value(3).toString());
        result.diagnostics = diagnostics.join('\n');
        if (result.error.isEmpty() && (!failures.isEmpty() || after.value(0).toString().trimmed()!="Y"))
            result.error = "Db2 目录中仍有未通过重验证的定义。";
        result.applied = result.error.isEmpty();
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        if (!result.cancelled) {
            if (!result.error.isEmpty()) result.error += '\n';
            result.error += QString::fromUtf8(error.what());
        }
    }
    return result;
}

CatalogObjectChangeResult changeCatalogObject(const ConnectionProfile& profile, const CatalogNode& node,
                                              Change change, const Cancellation& cancel, const QString& newName) {
    const auto rename = change == Change::Rename ? objectRename(profile.driver, node.kind).method : RenameMethod::Unsupported;
    if (rename == RenameMethod::SqliteView) return renameSqliteView(profile, node, newName, cancel);
    if (rename == RenameMethod::SqlServerView) return renameSqlServerView(profile, node, newName, cancel);
    if (rename == RenameMethod::Db2) return renameDb2Object(profile, node, newName, cancel);
    CatalogObjectChangeResult result;
    try {
        if (isGenericJdbc(profile.driver) && supportsSourceDesign(profile.driver,node) && change==Change::Drop) {
            catalogObjectChangeSql(profile,node,change);
            auto connection=profile;
            connection.advanced.initialSql.clear();
            const auto before=[&] {
                const auto db=connectDatabase(connection);
                return readSourceDefinition(*db,connection,node,cancel);
            }();
            const auto drop=applySourceChanges(connection,before,node,{},true,cancel);
            result.applied=drop.applied;
            result.cancelled=drop.cancelled;
            result.error=drop.error;
            if (drop.partial) result.diagnostics="删除结果待核对，请刷新目录。";
            return result;
        }
        if (profile.driver==K::Trino && node.kind=="function" && change==Change::Compile) {
            auto target=scopeDatabase(profile,node);
            target.advanced.initialSql.clear();
            auto database=connectDatabase(target);
            validateTrinoRoutine(*database,target,node,cancel);
            result.applied=true;
            return result;
        }
        if (profile.driver==K::GBase8a && node.kind=="materializedView" &&
            (change==Change::RefreshMaterializedView || change==Change::Drop)) {
            auto target=scopeDatabase(profile,node);
            target.advanced.initialSql.clear();
            auto database=connectDatabase(target);
            const auto actual=readGbaseMaterializedView(*database,target,node,cancel);
            read(*database,gbaseMaterializedViewCommand(target,actual.node,change==Change::RefreshMaterializedView),cancel);
            result.applied=true;
            return result;
        }
        if (profile.driver==K::H2 && node.kind=="materializedView" && change==Change::RefreshMaterializedView) {
            const auto sql=materializedViewRefreshSql(profile,node);
            auto target=profile;
            target.advanced.initialSql.clear();
            auto database=connectDatabase(target);
            if (!h2MaterializedViews(database->serverVersion())) fail("当前 H2 版本不支持物化视图。");
            auto scope=node;
            scope.kind="materializedViews";
            const auto catalog=readH2Relations(*database,scope,cancel);
            if (catalog.truncated || !catalog.error.isEmpty() || std::none_of(catalog.nodes.cbegin(),catalog.nodes.cend(),
                [&](const auto& view){return view.object==node.object;})) fail("物化视图已变化，请重新选择。");
            read(*database,sql,cancel);
            result.applied=true;
            return result;
        }
        if (isTrinoFamily(profile.driver) && node.kind=="materializedView" && change==Change::RefreshMaterializedView) {
            const auto sql=materializedViewRefreshSql(profile,node);
            auto target=scopeDatabase(profile,node);
            target.advanced.initialSql.clear();
            auto database=connectDatabase(target);
            readSourceDefinition(*database,target,node,cancel);
            read(*database,sql,cancel);
            result.applied=true;
            return result;
        }
        if (profile.driver==K::Redshift && routine(node.kind) && change==Change::Compile) {
            auto target=profile;
            target.advanced.initialSql.clear();
            auto database=connectDatabase(target);
            validateRedshiftRoutine(*database,target,node,cancel);
            result.applied=true;
            return result;
        }
        if (profile.driver==K::Redshift && node.kind=="materializedView" &&
            (change==Change::RefreshMaterializedView || !materializedViewSettingKey(change).isEmpty())) {
            auto target=profile;
            target.advanced.initialSql.clear();
            auto database=connectDatabase(target);
            const auto actual=readRedshiftView(*database,target,node,cancel);
            if (actual.node.tableProperties.value("redshiftSubtype").toString()!="MATERIALIZED VIEW")
                fail("请选择 Redshift 原生物化视图。");
            read(*database,catalogObjectChangeSql(target,actual.node,change,newName),cancel);
            result.applied=true;
            return result;
        }
        if (profile.driver==K::Oscar && node.kind=="materializedView" &&
                (change==Change::RefreshMaterializedView || change==Change::SetMaterializedViewRewrite)) {
            auto target=profile;
            target.advanced.initialSql.clear();
            const auto statement=catalogObjectChangeSql(target,node,change,newName);
            auto local=connectDatabase(target);
            const auto before=readOscarView(*local,target,node,cancel);
            read(*local,statement,cancel);
            result.applied=true;
            if (change==Change::SetMaterializedViewRewrite) {
                const auto actual=readOscarView(*local,target,before.node,cancel);
                if (actual.node.tableProperties.value("rewrite").toString()!="N")
                    fail("已提交神通查询重写设置，请重新读取服务器状态。");
            }
            return result;
        }
        if (change==Change::Drop &&
            (((profile.driver==K::SunDb || profile.driver==K::XuguDb) && (node.kind=="view" || routine(node.kind))) ||
             ((profile.driver==K::Oscar || profile.driver==K::Redshift) && isSourceRelation(node.kind)) ||
             (profile.driver==K::Redshift && routine(node.kind)))) {
            if (profile.readOnly || profile.http.enabled || isSystemCatalogNode(profile.driver,node))
                fail("请选择可写的用户对象。");
            auto target=profile;
            target.advanced.initialSql.clear();
            auto local=connectDatabase(target);
            const auto before=readSourceDefinition(*local,target,node,cancel);
            local.reset();
            const auto removed=applySourceChanges(target,before,before.node,{},true,cancel);
            result.applied=removed.applied;
            result.cancelled=removed.cancelled;
            result.error=removed.error;
            result.diagnostics=removed.warning;
            return result;
        }
        if (usesInformixObjectCatalog(profile.driver) && change==Change::Drop &&
            (isSourceRelation(node.kind) || node.kind=="trigger" || (routine(node.kind) && !isPackageMember(node)))) {
            const auto target=informixObjectProfile(profile,node);
            auto local=connectDatabase(target);
            const auto before=readSourceDefinition(*local,target,node,cancel);
            local.reset();
            const auto removed=applySourceChanges(target,before,before.node,{},true,cancel);
            result.applied=removed.applied;
            result.error=removed.error;
            result.cancelled=removed.cancelled;
            return result;
        }
        if (profile.driver==K::Firebird && change==Change::Compile) {
            catalogObjectChangeSql(profile,node,change);
            auto target=profile;
            target.advanced.initialSql.clear();
            auto db=connectDatabase(target);
            if (isPackageMember(node) || isPackageObject(node.kind)) {
                const auto package=isPackageMember(node) ? packageMemberBody(node) : node;
                recompileFirebirdPackage(*db,target,package,cancel);
                result.applied=true;
                return result;
            }
            const auto before=readSourceDefinition(*db,target,node,cancel);
            db.reset();
            const auto compiled=applySourceChanges(target,before,before.node,before.sql,false,cancel);
            result.applied=compiled.applied;
            result.cancelled=compiled.cancelled;
            result.error=compiled.error;
            result.diagnostics=QStringList{compiled.refreshError,compiled.warning}.join('\n').trimmed();
            return result;
        }
        if (profile.driver == K::Db2 && change == Change::Compile) {
            catalogObjectChangeSql(profile,node,change);
            auto target = scopeDatabase(profile,node);
            target.advanced.initialSql.clear();
            auto db = connectDatabase(target);
            if (node.kind=="packageBody") {
                const auto before = readPackageDefinition(*db,target,node,cancel);
                const auto refreshed = applyPackageChanges(*db,target,before,before.node,before.sql,false,cancel);
                result.applied = refreshed.applied;
                result.cancelled = refreshed.cancelled;
                result.error = refreshed.error;
                result.diagnostics = refreshed.refreshError;
                return result;
            }
            return revalidateDb2Object(*db,target,node,cancel);
        }
        if ((profile.driver==K::SQLServer || usesTypedPgwireValues(profile.driver)) && node.kind=="database" && change==Change::DropCascade) {
            const auto dropped=dropNamespace(profile,NamespaceKind::Database,node.database,cancel,true);
            result.error=dropped.error;
            result.applied=dropped.applied;
            result.cancelled=dropped.cancelled;
            return result;
        }
        if (profile.driver==K::GBase8s && change==Change::RefreshMaterializedView) {
            const auto statement=materializedViewRefreshSql(profile,node);
            const auto target=informixObjectProfile(profile,node,InformixSqlMode::Oracle);
            auto local=connectDatabase(target);
            readInformixSource(*local,node,cancel);
            const auto refreshed=local->execute(statement,{},cancel);
            result.cancelled=refreshed.cancelled;
            result.error=refreshed.error;
            result.applied=!result.cancelled && result.error.isEmpty();
            return result;
        }
        if (profile.driver==K::GBase8s && change==Change::Compile &&
            (isPackageObject(node.kind) || isPackageMember(node))) {
            const auto object=isPackageMember(node)?packageMemberBody(node):node;
            const auto target=informixObjectProfile(profile,object,InformixSqlMode::Oracle);
            auto local=connectDatabase(target);
            verifyPackageWriteScope(*local,target,object,cancel);
            QVector<CatalogNode> parts{object};
            if (object.kind=="package") {
                const auto catalog=loadPackageCatalog(*local,target,object,cancel);
                if (catalog.cancelled || catalog.truncated || !catalog.error.isEmpty())
                    fail(catalog.error.isEmpty()?"无法读取 GBase 8s 程序包的完整目录。":catalog.error);
                parts=catalog.nodes;
            }
            QVector<SourceDefinition> definitions;
            for (const auto& part:parts) definitions<<readPackageDefinition(*local,target,part,cancel);
            for (const auto& definition:definitions) {
                const auto compiled=applyPackageChanges(*local,target,definition,definition.node,definition.sql,false,cancel);
                if (!compiled.applied || !compiled.error.isEmpty() || !compiled.refreshError.isEmpty()) {
                    result.error=!compiled.error.isEmpty()?compiled.error:compiled.refreshError;
                    result.cancelled=compiled.cancelled;
                    result.diagnostics=compiled.warning;
                    return result;
                }
                result.applied=true;
            }
            return result;
        }
        if (profile.driver==K::Derby && change==Change::Drop &&
            (node.kind=="view" || node.kind=="trigger" || routine(node.kind))) {
            if (profile.readOnly || profile.http.enabled || isSystemCatalogNode(profile.driver,node))
                fail("请选择可写 Derby 连接中的用户对象。");
            auto target=profile;
            target.advanced.initialSql.clear();
            auto db=connectDatabase(target);
            const auto definition=readSourceDefinition(*db,target,node,cancel);
            db.reset();
            const auto outcome=applySourceChanges(target,definition,definition.node,{},true,cancel);
            result.applied=outcome.applied;
            result.cancelled=outcome.cancelled;
            result.error=outcome.error;
            result.diagnostics=outcome.warning;
            return result;
        }
        if (usesInformixObjectCatalog(profile.driver) && change==Change::Compile) {
            if (profile.readOnly || !routine(node.kind) || isSystemCatalogNode(profile.driver,node))
                fail("请选择可写的 Informix 例程。");
            const auto target=informixObjectProfile(profile,node);
            auto local=connectDatabase(target);
            if (!node.database.isEmpty() && informixDatabase(*local,cancel)!=node.database)
                fail("JDBC 会话未连接到所选 Informix 数据库。");
            const auto definition=readVendorRoutine(*local,target,node,cancel);
            if (profile.driver==K::GBase8s && definition.creationContext.value("informixOracleSyntax").toBool()) {
                local.reset();
                const auto configured=informixObjectProfile(profile,node,InformixSqlMode::Oracle);
                const auto compiled=applyVendorRoutine(configured,definition,definition.node,definition.sql,false,cancel);
                result.cancelled=compiled.cancelled;
                result.error=compiled.error;
                result.applied=compiled.applied;
                result.diagnostics=compiled.warning;
                return result;
            }
            const auto compiled=local->execute(catalogObjectChangeSql(target,definition.node,change),{},cancel);
            result.cancelled=compiled.cancelled;
            result.error=compiled.error;
            result.applied=!result.cancelled && result.error.isEmpty();
            return result;
        }
        if (usesTranswarpWarehouse(profile.driver) && change==Change::Compile) {
            if (profile.readOnly || !supportsObjectCompile(profile.driver,node.kind) || isSystemCatalogNode(profile.driver,node))
                fail("请选择可写的用户例程或程序包。");
            auto target=scopeDatabase(profile,node);
            target.advanced.initialSql.clear();
            auto db=connectDatabase(target);
            QVector<CatalogNode> parts{isPackageMember(node) ? packageMemberBody(node) : node};
            if (node.kind=="package") {
                auto package=loadPackageCatalog(*db,target,node,cancel);
                if (!package.error.isEmpty() || package.truncated || package.cancelled || package.nodes.isEmpty())
                    fail("未能完整取得程序包源码。");
                parts=std::move(package.nodes);
            }
            QVector<SourceDefinition> definitions;
            for (const auto& part:parts) definitions<<readSourceDefinition(*db,target,part,cancel);
            db.reset();
            int compiled=0;
            for (const auto& definition:definitions) {
                const auto outcome=applySourceChanges(target,definition,definition.node,definition.sql,false,cancel);
                if (!outcome.applied || !outcome.error.isEmpty() || outcome.cancelled) {
                    result.error=QString("已重新编译 %1/%2 项。%3").arg(compiled).arg(definitions.size()).arg(outcome.error);
                    result.cancelled=outcome.cancelled;
                    return result;
                }
                ++compiled;
            }
            result.applied=true;
            return result;
        }
        if(isInterSystems(profile.driver) && change==Change::Compile) {
            if(profile.readOnly || profile.http.enabled || !supportsObjectCompile(profile.driver,node.kind))
                fail("此对象编译需要可写的 InterSystems 连接。");
            if (profile.driver==K::Cache && profile.interSystemsAtelierPort==0)
                fail("请在连接的高级设置中填写 Atelier 源码 API 端口。");
            auto target=scopeDatabase(profile,node);
            target.advanced.initialSql.clear();
            auto db=connectDatabase(target);
            const auto compiled=compileIrisSource(*db,target,node,cancel);
            result.error=compiled.error;result.cancelled=compiled.cancelled;result.applied=result.error.isEmpty() && !result.cancelled;return result;
        }
        if (usesInformixObjectCatalog(profile.driver) && node.kind=="sequence") {
            auto target=informixObjectProfile(profile,node);
            auto local=connectDatabase(target);
            if (node.database.isEmpty() || informixDatabase(*local,cancel)!=node.database)
                fail("JDBC 会话未连接到所选 Informix 数据库。");
            const auto sequence=readSequenceDefinition(*local,target,node,cancel);
            if (!sequence.exists || (!node.key.isEmpty() && sequence.node.key!=node.key))
                fail("序列已变化，请刷新目录。");
            const auto changed=local->execute(catalogObjectChangeSql(target,sequence.node,change,newName),{},cancel);
            result.cancelled=changed.cancelled;
            result.error=changed.error;
            result.applied=!result.cancelled && result.error.isEmpty();
            return result;
        }
        auto sql = catalogObjectChangeSql(profile, node, change, newName);
        if (cancel->load()) { result.cancelled = true; return result; }
        if (isInterSystems(profile.driver) && node.kind=="view" && (change==Change::Drop || change==Change::DropCascade)) {
            auto target=scopeDatabase(profile,node);
            target.advanced.initialSql.clear();
            auto database=connectDatabase(target);
            const auto live=readInterSystemsView(*database,target,node,cancel);
            if (live.node.key.isEmpty() || (!node.key.isEmpty() && live.node.key!=node.key) ||
                live.creationContext.value("readOnlyDefinition").toBool())
                fail("视图身份已变化或由投影类管理。");
            read(*database,sql,cancel);
            result.applied=true;
            return result;
        }
        auto targetProfile = profile;
        if (profile.driver==K::BigQuery || isStreamingSql(profile.driver)) {
            targetProfile=scopeDatabase(profile,node);
            targetProfile.advanced.initialSql.clear();
        }
        const bool damengCascade = profile.driver == K::Dameng && change == Change::DropCascade &&
            (node.kind == "table" || node.kind == "view");
        const bool heatWaveRefresh = usesStandardMySqlDialect(profile.driver) && change == Change::RefreshMaterializedView;
        const bool checkedViewRename = (profile.driver == K::CustomMySql || profile.driver == K::TiDB || profile.driver == K::OceanBase ||
            profile.driver == K::PolarDbMySql || profile.driver == K::PolarDbXStandard || profile.driver == K::GreatSql ||
            profile.driver == K::Dolt || profile.driver == K::GoldenDb) && node.kind == "view" && change == Change::Rename;
        const bool polarView = profile.driver == K::PolarDbMySql && node.kind == "materializedView";
        const bool polarXView = profile.driver == K::PolarDbX && node.kind == "materializedView";
        const bool greatSqlView = profile.driver == K::GreatSql && node.kind == "materializedView";
        const bool oceanBaseRefresh = profile.driver == K::OceanBase && change == Change::RefreshMaterializedView;
        if (oceanBaseRefresh) targetProfile.database = node.database;
        if (damengCascade || heatWaveRefresh || checkedViewRename || oceanBaseRefresh || polarView || polarXView || greatSqlView ||
            (profile.driver == K::GreatSql && node.kind == "trigger") ||
            (profile.driver == K::PolarDbXStandard && node.kind == "sequence") ||
            (profile.driver == K::TiDB && change == Change::Rename)) targetProfile.advanced.initialSql.clear();
        if (profile.driver == K::Dolt || profile.driver==K::Doltgres || usesTranswarpWarehouse(profile.driver)) {
            targetProfile=scopeDatabase(profile,node);
            targetProfile.advanced.initialSql.clear();
        }
        if (profile.driver == K::GoldenDb) {
            if (!node.database.isEmpty()) targetProfile.database = node.database;
            targetProfile.advanced.initialSql.clear();
        }
        if ((profile.driver == K::SQLServer && (change == Change::Compile || change == Change::DropCascade)) ||
            ((usesPostgresCatalogDdl(profile.driver) || profile.driver==K::YugabyteDb) && change == Change::Compile) ||
            (profile.driver == K::TimescaleDb && node.kind == "materializedView") ||
            profile.driver==K::PolarDbPostgres || profile.driver==K::IvorySql || usesGaussWireCatalog(profile.driver) ||
            usesPostgresCoordinator(profile.driver) || usesPostgresJdbcBindings(profile.driver) || isDistributedPostgres(profile.driver)) {
            targetProfile.advanced.initialSql.clear();
            if (!node.database.isEmpty()) targetProfile.database = node.database;
        }
        if (profile.driver==K::Exasol) targetProfile.advanced.initialSql.clear();
        if (profile.driver==K::KwDb) {
            if (!node.database.isEmpty()) targetProfile.database=node.database;
            targetProfile.advanced.initialSql.clear();
        }
        auto db = connectDatabase(targetProfile);
        if (profile.driver==K::Materialize && (materializeSourceKind(node.kind) || node.kind=="table" || node.kind=="index") &&
            (change==Change::Drop || change==Change::DropCascade || change==Change::Rename)) {
            const auto identity=read(*db,materializeDefinitionSql(node),cancel,2);
            if (identity.rows.size()!=1) fail("Materialize 对象身份已变化，请刷新目录。");
        }
        if (profile.driver==K::RisingWave && supportsSourceDesign(profile.driver,node.kind) &&
            (change==Change::Drop || change==Change::DropCascade || change==Change::Rename)) {
            const auto definition=readRisingWaveSource(*db,node,cancel);
            sql=catalogObjectChangeSql(targetProfile,definition.node,change,newName);
        }
        if (profile.driver==K::Exasol && node.kind=="function" && change==Change::Drop) {
            const auto baseline=readSourceDefinition(*db,targetProfile,node,cancel);
            db.reset();
            const auto outcome=applySourceChanges(targetProfile,baseline,node,{},true,cancel);
            result.applied=outcome.applied;
            result.cancelled=outcome.cancelled;
            result.error=outcome.error;
            return result;
        }
        if (profile.driver==K::Exasol && change==Change::Rename && (node.kind=="view" || node.kind=="function")) {
            const auto begin=db->transaction(TransactionAction::Begin,cancel);
            if (begin.cancelled || cancel->load()) fail("Exasol 重命名已停止。");
            if (!begin.error.isEmpty()) fail(begin.error);
            try {
                readSourceDefinition(*db,targetProfile,node,cancel);
                read(*db,sql,cancel);
                const auto commit=db->transaction(TransactionAction::Commit,cancel);
                if (commit.cancelled || cancel->load()) fail("Exasol 重命名已停止，请重新读取对象。");
                if (!commit.error.isEmpty()) fail(commit.error);
                result.applied=true;
                return result;
            } catch (...) {
                try { db->transaction(TransactionAction::Rollback,cancellation()); } catch (...) {}
                throw;
            }
        }
        if (profile.driver==K::Doltgres && change!=Change::Compile) prepareDoltgresWrite(*db,targetProfile.database,cancel);
        if (hasGaussDatabaseNode(profile.driver) || usesPostgresDatabaseCatalogJdbc(profile.driver) ||
            usesGaussWireCatalog(profile.driver) || usesPostgresCoordinator(profile.driver))
            requirePostgresJdbcDatabase(*db,node.database,cancel,profile.driver);
        if (profile.driver==K::CockroachDb && node.kind=="materializedView")
            readCockroachMaterializedView(*db,targetProfile,node,cancel);
        if (profile.driver==K::YugabyteDb && node.kind=="materializedView")
            readPostgresMaterializedView(*db,targetProfile,node,cancel);
        if (profile.driver == K::TimescaleDb && node.kind == "materializedView" &&
            (change == Change::RefreshMaterializedView || change == Change::SetContinuousAggregateMode ||
             node.tableProperties.value("timescaleContinuous").toBool())) {
            const auto aggregate=readTimescaleContinuousAggregate(*db,node,cancel);
            if (!aggregate && (node.tableProperties.value("timescaleContinuous").toBool() ||
                change == Change::SetContinuousAggregateMode)) fail("连续聚合已变化，请刷新目录。");
            if (aggregate && change == Change::RefreshMaterializedView) {
                const auto schema=timescaleExtensionSchema(*db,cancel);
                sql="CALL " + quoteIdentifier(schema,profile.driver) + ".refresh_continuous_aggregate(" +
                    literal(viewQualifiedName(profile,node),profile.driver) + "::regclass, NULL, NULL)";
            }
        }
        if (profile.driver==K::OpenTenBase && node.kind=="packageBody" && change==Change::Drop) {
            const auto before=readPackageDefinition(*db,targetProfile,node,cancel);
            const auto removed=applyPackageChanges(*db,targetProfile,before,node,{},true,cancel);
            result.applied=removed.applied;
            result.cancelled=removed.cancelled;
            result.error=removed.error;
            result.diagnostics=removed.warning;
            return result;
        }
        if (profile.driver == K::SQLServer && change == Change::DropCascade) {
            executeSqlServerCascade(*db,targetProfile,node,cancel);
            result.applied=true;
            return result;
        }
        if (profile.driver==K::IvorySql && node.kind=="view" && change==Change::Compile) {
            const auto definition=readSourceDefinition(*db,targetProfile,node,cancel);
            const auto mode=definition.creationContext.value("ivoryForceViewMode").toString();
            if (!mode.isEmpty()) {
                if (!QStringList{"normal","lowercase","interchange"}.contains(mode))
                    fail("请重新读取 IvorySQL 视图的创建模式。");
                read(*db,"SET ivorysql.identifier_case_switch = "+mode,cancel);
                read(*db,sql,cancel);
            }
            result.applied=true;
            return result;
        }
        if ((profile.driver==K::Kingbase || profile.driver==K::HighGo || profile.driver==K::Vastbase ||
             profile.driver==K::OpenTenBase) && change==Change::Compile &&
            (isPackageObject(node.kind) || isPackageMember(node))) {
            const auto target=isPackageMember(node) ? packageMemberBody(node) : node;
            verifyPackageWriteScope(*db,targetProfile,target,cancel);
            readPackageDefinition(*db,targetProfile,target,cancel);
            read(*db,packageCompileSql(targetProfile,target),cancel);
            result.applied=true;
            return result;
        }
        if ((profile.driver==K::IvorySql || profile.driver==K::OpenGauss || profile.driver==K::GaussDb || profile.driver==K::UxDb || profile.driver==K::GBase8c) && change==Change::Compile &&
            (isPackageObject(node.kind) || isPackageMember(node))) {
            validateStoredPgPackage(*db,targetProfile,isPackageMember(node) ? packageMemberBody(node) : node,cancel);
            result.applied=true;
            return result;
        }
        if (profile.driver==K::PolarDbPostgres && change==Change::Compile &&
            (isPackageObject(node.kind) || isPackageMember(node))) {
            requirePolarPackageVersion(*db,cancel,"2.0.14.22.48.0","独立编译包");
            const auto target=isPackageMember(node) ? packageMemberBody(node) : node;
            verifyPackageWriteScope(*db,targetProfile,target,cancel);
            readPackageDefinition(*db,targetProfile,target,cancel);
            read(*db,sql,cancel);
            result.applied=true;
            return result;
        }
        if ((usesPostgresCatalogDdl(profile.driver) || profile.driver==K::YugabyteDb || profile.driver==K::Doltgres || usesPostgresJdbcBindings(profile.driver)) && change == Change::Compile) {
            validatePostgresRoutine(*db,targetProfile,node,cancel);
            result.applied = true;
            return result;
        }
        if (profile.driver == K::SQLServer && change == Change::Compile) {
            const auto current = db->executeBound(
                "SELECT DB_NAME(),SCHEMA_NAME(schema_id),name,type,object_id FROM sys.objects "
                "WHERE schema_id=SCHEMA_ID(?) AND name=? AND is_ms_shipped=0",
                {node.schema,node.object},{2,8192,1024},cancel);
            const auto row = current.rows.value(0);
            const QStringList types = node.kind=="trigger" ? QStringList{"TR"} :
                node.kind=="procedure" ? QStringList{"P"} : QStringList{"FN","IF","TF"};
            if (current.cancelled || cancel->load()) fail("操作已停止。");
            if (!current.error.isEmpty()) fail(current.error);
            if (current.truncated || current.cellTruncated || current.rows.size()!=1 ||
                row.value(0).toString()!=targetProfile.database || row.value(1).toString()!=node.schema ||
                row.value(2).toString()!=node.object || !types.contains(row.value(3).toString().trimmed()) ||
                (!node.key.isEmpty() && node.kind!="trigger" && row.value(4).toString()!=node.key))
                fail("无法确认需要重新编译的 T-SQL 对象身份。");
            read(*db,sql,cancel);
            result.applied=true;
            return result;
        }
        if (profile.driver == K::GoldenDb && change == Change::Compile) {
            const auto target = isPackageMember(node) ? packageMemberBody(node) : node;
            if (isPackageObject(target.kind)) {
                verifyPackageWriteScope(*db,profile,target,cancel);
                readPackageDefinition(*db,profile,target,cancel);
            } else {
                const auto owner = target.schema.isEmpty() ? target.database : target.schema;
                const auto source = db->executeBound(
                    "SELECT DISTINCT owner,name,type FROM all_source WHERE owner=? AND name=? AND type=?",
                    {owner,target.object,target.kind.toUpper()},{2,8192,2048},cancel);
                if (source.cancelled || cancel->load()) fail("操作已停止。");
                if (!source.error.isEmpty() || source.truncated || source.cellTruncated ||
                    source.rows.size()!=1 || source.rows.front().value(0).toString()!=owner ||
                    source.rows.front().value(1).toString()!=target.object)
                    fail("此操作需要 Oracle 兼容租户的可见例程源码目录。");
            }
        }
        if (profile.driver == K::Dolt) prepareDoltWrite(*db,targetProfile.database,cancel);
        if (damengCascade) prepareDamengCascade(*db, cancel);
        if (isCqlRelation(profile.driver, node)) {
            const bool view = node.kind == "view";
            const auto sql = view ? "SELECT id,base_table_name FROM system_schema.views WHERE keyspace_name=? AND view_name=?"
                                  : "SELECT id FROM system_schema.tables WHERE keyspace_name=? AND table_name=?";
            const auto current = db->executeBound(sql, {node.schema, node.object}, {2, 4096, 256}, cancel);
            if (current.cancelled || cancel->load()) fail("已停止");
            if (!current.error.isEmpty()) fail(current.error);
            if (current.truncated || current.cellTruncated || current.rows.size() != 1 ||
                QUuid(current.rows.front().value(0).toString()) != QUuid(node.key))
                fail("对象已变化，请刷新目录后重新选择。");
            if (view)
                verifyCqlViewStorage(*db, profile.driver, node, current.rows.front().value(1).toString(), cancel);
            else
                requireWritableCqlTable(*db, targetProfile, node, cancel);
        }
        if (isPackageObject(node.kind) && (profile.driver==K::IvorySql || profile.driver==K::MogDb))
            verifyPackageWriteScope(*db,profile,node,cancel);
        if (profile.driver==K::PolarDbPostgres && isPackageObject(node.kind) &&
            (change==Change::Drop || change==Change::DropCascade)) {
            verifyPackageWriteScope(*db,targetProfile,node,cancel);
            if (node.kind=="packageBody")
                requirePolarPackageVersion(*db,cancel,"2.0.14.17.34.0","单独删除包体");
            readPackageDefinition(*db,targetProfile,node,cancel);
        }
        if(isPackageObject(node.kind) && profile.driver==K::GBase8s){
            verifyPackageWriteScope(*db,profile,node,cancel);
            read(*db,"SET ENVIRONMENT SQLMODE 'ORACLE'",cancel);
        }
        if (profile.driver==K::XuguDb && change==Change::Compile && !isPackageObject(node.kind)) {
            const auto source=readSourceDefinition(*db,profile,node,cancel);
            if (source.creationContext["readOnlyDefinition"].toBool())
                fail("此虚谷对象仅供查看。");
        }
        if(isPackageObject(node.kind) && profile.driver==K::XuguDb){
            const auto before=readPackageDefinition(*db,profile,node,cancel);
            if(change==Change::Compile){
                if (node.kind=="packageBody") {
                    auto specification=node;
                    specification.kind="packageSpec";
                    const auto header=readPackageDefinition(*db,profile,specification,cancel);
                    const auto compiled=applyPackageChanges(*db,profile,before,before.node,before.sql,false,cancel);
                    result.applied=compiled.applied;
                    result.cancelled=compiled.cancelled;
                    result.error=compiled.error;
                    result.diagnostics=compiled.warning;
                    if (!result.applied) return result;
                    if (readPackageDefinition(*db,profile,specification,cancel).sql!=header.sql)
                        fail("虚谷包体已重新编译，包规范在操作期间发生变化，请刷新。");
                } else {
                    read(*db,sql,cancel);
                    result.applied=true;
                }
                const auto after=readPackageDefinition(*db,profile,node,cancel);
                if(!after.creationContext["valid"].toBool() || !after.creationContext["allOk"].toBool())
                    result.error="服务器重新编译后包或包内成员仍处于无效状态";
                return result;
            }
        }
        if (node.kind=="sequence") {
            verifySequenceSessionScope(*db,profile,node,cancel);
            if (profile.driver==K::Oscar && change==Change::Rename) {
                const auto lookup=[&](QString name) {
                    return read(*db,"SELECT C.OID FROM INFO_SCHEM.V_SYS_CLASS C JOIN SYS_NAMESPACE N "
                        "ON N.OID=C.RELNAMESPACE WHERE C.RELKIND='S' AND N.NSPNAME="+
                        literal(node.schema,K::Oscar)+" AND C.RELNAME="+literal(name,K::Oscar),cancel,2);
                };
                const auto before=lookup(node.object);
                if (before.rows.size()!=1 || before.rows.front().value(0).toString().isEmpty())
                    fail("未能确认神通序列身份，请刷新目录。");
                read(*db,sql,cancel);
                result.applied=true;
                const auto after=lookup(newName);
                if (after.rows.size()!=1 || after.rows.front().value(0)!=before.rows.front().value(0))
                    fail("已提交序列重命名，请刷新并核对目录。");
                return result;
            }
            if ((profile.driver == K::PolarDbX || profile.driver == K::PolarDbXStandard) &&
                change == Change::Rename)
                readSequenceDefinition(*db,profile,node,cancel);
            if ((profile.driver == K::MariaDB || profile.driver == K::TiDB) && change == Change::Rename) {
                const auto current = read(*db, "SHOW CREATE SEQUENCE " +
                    sequenceQualifiedName(profile, node), cancel);
                if (current.rows.size() != 1 ||
                    !current.rows.front().value(1).toString().startsWith("CREATE SEQUENCE ", Qt::CaseInsensitive))
                    fail("对象已不再是序列，请刷新目录。");
            }
        }
        if (checkedViewRename || (profile.driver == K::OceanBase && node.kind == "view" && change == Change::Compile))
            readSourceDefinition(*db,profile,node,cancel);
        if (profile.driver == K::OceanBase && node.kind == "view" && change == Change::Compile) {
            const auto version = compilerDistributedMySqlVersion(profile.driver,DatabaseVersion::Auto,
                                               DatabaseVersion::Unknown,db->serverVersion());
            if (!version || !version->couldMeet(5,0,1))
                fail("OceanBase MySQL 独立编译视图需要 5.0.1 或更高版本。");
        }
        verifyRoutineIdentity(*db, profile, node, cancel);
        if (profile.driver == K::OceanBase && node.kind == "materializedView" &&
            (change == Change::SetMaterializedViewParallel || change == Change::SetMaterializedViewNestedRefresh ||
             change == Change::Rename)) {
            const auto version = compilerDistributedMySqlVersion(profile.driver,DatabaseVersion::Auto,
                                               DatabaseVersion::Unknown,db->serverVersion());
            if (!version || !version->couldMeet(4,4,2))
                fail("修改 OceanBase MySQL 物化视图属性或名称需要 4.4.2 或更高版本。");
        }
        if (polarView && !polarDbMySqlMaterializedViewsAvailable(*db,cancel))
            fail("当前 PolarDB MySQL 内核版本未提供物化视图。");
        if (greatSqlView) {
            read(*db,"SET SESSION sql_mode='ORACLE'",cancel,1);
            readSourceDefinition(*db,profile,node,cancel);
        }
        verifyMaterializedViewIdentity(*db, profile, node, cancel);
        if (profile.driver == K::GoldenDb && !materializedViewSettingKey(change).isEmpty() &&
            !goldenDbCatalogAvailable(*db,"SELECT refresh_method,refresh_mode FROM all_mviews WHERE 1=0",cancel))
            fail("当前 GoldenDB 租户未公开物化视图刷新策略。");
        if (profile.driver == K::GoldenDb && change == Change::RefreshMaterializedView &&
            !goldenDbMaterializedViewRefreshAvailable(*db,cancel))
            fail("当前 GoldenDB 租户未提供可见的 DBMS_MVIEW.REFRESH 接口。");
        if (polarXView && (change == Change::CreateMaterializedViewSchedule ||
                          change == Change::SetMaterializedViewTaskState)) {
            const auto scheduled = readPolarDbXViewSchedule(*db,node,cancel);
            if (change == Change::CreateMaterializedViewSchedule && !scheduled.rows.isEmpty())
                fail("此物化视图已存在定时任务，请刷新后查看。");
            if (change == Change::SetMaterializedViewTaskState &&
                (scheduled.rows.size()!=1 || scheduled.rows.front().value(0).toString()!=newName.section(':',1)))
                fail("物化视图定时任务已变化，请刷新后重新选择。");
        }
        if (change == Change::Rename && profile.driver == K::ClickHouse && node.kind == "view") {
            // Enforce both dependency checks in the DDL session, including ordinary dependent views.
            read(*db, "SET check_table_dependencies=1, check_referential_table_dependencies=1", cancel);
            readClickHouseViewIdentity(*db, profile, node, cancel);
        }
        if(change==Change::Compile && usesGaussRoutines(profile.driver) && routine(node.kind)) {
            const auto found=read(*db,"SELECT count(*) FROM pg_proc p JOIN pg_namespace s ON s.oid=p.pronamespace WHERE s.nspname="+literal(node.schema,profile.driver)+" AND p.proname="+literal(node.object,profile.driver),cancel,1);
            if(found.rows.size()!=1 || found.rows[0][0].toInt()!=1)fail("独立编译按名称定位；此对象有重载，请通过保存完整定义重新编译当前签名");
        }
        if (profile.driver == K::OceanBaseOracle && node.kind == "materializedView" &&
            (change == Change::Rename || change == Change::SetMaterializedViewNestedRefresh) &&
            QVersionNumber::fromString(db->serverVersion()) < QVersionNumber(4, 4, 2))
            fail("物化视图重命名和嵌套刷新策略需要 OceanBase 4.4.2 或更高版本。");
        if (change == Change::Rename && usesOracleSql(profile.driver) &&
            (node.kind == "view" || node.kind == "sequence" || node.kind == "materializedView")) {
            const auto scope = read(*db, "SELECT SYS_CONTEXT('USERENV','SESSION_USER'),"
                "SYS_CONTEXT('USERENV','CURRENT_SCHEMA') FROM dual", cancel, 2);
            if (scope.rows.size()!=1 || scope.rows[0][0].toString()!=node.schema || scope.rows[0][1].toString()!=node.schema)
                fail("请用对象所属 Schema 的账号连接，在该 Schema 下重命名");
            if (profile.driver == K::OceanBaseOracle && node.kind == "view") {
                const auto identity = db->executeBound("SELECT object_id FROM sys.all_objects "
                    "WHERE owner=? AND object_name=? AND object_type='VIEW' AND subobject_name IS NULL",
                    {node.schema, node.object}, {2, 4096, 1024}, cancel);
                if (identity.cancelled || cancel->load()) fail("已停止");
                if (!identity.error.isEmpty()) fail(identity.error);
                if (identity.rows.size() != 1 || identity.truncated || identity.cellTruncated ||
                    (!node.key.isEmpty() && identity.rows.front().value(0).toString() != node.key))
                    fail("视图已变化，请刷新目录后重新选择。");
            }
        }
        if (change == Change::Compile && profile.driver == K::Dameng &&
            (node.kind == "packageBody" || isPackageMember(node))) {
            // The native whole-package COMPILE also touches the specification.
            // Recompiling the stored body alone preserves the public interface.
            auto body = isPackageMember(node) ? packageMemberBody(node) : node;
            const auto definition = readPackageDefinition(*db,profile,body,cancel);
            if (definition.creationContext.value("wrapped").toBool())
                fail("达梦包体源码不可读取，无法独立重编译。");
            const auto statement = preparePackageSql(definition.sql,profile,body,true);
            const auto result = db->executeDefinition(statement,{},cancel);
            if (result.cancelled || cancel->load()) fail("操作已停止");
            if (!result.error.isEmpty()) fail(result.error);
            const auto status = read(*db,"SELECT status FROM SYS.ALL_OBJECTS WHERE" +
                oraclePredicate(profile,body,"object_name","object_type"),cancel,2);
            CatalogObjectChangeResult compiled;
            compiled.applied = true;
            if (status.rows.size() != 1 || status.rows.front().value(0).toString() != "VALID")
                compiled.error = "服务器重新编译后包体仍处于无效状态。";
            return compiled;
        }
        if (profile.driver==K::Teradata && change==Change::Compile) {
            readSourceDefinition(*db,profile,node,cancel);
            read(*db,sql,cancel);
            result.applied=true;
            return result;
        }
        if ((change==Change::EnableTrigger || change==Change::DisableTrigger) && profile.driver==K::Teradata) {
            const bool desired=change==Change::EnableTrigger;
            if (teradataTriggerEnabled(*db,node,cancel)!=desired) {
                read(*db,sql,cancel);
                result.applied=true;
                if (teradataTriggerEnabled(*db,node,cancel)!=desired)
                    result.error="已提交 ALTER TRIGGER，请刷新目录核对启用状态。";
            } else result.applied=true;
            return result;
        }
        if ((change==Change::EnableTrigger || change==Change::DisableTrigger) && profile.driver==K::GoldenDb) {
            const auto state = goldenDbTriggerState(*db,node,cancel);
            if (!state) fail("当前 GoldenDB 租户或权限未提供触发器启用状态。");
            const bool enable = change==Change::EnableTrigger;
            if (*state != enable) {
                read(*db,sql,cancel);
                const auto after = goldenDbTriggerState(*db,node,cancel);
                if (!after || *after != enable)
                    fail("已提交 ALTER TRIGGER，但无法确认状态，请刷新目录。");
            }
        } else if(change==Change::EnableTrigger || change==Change::DisableTrigger){
            if (profile.driver==K::CockroachDb &&
                QVersionNumber::fromString(cockroachVersionNumber(db->serverVersion()))<QVersionNumber(26,2))
                fail("CockroachDB 需要 26.2 或更高版本才能切换触发器状态。");
            const auto d=profile.driver==K::GreatSql ? readSourceDefinition(*db,profile,node,cancel)
                                                    : readTriggerDefinition(*db,profile,node,cancel);
            if (profile.driver==K::GreatSql && !d.creationContext["enabled"].isBool())
                fail("当前 GreatSQL 内核没有返回触发器状态。");
            const bool enable=change==Change::EnableTrigger;
            read(*db,triggerStateSql(profile,d,enable),cancel);
            if (profile.driver==K::CockroachDb &&
                readTriggerDefinition(*db,profile,node,cancel).creationContext["enabled"].toBool()!=enable)
                fail("已提交状态修改，请刷新目录核对触发器状态。");
        } else if (change == Change::RefreshMaterializedView && profile.driver == K::ClickHouse) {
            read(*db, sql, cancel);
            read(*db, "SYSTEM WAIT VIEW " + viewQualifiedName(profile, node), cancel);
        } else if (heatWaveRefresh) {
            if (!mysqlHeatWaveAvailable(*db,cancel)) fail("刷新需要启用 HeatWave 的 MySQL 9.5 或更高版本。");
            read(*db, "SET SESSION use_secondary_engine=FORCED", cancel);
            read(*db, "SET SESSION autocommit=1", cancel);
            read(*db, sql, cancel, 1);
        } else read(*db, sql, cancel);
        result.applied = true;
        if(change==Change::Compile && profile.driver==K::XuguDb && routine(node.kind)){const auto d=readVendorRoutine(*db,profile,node,cancel);if(d.creationContext["status"].toString().compare("T",Qt::CaseInsensitive)!=0)result.error="服务器重新编译后例程仍处于无效状态";return result;}
        if(change==Change::Compile && profile.driver==K::SapHana) {
            const auto d=readVendorRoutine(*db,profile,node,cancel);
            if(d.creationContext["status"].toString().compare("TRUE",Qt::CaseInsensitive)!=0)result.error="服务器编译后例程仍处于无效状态";
            return result;
        }
        if(change==Change::Compile && (usesGaussRoutines(profile.driver) || profile.driver==K::SunDb))return result;
        if (change==Change::Compile && profile.driver==K::XuguDb) {
            const auto refreshed=readSourceDefinition(*db,profile,node,cancel);
            const auto key=node.kind=="trigger" ? "valid" : "xuguViewValid";
            if (!refreshed.creationContext.value(key).toBool())
                result.error="服务器重新编译后对象仍无效。";
            return result;
        }
        if (change == Change::Compile) {
            if (profile.driver == K::OceanBase && node.kind == "view") return result;
            if (profile.driver == K::Dameng && node.kind == "materializedView") return result;
            // Oscar's explicit COMPILE reports member errors through JDBC;
            // ALL_OBJECTS has no independent PACKAGE BODY status row.
            if (profile.driver==K::Oscar && isPackageObject(node.kind)) return result;
            if(node.kind=="package" || (isPackageObject(node.kind) && profile.driver==K::Dameng)) {
                auto spec=node;spec.kind="packageSpec";auto body=node;body.kind="packageBody";
                result.diagnostics=compileMessages(*db,profile,spec,cancel);
                const auto bodyMessages=compileMessages(*db,profile,body,cancel);
                if(!bodyMessages.isEmpty())result.diagnostics+="\n"+bodyMessages;
                const auto invalid=read(*db,"SELECT object_type FROM "+QString(profile.driver==K::SunDb?"DICTIONARY_SCHEMA.ALL_OBJECTS WHERE schema_name=":"all_objects WHERE owner=")+literal(profile.driver==K::GoldenDb && node.schema.isEmpty() ? node.database : node.schema,profile.driver)+" AND object_name="+literal(node.object,profile.driver)+" AND object_type IN('PACKAGE','PACKAGE BODY') AND status<>'VALID'",cancel,2);
                if(!invalid.rows.isEmpty())result.error="服务器编译后包头或包体仍处于无效状态";
                return result;
            }
            result.diagnostics = compileMessages(*db, profile, node, cancel);
            const auto status = read(*db, "SELECT status FROM "+QString(profile.driver==K::SunDb && isPackageObject(node.kind)?"DICTIONARY_SCHEMA.ALL_OBJECTS":"all_objects")+" WHERE" +
                oraclePredicate(profile, node, "object_name", "object_type") + (profile.driver==K::Dameng?QString{}:QString(" AND subobject_name IS NULL")), cancel, 2);
            if (status.rows.size() != 1 || status.rows[0][0].toString() != "VALID")
                result.error = "服务器编译后对象仍处于无效状态";
        }
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(error.what());
    }
    return result;
}
QStringList catalogBatchDropSql(const ConnectionProfile& profile, const QVector<CatalogNode>& nodes, bool cascade) {
    checkBatch(nodes);
    const auto kind = nodes.front().kind;
    if (!supportsObjectBatchDrop(profile.driver,kind)) fail("此对象暂不支持批量删除");
    const auto change = cascade ? Change::DropCascade : Change::Drop;
    if (usesNativePostgres(profile.driver) && profile.driver!=K::Doltgres && kind!="trigger" && !isPackageObject(kind)) {
        const auto prefix = "DROP " + keyword(kind) + " ";
        const auto suffix = cascade ? QString(" CASCADE") : QString{};
        QStringList names;
        for (const auto& node : nodes) {
            const auto sql = catalogObjectChangeSql(profile,node,change);
            names << sql.mid(prefix.size(), sql.size()-prefix.size()-suffix.size());
        }
        return {prefix + names.join(", ") + suffix};
    }
    QStringList sql;
    for (const auto& node : nodes) sql << catalogObjectChangeSql(profile,node,change);
    return sql;
}

CatalogBatchDropResult dropCatalogBatch(const ConnectionProfile& profile, const QVector<CatalogNode>& nodes,
                                        bool cascade, const TaskContext& context) {
    CatalogBatchDropResult result;
    std::unique_ptr<Database> db;
    bool transaction = false;
    const auto driver = profile.driver;
    try {
        auto commands = catalogBatchDropSql(profile,nodes,cascade);
        if (context.cancel->load()) { result.cancelled=true; return result; }
        const bool damengCascade = driver == K::Dameng && cascade &&
            (nodes.front().kind == "table" || nodes.front().kind == "view");
        const bool greatSqlViews = driver == K::GreatSql && nodes.front().kind == "materializedView";
        auto target = profile;
        const bool sqlServerCascade=driver==K::SQLServer && cascade;
        if (damengCascade || greatSqlViews || sqlServerCascade || driver==K::ManticoreSearch || driver==K::Access)
            target.advanced.initialSql.clear();
        if (driver==K::ManticoreSearch) target.database.clear();
        if (isStreamingSql(driver)) {
            target=scopeDatabase(profile,nodes.front());
            target.advanced.initialSql.clear();
        }
        if (sqlServerCascade && !nodes.front().database.isEmpty()) target.database=nodes.front().database;
        if (driver==K::PolarDbPostgres || driver==K::IvorySql || driver==K::Doltgres || usesPostgresCoordinator(driver)) {
            target.advanced.initialSql.clear();
            target.database=scopeDatabase(profile,nodes.front()).database;
        }
        if (usesSparkObjectDialect(driver)) target=scopeSparkCatalog(std::move(target),nodes.front().database);
        db = connectDatabase(target);
        if (usesPostgresCoordinator(driver))
            requirePostgresJdbcDatabase(*db,nodes.front().database,context.cancel,driver);
        if (driver==K::Doltgres) prepareDoltgresWrite(*db,target.database,context.cancel);
        if (damengCascade) prepareDamengCascade(*db, context.cancel);
        if (greatSqlViews) read(*db,"SET SESSION sql_mode='ORACLE'",context.cancel,1);
        if (nodes.front().kind=="sequence") verifySequenceSessionScope(*db,profile,nodes.front(),context.cancel);
        if (sqlServerCascade) {
            read(*db,"SET LOCK_TIMEOUT 5000",context.cancel);
            read(*db,"SET TRANSACTION ISOLATION LEVEL SERIALIZABLE",context.cancel);
        }
        const bool combine=usesNativePostgres(driver) && driver!=K::Doltgres && nodes.front().kind!="trigger" && !isPackageObject(nodes.front().kind);
        if (driver==K::SQLite || driver==K::SQLServer || driver==K::Doltgres || (usesPostgresCatalogDdl(driver) && !combine)) {
            read(*db, driver==K::SQLite ? "BEGIN IMMEDIATE" : "BEGIN TRANSACTION", context.cancel);
            transaction = true;
        }
        if (context.report) context.report({0,nodes.size(),TaskUnit::Items,"正在核对对象"});
        for (const auto& node : nodes) {
            if (driver==K::Access && !accessLocalTable(readAccessTable(*db,node,context.cancel,false).node))
                fail("Access 已选对象不是本地表。");
            if (driver==K::ManticoreSearch && !manticoreLocalRt(readManticoreTable(*db,node,context.cancel,false).node))
                fail("Manticore 已选对象不是本地实时表，请刷新后重试。");
            if (isPackageObject(node.kind) && (driver==K::IvorySql || driver==K::MogDb))
                verifyPackageWriteScope(*db,profile,node,context.cancel);
            if (driver==K::PolarDbPostgres && isPackageObject(node.kind)) {
                verifyPackageWriteScope(*db,target,node,context.cancel);
                if (node.kind=="packageBody")
                    requirePolarPackageVersion(*db,context.cancel,"2.0.14.17.34.0","单独删除包体");
                readPackageDefinition(*db,target,node,context.cancel);
            }
            verifyRoutineIdentity(*db,profile,node,context.cancel);
            if (greatSqlViews) readSourceDefinition(*db,profile,node,context.cancel);
            verifyMaterializedViewIdentity(*db, profile, node, context.cancel);
        }
        if (driver==K::Materialize) {
            for (const auto& node : nodes) {
                const auto identity=read(*db,materializeDefinitionSql(node),context.cancel,2);
                if (identity.rows.size()!=1) fail("Materialize 对象身份已变化，请刷新目录。");
            }
        }
        if (driver==K::RisingWave && supportsSourceDesign(driver,nodes.front().kind)) {
            for (int i=0; i<nodes.size(); ++i) {
                const auto definition=readRisingWaveSource(*db,nodes[i],context.cancel);
                commands[i]=risingWaveSourceDrop(definition.node,cascade);
            }
        }
        if (combine) {
            read(*db, commands.front(), context.cancel);
            result.removed = nodes;
        } else {
            for (int i = 0; i < commands.size(); ++i) {
                try {
                    if (sqlServerCascade)
                        for (const auto& statement : sqlServerCascadeStatements(*db,target,nodes[i],context.cancel))
                            read(*db,statement,context.cancel);
                    else read(*db, commands[i], context.cancel);
                }
                catch (const std::exception& error) {
                    fail(nodes[i].name + " · " + QString::fromUtf8(error.what()));
                }
                result.removed << nodes[i];
                if (context.report) context.report({i+1,nodes.size(),TaskUnit::Items,"正在删除对象"});
            }
        }
        if (transaction) {
            read(*db,"COMMIT",context.cancel);
            transaction=false;
        }
        if (context.report) context.report({nodes.size(),nodes.size(),TaskUnit::Items,"删除完成"});
    } catch (const std::exception& error) {
        result.cancelled=context.cancel->load();
        if (!result.cancelled) result.error=QString::fromUtf8(error.what());
        if (transaction && db) {
            try {
                read(*db,"ROLLBACK",cancellation());
                result.rolledBack=true;
                result.removed.clear();
            } catch (const std::exception&) {
                result.error += "\n无法确认回滚结果，请刷新目录核对。";
            }
        }
    }
    return result;
}

namespace {
bool scriptNamespace(const CatalogNode& node) {
    return node.kind=="database" || node.kind=="schema";
}
NamespaceKind scriptNamespaceKind(const CatalogNode& node) {
    return node.kind=="schema" ? NamespaceKind::Schema : NamespaceKind::Database;
}
bool scriptTableChild(const CatalogNode& node) {
    return !node.object.isEmpty() && !node.name.isEmpty() &&
        (node.kind=="index" || node.kind=="foreignKey" || node.kind=="check");
}
QString terminateCatalogSql(QString sql, K driver, const CatalogNode& node, bool definition) {
    sql = sql.trimmed();
    if (definition && isPackageObject(node.kind)) return sql;
    if (definition && isMySqlFamily(driver) && (routine(node.kind) || node.kind=="trigger" || node.kind=="event")) {
        QString delimiter;
        for (const auto* candidate : {"$$","//","%%","//QUESAIL//"})
            if (!sql.contains(candidate)) { delimiter=candidate; break; }
        if (delimiter.isEmpty()) fail(node.name+" · 无法为 MySQL 定义选择结束符");
        return "DELIMITER "+delimiter+"\n"+sql+delimiter+"\nDELIMITER ;";
    }
    const bool slash = definition && usesOracleSql(driver) && (routine(node.kind) || node.kind=="trigger");
    if ((slash && sql.endsWith("\n/")) ||
        (driver==K::SQLServer && sql.endsWith("\nGO",Qt::CaseInsensitive))) return sql;
    if (!sql.endsWith(';')) sql += ';';
    if (slash) sql += "\n/";
    if (driver==K::SQLServer) sql += "\nGO";
    return sql;
}
}

bool supportsCatalogDdl(K driver, const CatalogNode& node, CatalogDdl action) {
    if (driver==K::Unknown || isCommandDatabase(driver) || isCqlFamily(driver) ||
        driver==K::IoTDb || driver==K::CnosDb || isPackageMember(node))
        return false;
    const bool drop = action==CatalogDdl::Drop;
    if (drop && (isSystemCatalogNode(driver,node) ||
        (node.kind=="schema" && protectedSchema(driver,node.schema))))
        return false;
    if (scriptNamespace(node)) {
        const auto kind=scriptNamespaceKind(node);
        const auto name=kind==NamespaceKind::Schema ? node.schema : node.database;
        if (name.isEmpty()) return false;
        if (drop) return supportsNamespaceDrop(driver,kind);
        // A schema backed by an account also needs that account's credentials.
        return !usesOracleSql(driver) && driver!=K::Firebird &&
            driver!=K::Teradata && supportsNamespace(driver,kind);
    }
    if (node.kind=="tablespace") {
        ConnectionProfile profile;
        profile.driver=driver;
        if (drop) return tablespaceActions(profile,node).contains(TablespaceAction::Drop);
        return tablespaceFamily(driver)==TablespaceFamily::PostgreSql &&
            !node.tableProperties.value("location").toString().isEmpty();
    }
    if (scriptTableChild(node)) {
        if (driver==K::SQLite && node.kind!="index") return false;
        return tableMetadataSupported(driver) && supportsObjectProperties(driver,node.kind);
    }
    if (node.object.isEmpty()) return false;
    if (isGenericJdbc(driver)) return supportsSourceDesign(driver,node);
    if (drop) return supportsObjectBatchDrop(driver,node.kind) ||
        (node.kind=="materializedView" && supportsSourceDesign(driver,node.kind));
    return supportsObjectBatchSql(driver,node.kind,std::nullopt) ||
        (node.kind=="table" && supportsObjectProperties(driver,node.kind)) ||
        (node.kind=="materializedView" && supportsMaterializedViewRefresh(driver));
}

QString readCatalogDdl(Database& db, const ConnectionProfile& original, const CatalogNode& node,
                       CatalogDdl action, const Cancellation& cancel) {
    if (!supportsCatalogDdl(original.driver,node,action))
        fail("此对象暂无可生成的 SQL 定义。");
    if (cancel->load()) fail("已停止");
    auto syntax=original;
    // The profile copy is only used by SQL builders, never to open a writable session.
    syntax.readOnly=false;
    syntax.http.enabled=false;
    const bool drop=action==CatalogDdl::Drop;
    QString sql;
    if (scriptNamespace(node)) {
        NamespaceDraft draft;
        draft.kind=scriptNamespaceKind(node);
        draft.name=draft.kind==NamespaceKind::Schema ? node.schema : node.database;
        if (drop) sql=dropNamespaceSql(syntax,draft.kind,draft.name);
        else {
            if (draft.kind==NamespaceKind::Database && supportsDatabaseEdit(original.driver)) {
                const auto settings=loadDatabaseProperties(original,node,cancel);
                draft.charset=settings.charset;
                draft.collation=settings.collation;
                if (usesNativePostgres(original.driver) || original.driver==K::SQLServer)
                    draft.owner=settings.owner;
            }
            sql=namespaceSql(syntax,draft);
        }
    } else if (node.kind=="tablespace") {
        TablespaceRequest request;
        request.action=drop ? TablespaceAction::Drop : TablespaceAction::Create;
        request.name=node.object.isEmpty() ? node.name : node.object;
        request.location=node.tableProperties.value("location").toString();
        request.owner=node.tableProperties.value("owner").toString();
        sql=tablespaceSql(syntax,node,request);
    } else if (drop && scriptTableChild(node) && supportsObjectProperties(syntax.driver,node.kind)) {
        auto table=node;
        table.kind="table";
        table.name=table.object;
        table.key.clear();
        const auto definition=readTableDefinition(db,original,table,cancel);
        const auto item=std::find_if(definition.objects.cbegin(),definition.objects.cend(),[&](const auto& entry) {
            return tableObjectKindKey(entry.kind)==node.kind && entry.name==node.name;
        });
        if (item==definition.objects.cend()) fail("表对象已变化，请刷新导航树。");
        auto before=definition;
        before.objects={*item};
        auto after=before;
        after.objects.clear();
        sql=tableObjectDrops(syntax,before,after).join(";\n");
    } else if (drop) {
        verifyRoutineIdentity(db,original,node,cancel);
        sql=catalogObjectChangeSql(syntax,node,CatalogObjectChange::Drop);
    } else {
        const auto details=readCatalogObjectDetails(db,original,node,cancel);
        if (details.cancelled || cancel->load()) fail("已停止");
        if (!details.error.isEmpty()) fail(details.error);
        if (details.incompleteDefinition || details.sql.trimmed().isEmpty())
            fail(details.warning.isEmpty() ? QString("未能读取完整的创建定义。") : details.warning);
        sql=details.sql;
    }
    if (sql.trimmed().isEmpty()) fail("此对象暂无完整的 SQL 定义。");
    return terminateCatalogSql(sql,original.driver,node,!drop);
}

void writeCatalogBatchSql(const ConnectionProfile& profile, const QVector<CatalogNode>& nodes,
                          std::optional<StatementTemplate> statement, QIODevice& output, const TaskContext& task, qint64 byteLimit) {
    checkBatch(nodes);
    if (!supportsObjectBatchSql(profile.driver,nodes.front().kind,statement)) fail("此对象不支持所选 SQL 模板");
    if (task.cancel->load()) fail("已停止");
    auto db = connectDatabase(profile);
    qint64 written = 0;
    for (int i=0; i<nodes.size(); ++i) {
        const auto& node=nodes[i];
        if (task.cancel->load()) fail("已停止");
        QString sql;
        if (statement) {
            sql = node.kind=="table" ? statementTemplate(profile,readTableDefinition(*db,profile,node,task.cancel,false),*statement)
                                     : previewSql(profile,node);
        } else {
            const auto details = readCatalogObjectDetails(*db,profile,node,task.cancel);
            if(details.incompleteDefinition)fail(node.name+" · "+details.warning);
            if (details.sql.isEmpty()) fail(node.name + " · " +
                (details.warning.isEmpty() ? QString("无法读取 SQL 定义") : details.warning));
            sql = details.sql.trimmed();
        }
        sql = terminateCatalogSql(sql,profile.driver,node,!statement);
        const auto bytes=(sql+"\n\n").toUtf8();
        if (byteLimit && written+bytes.size()>byteLimit) fail("SQL 草稿超过 4 MiB，请使用导出 SQL");
        if (output.write(bytes)!=bytes.size()) fail(output.errorString());
        written += bytes.size();
        if (task.report) task.report({i+1,nodes.size(),TaskUnit::Items,"正在读取并生成 SQL"});
    }
}

}
