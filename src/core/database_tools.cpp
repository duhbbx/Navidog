#include "quesail/intersystems.hpp"
#include "quesail/materialize.hpp"
#include "dremio.hpp"
#include "hsql_objects.hpp"
#include "quesail/kwdb.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/spanner.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/source_design.hpp"
#include "quesail/query_context.hpp"
#include "quesail/sql.hpp"
#include <QSaveFile>
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/er_model.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "quesail/manticore.hpp"
#include "quesail/access.hpp"
#include "table_design_internal.hpp"
#include "database_search_internal.hpp"
#include "quesail/vector_service.hpp"
#include "jdbc_catalog.hpp"

#include <QRegularExpression>
#include <QMap>
#include <QJsonDocument>
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {
using K = DatabaseKind;
constexpr int maxRelations = 20000;

QRegularExpression searchRegex(const QString& pattern) {
    // Bound the work per value during a scan, including on engines with JIT support.
    return QRegularExpression("(*NO_JIT)(*LIMIT_MATCH=10000)(*LIMIT_DEPTH=1000)" + pattern,
        QRegularExpression::CaseInsensitiveOption | QRegularExpression::UseUnicodePropertiesOption);
}

void require(bool condition, const QString& message) {
    if (!condition) design::fail(message);
}

QueryResult read(Database& db, const QString& sql, const Cancellation& cancel, int maxRows = 1) {
    QueryLimits limits;
    limits.maxRows = maxRows;
    auto result = db.execute(sql, limits, cancel);
    require(!result.cancelled && !cancel->load(), "操作已停止");
    require(result.error.isEmpty(), result.error);
    require(!result.truncated && !result.cellTruncated, "数据库目录结果超过读取上限");
    return result;
}

QStringList databaseSchemas(Database& db, const ConnectionProfile& profile, QString schema,
                            const Cancellation& cancel) {
    if (!schema.isEmpty()) return {schema};
    if (profile.driver==K::Hive) return {profile.database.isEmpty() ? QString("default") : profile.database};
    if (profile.driver==K::Snowflake || profile.driver==K::DatabricksSql || usesSparkObjectDialect(profile.driver)) {
        CatalogNode scope;
        scope.kind="database";
        scope.database=usesSparkObjectDialect(profile.driver) && profile.sparkJdbcSchema.isNull() ? QString("spark_catalog") : profile.database;
        const auto result=loadCatalog(db,profile,scope,cancel);
        require(result.error.isEmpty(),result.error);
        require(!result.truncated,"请选择一个 Schema。");
        QStringList schemas;
        for (const auto& node:result.nodes)
            if (!isSystemCatalogNode(profile.driver,node)) schemas<<node.name;
        return schemas;
    }
    if (!usesNativePostgres(profile.driver) && profile.driver != K::SQLServer)
        return {QString{}};

    const auto query = usesNativePostgres(profile.driver)
        ? "SELECT schema_name FROM information_schema.schemata WHERE schema_name <> 'information_schema' "
          "AND left(schema_name, 3) <> 'pg_' ORDER BY schema_name"
        : "SELECT name FROM sys.schemas WHERE name NOT IN ('sys','INFORMATION_SCHEMA') "
          "AND schema_id < 16384 ORDER BY name";
    QStringList names;
    for (const auto& row : read(db, query, cancel, 4096).rows)
        names << row.value(0).toString();
    return names;
}

QVector<TableDefinition> inventory(Database& db, const ConnectionProfile& profile,
                                   const QString& schema, bool views, const Cancellation& cancel) {
    QVector<TableDefinition> relations;
    for (const auto& name : databaseSchemas(db, profile, schema, cancel)) {
        er::ImportOptions options;
        options.schema = name;
        options.includeViews = views;
        auto imported = er::reverse(db, profile, options, cancel);
        require(relations.size() + imported.project.entities.size() <= maxRelations,
                        "对象超过 20000 个，请选择单个 Schema 或缩小范围");
        for (auto& entity : imported.project.entities)
            relations.push_back(std::move(entity.table));
    }
    return relations;
}

QString qualified(const CatalogNode& node, K driver) {
    if (driver==K::ManticoreSearch) return manticoreTableName(node);
    if (driver==K::Tdengine) return tdengineName(node);
    if (driver==K::CnosDb) return cnosDbName(node);
    if (driver==K::KwDb) return kwdbQualifiedName(node);
    if (driver==K::Access) return accessTableName(node);
    if (driver==K::BigQuery) {
        ConnectionProfile profile;
        profile.database=node.database;
        return bigQueryRelationName(profile,node);
    }
    if (driver==K::Kylin) return kylinQualifiedName(node);
    if (usesTranswarpWarehouse(driver)) return transwarpQualifiedName({},node);
    if (driver==K::Snowflake) return snowflakeQualifiedName({},node);
    if (driver==K::DatabricksSql) return databricksQualifiedName({},node);
    if (usesSparkObjectDialect(driver)) return sparkQualifiedName({},node);
    if (driver==K::Impala) return impalaQualifiedName({},node);
    const auto prefix = isMySqlFamily(driver) || isAnalyticalMySql(driver) || driver == K::ClickHouse ? node.database : node.schema;
    return (prefix.isEmpty() ? QString{} : quoteIdentifier(prefix, driver) + ".") +
           quoteIdentifier(node.object, driver);
}

bool searchable(const QString& declaredType, K driver) {
    const auto type = declaredType.toUpper();
    if (isSpanner(driver)) {
        TableColumn column;
        column.type=declaredType;
        return driver==K::SpannerPostgres ? spannerPostgresScalarColumn(column) && type!="BYTEA" :
            spannerScalarColumn(column) && !type.startsWith("BYTES");
    }
    if (driver==K::BigQuery) return !type.startsWith("ARRAY<") && !type.startsWith("STRUCT<") && type!="BYTES";
    if (driver==K::Access) return !QStringList{"OLE","BLOB","COMPLEX_TYPE","ATTACHMENT","OTHER"}.contains(type.section('(',0,0));
    if (driver==K::ManticoreSearch) return !QStringList{"MULTI","MULTI64","FLOAT_VECTOR"}.contains(type);
    if (driver==K::Snowflake) return !QStringList{"BINARY","VARBINARY","VECTOR"}.contains(type.section('(',0,0));
    if (isCqlFamily(driver) && QStringList{"ASCII","COUNTER","VARINT","TIMEUUID","DURATION"}.contains(type)) return true;
    if (driver == K::SQLite) return !type.contains("BLOB");
    if (driver == K::ClickHouse) return !type.contains("AGGREGATEFUNCTION");
    if (driver == K::DuckDb) return !type.contains("BLOB") && !type.contains("BITSTRING");
    static const QRegularExpression scalar(
        R"(^(?:[N]?CHAR\w*|[N]?VARCHAR\w*|TINYTEXT|MEDIUMTEXT|LONGTEXT|[N]?TEXT|CLOB|NCLOB|STRING|VARCHAR2|NVARCHAR2|HUGEINT|UHUGEINT|UBIGINT|UINTEGER|USMALLINT|UTINYINT|INT8|INT16|INT32|INT64|INT128|UINT8|UINT16|UINT32|UINT64|UINT128|FLOAT32|FLOAT64|DECIMAL32|DECIMAL64|DECIMAL128|INET|INTERVAL|UUID|UNIQUEIDENTIFIER|CITEXT|ENUM|SET|UROWID|ROWID|JSONB?|DATE|TIME\w*|SMALLDATETIME|DATETIME\w*|INT\w*|BIGINT|MEDIUMINT|SMALLINT|TINYINT|DECIMAL|NUMERIC|NUMBER|FLOAT|REAL|DOUBLE\w*|BINARY_FLOAT|BINARY_DOUBLE|MONEY|SMALLMONEY|BOOL\w*|BIT)(?:\b|\())");
    return scalar.match(type).hasMatch();
}

QString dataPredicate(const TableColumn& column, K driver, const DatabaseSearchRequest& request) {
    const auto name = quoteIdentifier(column.name, driver);
    const auto type = driver == K::SQLServer ? "NVARCHAR(MAX)" :
                      isMySqlFamily(driver) ? "CHAR CHARACTER SET utf8mb4" :
                      (isAnalyticalMySql(driver) || driver==K::DatabricksSql || driver==K::Hive || usesSparkObjectDialect(driver) || driver==K::Impala) ? "STRING" : driver == K::ClickHouse ? "String" :
                      usesOracleSql(driver) || usesSchemaOnlyJdbc(driver) ? "VARCHAR2(4000)" :
                      (driver == K::Db2 || driver==K::Derby) ? "VARCHAR(32672)" : driver==K::HsqlDb ? "VARCHAR(32768)" : isH2Family(driver) ? "VARCHAR" : "TEXT";
    const bool lob = usesOracleSql(driver) &&
        (column.type.compare("CLOB", Qt::CaseInsensitive) == 0 ||
         column.type.compare("NCLOB", Qt::CaseInsensitive) == 0);
    const auto value = lob ? "LOWER(" + name + ")" : "LOWER(CAST(" + name + " AS " + type + "))";
    const auto needle = "LOWER(" + ((driver==K::Hive || usesSparkObjectDialect(driver) || driver==K::Impala) ? hiveSqlLiteral(request.text) : driver==K::DatabricksSql ? databricksLiteral(request.text) : driver==K::Snowflake ? snowflakeLiteral(request.text) :
        search_detail::literal(request.text, driver)) + ")";
    QString predicate;
    if (request.mode == DatabaseSearchMode::Exact) {
        predicate = lob ? "DBMS_LOB.COMPARE(" + value + ", TO_CLOB(" + needle + ")) = 0"
                        : value + " = " + needle;
    } else {
        const auto position = (isMySqlFamily(driver) || isAnalyticalMySql(driver) ? "LOCATE(" + needle + "," + value
            : driver == K::SQLServer ? "CHARINDEX(" + needle + "," + value
            : driver==K::RisingWave ? "POSITION("+needle+" IN "+value
            : (driver==K::Materialize || usesPostgresCompatibleSql(driver)) ? "STRPOS(" + value + "," + needle
            : driver == K::ClickHouse ? "position(" + value + "," + needle
            : driver==K::Snowflake ? "POSITION("+needle+","+value
            : "INSTR(" + value + "," + needle) + ")";
        predicate = position + (request.mode == DatabaseSearchMode::StartsWith ? " = 1" : " > 0");
    }
    if (driver == K::SQLite)
        return "(typeof(" + name + ") <> 'blob' AND " + predicate + ")";
    return predicate;
}

QString optionName(const QString& value) {
    static const QRegularExpression valid(QStringLiteral("\\A[A-Za-z0-9_]+\\z"));
    require(valid.match(value).hasMatch(), "字符集或排序规则名称无效");
    return value;
}

bool isOceanBaseSystemNamespace(const QString& name) {
    static const QSet<QString> known{"oceanbase", "__recyclebin", "sys", "lbacsys",
        "oraauditor", "sys_external_tbs", "ocs", "information_schema", "mysql", "performance_schema"};
    return known.contains(name.toCaseFolded());
}

bool isSystemSchema(K driver, const QString& schema) {
    if (isGenericJdbc(driver)) {
        const auto name=schema.toLower();
        return name.startsWith("pg_") || QStringList{"information_schema","sys","syscat","sysfun",
            "sysibm","sysibmadm","sysproc","sysstat","syscs_diag","syscs_util","sysibmadmin"}.contains(name);
    }
    if (isInterSystems(driver)) return interSystemsSystemSchema(schema);
    if (driver==K::Ignite3) return QStringList{"SYSTEM","DEFINITION_SCHEMA","INFORMATION_SCHEMA"}.contains(schema);
    if (driver==K::Ignite2) return schema=="SYS" || schema=="INFORMATION_SCHEMA";
    if (driver == K::OceanBaseOracle && isOceanBaseSystemNamespace(schema))
        return true;
    if (driver==K::KwDb) return schema=="pg_catalog" || schema=="information_schema" || schema=="kwdb_internal" || schema.startsWith("pg_temp");
    if (isCqlFamily(driver)) return schema=="system" || schema.startsWith("system_");
    if (driver==K::UxDb) {
        const auto name=schema.toLower();
        if (name=="information_schema" || name=="sys" || name=="ux_catalog" || name=="uxaudit" ||
            name.startsWith("ux_toast") || name.startsWith("ux_temp_") || name.startsWith("plsql_debug"))
            return true;
    }
    if (driver == K::HighGo) {
        // Names created by HighGo's Oracle and MySQL compatibility features.
        static const QSet<QString> compatibilitySchemas{
            "dbms_alert", "dbms_assert", "dbms_output", "dbms_pipe", "dbms_random", "dbms_utility",
            "mysql", "oracle", "oracle_catalog", "plunit", "plvchr", "plvdate", "plvlex",
            "plvstr", "plvsubst", "utl_file", "wmsys"
        };
        if (compatibilitySchemas.contains(schema))
            return true;
    }
    if (usesPostgresCompatibleSql(driver)) {
        return schema == "information_schema" || schema == "pg_catalog" || schema == "pg_toast" ||
            schema.startsWith("pg_temp_") || schema.startsWith("pg_toast_temp_") ||
            (driver == K::CockroachDb && schema == "crdb_internal") ||
            (driver == K::Cloudberry && (schema=="gp_toolkit" || schema=="gp_internal" || schema.startsWith("pg_aoseg"))) ||
            (driver == K::IvorySql && schema == "sys") || (driver==K::Doltgres && schema=="dolt") ||
            (driver == K::HighGo && QStringList{"sys","hg_catalog","hg_security","hg_audit"}.contains(schema.toLower())) ||
            (driver == K::Kingbase && (schema == "sys" || schema == "sys_catalog" ||
                schema == "plsql_debug" || schema.startsWith("sys_temp_") || schema.startsWith("sys_toast"))) ||
            ((hasGaussDatabaseNode(driver) || usesGaussWireCatalog(driver)) && (schema == "db4ai" || schema == "snapshot" || schema == "sys" ||
                schema == "sqladvisor" || schema == "blockchain" || schema.startsWith("dbe_") ||
                schema.startsWith("pg_") || schema.startsWith("gs_"))) ||
            (driver == K::PolarDbPostgres && QStringList{"sys","polar_catalog","polar_ivm",
                "polar_matview","polar_matview_monitor","polar_autonest_dimv","polar_feature_utils","wmsys"}.contains(schema.toLower())) ||
            (driver == K::TimescaleDb && (schema.startsWith("_timescaledb_") ||
              schema == "timescaledb_information" || schema == "timescaledb_experimental"));
    }
    if (usesOracleSql(driver)) {
        static const QSet<QString> owners{"SYS", "SYSTEM", "OUTLN", "XDB", "MDSYS", "CTXSYS",
            "ORDSYS", "DBSNMP", "AUDSYS", "GSMADMIN_INTERNAL", "OJVMSYS", "WMSYS", "LBACSYS",
            "APPQOSSYS", "DVSYS", "DVF", "GGSYS", "ORDDATA", "ORDPLUGINS", "OLAPSYS", "ANONYMOUS"};
        return owners.contains(schema.toUpper());
    }
    const auto name = schema.toCaseFolded();
    if (driver==K::Redshift) return name=="pg_catalog" || name=="information_schema" ||
        name.startsWith("pg_temp_") || name.startsWith("pg_toast");
    if (driver==K::Oscar) return QStringList{"info_schem","information_schema","sys","sys_catalog","sys_toast",
        "pg_catalog","pg_toast"}.contains(name) || name.startsWith("sys_temp_") || name.startsWith("pg_temp_");
    if (driver==K::SunDb) return QStringList{"definition_schema", "dictionary_schema", "fixed_table_schema",
        "information_schema", "performance_view_schema", "sys", "system"}.contains(name);
    if (driver==K::BigQuery) return name=="information_schema" || name.startsWith("_script") || name.startsWith("_session");
    if (isSpanner(driver)) return name=="information_schema" || name=="spanner_sys" || (driver==K::SpannerPostgres && name=="pg_catalog");
    if (driver==K::Materialize) return name=="pg_catalog" || name=="information_schema" || name.startsWith("mz_");
    if (driver==K::RisingWave) return name=="information_schema" || name=="rw_catalog" || name=="pg_catalog";
    if (driver==K::Phoenix) return name=="system" || name=="hbase" || name=="information_schema";
    if (driver==K::Exasol) return name=="sys" || name=="exa_statistics" || name=="information_schema";
    if (driver==K::Vertica) return name=="v_catalog" || name=="v_monitor" || name=="v_internal" || name=="information_schema";
    if (driver==K::SapHana) return name=="sys" || name=="information_schema" || name.startsWith("_sys_");
    if (usesTranswarpWarehouse(driver)) return name=="system" || name=="information_schema";
    if (driver == K::SQLServer) return name == "sys" || name == "information_schema";
    if (driver==K::Snowflake || driver==K::DatabricksSql || driver==K::Hive) return name=="information_schema";
    if (driver == K::YashanDb) return name == "sys" || name == "sysauditor" || name == "syssso";
    if (driver == K::Dameng) return name == "sys" || name == "sysdba" || name == "sysauditor" || name == "syssso";
    if (driver == K::Db2) {
        return name == "syscat" || name == "sysstat" || name == "sysibm" ||
            name == "sysibmadm" || name == "sysibmts" || name == "sysproc" || name == "sysfun" ||
            name == "syspublic" || name == "systools" || name == "db2qp";
    }
    if (driver == K::DuckDb) return name == "information_schema" || name == "pg_catalog";
    if (driver==K::Dremio) {
        const auto root=name.startsWith('"') ? name.section('"',1,1) : name.section('.',0,0);
        return root=="sys" || root=="information_schema";
    }
    if (isTrinoFamily(driver)) return name=="system" || name=="information_schema";
    if (driver==K::Derby)
        return name.startsWith("sys") || QStringList{"sqlj","nullid","session"}.contains(name);
    if (driver==K::HsqlDb)
        return QStringList{"information_schema","system_schema","system_lobs","definition_schema","session","sqlj"}.contains(name);
    return isH2Family(driver) && name=="information_schema";
}
}

bool isSystemCatalogNode(DatabaseKind driver, const CatalogNode &node) {
    if (driver==K::PrestoSql && !node.object.isEmpty() && isPrestoSqlMaterializedStorage(node.object))
        return true;
    if (driver==K::Firebird) {
        const auto name=(node.object.isEmpty() ? node.name : node.object).toUpper();
        if (name.startsWith("RDB$") || name.startsWith("MON$") || name.startsWith("SEC$")) return true;
    }
    if ((driver==K::Informix || driver==K::GBase8s) && node.tableProperties.value("informixSystemObject").toBool()) return true;
    if (driver==K::XuguDb && node.tableProperties.value("xuguSystemObject").toBool()) return true;
    if (isInterSystems(driver) && (node.database.compare("%SYS",Qt::CaseInsensitive)==0 ||
        interSystemsSystemSchema(node.schema) || (node.kind=="schema" && interSystemsSystemSchema(node.name))))
        return true;
    if (driver==K::Access) return accessSystemName(node.object.isEmpty() ? node.name : node.object);
    if (driver==K::ManticoreSearch)
        return node.object.startsWith("system.",Qt::CaseInsensitive);
    const auto database = node.kind == "database" && node.database.isEmpty() ? node.name : node.database;
    const auto schema = node.kind == "schema" && node.schema.isEmpty() ? node.name : node.schema;
    if (search_detail::isSystemDatabase(driver, database) || isSystemSchema(driver, schema))
        return true;
    if ((driver == K::Dolt || driver==K::Doltgres) && node.kind != "database" &&
        node.object.startsWith("dolt_", Qt::CaseInsensitive))
        return true;
    if (driver == K::SQLite) {
        return node.object.startsWith("sqlite_", Qt::CaseInsensitive) ||
            (node.kind == "index" && node.name.startsWith("sqlite_", Qt::CaseInsensitive)) ||
            (node.kind == "builtin" && node.tableProperties.value("builtin",node.key=="1").toBool());
    }
    if (isMongoFamily(driver))
        return node.kind == "mongoCollection" && node.name.startsWith("system.");
    if (isCqlFamily(driver))
        return node.schema == "system" || node.schema.startsWith("system_");
    return false;
}

namespace search_detail {
bool isSystemDatabase(K driver, const QString& database) {
    const auto name = (driver == K::Dolt ? database.section('/',0,0) : database).toCaseFolded();
    if (driver==K::Informix || driver==K::GBase8s) return name=="sysmaster" || name=="sysadmin" || name=="sysutils" || name=="sysuser";
    if (isInterSystems(driver)) return name=="%sys";
    if (driver==K::KwDb) return name=="system" || name=="postgres" || name=="template0" || name=="template1";
    if (driver==K::CnosDb) return name=="information_schema" || name=="cluster_schema" || name=="usage_schema";
    if (driver==K::IoTDb) return name=="information_schema" || name=="root.__system" || name.startsWith("root.__system.");
    if (driver==K::Tdengine) return name=="information_schema" || name=="performance_schema" || name=="log";
    if (driver==K::GBase8a) return name=="gbase" || name=="gclusterdb" || name=="gctmpdb" || name=="performance_schema" || name=="information_schema" || name=="sys";
    if (driver==K::Teradata) return name=="dbc" || name=="sys_calendar" || name=="sysadmin" || name=="syslib" ||
        name=="td_sysfnlib" || name=="td_sysxml" || name.startsWith("td_sys");
    if (driver == K::Dolt && name == "dolt_cluster") return true;
    if (driver == K::Snowflake) return name=="snowflake" || name=="snowflake_sample_data";
    if (driver==K::DatabricksSql) return name=="system" || name=="samples";
    if (driver==K::Impala) return name=="_impala_builtins" || name=="information_schema";
    if (driver == K::GoldenDb && QStringList{"sys","system","outln","xdb","dbsnmp","audsys"}.contains(name))
        return true;
    if (driver == K::TdSql && (name == "sysdb" || name == "__tencentdb__" || name == "__recyclebin")) return true;
    if (driver == K::TiDB && (name == "metrics_schema" || name == "inspection_schema"))
        return true;
    if ((driver == K::OceanBase || driver == K::OceanBaseOracle) && isOceanBaseSystemNamespace(name))
        return true;
    if (driver == K::PolarDbX && (name == "__cdc__" || name == "__meta_db__"))
        return true;
    if (isMySqlFamily(driver) || isAnalyticalMySql(driver))
        return name == "mysql" || name == "sys" || name == "information_schema" || name == "performance_schema";
    if (driver == K::SQLServer)
        return name == "master" || name == "model" || name == "msdb" || name == "tempdb";
    if (usesNativePostgres(driver) || usesGaussJdbc(driver))
        return database == "template0" || database == "template1" || (driver == K::CockroachDb && database == "system");
    if (driver == K::ClickHouse || driver==K::Databend) return name == "system" || name == "information_schema";
    if (isTrinoFamily(driver)) return name == "system";
    if (isMongoFamily(driver)) return name == "admin" || name == "config" || name == "local";
    return false;
}

TextMatcher::TextMatcher(const DatabaseSearchRequest& request) : request_(request) {
    if (request_.mode == DatabaseSearchMode::WholeWord) {
        const auto word = QStringLiteral(R"([\p{L}\p{M}\p{N}_])");
        expression_ = QRegularExpression("(?<!" + word + ")" + QRegularExpression::escape(request_.text) +
                                        "(?!" + word + ")", QRegularExpression::CaseInsensitiveOption);
    } else if (request_.mode == DatabaseSearchMode::Regex) {
        expression_ = searchRegex(request_.text);
    }
}

QPair<int, int> TextMatcher::next(const QString& value, int from) const {
    if (request_.text.isEmpty()) return {-1, 0};
    const auto length = int(request_.text.size());
    switch (request_.mode) {
    case DatabaseSearchMode::Exact:
        return {from == 0 && value.compare(request_.text, Qt::CaseInsensitive) == 0 ? 0 : -1, length};
    case DatabaseSearchMode::StartsWith:
        return {from == 0 && value.startsWith(request_.text, Qt::CaseInsensitive) ? 0 : -1, length};
    case DatabaseSearchMode::Contains:
        return {int(value.indexOf(request_.text, from, Qt::CaseInsensitive)), length};
    case DatabaseSearchMode::WholeWord:
    case DatabaseSearchMode::Regex: {
        const auto match = expression_.match(value, from);
        return {int(match.capturedStart()), int(match.capturedLength())};
    }
    }
    return {-1, 0};
}

bool TextMatcher::matches(const QString& value) const { return next(value, 0).first >= 0; }

SearchHighlightRanges TextMatcher::ranges(const QString& value, int from) const {
    SearchHighlightRanges hits;
    if (request_.mode == DatabaseSearchMode::WholeWord || request_.mode == DatabaseSearchMode::Regex) {
        auto matches = expression_.globalMatch(value, from);
        while (hits.size() < 32 && matches.hasNext()) {
            const auto match = matches.next();
            hits.append({int(match.capturedStart()), int(match.capturedLength())});
        }
        return hits;
    }
    while (from < value.size() && hits.size() < 32) {
        const auto hit = next(value, from);
        if (hit.first < 0) break;
        hits.append(hit);
        from = hit.first + hit.second;
    }
    return hits;
}

DatabaseSearchSnippet TextMatcher::snippet(const QString& value, const QString& title) const {
    const auto [position, length] = next(value, 0);
    if (position < 0) return {};
    int begin = qMax(0, position - 24);
    int end = qMin(int(value.size()), qMax(begin + 160, position + length + 32));
    if (begin > 0 && value.at(begin).isLowSurrogate()) --begin;
    if (end < value.size() && value.at(end).isLowSurrogate()) ++end;
    auto prefix = title + " · ";
    if (begin > 0) prefix += "…";
    auto text = value.mid(begin, end - begin);
    text.replace('\n', ' ').replace('\r', ' ').replace('\t', ' ');
    DatabaseSearchSnippet snippet{prefix + text, {}};
    if (end < value.size()) snippet.text += "…";
    for (const auto& [start, size] : ranges(value, position)) {
        if (start >= end) break;
        if (size > 0) snippet.highlights.append({int(prefix.size()) + start - begin, qMin(size, end - start)});
    }
    return snippet;
}

QString literal(QString text, DatabaseKind kind) {
    if (isAnalyticalMySql(kind) || kind == K::ClickHouse)
        return "unhex('"+QString::fromLatin1(text.toUtf8().toHex())+"')";
    if (usesPostgresCompatibleSql(kind)) {
        text.replace("\\","\\\\"); text.replace("'","''");
        return "E'"+text+"'";
    }
    return design::lit(text,kind);
}
}

bool supportsDatabaseEdit(DatabaseKind kind) {
    return (isMySqlFamily(kind) && kind != K::Dolt) || kind==K::GBase8a || kind==K::PostgreSQL || kind==K::CustomPostgres || kind==K::PolarDbPostgres || kind==K::IvorySql ||
        kind==K::SQLServer || kind==K::SQLite || kind==K::DatabricksSql;
}

bool supportsDatabaseSqlDump(DatabaseKind kind, bool schema, bool withData) {
    if (kind==K::Materialize || isInterSystems(kind)) return !withData;
    if (kind==K::RisingWave) return schema && !withData;
    if (kind==K::HsqlDb || kind==K::Derby || kind==K::Ignite3 || kind==K::Ignite2) return schema && !withData;
    if (kind==K::Tdengine || kind==K::IoTDb || kind==K::CnosDb || kind==K::Firebird) return !schema;
    if (kind==K::Neo4j || kind==K::Teradata || kind==K::GBase8a || hasOlapWorkbench(kind)) return !schema && !withData;
    if (isTrinoFamily(kind) || kind==K::Vertica || kind==K::Exasol || kind==K::Phoenix || kind==K::BigQuery || isSpanner(kind) || kind==K::SapHana) return schema && !withData;
    if (kind==K::Snowflake || kind==K::DatabricksSql) return !withData;
    if (kind==K::Hive || usesTranswarpWarehouse(kind) || usesSparkObjectDialect(kind)) return schema && !withData;
    if (kind==K::Impala) return !schema && !withData;
    if (isMongoFamily(kind)) return !schema && withData;
    if (usesPostgresDatabaseCatalogJdbc(kind)) return true;
    if (usesGaussJdbc(kind)) return schema;
    if (withData)
        return kind == K::SQLServer || usesTypedPgwireValues(kind) || (schema ? kind == K::Oracle : kind == K::SQLite || isMySqlFamily(kind));
    return kind == K::SQLServer || usesTypedPgwireValues(kind) ||
           (schema ? kind == K::Oracle || kind == K::Dameng || kind == K::DuckDb || kind == K::Db2 || isCqlFamily(kind)
                   : kind == K::SQLite || kind == K::Firebird || kind == K::ClickHouse || isMySqlFamily(kind));
}

QString exportHsqlSchema(const ConnectionProfile& profile,const CatalogNode& node,
                         const QString& path,const TaskContext& task) {
    try {
        require(profile.driver==K::HsqlDb && !profile.http.enabled && node.kind=="schema" &&
            !node.schema.isEmpty() && !path.isEmpty() && !isSystemCatalogNode(profile.driver,node),
            "请选择 HyperSQL 用户 Schema。");
        auto scoped=profile;
        scoped.advanced.initialSql.clear();
        auto db=connectDatabase(scoped);
        const auto script=readHsqlStructure(*db,node,task.cancel);
        QSaveFile file(path);
        require(file.open(QIODevice::WriteOnly),file.errorString());
        const auto write=[&](const QByteArray& bytes) {
            require(!task.cancel->load(),"已停止导出。");
            require(file.write(bytes)==bytes.size(),file.errorString());
        };
        write("-- HyperSQL schema structure. Create referenced schemas and owners before replay.\n"
              "-- This export does not contain account statements, grants, or data.\n");
        qint64 index=0;
        for (auto statement:script) {
            if (!statement.endsWith(';')) statement+=';';
            write((statement+"\n\n").toUtf8());
            if (task.report) task.report({++index,script.size(),TaskUnit::Items,"正在写入 HyperSQL Schema 结构"});
        }
        require(!task.cancel->load(),"已停止导出。");
        require(file.commit(),file.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

QString exportTrinoSchema(const ConnectionProfile& profile,const CatalogNode& node,
                          const QString& path,const TaskContext& task) {
    try {
        const auto kind=profile.driver;
        const auto& cancel=task.cancel;
        require(isTrinoFamily(kind) && !profile.http.enabled && node.kind=="schema" &&
            !node.database.isEmpty() && !node.schema.isEmpty() && !path.isEmpty() &&
            !isSystemCatalogNode(kind,node),"请选择要导出的 Trino 用户 Schema。");
        auto target=scopeDatabase(profile,node);
        target.advanced.initialSql.clear();
        auto db=connectDatabase(target);
        applyQuerySchema(*db,target,node.schema,cancel);
        QSaveFile file(path);
        require(file.open(QIODevice::WriteOnly),file.errorString());
        const auto write=[&](QString sql) {
            require(!cancel->load(),"导出已停止。");
            sql=sql.trimmed();
            require(!sql.isEmpty(),"对象定义为空，未写入不完整的导出。");
            if (!sql.endsWith(';')) sql+=';';
            const auto bytes=(sql+"\n\n").toUtf8();
            require(file.write(bytes)==bytes.size(),file.errorString());
        };
        const auto readDefinition=[&](const CatalogNode& object) {
            const auto result=db->execute(definitionSql(target,object),{2,4*1024*1024,1048576},cancel);
            require(!cancel->load() && !result.cancelled,"导出已停止。");
            require(result.error.isEmpty(),result.error);
            require(result.rows.size()==1 && !result.truncated && !result.cellTruncated,
                "对象定义未完整返回："+object.name);
            return result.rows.front().value(0).toString();
        };
        write(readDefinition(node));
        const auto use="USE "+quoteIdentifier(node.database,kind)+"."+quoteIdentifier(node.schema,kind);
        if (kind==K::PrestoSql)
            write("-- PrestoSQL 350 returns the logical materialized view without its storage properties.\n"+use);
        else write(use);
        QMap<QString,QString> views;
        qint64 count=0;
        const auto groups=kind==K::Trino ? QStringList{"tables","functions","views","materializedViews"} :
            QStringList{"tables","views","materializedViews"};
        for (const auto& group : groups) {
            auto folder=node;
            folder.kind=group;
            const auto catalog=loadCatalog(*db,target,folder,cancel);
            require(!catalog.cancelled && !catalog.truncated && catalog.error.isEmpty(),
                "对象目录未完整返回："+folder.kind+" "+catalog.error);
            for (const auto& object : catalog.nodes) {
                const auto sql=object.kind=="function" ? readSourceDefinition(*db,target,object,cancel).sql :
                    readDefinition(object);
                if (object.kind=="view" || object.kind=="materializedView")
                    views.insert(object.object.toCaseFolded(),sql);
                else write(sql);
                if (task.report) task.report({++count,0,TaskUnit::Items,"正在读取 Trino 定义"});
            }
        }
        const auto dependencies=[&](const QString& source) {
            QSet<QString> names;
            const auto bytes=source.toUtf8();
            const auto result=sql::lex(bytes.toStdString(),sql::Dialect::Trino);
            require(result.diagnostics.empty(),"无法读取视图依赖。");
            QVector<sql::Token> tokens;
            for (const auto& token : result.tokens)
                if (token.kind!=sql::TokenKind::Comment) tokens << token;
            const auto part=[&](qsizetype index) {
                const auto& token=tokens[index];
                auto value=QString::fromUtf8(bytes.mid(token.begin,token.end-token.begin));
                if (token.kind==sql::TokenKind::Identifier && value.startsWith('"') && value.endsWith('"'))
                    value=value.mid(1,value.size()-2).replace("\"\"","\"");
                return value.toCaseFolded();
            };
            for (qsizetype i=0;i+1<tokens.size();++i) {
                if (tokens[i].kind!=sql::TokenKind::Word || (part(i)!="from" && part(i)!="join")) continue;
                QStringList pathParts;
                auto j=i+1;
                while (j<tokens.size() && (tokens[j].kind==sql::TokenKind::Word || tokens[j].kind==sql::TokenKind::Identifier)) {
                    pathParts << part(j++);
                    if (j>=tokens.size() || part(j)!=".") break;
                    ++j;
                }
                if (pathParts.isEmpty() || pathParts.size()>3 ||
                    (pathParts.size()==3 && pathParts.front()!=node.database.toCaseFolded()) ||
                    (pathParts.size()>=2 && pathParts[pathParts.size()-2]!=node.schema.toCaseFolded()))
                    continue;
                names.insert(pathParts.back());
            }
            return names;
        };
        QMap<QString,QSet<QString>> edges;
        for (auto it=views.cbegin();it!=views.cend();++it) {
            auto refs=dependencies(it.value());
            refs.remove(it.key());
            edges.insert(it.key(),refs);
        }
        while (!views.isEmpty()) {
            QStringList ready;
            for (auto it=views.cbegin();it!=views.cend();++it) {
                const auto& refs=edges[it.key()];
                if (std::none_of(refs.cbegin(),refs.cend(),[&](const auto& name) { return views.contains(name); }))
                    ready << it.key();
            }
            require(!ready.isEmpty(),"无法确认视图依赖顺序，原导出文件未覆盖。");
            for (const auto& name : ready) write(views.take(name));
        }
        require(!cancel->load(),"导出已停止。");
        require(file.commit(),file.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}

ConnectionProfile scopeDatabase(ConnectionProfile profile, const CatalogNode& node) {
    if (isSpanner(profile.driver) || profile.driver==K::SapHana) return profile;
    if (profile.driver==K::BigQuery) {
        if (!node.schema.isEmpty()) {
            const auto project=profile.database.section('.',0,0);
            if (!node.database.isEmpty() && node.database!=project)
                throw std::runtime_error("请选择此连接项目下的 BigQuery 数据集。");
            profile.database=project+"."+node.schema;
        }
        return profile;
    }
    if (profile.driver==K::Kylin) return scopeKylinProject(std::move(profile),node.database);
    if (usesTranswarpWarehouse(profile.driver)) {
        if (!node.schema.isEmpty()) profile.database=node.schema;
        else if (!node.database.isEmpty()) profile.database=node.database;
        return profile;
    }
    if (profile.driver==K::SparkSql || (canUseSparkObjectDialect(profile) &&
        (node.tableProperties.value("kyuubiSparkCatalog").toBool() || !profile.sparkJdbcSchema.isNull())))
        return scopeSparkCatalog(std::move(profile),node.database);
    if (profile.driver==K::Kyuubi) return profile;
    if (profile.driver==K::Doltgres && profile.database.contains('/') &&
        profile.database.section('/',0,0)==node.database)
        return profile;
    if (profile.driver != K::SQLite && profile.driver != K::DuckDb &&
        !usesSchemaOnlyJdbc(profile.driver) && !usesOracleSql(profile.driver) && !node.database.isEmpty())
        profile.database = node.database;
    return profile;
}

DatabaseProperties loadDatabaseProperties(const ConnectionProfile& profile, const CatalogNode& node,
                                          const Cancellation& cancel) {
    auto target = scopeDatabase(profile, node);
    target.advanced.initialSql.clear();
    auto db = connectDatabase(target);
    DatabaseProperties properties;
    if (target.driver == K::SQLite) {
        properties.userVersion = read(*db, "PRAGMA main.user_version", cancel).rows.value(0).value(0).toInt();
        properties.charset = read(*db, "PRAGMA main.encoding", cancel).rows.value(0).value(0).toString();
        return properties;
    }

    if (target.driver==K::DatabricksSql) {
        const auto schema=readDatabricksObject(*db,target,node,cancel);
        properties.charset="UTF-8";
        properties.collation=schema.tableProperties.value("default collation","UTF8_BINARY").toString();
        const auto choices=db->execute("SELECT NAME FROM collations() ORDER BY NAME",{10000,4*1024*1024,1024},cancel);
        if (choices.error.isEmpty() && !choices.truncated && !choices.cellTruncated && !choices.cancelled)
            for (const auto& row:choices.rows) properties.options.collations<<row.value(0).toString();
        else properties.options.error=choices.error;
        return properties;
    }
    const auto rows = read(*db, definitionSql(target, node), cancel).rows;
    require(!rows.isEmpty(), "未找到所选数据库的属性");
    const auto& row = rows.front();
    if (isMySqlFamily(target.driver) || target.driver==K::GBase8a) {
        properties.charset = row.value(1).toString();
        properties.collation = row.value(2).toString();
    } else if (usesPostgresCatalogDdl(target.driver) || target.driver==K::Doltgres || isStreamingSql(target.driver)) {
        properties.owner = row.value(1).toString();
        properties.charset = row.value(2).toString();
        properties.collation = row.value(3).toString();
    } else if (target.driver == K::SQLServer) {
        properties.collation = row.value(2).toString();
    }
    if (!target.readOnly)
        properties.options = loadNamespaceOptions(target, NamespaceKind::Database, cancel);
    return properties;
}

QString alterDatabaseSql(const ConnectionProfile& profile, const CatalogNode& node,
                         const DatabaseProperties& properties) {
    require(!profile.readOnly && supportsDatabaseEdit(profile.driver), "此连接不能修改数据库属性");
    if (profile.driver==K::DatabricksSql) {
        require(node.kind=="schema" && node.database!="hive_metastore" && !isSystemCatalogNode(profile.driver,node),
            "请选择 Unity Catalog 下的用户 Schema。");
        return "ALTER SCHEMA "+databricksQualifiedName(profile,node)+" DEFAULT COLLATION "+optionName(properties.collation)+";";
    }
    require(node.kind == "database", "请选择数据库节点");
    if (profile.driver==K::TdSql || profile.driver==K::GBase8a)
        require(!isSystemCatalogNode(profile.driver,node), "此入口只修改用户数据库。");
    if (profile.driver == K::SQLite) {
        require(properties.userVersion >= 0, "用户版本必须是非负整数");
        return "PRAGMA main.user_version = " + QString::number(properties.userVersion) + ";";
    }
    require(!node.database.isEmpty() && !node.database.contains(QChar::Null), "数据库名称无效");
    const auto root = "ALTER DATABASE " + quoteIdentifier(node.database, profile.driver);
    if (isMySqlFamily(profile.driver) || profile.driver==K::GBase8a)
        return root + " DEFAULT CHARACTER SET " + optionName(properties.charset) +
               " COLLATE " + optionName(properties.collation) + ";";
    if (profile.driver == K::SQLServer)
        return root + " COLLATE " + optionName(properties.collation) + ";";
    require(!properties.owner.isEmpty() && !properties.owner.contains(QChar::Null),
                    "所有者名称无效");
    return root + " OWNER TO " + quoteIdentifier(properties.owner, profile.driver) + ";";
}

void applyDatabaseProperties(const ConnectionProfile& profile, const CatalogNode& node,
                             const DatabaseProperties& properties, const Cancellation& cancel) {
    const auto sql = alterDatabaseSql(profile, node, properties);
    auto target = scopeDatabase(profile, node);
    target.advanced.initialSql.clear();
    if (target.driver == K::SQLServer)
        target.database = "master";
    auto db = connectDatabase(target);
    read(*db, sql, cancel);
}

DatabaseSearchResult searchDatabase(const ConnectionProfile& profile, const DatabaseSearchRequest& request,
                                    const Cancellation& cancel, const DatabaseProgress& progress) {
    auto result = searchDatabaseObjects(profile, profile.database, request, {}, true, cancel);
    if (progress) progress(result.scanned, result.scanned);
    return result;
}

QString databaseSearchRegexError(const QString& pattern) {
    const auto expression = searchRegex(pattern);
    return expression.isValid() ? QString{} : expression.errorString();
}

bool databaseSearchKindHasCode(const QString& kind) {
    return kind == "function" || kind == "procedure" || kind == "trigger" ||
           kind == "package" || kind == "event";
}

DatabaseSearchResult searchDatabaseObjects(const ConnectionProfile& profile, const QString& database,
                                           const DatabaseSearchRequest& request, const QString& cachePath,
                                           bool canRefresh, const Cancellation& cancel,
                                           const DatabaseSearchHitSink& onHit) {
    const OperationTimer timing(TimedOperation::LoadCatalog);
    require(!request.text.isEmpty() && request.text.size() <= 512 &&
            !request.text.contains(QChar::Null), "请输入长度不超过 512 的对象查找内容");
    if (cancel->load() || !request.scope) return {};
    if (request.mode == DatabaseSearchMode::Regex) {
        const auto error = databaseSearchRegexError(request.text);
        require(error.isEmpty(), "正则表达式无效：" + error);
    }
    if (isEtcd(profile.driver) || profile.driver==DatabaseKind::ZooKeeper || profile.driver==DatabaseKind::Consul || profile.driver==DatabaseKind::Nacos) {
        DatabaseSearchResult unavailable;
        if (!canRefresh) {
            unavailable.skipped=1;
            unavailable.warnings << "请先打开连接，再搜索当前目录。";
            return unavailable;
        }
        auto target=profile;
        target.readOnly=true;
        target.advanced.initialSql.clear();
        target.advanced.readTimeout=qBound(1,target.advanced.readTimeout>0 ? target.advanced.readTimeout : 10,15);
        try {
            auto service=connectDatabase(target);
            if (target.driver==DatabaseKind::ZooKeeper)
                return search_detail::zooKeeperObjects(*service,target,request,cancel,onHit);
            if (target.driver==DatabaseKind::Nacos)
                return search_detail::nacosObjects(*service,target,database,request,cancel,onHit);
            if (target.driver==DatabaseKind::Consul)
                return search_detail::consulObjects(*service,target,request,cancel,onHit);
            return search_detail::etcdObjects(*service,target,request,cancel,onHit);
        } catch (const std::exception& error) {
            if (!cancel->load()) {
                unavailable.skipped=1;
                unavailable.warnings << QString::fromUtf8(error.what()).left(500);
            }
            return unavailable;
        }
    }
    if (supportsVectorService(profile.driver))
        return search_detail::vectorObjects(profile, database, request, cachePath, canRefresh, cancel, onHit);
    if (isCommandDatabase(profile.driver)) {
        if (!isRedisFamily(profile.driver) && !isMongoFamily(profile.driver)) {
            DatabaseSearchResult unavailable;
            unavailable.warnings << "此连接类型暂不支持对象搜索";
            return unavailable;
        }
        if (canRefresh) return search_detail::commands(profile, database, request, cancel, onHit);
        DatabaseSearchResult unavailable; unavailable.skipped=1;
        unavailable.warnings << "此数据库的搜索需要先打开连接";
        return unavailable;
    }
    const bool dataSearch = request.scope.testFlag(DatabaseSearchScope::Data);
    const bool namesSearch = request.scope.testFlag(DatabaseSearchScope::ObjectNames);
    const bool codeSearch = request.scope.testFlag(DatabaseSearchScope::ObjectDefinitions);
    const bool commentsSearch = request.scope.testFlag(DatabaseSearchScope::Comments);
    const bool codeOnly = codeSearch && !namesSearch && !commentsSearch && !dataSearch;
    const bool manticore=profile.driver==K::ManticoreSearch;
    const bool quest=profile.driver==K::QuestDb;
    const bool tdengine=profile.driver==K::Tdengine;
    const bool iotdb=profile.driver==K::IoTDb;
    const bool cnos=profile.driver==K::CnosDb;
    const bool ignite=profile.driver==K::Ignite3 || profile.driver==K::Ignite2;
    const bool kwdb=profile.driver==K::KwDb;
    const bool streaming=isStreamingSql(profile.driver);
    const bool interSystems=isInterSystems(profile.driver);
    QSet<QString> globalObjects;
    const bool flatServer=manticore || quest;
    const bool access=profile.driver==K::Access;
    const bool bigquery=profile.driver==K::BigQuery;
    const bool spanner=isSpanner(profile.driver);
    const auto project=bigquery ? profile.database.section('.',0,0) : QString{};
    const auto kindHasCode=[&](const QString& kind) {
        if (access) return kind=="view" || kind=="accessSavedQuery";
        if (tdengine) return kind=="tdStream";
        if (iotdb || cnos || ignite) return false;
        return manticore ? kind=="materializedView" : databaseSearchKindHasCode(kind);
    };
    if (codeOnly && !request.objectKinds.isEmpty() &&
        std::none_of(request.objectKinds.cbegin(), request.objectKinds.cend(), kindHasCode))
        return {};
    const bool fieldsSearch = request.separateFields && request.objectKinds.contains("column") &&
        (namesSearch || commentsSearch);
    const bool needsSeparateComments = request.separateFields && commentsSearch;
    const search_detail::TextMatcher matcher(request);
    DatabaseSearchResult out;
    const auto warn = [&](const QString& message) {
        ++out.skipped;
        if (out.warnings.size() < 10) out.warnings.push_back(message.left(500));
    };
    std::unique_ptr<MetadataStore> cache;
    try {
        if (!cachePath.isEmpty()) cache = std::make_unique<MetadataStore>(cachePath);
    } catch (const std::exception&) { warn("本地元数据缓存暂不可用"); }
    auto target = profile;
    // Only request a driver-enforced read-only session where one is supported.
    // Other adapters execute the fixed catalog/SELECT queries with the account's permissions.
    target.readOnly = profile.readOnly || isFileDatabase(profile.driver) ||
        (isMySqlFamily(profile.driver) && profile.driver != K::Dolt && profile.driver != K::TdSql && profile.driver != K::GoldenDb) ||
        usesNativePostgres(profile.driver);
    target.advanced.initialSql.clear();
    target.advanced.connectTimeout = qBound(1, target.advanced.connectTimeout, 5);
    const bool ownerCatalog = usesOracleSql(profile.driver) || profile.driver == K::YashanDb;
    const bool hiveSchema=profile.driver==K::Hive || usesTranswarpWarehouse(profile.driver);
    const bool cql=isCqlFamily(profile.driver);
    const bool igniteFields=ignite && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const bool igniteIndexes=ignite && (request.objectKinds.isEmpty() || request.objectKinds.contains("index"));
    const auto igniteSuffix=QString(profile.driver==K::Ignite2?"-ignite2":"-ignite3")+
        (igniteIndexes?"-indexes":"")+(igniteFields?"-fields":"");
    const bool cnosFields=cnos && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const bool kwdbFields=kwdb && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const auto kwdbSuffix=QString("-kwdb-search")+(kwdbFields?"-fields":"")+
        (codeSearch?"-code":"")+(request.excludeSystemObjects?"":"-system");
    const auto cnosSuffix=QString("-cnosdb")+(cnosFields?"-fields":"");
    const bool iotdbFields=iotdb && (fieldsSearch || dataSearch || (!request.separateFields && (namesSearch || commentsSearch)));
    const auto iotdbSuffix=QString(profile.iotdbTable?"-iotdb-table":"-iotdb-tree")+(iotdbFields?"-fields":"");
    const bool tdengineFields=tdengine && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const auto tdengineSuffix=QString("-tdengine")+(codeSearch?"-code":"")+(tdengineFields?"-fields":"");
    const bool questFields=quest && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const bool questIndexes=quest && (request.objectKinds.isEmpty() || request.objectKinds.contains("index"));
    const auto questSuffix = QString("-questdb-search") + (questFields ? "-fields" : "") + (questIndexes ? "-indexes" : "");
    const bool manticoreFields=manticore && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const bool manticoreIndexes=manticore && (request.objectKinds.isEmpty() || request.objectKinds.contains("index"));
    const bool accessIndexes=access && (request.objectKinds.isEmpty() || request.objectKinds.contains("index"));
    const QString accessSuffix=QString("-access-search")+(accessIndexes ? "-indexes" : "")+(codeSearch ? "-code" : "");
    const auto interSystemsSuffix=QString("-intersystems-search")+(codeSearch?"-code":"")+
        ((request.objectKinds.isEmpty() || request.objectKinds.contains("index"))?"-indexes":"")+
        (request.excludeSystemObjects?"":"-system");
    const bool bigQueryFields=bigquery && (fieldsSearch || dataSearch || (!request.separateFields && namesSearch));
    const bool bigQueryIndexes=bigquery && (request.objectKinds.isEmpty() || request.objectKinds.contains("index"));
    const auto spannerSuffix=QString("-spanner-search")+(codeSearch?"-code":"");
    const auto bigQuerySuffix=QString("-bigquery-search")+(bigQueryFields?"-fields":"")+
        (bigQueryIndexes?"-indexes":"")+(codeSearch?"-code":"");
    if (bigquery) {
        target.database=project;
        target.readOnly=true;
    }
    const auto manticoreSearchSuffix=QString("-manticore-search") +
        (manticoreFields ? "-columns" : "") + (manticoreIndexes ? "-indexes" : "") +
        (codeSearch ? "-code" : "") + (dataSearch ? "-data" : "");
    if (profile.driver==K::Dremio) target.database.clear();
    if (manticore) {
        target.database.clear();
        target.readOnly=true;
    }
    const bool spark=canUseSparkObjectDialect(profile);
    if (profile.driver==K::Kyuubi && !spark) {
        warn("对象搜索适用于 Kyuubi 的 Spark SQL 引擎。");
        return out;
    }
    const bool dremio=profile.driver==K::Dremio;
    const bool scopedCatalog=ownerCatalog || hiveSchema || spark || cql || bigquery || spanner || dremio || ignite || streaming || interSystems;
    const bool sqlite = isFileDatabase(profile.driver);
    const bool service = usesSchemaAtConnection(profile.driver) && !spark;
    const auto schemaFilter = flatServer || isMySqlFamily(profile.driver) || isAnalyticalMySql(profile.driver) || profile.driver == K::SQLite ? QString{} : request.schema;
    if (request.excludeSystemObjects &&
        (search_detail::isSystemDatabase(profile.driver, database) || isSystemSchema(profile.driver, schemaFilter)))
        return out;
    // Older snapshots for these drivers omit system objects during collection.
    // Keep them usable with the default filter and use a distinct snapshot for the expanded inventory.
    const bool includeSystemCatalog = !request.excludeSystemObjects &&
        (profile.driver == K::SQLite || profile.driver == K::DuckDb || isDistributedPostgres(profile.driver));
    using Scope = QPair<QString, QString>;
    QMap<Scope, QStringList> candidates;
    const auto addScope = [&](const QString& db, const QString& schema) {
        auto& variants = candidates[{db, scopedCatalog ? schema : QString{}}];
        if (!variants.contains(schema)) variants << schema;
    };
    if (flatServer) addScope(quest ? profile.database : QString{},{});
    else if (cache) try {
        for (const auto& scope : cache->searchScopes(profile)) {
            if ((service || sqlite) && scope.first != (bigquery ? project : profile.database)) continue;
            if (!service && !sqlite && !database.isEmpty() && scope.first != database) continue;
            if (scopedCatalog && !schemaFilter.isEmpty() && scope.second != schemaFilter) continue;
            // The default Oracle snapshot represents one implicit owner, not the whole service.
            addScope(scope.first, ownerCatalog && scope.second.isEmpty() ? profile.user.toUpper() : scope.second);
            if (ownerCatalog && scope.second.isEmpty()) candidates[{scope.first, profile.user.toUpper()}] << QString{};
        }
    } catch (const std::exception&) { warn("无法读取本地对象索引"); }
    const bool wholeConnection = (streaming || interSystems) ? database.isEmpty() :
        scopedCatalog ? schemaFilter.isEmpty() : !service && !sqlite && database.isEmpty();
    std::unique_ptr<Database> discovery;
    if (!flatServer && !wholeConnection) {
        const auto db = bigquery ? project : usesTranswarpWarehouse(profile.driver) ? schemaFilter : service || sqlite ? profile.database : database;
        auto& variants = candidates[{db, scopedCatalog ? schemaFilter : QString{}}];
        if (variants.isEmpty()) variants << (scopedCatalog ? schemaFilter : QString{});
    } else if (!flatServer && canRefresh && !cancel->load()) {
        try {
            discovery = connectDatabase(target);
            if (ownerCatalog) {
                for (const auto& row : read(*discovery, "SELECT DISTINCT owner FROM all_objects WHERE object_type "
                    "IN('TABLE','VIEW','MATERIALIZED VIEW','FUNCTION','PROCEDURE','UDF','INDEX','SEQUENCE','TRIGGER','TYPE','SYNONYM','PACKAGE') "
                    "ORDER BY owner", cancel, 4096).rows) {
                    const auto owner = row.value(0).toString();
                    if (!candidates.contains({profile.database, owner})) addScope(profile.database, owner);
                }
            } else {
                CatalogNode root; root.kind = "connection";
                if (spark && !kyuubiSparkSession(*discovery,target,cancel)) {
                    warn("当前 Kyuubi 后端不支持 Spark 对象搜索。");
                    return out;
                }
                const auto namespaces = spark ? loadSparkCatalog(*discovery,target,root,cancel)
                    : loadCatalog(*discovery,target,root,cancel);
                require(namespaces.error.isEmpty(), namespaces.error);
                if (namespaces.truncated) warn("连接目录已达到读取上限");
                for (const auto& node : namespaces.nodes) {
                    if ((hiveSchema || cql || bigquery || spanner || dremio || ignite) && node.kind=="schema") {
                        addScope(bigquery ? project : usesTranswarpWarehouse(profile.driver) ? node.schema : profile.database,node.schema);
                        continue;
                    }
                    if (node.kind != "database") continue;
                    if (interSystems && !database.isEmpty() && node.database.compare(database,Qt::CaseInsensitive)) continue;
                    if (spark) {
                        if (!database.isEmpty() && node.database!=database) continue;
                        const auto scopes=loadSparkCatalog(*discovery,target,node,cancel);
                        if (!scopes.error.isEmpty()) { warn(scopes.error); continue; }
                        if (scopes.nodes.isEmpty()) addScope(node.database,{});
                        for (const auto& item:scopes.nodes) addScope(node.database,item.schema);
                        continue;
                    }
                    if (!candidates.contains({node.database, (streaming || interSystems) ? schemaFilter : QString{}}))
                        addScope(node.database, (streaming || interSystems) ? schemaFilter : QString{});
                }
            }
        } catch (const std::exception& e) { warn("无法读取连接目录：" + QString::fromUtf8(e.what())); }
    }
    if (candidates.isEmpty() && canRefresh && !cancel->load() && !cql && !bigquery) addScope(profile.database, ownerCatalog ? profile.user.toUpper() : QString{});
    discovery.reset();
    auto scopes = candidates.keys();
    const Scope preferred{profile.database, ownerCatalog ? profile.user.toUpper() : QString{}};
    if (scopes.removeAll(preferred)) scopes.prepend(preferred);
    qint64 resultBytes = 0;
    if (dataSearch && !canRefresh) warn("数据搜索需要打开连接，当前仅搜索已缓存的对象");
    constexpr int hitLimit = 2000;
    const auto publish = [&](DatabaseSearchHit hit) {
        const auto& node = hit.node;
        resultBytes += 2LL * (hit.definition.size() + hit.previewSql.size() + hit.excerpt.size() + node.name.size() +
            node.object.size() + node.schema.size() + node.database.size() + hit.matchPreview.text.size()) +
            qsizetype(sizeof(QPair<int, int>)) * (hit.nameHighlights.size() + hit.matchPreview.highlights.size());
        if (out.hits.size() >= hitLimit || resultBytes > 8*1024*1024) {
            warn("结果达到显示上限，请缩小搜索范围");
            return false;
        }
        out.hits.push_back(std::move(hit));
        if (onHit) onHit(out.hits.back());
        return true;
    };
    const auto matchComment = [&](const QString& comments) -> DatabaseSearchSnippet {
        if (comments.isEmpty()) return {};
        auto snippet = matcher.snippet(comments, "注释");
        if (snippet.text.isEmpty() && comments.contains('\n')) {
            for (const auto& line : comments.split('\n')) {
                snippet = matcher.snippet(line, "注释");
                if (!snippet.text.isEmpty()) break;
            }
        }
        return snippet;
    };
    for (const auto& scope : scopes) {
        if (cancel->load()) break;
        if (request.excludeSystemObjects &&
            (search_detail::isSystemDatabase(profile.driver, scope.first) || isSystemSchema(profile.driver, scope.second)))
            continue;
        const auto name = flatServer ? profile.name : scopedCatalog && !scope.second.isEmpty() ? scope.second : sqlite ? profile.name : scope.first;
        MetadataSnapshotPtr snapshot;
        MetadataSnapshotPtr namesOnlySnapshot;
        if (spark) target=scopeSparkCatalog(std::move(target),scope.first);
        else if (profile.driver==K::Kylin) {
            target.jdbcConnectionUrl=profile.jdbcConnectionUrl;
            target=scopeKylinProject(std::move(target),scope.first);
        }
        else target.database = usesTranswarpWarehouse(profile.driver) && !scope.second.isEmpty() ? scope.second : scope.first;
        if (cache) try {
            for (const auto& variant : candidates.value(scope)) {
                const auto key = metadataKey(target, target.database, variant);
                QStringList keys{key + "-search-system-fields"};
                if (!includeSystemCatalog) keys << key + "-search-fields";
                keys << key + "-search-system";
                if (!includeSystemCatalog) keys << key << key + "-search";
                if (access) {
                    keys= QStringList{key+accessSuffix};
                    if (!accessIndexes && !codeSearch) keys<<key;
                }
                if (bigquery) keys= QStringList{key+bigQuerySuffix};
                if (spanner) keys= QStringList{key+spannerSuffix};
                if (interSystems) keys=QStringList{key+interSystemsSuffix};
                if (quest) keys=QStringList{key+questSuffix,key};
                if (tdengine) keys=QStringList{key+tdengineSuffix};
                if (iotdb) keys=QStringList{key+iotdbSuffix};
                if (cnos) keys=QStringList{key+cnosSuffix};
                if (ignite) keys=QStringList{key+igniteSuffix};
                if (kwdb) keys=QStringList{key+kwdbSuffix};
                if (manticore) {
                    keys= QStringList{key+manticoreSearchSuffix};
                    if (!manticoreIndexes && !codeSearch && !dataSearch) keys<<key;
                }
                for (const auto& candidate : keys) {
                    auto read = cache->load(candidate);
                    const auto now = QDateTime::currentMSecsSinceEpoch();
                    if (!read || ((!access || codeSearch) && !read->definitionsRead) || read->invalidated || read->refreshedMs > now ||
                        now - read->refreshedMs >= MetadataSnapshot::ttlMs) continue;
                    if (!flatServer && !tdengine && !iotdb && !cnos && !kwdb && !access && !bigquery && !spanner && !ignite && !streaming && !interSystems && needsSeparateComments && !candidate.endsWith("-fields")) {
                        if (namesSearch && (!namesOnlySnapshot || read->refreshedMs > namesOnlySnapshot->refreshedMs))
                            namesOnlySnapshot = std::move(read);
                        continue;
                    }
                    if (commentsSearch && !read->commentsRead && canRefresh) continue;
                    if (!snapshot || read->refreshedMs > snapshot->refreshedMs) snapshot = std::move(read);
                }
            }
        } catch (const std::exception&) { warn(name + " · 无法读取缓存"); }
        if (snapshot) ++out.cachedScopes;
        else if (canRefresh) {
            try {
                const auto generation = cache ? cache->generation(profile.id) : -1;
                auto db = connectDatabase(target);
                auto fresh = kwdb ? search_detail::collectKwDb(*db,target,cancel,kwdbFields,codeSearch,!request.excludeSystemObjects) : spark ? collectSparkMetadata(*db,target,scope.first,scope.second,cancel,true) :
                    manticore ? search_detail::collectManticore(*db,target,cancel,manticoreFields,manticoreIndexes,codeSearch,dataSearch) :
                    cnos ? search_detail::collectCnosDb(*db,target,cancel,cnosFields) :
                    ignite ? search_detail::collectIgnite(*db,target,scope.second,cancel,igniteFields,igniteIndexes) :
                    iotdb ? search_detail::collectIoTDb(*db,target,cancel,iotdbFields) :
                    tdengine ? search_detail::collectTdengine(*db,target,cancel,tdengineFields,codeSearch) :
                    quest ? search_detail::collectQuestDb(*db,target,cancel,questFields,questIndexes) :
                    access ? collectAccessMetadata(*db,target,cancel,true,codeSearch,accessIndexes) :
                    bigquery ? collectBigQueryMetadata(*db,target,scope.second,cancel,bigQueryFields,codeSearch,bigQueryIndexes) :
                    spanner ? collectSpannerMetadata(*db,target,scope.second,cancel,codeSearch) :
                    profile.driver==K::Materialize ? collectMaterializeMetadata(*db,target,scope.second,cancel,true) :
                    profile.driver==K::RisingWave ? collectRisingWaveMetadata(*db,target,scope.second,cancel,true) :
                    interSystems ? collectInterSystemsSearch(*db,target,scope.second,codeSearch,
                        request.objectKinds.isEmpty() || request.objectKinds.contains("index"),!request.excludeSystemObjects,cancel) :
                    dremio ? collectDremioMetadata(*db,target,scope.second,cancel,request.separateFields,codeSearch) :
                    search_detail::collect(*db, target, scope.second, cancel, includeSystemCatalog);
                if (manticore) fresh.key += manticoreSearchSuffix;
                else if (quest) fresh.key += questSuffix;
                else if (tdengine) fresh.key += tdengineSuffix;
                else if (iotdb) fresh.key += iotdbSuffix;
                else if (cnos) fresh.key += cnosSuffix;
                else if (ignite) fresh.key += igniteSuffix;
                else if (kwdb) fresh.key += kwdbSuffix;
                else if (access) fresh.key += accessSuffix;
                else if (bigquery) fresh.key += bigQuerySuffix;
                else if (spanner) fresh.key += spannerSuffix;
                else if (interSystems) fresh.key += interSystemsSuffix;
                else {
                    fresh.key += includeSystemCatalog ? "-search-system" : "-search";
                    if (request.separateFields) fresh.key += "-fields";
                }
                snapshot = std::make_shared<const MetadataSnapshot>(std::move(fresh));
                ++out.refreshedScopes;
                if (cache) try { cache->replace(*snapshot, generation); }
                    catch (const std::exception&) { warn(name + " · 缓存未保存"); }
            } catch (const std::exception& e) { warn(name + " · " + QString::fromUtf8(e.what())); }
        }
        const bool namesOnly = !snapshot && bool(namesOnlySnapshot);
        if (namesOnly) {
            snapshot = std::move(namesOnlySnapshot);
            ++out.cachedScopes;
            warn(name + " · 本地缓存需要更新注释，当前按名称查找");
        }
        if (!snapshot) continue;
        if (!snapshot->tablesComplete || !snapshot->routinesComplete || (((!flatServer && !tdengine) || manticoreFields || questFields || tdengineFields) && !snapshot->columnsComplete) ||
            (codeSearch && !snapshot->definitionsComplete) || (commentsSearch && !snapshot->commentsComplete) ||
            (namesSearch && !snapshot->objectWarning.isEmpty()))
            warn(name + " · 部分元数据超过读取限制或服务器未返回定义");
        std::unique_ptr<Database> dataDb;
        bool dataUnavailable = !canRefresh;
        for (const auto& object : snapshot->objects) {
            if (cancel->load()) break;
            if (((tdengine || iotdb) && (object.kind=="function" || object.kind=="trigger")) || (kwdb && object.kind=="function")) {
                const auto identity=object.kind+':'+object.name;
                if (globalObjects.contains(identity)) continue;
                globalObjects.insert(identity);
            }
            const bool hasCode = codeSearch && kindHasCode(object.kind);
            if (codeOnly && !hasCode) continue;
            const bool relation = object.kind == "table" || object.kind == "view" || object.kind == "materializedView" ||
                (iotdb && object.kind=="iotdbDevice") || (cnos && object.kind=="cnosStream");
            const bool routine = object.kind == "function" || object.kind == "procedure";
            if (request.scope == DatabaseSearchScopes{DatabaseSearchScope::Data} && !relation) continue;
            const bool matchObject = request.objectKinds.isEmpty() || request.objectKinds.contains(object.kind);
            if (!matchObject && !(fieldsSearch && relation)) continue;
            if (!spark && object.kind == "database" && object.name != scope.first) continue;
            const auto owner = object.kind == "schema" ? object.name : object.schema;
            if (!schemaFilter.isEmpty() && owner != schemaFilter) continue;
            if (scopedCatalog && !scope.second.isEmpty() && owner != scope.second) continue;
            if (profile.driver == K::SQLite && routine) continue; // Built-in SQLite functions have no database object identity.
            const bool cdcLog = profile.driver==K::ScyllaDb && relation && object.definition=="-- ScyllaDB CDC log";
            const bool manticoreSystem=manticore &&
                (object.name.startsWith("system.",Qt::CaseInsensitive) ||
                 object.packageName.startsWith("system.",Qt::CaseInsensitive));
            if (request.excludeSystemObjects && (cdcLog || manticoreSystem || search_detail::isSystemDatabase(profile.driver,object.database) || isSystemSchema(profile.driver, owner) ||
                (profile.driver == K::SQLite && object.name.startsWith("sqlite_", Qt::CaseInsensitive)))) continue;
            CatalogNode node;
            node.kind = object.kind;
            node.name = node.object = object.name;
            node.database = (sqlite || service) && !bigquery ? QString{} : object.database;
            if (cnos) node.detail=object.type;
            if (interSystems) {
                node.key=object.key;
                if (object.kind=="schema" || object.kind=="database") node.object.clear();
                if (object.kind=="index") node.object=object.packageName;
            }
            if (streaming) {
                node.key=object.key;
                if (object.kind=="schema" || object.kind=="database") node.object.clear();
                else if (object.kind=="index" && profile.driver==K::RisingWave) {
                    node.key.clear();
                    node.object=object.packageName;
                }
            }
            if (ignite) {
                node.key=object.key;
                node.detail=object.type;
                if (object.kind=="index") node.object=object.packageName;
            }
            if (kwdb) {
                node.detail=object.type;
                if (object.kind=="trigger") node.tableProperties["triggerTable"]=object.packageName;
                if (object.kind=="index") node.object=object.type;
                if (object.type.contains("TIME SERIES") || object.type=="TEMPLATE TABLE")
                    node.tableProperties["kwdbEngine"]="TIME SERIES";
            }
            if (iotdb) {
                node.tableProperties["iotdbTable"]=profile.iotdbTable;
                node.tableProperties["iotdbAligned"]=object.type=="ALIGNED";
                node.tableProperties["iotdbRelation"]=object.kind;
            }
            if (tdengine && node.kind=="table") node.tableProperties["tdengineTableKind"]=object.type;
            if (bigquery && relation) node.detail=object.type;
            if (bigquery && routine) node.tableProperties["routineType"]=object.type;
            if ((bigquery || spanner) && object.kind=="index") node.object=object.packageName;
            if (spanner && relation) node.detail=object.type;
            node.schema = isMySqlFamily(profile.driver) || isAnalyticalMySql(profile.driver) ? QString{} : owner;
            if (spark && profile.driver==K::Kyuubi) node.tableProperties["kyuubiSparkCatalog"]=true;
            if ((profile.driver==K::Snowflake || profile.driver==K::DatabricksSql) && routine) node.key=object.type;
            if (usesTranswarpWarehouse(profile.driver) && routine) node.key=object.type;
            if (profile.driver==K::ArgoDb && object.type=="argoMaterializedV2")
                node.tableProperties["argoMaterializedV2"]=true;
            if (profile.driver==K::Impala && routine) {
                node.key=object.type.section(':',1);
                node.tableProperties["impalaAggregate"]=object.type.startsWith("aggregate:");
                if (node.key=="java") node.tableProperties["impalaBinary"]="JAVA";
            }
            if (!relation && !routine) node.detail = object.type;
            if (cql && relation) node.key=object.type;
            if (cdcLog) node.tableProperties["scyllaCdcLog"]=true;
            if (manticore && object.kind=="table") node.tableProperties["manticoreType"]=object.type.toLower();
            if (manticore && object.kind=="function") node.tableProperties["library"]=object.packageName;
            if (access) {
                node.key=object.packageName;
                if (object.kind=="table") node.tableProperties["accessLinked"]=object.type=="链接表";
                if (object.kind=="index") {
                    node.object=object.packageName;
                    node.key.clear();
                }
            }
            if (flatServer && object.kind=="index") {
                node.key=object.name;
                node.object=object.packageName;
            }
            if (cql && object.kind=="index") {
                node.key=object.name;
                node.object=object.packageName;
                node.tableProperties["options"]=QJsonDocument::fromJson(object.definition.toUtf8()).toVariant();
            }
            if (fieldsSearch && relation) {
                for (const auto& field : object.columns) {
                    if (cancel->load()) break;
                    ++out.scanned;
                    auto nameRanges = namesSearch ? matcher.ranges(field.name) : SearchHighlightRanges{};
                    auto comment = commentsSearch && !namesOnly ? matchComment(field.comments) : DatabaseSearchSnippet{};
                    const bool nameMatched = !nameRanges.isEmpty();
                    const bool commentMatched = !comment.text.isEmpty();
                    if (!nameMatched && !commentMatched) continue;
                    auto column = node;
                    column.kind = "column";
                    column.name = field.name;
                    column.detail = field.type;
                    column.expandable = false;
                    column.tableProperties.insert("parentKind", object.kind);
                    QStringList reasons;
                    if (nameMatched) reasons << "名称";
                    if (commentMatched) reasons << "注释";
                    if (!publish({column, reasons.size(), {}, {}, reasons.join("、"),
                                  commentMatched ? field.comments.left(4096) : QString{}, {},
                                  std::move(nameRanges), std::move(comment)})) return out;
                }
            }
            if (!matchObject || cancel->load()) continue;
            ++out.scanned;
            QStringList matched;
            qint64 matches = 0;
            SearchHighlightRanges nameHighlights;
            DatabaseSearchSnippet matchPreview;
            if (namesSearch) {
                nameHighlights = matcher.ranges(object.name);
                qint64 names = nameHighlights.isEmpty() ? 0 : 1;
                if (relation && !request.separateFields) {
                    for (const auto& column : object.columns) {
                        if (!matcher.matches(column.name)) continue;
                        ++names;
                        if (matchPreview.text.isEmpty()) matchPreview = matcher.snippet(column.name, "字段");
                    }
                }
                if (names) { matches += names; matched << (request.separateFields ? "名称" : "名称 / 字段"); }
            }
            if (hasCode && !object.definition.isEmpty() && matcher.matches(object.definition)) {
                ++matches; matched << "定义";
                if (matchPreview.text.isEmpty()) matchPreview = matcher.snippet(object.definition, "定义");
            }
            QString comments;
            if (commentsSearch && !namesOnly) {
                comments = object.comments;
                if (relation && !request.separateFields) {
                    for (const auto& field : object.columns) {
                        if (field.comments.isEmpty() || comments.size() + field.comments.size() >= 65536) continue;
                        if (!comments.isEmpty()) comments += '\n';
                        comments += field.comments;
                    }
                }
                auto comment = matchComment(comments);
                if (!comment.text.isEmpty()) {
                    ++matches; matched << "注释";
                    if (matchPreview.text.isEmpty()) matchPreview = std::move(comment);
                }
            }
            QString preview;
            if (dataSearch && relation && !dataUnavailable && !cancel->load()) {
                try {
                    if (!dataDb) {
                        dataDb = connectDatabase(target);
                        if (bigquery) dataDb->setQuerySchema(scope.second,cancel);
                    }
                    QStringList predicates, fields;
                    const bool matchLocally = interSystems || flatServer || tdengine || iotdb || cnos || access || cql || bigquery || spanner || ignite || request.mode == DatabaseSearchMode::WholeWord ||
                                              request.mode == DatabaseSearchMode::Regex;
                    const auto viewTarget=manticore && object.kind=="materializedView";
                    auto source=node;
                    if (viewTarget) source.object=object.packageName;
                    const auto viewTable=viewTarget ? std::find_if(snapshot->objects.cbegin(),snapshot->objects.cend(),
                        [&](const auto& entry){return entry.kind=="table" && entry.name==source.object;}) : snapshot->objects.cend();
                    const auto& columns=viewTable==snapshot->objects.cend() ? object.columns : viewTable->columns;
                    for (const auto& column : columns) {
                        if (!searchable(column.type, target.driver) || (manticore && column.hidden)) continue;
                        if (matchLocally) {
                            fields << (manticore ? manticoreName(column.name,true) :
                                bigquery ? bigQueryIdentifier(column.name) : quoteIdentifier(column.name,target.driver));
                        } else {
                            TableColumn field;
                            field.name = column.name;
                            field.type = column.type;
                            predicates << dataPredicate(field, target.driver, request);
                        }
                    }
                    if (!fields.isEmpty()) {
                        const auto nativeIoTDb=iotdb ?
                            (profile.iotdbTable ? "SELECT "+fields.join(", ")+" FROM "+iotdbObjectName(profile,source)+" LIMIT 10001" :
                             iotdbPreviewSql(profile,source).replace(" LIMIT 100"," LIMIT 10001")) : QString{};
                        const auto rows = dataDb->execute(iotdb?nativeIoTDb:QString((access || interSystems) ? "SELECT TOP 10001 " : "SELECT ") + fields.join(", ") + " FROM " +
                            qualified(source, target.driver) + (manticore ? " LIMIT 10001 OPTION max_matches=10001" :
                            (bigquery || spanner || quest || tdengine || cnos || ignite) ? " LIMIT 10001" : target.driver==K::ScyllaDb ? " BYPASS CACHE" : ""),
                            {10000, 8 * 1024 * 1024, 65536}, cancel);
                        if (!rows.error.isEmpty()) warn(name + " / " + object.name + " · " + rows.error);
                        if (rows.truncated || rows.cellTruncated)
                            warn(name + " / " + object.name + " · 数据搜索达到读取上限，请缩小范围");
                        qint64 records = 0;
                        for (const auto& row : rows.rows) {
                            if (cancel->load()) break;
                            const auto match = std::find_if(row.cbegin(), row.cend(), [&](const QVariant& value) {
                                return !value.isNull() && value.userType() != QMetaType::QByteArray &&
                                       matcher.matches(value.toString());
                            });
                            if (match != row.cend()) {
                                ++records;
                                if (matchPreview.text.isEmpty()) matchPreview = matcher.snippet(match->toString(), "数据");
                            }
                        }
                        if (records) {
                            matches += records;
                            matched << "数据";
                        }
                    } else if (!predicates.isEmpty()) {
                        const auto from = " FROM " + qualified(node,target.driver) + " WHERE " + predicates.join(" OR ");
                        const auto count = dataDb->execute((target.driver == K::SQLServer ? "SELECT COUNT_BIG(*)" : "SELECT COUNT(*)")+from,
                            {1,4096,1024},cancel);
                        if (!count.error.isEmpty()) warn(name+" / "+object.name+" · "+count.error);
                        else if (!count.cancelled && !cancel->load()) {
                            const auto records = count.rows.value(0).value(0).toLongLong();
                            if (records > 0) {
                                matches += records; matched << "数据";
                                preview = (target.driver == K::SQLServer ? "SELECT TOP (100) *" : "SELECT *")+from;
                                if (usesOracleSql(target.driver) || usesSchemaOnlyJdbc(target.driver))
                                    preview = "SELECT * FROM ("+preview+") WHERE ROWNUM <= 100";
                                else if (target.driver == K::Db2) preview += " FETCH FIRST 100 ROWS ONLY";
                                else if (target.driver != K::SQLServer) preview += " LIMIT 100";
                                preview += ";";
                                if (matchPreview.text.isEmpty()) {
                                    const auto example = dataDb->execute(preview, {4, 256 * 1024, 4096}, cancel);
                                    for (const auto& row : example.rows) {
                                        for (const auto& value : row) {
                                            if (value.isNull() || value.userType() == QMetaType::QByteArray) continue;
                                            matchPreview = matcher.snippet(value.toString(), "数据");
                                            if (!matchPreview.text.isEmpty()) break;
                                        }
                                        if (!matchPreview.text.isEmpty()) break;
                                    }
                                }
                            }
                        }
                    }
                } catch (const std::exception& e) {
                    warn(name+" / "+object.name+" · "+QString::fromUtf8(e.what()));
                    if (!dataDb) dataUnavailable = true;
                }
            }
            if (!matches || cancel->load()) continue;
            const auto excerpt = matched.contains("注释") ? comments.left(4096) : QString{};
            const auto definition = preview.isEmpty() ? object.definition : QString{};
            if (!publish({node,matches,preview,definition,matched.join("、"),excerpt,object.key,
                          std::move(nameHighlights),std::move(matchPreview)})) return out;
        }
    }
    if (!out.cachedScopes && !out.refreshedScopes && !cancel->load() && !canRefresh)
        warn("此范围没有可用的对象缓存，请先打开连接再查找");
    else if (wholeConnection && !canRefresh && !cancel->load())
        warn("当前仅查找已有缓存的范围，打开连接后可查找其余对象");
    return out;
}

DatabaseDictionary loadDatabaseDictionary(const ConnectionProfile& profile, const QString& schema,
                                          const Cancellation& cancel) {
    auto target = profile;
    target.readOnly = profile.readOnly || (profile.driver != K::Dolt && profile.driver != K::TdSql && profile.driver != K::GoldenDb);
    target.advanced.initialSql.clear();
    auto db = connectDatabase(target);
    auto tables = inventory(*db, target, schema, true, cancel);
    DatabaseDictionary dictionary;
    dictionary.serverVersion = db->serverVersion();
    dictionary.scope = target.driver == K::SQLite ? target.name : target.database;
    if (!schema.isEmpty() && target.driver != K::SQLite && !isMySqlFamily(target.driver)) {
        if (!dictionary.scope.isEmpty()) dictionary.scope += " / ";
        dictionary.scope += schema;
    }
    dictionary.tables.reserve(tables.size());
    for (auto& table : tables) {
        require(!cancel->load(), "操作已停止");
        dictionary.tables.push_back({qualified(table.node, target.driver), std::move(table.comment),
                                     std::move(table.columns), table.node.kind, table.node.object,
                                     std::move(table.objects)});
    }
    return dictionary;
}

QString databaseDictionaryHtml(const DatabaseDictionary& dictionary, const Cancellation& cancel) {
    const auto& tables = dictionary.tables;
    const auto formattedComment = [](QString text) {
        return text.replace("\r\n", "\n").replace('\r', '\n').toHtmlEscaped().replace("\n", "<br>");
    };
    QString html = "<!doctype html><html lang='zh'><head><meta charset='utf-8'>"
        "<title>数据库字典</title><style>body{font:15px system-ui;margin:2rem;color:#253548}"
        "table{border-collapse:collapse;margin-bottom:2rem;width:100%}td,th{border:1px solid #d6e0ea;padding:6px 10px}"
        "th{background:#edf3f8;text-align:left}</style></head><body>";
    html += "<h1>数据库字典</h1><p>" + dictionary.scope.toHtmlEscaped() + "</p><ol>";
    for (int i = 0; i < tables.size(); ++i)
        html += "<li><a href='#object-" + QString::number(i) + "'>" +
                tables[i].name.toHtmlEscaped() + "</a></li>";
    html += "</ol>";
    for (int i = 0; i < tables.size(); ++i) {
        require(!cancel->load(), "操作已停止");
        const auto& table = tables[i];
        html += "<h2 id='object-" + QString::number(i) + "'>" +
                table.name.toHtmlEscaped() + "</h2>";
        if (!table.comment.isEmpty()) html += "<p>" + formattedComment(table.comment) + "</p>";
        html += "<table><thead><tr><th>字段</th><th>类型</th><th>允许空值</th>"
                "<th>主键</th><th>默认值</th><th>注释</th></tr></thead><tbody>";
        for (const auto& column : table.columns)
            html += "<tr><td>" + column.name.toHtmlEscaped() + "</td><td>" +
                    column.type.toHtmlEscaped() + "</td><td>" + (column.nullable ? "是" : "否") +
                    "</td><td>" + (column.primaryKey ? "是" : "") + "</td><td>" +
                    column.defaultExpression.toHtmlEscaped() + "</td><td>" + formattedComment(column.comment) +
                    "</td></tr>";
        html += "</tbody></table>";
        require(html.size() <= 8 * 1024 * 1024, "字典超过 8 MiB，请按 Schema 导出");
    }
    return html + "</body></html>";
}
}
