#include "quesail/materialize.hpp"
#include "dremio.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/spanner.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/access.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/catalog.hpp"
#include "quesail/package_design.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/mysql_event_design.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "jdbc_catalog.hpp"
#include "extended_catalog.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "quesail/query_context.hpp"
#include "quesail/view_design.hpp"
#include "metadata_relation_proofs.hpp"
#include "database_search_internal.hpp"
#include "postgres_type_metadata.hpp"
#include "sqlserver_type_metadata.hpp"
#include <QCryptographicHash>
#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <algorithm>
#include <stdexcept>
namespace quesail {
namespace {
QString literal(QString value, const ConnectionProfile &p) {
  if (isMySqlFamily(p.driver))
    return "CONVERT(0x" + QString::fromLatin1(value.toUtf8().toHex()) +
           " USING utf8mb4)";
  value.replace("'", "''");
  if (usesNativePostgres(p.driver))
    value.replace("\\", "\\\\");
  return (usesNativePostgres(p.driver)  ? "E'"
          : p.driver == DatabaseKind::SQLServer ? "N'"
                                                : "'") +
         value + "'";
}
} // namespace

QString metadataObjectFingerprint(const QString &kind, const QString &schema,
                                  const QString &identity) {
  return QString::fromLatin1(
      QCryptographicHash::hash(QJsonDocument(QJsonArray{kind, schema, identity})
                                   .toJson(QJsonDocument::Compact),
                               QCryptographicHash::Sha256)
          .toHex());
}

void metadata_detail::appendPostgresTypeMetadata(
    MetadataSnapshot &snapshot, const QString &schema,
    const std::function<QueryResult(const QString &, int)> &read) {
  if (snapshot.objects.size() >= 20000) return;
  ConnectionProfile profile;
  profile.driver = snapshot.driver;
  const QString scope = schema.isEmpty() ? QString{} : " AND n.nspname=" + literal(schema, profile);
  // Select both names and all their members in one catalog snapshot. A
  // composite backing a table is already represented by the table catalog.
  const auto rows = read(
      "WITH visible AS (SELECT t.oid,t.typname,n.nspname,t.typtype,t.typrelid "
      "FROM pg_catalog.pg_type t JOIN pg_catalog.pg_namespace n ON n.oid=t.typnamespace "
      "LEFT JOIN pg_catalog.pg_class c ON c.oid=t.typrelid "
      "WHERE (t.typtype='e' OR (t.typtype='c' AND c.relkind='c')) "
      "AND n.nspname NOT IN ('pg_catalog','information_schema') "
      "AND n.nspname !~ '^pg_(temp_|toast)' "
      "AND pg_catalog.has_schema_privilege(n.oid,'USAGE') "
      "AND pg_catalog.has_type_privilege(t.oid,'USAGE')" + scope +
      ") SELECT v.nspname,v.typname,v.oid::text,v.typtype::text,COALESCE(a.attnum,0)::bigint,"
      "a.attname::text," + metadata_detail::postgresAttributeTypeSql +
      " FROM visible v LEFT JOIN pg_catalog.pg_attribute a ON a.attrelid=v.typrelid "
      "AND a.attnum>0 AND NOT a.attisdropped " + metadata_detail::postgresAttributeTypeJoins +
      "WHERE v.typtype='c' "
      "UNION ALL SELECT nspname,typname,v.oid::text,typtype::text,"
      "CASE WHEN e.oid IS NULL THEN 0 ELSE row_number() OVER (PARTITION BY v.oid ORDER BY e.enumsortorder) END,"
      "e.enumlabel::text,NULL FROM visible v LEFT JOIN pg_catalog.pg_enum e ON e.enumtypid=v.oid "
      "WHERE typtype='e' ORDER BY 1,2,3,5 LIMIT 8193", 8192);
  if (rows.cancelled || !rows.error.isEmpty())
    throw std::runtime_error("PostgreSQL type metadata query failed");
  if (rows.truncated || rows.cellTruncated || rows.cachedBytes > 2 * 1024 * 1024) {
    if (snapshot.objectWarning.isEmpty()) snapshot.objectWarning = "复合类型和枚举已达到读取上限";
    return;
  }

  QVector<MetadataObject> shapes;
  QString previousOid;
  for (const auto &row : rows.rows) {
    if (row.size() != 7 || row[2].toString().isEmpty() ||
        (row[3].toString() != "c" && row[3].toString() != "e"))
      throw std::runtime_error("invalid PostgreSQL type metadata shape");
    const auto oid = row[2].toString();
    if (shapes.isEmpty() || previousOid != oid) {
      MetadataObject type;
      type.kind = "type";
      type.database = snapshot.database;
      type.schema = row[0].toString();
      type.name = row[1].toString();
      type.key = metadataObjectFingerprint(type.kind, type.schema, oid);
      type.type = row[3].toString() == "c" ? postgresComposite : postgresEnum;
      shapes.push_back(std::move(type));
      previousOid = oid;
    }
    const auto ordinal = row[4].toInt();
    if (ordinal > 0)
      shapes.back().columns.push_back({row[5].toString(), row[6].toString(), {}, ordinal});
  }
  QHash<QString, int> known;
  qsizetype members = 0;
  for (int i = 0; i < snapshot.objects.size(); ++i) {
    const auto &object = std::as_const(snapshot.objects)[i];
    if (object.kind == "type") known.insert(object.key, i);
    members += object.columns.size() + object.resultColumns.size();
  }
  for (auto &shape : shapes) {
    if (members + shape.columns.size() > 100000) break;
    const auto position = known.value(shape.key, -1);
    if (position < 0 && snapshot.objects.size() >= 20000) continue;
    members += shape.columns.size();
    if (position >= 0)
      snapshot.objects[position] = std::move(shape);
    else
      snapshot.objects.push_back(std::move(shape));
  }
}
MetadataSnapshot collectMetadata(Database &db, const ConnectionProfile &p,
                                 const QString &schema,
                                 const Cancellation &cancel, bool searchOnly, bool includeSystemObjects) {
  if (p.driver==DatabaseKind::Materialize) return collectMaterializeMetadata(db,p,schema,cancel,searchOnly);
  if (p.driver==DatabaseKind::RisingWave) return collectRisingWaveMetadata(db,p,schema,cancel,searchOnly);
  if (isSpanner(p.driver)) return collectSpannerMetadata(db,p,schema,cancel,searchOnly);
  if (p.driver==DatabaseKind::Ignite3 || p.driver==DatabaseKind::Ignite2) {
    auto resolved=schema.isEmpty() ? (p.database.isEmpty()?QString("PUBLIC"):p.database) : schema;
    if (schema.isEmpty() && p.driver==DatabaseKind::Ignite2) {
      const auto current=db.jdbcMetadata(JdbcMetadata::CurrentSchema,{},{},{1,4096,512},cancel);
      if (!current.rows.value(0).value(0).toString().isEmpty()) resolved=current.rows.front().front().toString();
    }
    auto out=search_detail::collectIgnite(db,p,resolved,cancel,true,false);
    out.schema=schema;
    out.key=metadataKey(p,p.database,schema);
    out.searchPath<<resolved;
    return out;
  }
  if (p.driver==DatabaseKind::BigQuery)
    return collectBigQueryMetadata(db,p,schema,cancel,true,searchOnly,false);
  if (p.driver==DatabaseKind::Access)
    return collectAccessMetadata(db,p,cancel,true,false);
  if (p.driver==DatabaseKind::Tdengine) return search_detail::collectTdengine(db,p,cancel,true,searchOnly);
  if (p.driver==DatabaseKind::QuestDb)
    return search_detail::collectQuestDb(db,p,cancel,true,true);
  if (p.driver==DatabaseKind::ManticoreSearch)
    return search_detail::collectManticore(db,p,cancel,true,false,false,false);
  if (p.driver==DatabaseKind::Kylin) return collectKylinMetadata(db,p,schema,cancel);
  if (p.driver==DatabaseKind::Hive) return collectHiveMetadata(db,p,schema,cancel,searchOnly);
  if (p.driver==DatabaseKind::Impala) return collectImpalaMetadata(db,p,cancel,searchOnly);
  if (usesSparkObjectDialect(p.driver) && kyuubiSparkSession(db,p,cancel)) {
    auto result=collectSparkMetadata(db,p,p.sparkJdbcSchema.isNull() ? QString("spark_catalog") : p.database,schema,cancel,searchOnly);
    if (p.driver==DatabaseKind::Kyuubi && p.sparkJdbcSchema.isNull()) {
      result.database.clear();
      result.key=metadataKey(p,{},schema);
    }
    return result;
  }
  if (p.driver==DatabaseKind::DatabricksSql)
    return collectDatabricksMetadata(db,p,schema,cancel,searchOnly);
  if (p.driver==DatabaseKind::Snowflake)
    return collectSnowflakeMetadata(db,p,schema,cancel,searchOnly);
  if (p.driver==DatabaseKind::GBase8a || usesExtendedCatalog(p.driver))
    return collectExtendedMetadata(db,p,schema,cancel,searchOnly);
  if (p.driver==DatabaseKind::Dremio)
    return collectDremioMetadata(db,p,schema,cancel,true,true);
  if (isTrinoFamily(p.driver))
    return collectTrinoMetadata(db, p, schema, cancel, searchOnly);
  if (p.driver==DatabaseKind::Kyuubi) {
    auto result=collectJdbcMetadata(db,p,schema,cancel,searchOnly);
    result.database.clear();
    result.key=metadataKey(p,{},schema);
    return result;
  }
  if (p.driver==DatabaseKind::HsqlDb || p.driver==DatabaseKind::Derby || hasAnalyticalJdbcWorkbench(p.driver) || p.driver==DatabaseKind::SapHana || usesTranswarpWarehouse(p.driver) || usesJdbcCatalog(p.driver) || (isManualJdbc(p.driver) && p.driver != DatabaseKind::YashanDb && supportsPackages(p.driver)))
    return collectJdbcMetadata(db, p, schema, cancel, searchOnly);
  MetadataSnapshot out;
  out.profileId = p.id;
  out.identity = metadataIdentity(p);
  out.database = p.database;
  out.schema = schema;
  out.key = metadataKey(p, p.database, schema);
  out.driver = p.driver;
  out.serverVersion = db.serverVersion();
  QElapsedTimer elapsed;
  elapsed.start();
  qint64 total = 0;
  auto query = [&](const QString &sql, int maxRows) {
    if (cancel->load() || elapsed.elapsed() > 15000)
      throw std::runtime_error(
          "metadata refresh cancelled or exceeded time budget");
    QueryLimits limit;
    limit.maxRows = maxRows;
    limit.maxBytes = 8 * 1024 * 1024;
    limit.maxCellBytes = 4096;
    auto r = db.execute(sql, limit, cancel);
    if (r.cancelled || !r.error.isEmpty())
      throw std::runtime_error(r.error.isEmpty() ? "metadata refresh cancelled"
                                                 : r.error.toStdString());
    total += r.cachedBytes;
    if (total > 24 * 1024 * 1024)
      throw std::runtime_error("metadata collection byte budget exceeded");
    return r;
  };
  QString tables, columns, routines, parameters, postgresRoutineColumns;
  QString postgresRoutineKind = "p.prokind";
  QString postgresRoutineType;
  QString oraclePackageRoutines, oraclePackageParameters, oracleMacros;
  auto sch = literal(schema, p), database = literal(p.database, p);
  if (isMySqlFamily(p.driver)) {
    auto settings = query("SELECT @@lower_case_table_names", 1);
    out.caseSensitive =
        settings.rows.isEmpty() || settings.rows[0][0].toInt() == 0;
    out.searchPath = QStringList{p.database};
    tables = "SELECT table_schema,table_name,CASE WHEN table_type='VIEW' THEN "
             "'view' ELSE 'table' END,CASE WHEN table_type='VIEW' THEN NULL ELSE table_comment END "
             "FROM information_schema.tables WHERE "
             "table_schema=" +
             database + " ORDER BY table_name";
    columns = "SELECT "
              "table_schema,table_name,ordinal_position,column_name,column_"
              "type,CASE WHEN is_nullable='NO' AND extra NOT LIKE '%GENERATED%' THEN 1 ELSE 0 END,"
              "CASE WHEN UPPER(extra) LIKE '%INVISIBLE%' THEN 1 ELSE 0 END,column_comment "
              "FROM information_schema.columns WHERE table_schema=" +
              database + " ORDER BY table_name,ordinal_position";
    routines =
        "SELECT "
        "r.routine_schema,r.routine_name,LOWER(r.routine_type),r.data_type,r."
        "specific_name,COUNT(CASE WHEN p.ordinal_position>0 THEN 1 "
        "END),COUNT(CASE WHEN p.ordinal_position>0 THEN 1 END),0,r.routine_comment FROM "
        "information_schema.routines r LEFT JOIN information_schema.parameters "
        "p ON p.specific_schema=r.routine_schema AND "
        "p.specific_name=r.specific_name AND p.routine_type=r.routine_type "
        "WHERE r.routine_schema=" +
        database +
        " GROUP BY "
        "r.routine_schema,r.routine_name,r.routine_type,r.data_type,r.specific_"
        "name,r.routine_comment ORDER BY r.routine_name";
    parameters =
        "SELECT "
        "r.routine_schema,r.routine_name,LOWER(r.routine_type),r.specific_name,"
        "p.ordinal_position,p.parameter_name,p.dtd_identifier,COALESCE(p."
        "parameter_mode,'RETURN'),CASE WHEN p.parameter_mode IN('IN','INOUT') "
        "THEN 1 ELSE 0 END,0,0 FROM information_schema.routines r JOIN "
        "information_schema.parameters p ON p.specific_schema=r.routine_schema "
        "AND p.specific_name=r.specific_name AND p.routine_type=r.routine_type "
        "WHERE r.routine_schema=" +
        database +
        " AND p.ordinal_position>0 ORDER BY r.routine_name,p.ordinal_position";
  } else if (usesNativePostgres(p.driver)) {
    auto path = query("SELECT unnest(current_schemas(true))", 64);
    if (p.driver == DatabaseKind::HighGo) {
      const auto modern = query(
          "SELECT CASE WHEN EXISTS(SELECT 1 FROM pg_catalog.pg_attribute "
          "WHERE attrelid='pg_catalog.pg_proc'::regclass AND attname='prokind' AND NOT attisdropped) "
          "THEN 1 ELSE 0 END", 1);
      if (modern.rows.value(0).value(0).toInt() == 0) {
        postgresRoutineKind = "CASE WHEN p.proisagg THEN 'a' WHEN p.proiswindow THEN 'w' "
                              "ELSE COALESCE(pg_catalog.to_jsonb(p)->>'protype','f') END";
      }
    }
    postgresRoutineType = "CASE WHEN (" + postgresRoutineKind + ")='p' THEN 'procedure' ELSE 'function' END";
    if (schema.isEmpty())
      for (const auto &row : path.rows)
        out.searchPath << row[0].toString();
    else {
      out.searchPath << "pg_catalog" << schema;
      out.searchPath.removeDuplicates();
    }
    const QString filter=QString("n.nspname NOT LIKE 'pg_toast%' AND n.nspname NOT LIKE 'pg_temp_%' AND "
        "has_schema_privilege(n.oid,'USAGE')")+
        (p.driver==DatabaseKind::PolarDbPostgres ? " AND COALESCE(pg_catalog.to_jsonb(n)->>'nsppkgns','0')='0'" :
         p.driver==DatabaseKind::OpenTenBase ? " AND NOT EXISTS(SELECT 1 FROM pg_catalog.pg_package k WHERE k.pkgcrrspndingns=n.oid)" : "");
    const auto relationFilter=filter+(p.driver==DatabaseKind::Cloudberry
        ? " AND NOT COALESCE((pg_catalog.to_jsonb(c)->>'relisdynamic')::bool,false)" : "");
    const auto routineFilter = filter + (usesGaussWireCatalog(p.driver) ? " AND p.propackageid=0" : "");
    const QString generated=p.driver==DatabaseKind::PolarDbPostgres || p.driver==DatabaseKind::OpenTenBase || usesGaussWireCatalog(p.driver)
        ? "COALESCE(pg_catalog.to_jsonb(a)->>'attgenerated','')" : "a.attgenerated";
    // Oracle compatibility treats the empty SQL literal as NULL.
    const auto ordinaryColumn = p.driver == DatabaseKind::HighGo
        ? "COALESCE(pg_catalog.length((" + generated + ")::text),0)=0" : generated + "=''";
    tables = "SELECT n.nspname,c.relname,CASE WHEN c.relkind='m' THEN 'materializedView' WHEN c.relkind='v' THEN "
             "'view' ELSE 'table' END,c.oid::text,"
             "CASE WHEN c.relkind='r' AND NOT c.relhassubclass THEN 1 ELSE 0 END,"
             "(SELECT pg_catalog.json_agg(a.attname ORDER BY k.ord)::text "
             "FROM pg_catalog.pg_constraint pk JOIN pg_catalog.pg_index i ON i.indexrelid=pk.conindid "
             "CROSS JOIN LATERAL pg_catalog.unnest(pk.conkey) WITH ORDINALITY AS k(attnum,ord) "
             "JOIN pg_catalog.pg_attribute a ON a.attrelid=c.oid AND a.attnum=k.attnum "
             "WHERE pk.conrelid=c.oid AND pk.contype='p' AND pk.convalidated AND NOT pk.condeferrable "
             "AND i.indisvalid AND i.indisready AND i.indimmediate),"
             "CASE WHEN c.relkind='r' AND NOT c.relrowsecurity THEN 1 ELSE 0 END,"
             "CASE WHEN c.relkind='f' THEN 1 ELSE 0 END,pg_catalog.obj_description(c.oid,'pg_class') "
             "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace WHERE c.relkind "
             "IN('r','p','v','m','f') AND " +
             relationFilter +
             " AND "
             "has_table_privilege(c.oid,'SELECT,INSERT,UPDATE,DELETE,"
             "REFERENCES') ORDER BY n.nspname,c.relname";
    columns =
        QStringLiteral("SELECT n.nspname,c.relname,a.attnum,a.attname,") +
        metadata_detail::postgresAttributeTypeSql +
        ",CASE WHEN a.attnotnull AND "+ordinaryColumn+" THEN 1 ELSE 0 END,"
        "CASE WHEN "+generated+"='s' THEN 'stored' WHEN "+generated+"='v' THEN 'virtual' "
        "WHEN "+ordinaryColumn+" THEN 'ordinary' END,"
        "pg_catalog.col_description(c.oid,a.attnum) "
        "FROM pg_attribute a JOIN pg_class c ON c.oid=a.attrelid "
        "JOIN pg_namespace n ON n.oid=c.relnamespace " + metadata_detail::postgresAttributeTypeJoins +
        "WHERE a.attnum>0 AND NOT "
        "a.attisdropped AND c.relkind IN('r','p','v','m','f') AND " +
        relationFilter +
        " AND "
        "has_table_privilege(c.oid,'SELECT,INSERT,UPDATE,DELETE,REFERENCES') "
        "ORDER BY n.nspname,c.relname,a.attnum";
    const QString count = "CASE WHEN (" + postgresRoutineKind + ")='p' THEN "
                          "COALESCE(array_length(p.proallargtypes,1),p."
                          "pronargs) ELSE p.pronargs END";
    routines =
        "SELECT n.nspname,p.proname," + postgresRoutineType + ",format_type(p.prorettype,NULL),p.oid::text," +
        count +
        "-p.pronargdefaults-CASE WHEN p.provariadic<>0 THEN 1 ELSE 0 END," +
        count +
        ",CASE WHEN p.provariadic<>0 THEN 1 ELSE 0 END," + postgresRoutineKind +
        ",p.provolatile,CASE WHEN p.proretset THEN 1 ELSE 0 END,"
        "pg_catalog.obj_description(p.oid,'pg_proc') FROM pg_proc p JOIN "
        "pg_namespace n ON n.oid=p.pronamespace WHERE " +
        routineFilter +
        " AND has_function_privilege(p.oid,'EXECUTE') ORDER BY "
        "n.nspname,p.proname,p.oid";
    parameters =
        "SELECT n.nspname,p.proname," + postgresRoutineType +
        ",p.oid::text,a.ordinality,COALESCE(p.proargnames[a.ordinality],''),"
        "format_type(a.type,NULL),COALESCE(p.proargmodes["
        "a.ordinality],'i'),CASE WHEN "
        "COALESCE(p.proargmodes[a.ordinality],'i') IN('i','b','v') THEN 1 ELSE "
        "0 END,0,CASE WHEN COALESCE(p.proargmodes[a.ordinality],'i')='v' THEN "
        "1 ELSE 0 END FROM pg_proc p JOIN pg_namespace n ON "
        "n.oid=p.pronamespace CROSS JOIN LATERAL "
        "unnest(COALESCE(p.proallargtypes,p.proargtypes::oid[])) WITH "
        "ORDINALITY a(type,ordinality) WHERE " +
        routineFilter +
        " AND has_function_privilege(p.oid,'EXECUTE') ORDER BY "
        "p.oid,a.ordinality";
    postgresRoutineColumns =
        "WITH visible AS (SELECT n.nspname,p.oid,p.prorettype,p.proallargtypes,"
        "p.proargmodes,p.proargnames FROM pg_catalog.pg_proc p JOIN "
        "pg_catalog.pg_namespace n ON n.oid=p.pronamespace WHERE " + routineFilter +
        " AND (" + postgresRoutineKind + ")='f' AND pg_catalog.has_function_privilege(p.oid,'EXECUTE')) "
        "SELECT v.nspname,v.oid::text,a.attnum::bigint,a.attname::text,"
        "pg_catalog.format_type(a.atttypid,a.atttypmod) FROM visible v "
        "JOIN pg_catalog.pg_type t ON t.oid=v.prorettype "
        "JOIN pg_catalog.pg_attribute a ON a.attrelid=t.typrelid "
        "WHERE a.attnum>0 AND NOT a.attisdropped "
        "UNION ALL "
        "SELECT v.nspname,v.oid::text,o.pos,"
        "COALESCE(NULLIF(o.name,''),'column'||o.pos),pg_catalog.format_type(o.type,NULL) "
        "FROM visible v JOIN pg_catalog.pg_type t ON t.oid=v.prorettype "
        "CROSS JOIN LATERAL (SELECT a.type,v.proargnames[a.ord] AS name,"
        "pg_catalog.row_number() OVER (ORDER BY a.ord) AS pos,pg_catalog.count(*) OVER () AS width "
        "FROM pg_catalog.unnest(v.proallargtypes) WITH ORDINALITY a(type,ord) "
        "WHERE v.proargmodes[a.ord] IN('o','b','t')) o "
        "WHERE t.typrelid=0 AND (o.width>1 OR o.name<>'') ORDER BY 1,2,3";
  } else if (p.driver == DatabaseKind::SQLite) {
    out.caseSensitive = false;
    out.searchPath = QStringList{"main"};
    const QString userTables = includeSystemObjects ? QString{} : " AND substr(lower(m.name),1,7)<>'sqlite_'";
    tables = "SELECT 'main',m.name,m.type,m.name FROM main.sqlite_schema m WHERE m.type "
             "IN('table','view')" + userTables + " ORDER BY m.name";
    columns =
        "SELECT 'main',m.name,c.cid+1,c.name,c.type,CASE WHEN c.\"notnull\"=1 AND c.hidden=0 THEN 1 ELSE 0 END FROM main.sqlite_schema m "
        "JOIN pragma_table_xinfo(m.name) c WHERE m.type IN('table','view')" +
        userTables + " ORDER BY m.name,c.cid";
    routines = "SELECT 'main',name,'function','',name||':'||narg,CASE WHEN "
               "narg<0 THEN 0 ELSE narg END,CASE WHEN narg<0 THEN 2147483647 "
               "ELSE narg END,CASE WHEN narg<0 THEN 1 ELSE 0 END,type,flags FROM "
               "pragma_function_list ORDER BY name,narg";
  } else if (p.driver == DatabaseKind::YashanDb) {
    const auto current = query("SELECT SYS_CONTEXT('USERENV','CURRENT_SCHEMA') FROM dual", 1);
    const auto active = schema.isEmpty() ? current.rows.value(0).value(0).toString() : schema;
    out.searchPath = QStringList{active};
    out.caseSensitive = true;
    const auto scope = schema.isEmpty() && searchOnly ? QString{} : " AND o.owner=" + literal(active,p);
    tables = "SELECT o.owner,o.object_name,CASE WHEN o.object_type='MATERIALIZED VIEW' THEN 'materializedView' "
             "ELSE LOWER(o.object_type) END,TO_CHAR(o.object_id) FROM SYS.ALL_OBJECTS o "
             "WHERE o.object_type IN('TABLE','VIEW','MATERIALIZED VIEW') AND o.subobject_name IS NULL" + scope +
             " AND (o.object_type<>'TABLE' OR NOT EXISTS (SELECT 1 FROM SYS.ALL_MVIEWS m "
             "WHERE m.owner=o.owner AND m.mview_name=o.object_name)) ORDER BY o.owner,o.object_name";
    columns = "SELECT o.owner,o.table_name,o.column_id,o.column_name,o.data_type FROM SYS.ALL_TAB_COLUMNS o "
              "WHERE 1=1" + scope + " ORDER BY o.owner,o.table_name,o.column_id";
    const QString routineKind = "CASE WHEN o.object_type='PROCEDURE' THEN 'procedure' ELSE 'function' END";
    const auto routineFilter = " WHERE o.object_type IN('UDF','FUNCTION','PROCEDURE') AND o.subobject_name IS NULL" + scope;
    routines = "SELECT o.owner,o.object_name," + routineKind +
        ",MAX(CASE WHEN a.position=0 THEN a.data_type END),TO_CHAR(o.object_id),"
        "SUM(CASE WHEN a.position>0 AND NVL(a.defaulted,'N')<>'Y' THEN 1 ELSE 0 END),"
        "COUNT(CASE WHEN a.position>0 THEN 1 END),0 FROM SYS.ALL_OBJECTS o "
        "LEFT JOIN SYS.ALL_ARGUMENTS a ON a.object_id=o.object_id AND a.data_level=0" + routineFilter +
        " GROUP BY o.owner,o.object_name,o.object_type,o.object_id ORDER BY o.owner,o.object_name";
    parameters = "SELECT o.owner,o.object_name," + routineKind +
        ",TO_CHAR(o.object_id),a.position,NVL(a.argument_name,'RETURN'),a.data_type,a.in_out,"
        "CASE WHEN a.in_out IN('IN','IN/OUT','IN OUT','INOUT') AND a.position>0 THEN 1 ELSE 0 END,"
        "CASE WHEN a.defaulted='Y' THEN 1 ELSE 0 END,0 FROM SYS.ALL_OBJECTS o "
        "JOIN SYS.ALL_ARGUMENTS a ON a.object_id=o.object_id AND a.data_level=0" + routineFilter +
        " ORDER BY o.owner,o.object_name,a.sequence";
  } else if (p.driver == DatabaseKind::Dameng) {
    const auto current = query("SELECT SYS_CONTEXT('USERENV','CURRENT_SCHEMA') FROM dual", 1);
    out.searchPath = QStringList{schema.isEmpty() ? current.rows.value(0).value(0).toString() : schema};
    sch = literal(out.searchPath.front(), p);
    const auto scope = searchOnly ? QString{} : " AND owner=" + sch;
    tables = "SELECT DISTINCT owner,object_name,LOWER(object_type),object_name FROM all_objects "
             "WHERE object_type IN('TABLE','VIEW')" + scope + " ORDER BY owner,object_name";
    columns = "SELECT owner,table_name,column_id,column_name,data_type FROM all_tab_columns "
              "WHERE 1=1" + scope + " ORDER BY owner,table_name,column_id";
    routines = "SELECT owner,object_name,LOWER(object_type),'',TO_CHAR(object_id),0,2147483647,1 "
               "FROM all_objects WHERE object_type IN('FUNCTION','PROCEDURE')" + scope +
               " ORDER BY owner,object_name";
  } else if (usesOracleSql(p.driver)) {
    auto current =
        query("SELECT SYS_CONTEXT('USERENV','CURRENT_SCHEMA') FROM dual", 1);
    out.searchPath = QStringList{
        schema.isEmpty() ? current.rows.value(0).value(0).toString() : schema};
    sch = literal(out.searchPath[0], p);
    const bool oceanBase = p.driver == DatabaseKind::OceanBaseOracle;
    tables = oceanBase
        ? "SELECT o.owner,o.object_name,CASE WHEN o.object_type='MATERIALIZED VIEW' THEN 'materializedView' "
          "ELSE LOWER(o.object_type) END,TO_CHAR(o.object_id) FROM sys.all_objects o WHERE o.owner=" +
          sch + " AND o.object_type IN('TABLE','VIEW','MATERIALIZED VIEW') AND o.subobject_name IS NULL "
          "AND (o.object_type<>'TABLE' OR NOT EXISTS (SELECT 1 FROM sys.all_objects m WHERE "
          "m.owner=o.owner AND m.object_name=o.object_name AND m.object_type='MATERIALIZED VIEW')) ORDER BY o.object_name"
        : "SELECT owner,object_name,LOWER(object_type),TO_CHAR(object_id) FROM all_objects WHERE owner=" +
          sch + " AND object_type IN('TABLE','VIEW') ORDER BY object_name";
    columns = "SELECT owner,table_name,column_id,column_name,data_type FROM "
              "all_tab_columns WHERE owner=" +
              sch + " ORDER BY table_name,column_id";
    const auto versions = compilerServerVersions(p.driver, p.version, p.detectedVersion, out.serverVersion);
    if (!searchOnly && p.driver == DatabaseKind::Oracle && versions.oracleMajor.value_or(0) >= 21)
      oracleMacros = "SELECT owner,procedure_name,TO_CHAR(object_id)||':'||subprogram_id,sql_macro "
                     "FROM all_procedures WHERE owner=" + sch +
                     " AND sql_macro IN('SCALAR','TABLE') ORDER BY object_id,subprogram_id";
    if (p.driver == DatabaseKind::Oracle && (!versions.oracleMajor || *versions.oracleMajor >= 12))
      columns = "SELECT owner,table_name,ROW_NUMBER() OVER(PARTITION BY owner,table_name "
                "ORDER BY column_id NULLS LAST,internal_column_id),column_name,data_type,"
                "CASE WHEN nullable='N' AND virtual_column='NO' THEN 1 ELSE 0 END,"
                "CASE WHEN hidden_column='YES' THEN 1 ELSE 0 END "
                "FROM all_tab_cols WHERE user_generated='YES' AND owner=" +
                sch + " ORDER BY table_name,3";
    const QString standalone = oceanBase ? " AND p.object_name IS NULL" : " AND p.procedure_name IS NULL";
    const QString routineName = oceanBase ? "o.object_name" : "p.object_name";
    routines =
        "SELECT p.owner," + routineName + ",LOWER(o.object_type),MAX(CASE WHEN "
        "a.position=0 THEN a.data_type "
        "END),TO_CHAR(p.object_id)||':'||p.subprogram_id,SUM(CASE WHEN "
        "a.position>0 AND NVL(a.defaulted,'N')<>'Y' THEN 1 ELSE 0 END),COUNT(CASE WHEN "
        "a.position>0 THEN 1 END),0 FROM all_procedures p JOIN all_objects o "
        "ON o.object_id=p.object_id LEFT JOIN "
        "all_arguments a ON a.object_id=p.object_id AND "
        "a.subprogram_id=p.subprogram_id AND a.data_level=0 WHERE p.owner=" +
        sch + standalone + " AND o.object_type IN('FUNCTION','PROCEDURE') GROUP BY "
        "p.owner," + routineName + ",o.object_type,p.object_id,p.subprogram_id ORDER BY " + routineName;
    const QString oracleParameterType = p.driver == DatabaseKind::Oracle ?
        "CASE WHEN a.type_owner IN('SYS','PUBLIC') AND a.type_name='DBMS_TF' AND "
        "a.type_subname IN('TABLE_T','COLUMNS_T') THEN 'DBMS_TF.'||a.type_subname ELSE a.data_type END" :
        "a.data_type";
    parameters =
        "SELECT "
        "p.owner," + routineName + ",LOWER(o.object_type),TO_CHAR(p.object_id)||':'||"
        "p.subprogram_id,a.position,a.argument_name," + oracleParameterType + ",a.in_out,CASE "
        "WHEN a.in_out IN('IN','IN/OUT') THEN 1 ELSE 0 END,CASE WHEN "
        "a.defaulted='Y' THEN 1 ELSE 0 END,0 FROM all_procedures p JOIN "
        "all_objects o ON o.object_id=p.object_id JOIN "
        "all_arguments a ON a.object_id=p.object_id AND "
        "a.subprogram_id=p.subprogram_id WHERE p.owner=" +
        sch + standalone + " AND o.object_type "
        "IN('FUNCTION','PROCEDURE') AND a.data_level=0 AND a.position>0 ORDER "
        "BY p.object_id,p.subprogram_id,a.position";
    const auto packageMembers = "p.owner=" + sch +
        " AND p.object_type='PACKAGE' AND p.procedure_name IS NOT NULL";
    oraclePackageRoutines =
        "SELECT p.owner,p.procedure_name,CASE WHEN MAX(CASE WHEN a.position=0 "
        "AND a.data_type IS NOT NULL THEN 1 ELSE 0 END)=1 "
        "THEN 'package_function' ELSE 'package_procedure' END,"
        "MAX(CASE WHEN a.position=0 THEN a.data_type END),"
        "TO_CHAR(p.object_id)||':'||p.subprogram_id,"
        "SUM(CASE WHEN a.position>0 AND NVL(a.defaulted,'N')<>'Y' THEN 1 ELSE 0 END),"
        "COUNT(CASE WHEN a.position>0 THEN 1 END),p.object_name "
        "FROM all_procedures p LEFT JOIN all_arguments a ON a.owner=p.owner "
        "AND a.object_id=p.object_id AND a.subprogram_id=p.subprogram_id "
        "AND a.data_level=0 WHERE " + packageMembers +
        " GROUP BY p.owner,p.procedure_name,p.object_name,p.object_id,p.subprogram_id "
        "ORDER BY p.object_name,p.procedure_name,p.subprogram_id";
    oraclePackageParameters =
        "SELECT p.owner,TO_CHAR(p.object_id)||':'||p.subprogram_id,"
        "a.position,a.argument_name," + oracleParameterType + ",a.in_out,"
        "CASE WHEN a.in_out IN('IN','IN/OUT') THEN 1 ELSE 0 END,"
        "CASE WHEN a.defaulted='Y' THEN 1 ELSE 0 END "
        "FROM all_procedures p JOIN all_arguments a ON a.owner=p.owner "
        "AND a.object_id=p.object_id AND a.subprogram_id=p.subprogram_id "
        "WHERE a.data_level=0 AND a.position>0 AND " + packageMembers +
        " ORDER BY p.object_id,p.subprogram_id,a.position";
  } else if (p.driver == DatabaseKind::SQLServer) {
    const auto current = query("SELECT SCHEMA_NAME(),CASE WHEN 'a' COLLATE "
                               "DATABASE_DEFAULT='A' THEN 0 ELSE 1 END", 1);
    out.caseSensitive = current.rows.value(0).value(1).toBool();
    if (!searchOnly) {
      try {
        const auto capability = query(
            "SELECT compatibility_level FROM sys.databases WHERE database_id=DB_ID()", 1);
        bool known = false;
        const auto level = capability.rows.value(0).value(0).toInt(&known);
        if (known && level > 0 && level <= 255)
          out.sqlServerCompatibilityLevel = level;
      } catch (const std::exception &) {
        if (cancel->load()) throw;
        // Visibility of database properties is independent of object metadata.
      }
    }
    out.searchPath = QStringList{
        schema.isEmpty() ? current.rows.value(0).value(0).toString() : schema};
    if (!out.searchPath.contains("dbo"))
      out.searchPath << "dbo";
    tables = "SELECT s.name,o.name,CASE WHEN o.type='V' THEN 'view' ELSE "
             "'table' END,CONVERT(varchar(20),o.object_id) FROM sys.objects o "
             "JOIN sys.schemas s ON s.schema_id=o.schema_id WHERE o.type "
             "IN('U','V') AND o.is_ms_shipped=0 ORDER BY s.name,o.name";
    columns =
        "SELECT s.name,o.name,c.column_id,c.name,CASE WHEN x.name IS NOT NULL AND xs.name IS NOT NULL "
        "THEN N'xml('+CASE WHEN c.is_xml_document=1 THEN N'DOCUMENT ' ELSE N'CONTENT ' END"
        "+QUOTENAME(xs.name)+N'.'+QUOTENAME(x.name)+N')' ELSE TYPE_NAME(c.user_type_id) END,"
        "CASE WHEN c.is_nullable=0 AND c.is_computed=0 THEN 1 ELSE 0 END "
        "FROM sys.columns c JOIN sys.objects o ON o.object_id=c.object_id JOIN "
        "sys.schemas s ON s.schema_id=o.schema_id LEFT JOIN sys.xml_schema_collections x "
        "ON x.xml_collection_id=c.xml_collection_id LEFT JOIN sys.schemas xs ON xs.schema_id=x.schema_id "
        "WHERE o.type IN('U','V') AND "
        "o.is_ms_shipped=0 ORDER BY s.name,o.name,c.column_id";
    routines =
        "SELECT s.name,o.name,CASE WHEN o.type IN('P','PC') THEN 'procedure' "
        "ELSE 'function' END,'',CONVERT(varchar(20),o.object_id),"
        "CASE WHEN o.type IN('IF','TF','FT') THEN COUNT(CASE WHEN p.parameter_id>0 THEN 1 END) ELSE 0 END,COUNT(CASE "
        "WHEN p.parameter_id>0 THEN 1 END),0,o.type FROM sys.objects o JOIN "
        "sys.schemas s ON s.schema_id=o.schema_id LEFT JOIN sys.parameters p "
        "ON p.object_id=o.object_id WHERE o.type "
        "IN('P','PC','FN','IF','TF','FS','FT') AND o.is_ms_shipped=0 GROUP BY "
        "s.name,o.name,o.type,o.object_id ORDER BY s.name,o.name";
    parameters =
        "SELECT s.name,o.name,CASE WHEN o.type IN('P','PC') THEN 'procedure' "
        "ELSE 'function' "
        "END,CONVERT(varchar(20),o.object_id),p.parameter_id,p.name,"
        "CASE WHEN p.is_readonly=1 AND ts.name IS NOT NULL THEN QUOTENAME(ts.name)+N'.'+QUOTENAME(t.name) "
        "ELSE TYPE_NAME(p.user_type_id) END,"
        "CASE WHEN p.is_readonly=1 THEN 'READONLY' WHEN p.is_output=1 THEN 'INOUT' ELSE 'IN' END,"
        "1,p.has_default_value,0 FROM sys.objects o JOIN sys.schemas s ON "
        "s.schema_id=o.schema_id JOIN sys.parameters p ON p.object_id=o.object_id "
        "LEFT JOIN sys.types t ON t.user_type_id=p.user_type_id "
        "LEFT JOIN sys.schemas ts ON ts.schema_id=t.schema_id WHERE o.type "
        "IN('P','PC','FN','IF','TF','FS','FT') AND o.is_ms_shipped=0 AND "
        "p.parameter_id>0 ORDER BY o.object_id,p.parameter_id";
  } else
    throw std::runtime_error("metadata collection unavailable for this driver");
  const bool mysqlComments = isMySqlFamily(p.driver);
  const bool postgresComments = usesNativePostgres(p.driver);
  out.commentsRead = mysqlComments || postgresComments;
  QMap<QPair<QString, QString>, int> relations;
  QHash<QString, int> routineIds;
  auto tableRows = query(tables, 20000);
  out.tablesComplete = !tableRows.truncated && !tableRows.cellTruncated;
  const bool heatWave = usesStandardMySqlDialect(p.driver) && mysqlHeatWaveAvailable(db,cancel);
  for (const auto &row : tableRows.rows) {
    MetadataObject o;
    o.schema = row[0].toString();
    o.name = row[1].toString();
    o.kind = row[2].toString();
    o.database = p.database;
    if (out.commentsRead) o.comments = row.value(mysqlComments ? 3 : 8).toString();
    if (heatWave && o.kind == "view" && !cancel->load() && elapsed.elapsed() < 5000) {
      CatalogNode view;
      view.kind = "view";
      view.database = o.database;
      view.object = o.name;
      if (mysqlViewMaterialization(db,p,view,cancel).value_or(false))
        o.kind = "materializedView";
    }
    o.key = metadataObjectFingerprint(o.kind, o.schema, o.name);
    if (usesNativePostgres(p.driver) && o.kind == "table" && row.size() >= 6) {
      o.noDescendantsKnown = row[4].toInt() == 1;
      o.primaryKey = metadata_detail::decodePrimaryKey(row[5].toString());
      o.rowSecurityDisabledKnown = row.size() >= 7 && row[6].toInt() == 1;
      if (row.size() >= 8 && row[7].toInt() == 1) o.type = "foreign table";
    }
    relations.insert({o.schema, o.name}, out.objects.size());
    out.objects << o;
  }
  auto columnRows = query(columns, 50000);
  out.columnsComplete = !columnRows.truncated && !columnRows.cellTruncated;
  for (const auto &row : columnRows.rows) {
    auto found = relations.constFind({row[0].toString(), row[1].toString()});
    if (found != relations.cend()) {
      MetadataColumn column{row[3].toString(),row[4].toString(),{},row[2].toInt()};
      if (out.commentsRead) column.comments = row.value(7).toString();
      column.nonNullKnown=row.size()>5 && row[5].toInt()==1 && out.objects[*found].kind=="table";
      if ((isMySqlFamily(p.driver) || p.driver == DatabaseKind::Oracle) && row.size() > 6)
        column.hidden = row[6].toInt() == 1;
      if (usesNativePostgres(p.driver) && row.size() > 6 && out.objects[*found].kind == "table") {
        using Storage = sql::compiler::PostgresGeneratedStorage;
        const auto native = row[6].toString();
        if (native == "virtual") column.postgresGenerated = Storage::Virtual;
        else if (native == "stored") column.postgresGenerated = Storage::Stored;
        else if (native == "ordinary") column.postgresGenerated = Storage::Ordinary;
      }
      out.objects[*found].columns << std::move(column);
    }
  }
  auto routineRows = query(routines, 20000);
  out.routinesComplete = !routineRows.truncated && !routineRows.cellTruncated;
  for (const auto &row : routineRows.rows) {
    MetadataObject o;
    o.schema = row[0].toString();
    o.name = row[1].toString();
    o.kind = row[2].toString();
    o.type = row[3].toString();
    o.database = p.database;
    o.key = metadataObjectFingerprint(o.kind, o.schema, row[4].toString());
    o.minArgs = row[5].toInt();
    o.maxArgs = row[6].toInt();
    o.variadic = row[7].toBool();
    if (out.commentsRead) o.comments = row.value(mysqlComments ? 8 : 11).toString();
    using RK=sql::compiler::RoutineKind;using FV=sql::compiler::FunctionVolatility;
    if(o.kind=="procedure")o.routineKind=RK::Procedure;
    else if(isMySqlFamily(p.driver))o.routineKind=RK::Scalar;
    if(usesNativePostgres(p.driver) && row.size()>=11) {
      const auto kind=row[8].toString(),volatility=row[9].toString();
      o.routineKind=kind=="a"?RK::Aggregate:kind=="w"?RK::Window:kind=="p"?RK::Procedure:
        row[10].toBool()?RK::TableFunction:kind=="f"?RK::Scalar:RK::Unknown;
      o.volatility=volatility=="i"?FV::Immutable:volatility=="s"?FV::Stable:volatility=="v"?FV::Volatile:FV::Unknown;
      if (o.routineKind==RK::Scalar && o.type=="trigger") o.routineKind=RK::TriggerFunction;
      if (o.routineKind==RK::Scalar && o.type=="event_trigger") o.routineKind=RK::EventTriggerFunction;
    }
    if(p.driver==DatabaseKind::SQLite && row.size()>=10) {
      const auto kind=row[8].toString();
      o.routineKind=kind=="s"?RK::Scalar:kind=="a"?RK::Aggregate:kind=="w"?RK::Aggregate:RK::Unknown;
      // SQLite's 'w' routines may be used both as aggregate and window calls.
      // Dedicated ranking/offset routines require OVER, from the shared catalog.
      if(auto op=sql::compiler::builtinOperator(sql::compiler::Dialect::SQLite,{o.name.toStdString()},{},o.minArgs))
        if(op->kind==RK::Window)o.routineKind=RK::Window;
      o.volatility=(row[9].toLongLong() & 0x800)?FV::Immutable:FV::Unknown;
    }
    if(p.driver==DatabaseKind::SQLServer && row.size()>=9 && o.kind!="procedure") {
      const auto kind=row[8].toString();
      o.routineKind=(kind=="IF" || kind=="TF" || kind=="FT")?RK::TableFunction:
        (kind=="FN" || kind=="FS")?RK::Scalar:RK::Unknown;
    }
    routineIds.insert(o.key, out.objects.size());
    out.objects << o;
  }
  out.commentsComplete = out.commentsRead && out.tablesComplete && out.columnsComplete && out.routinesComplete;
  if (!parameters.isEmpty()) {
    auto rows = query(parameters, 50000);
    out.routinesComplete &= !rows.truncated && !rows.cellTruncated;
    for (const auto &row : rows.rows) {
      auto id =
          metadataObjectFingerprint(row[2].toString(), row[0].toString(), row[3].toString());
      auto found = routineIds.constFind(id);
      if (found == routineIds.cend())
        continue;
      MetadataColumn c;
      c.ordinal = row[4].toInt();
      c.name = row[5].toString();
      c.type = row[6].toString();
      c.mode = row[7].toString();
      c.input = row[8].toBool();
      c.hasDefault = row[9].toBool();
      c.variadic = row[10].toBool();
      out.objects[*found].columns << c;
    }
  }
  if (usesNativePostgres(p.driver))
    for (auto &routine : out.objects)
      if (routine.kind == "function" || routine.kind == "procedure") {
        int defaults = std::max(0, routine.maxArgs - routine.minArgs -
                                       (routine.variadic ? 1 : 0));
        for (int i = routine.columns.size() - 1; i >= 0 && defaults > 0; --i)
          if (routine.columns[i].input && !routine.columns[i].variadic) {
            routine.columns[i].hasDefault = true;
            --defaults;
          }
      }
  const auto readDefinitions = [&](const QString& sql, bool routine, bool lines = false) {
    if (cancel->load() || elapsed.elapsed() > 12000) { out.definitionsComplete = false; return; }
    QueryLimits limits;
    limits.maxRows = 20000;
    limits.maxBytes = 2 * 1024 * 1024;
    limits.maxCellBytes = 64 * 1024;
    try {
      const auto result = db.execute(sql, limits, cancel);
      if (!result.error.isEmpty() || result.cancelled) { out.definitionsComplete = false; return; }
      out.definitionsComplete &= !result.truncated && !result.cellTruncated;
      QHash<QString, int> byName;
      if (lines) for (auto it = routineIds.cbegin(); it != routineIds.cend(); ++it) {
        const auto& object = out.objects[it.value()];
        byName.insert(metadataObjectFingerprint(object.kind, object.schema, object.name), it.value());
      }
      QSet<int> oversized;
      for (const auto& row : result.rows) {
        if (cancel->load()) return;
        const auto owner = row.value(0).toString(), name = row.value(1).toString();
        int index = -1;
        if (routine) {
          const auto kind = row.value(2).toString();
          index = lines ? byName.value(metadataObjectFingerprint(kind, owner, name), -1)
                        : routineIds.value(metadataObjectFingerprint(kind, owner, row.value(3).toString()), -1);
        } else {
          index = relations.value({owner, name}, -1);
        }
        if (index < 0 || oversized.contains(index)) continue;
        auto definition = row.value(4).toString();
        auto& output = out.objects[index].definition;
        if (lines) output += definition;
        else output = std::move(definition);
        if (output.toUtf8().size() >= limits.maxCellBytes) {
          output.clear();
          oversized.insert(index);
          out.definitionsComplete = false;
        }
      }
      if (lines && result.truncated && !result.rows.isEmpty()) {
        const auto& last = result.rows.back();
        const auto index = byName.value(metadataObjectFingerprint(last.value(2).toString(), last.value(0).toString(),
                                                  last.value(1).toString()), -1);
        if (index >= 0) out.objects[index].definition.clear();
      }
    } catch (const std::exception&) { out.definitionsComplete = false; }
  };
  out.definitionsRead = out.definitionsComplete = true;
  if (isMySqlFamily(p.driver)) {
    readDefinitions("SELECT table_schema,table_name,'view','',view_definition FROM information_schema.views "
                    "WHERE table_schema=" + database + " ORDER BY table_name", false);
    readDefinitions("SELECT routine_schema,routine_name,LOWER(routine_type),specific_name,routine_definition "
                    "FROM information_schema.routines WHERE routine_schema=" + database + " ORDER BY routine_name", true);
  } else if (usesNativePostgres(p.driver)) {
    const QString userSchemas = " AND n.nspname NOT IN('pg_catalog','information_schema') AND n.nspname NOT LIKE 'pg_toast%' "
                                "AND n.nspname NOT LIKE 'pg_temp_%' AND has_schema_privilege(n.oid,'USAGE')";
    readDefinitions("SELECT n.nspname,c.relname,'view','',pg_get_viewdef(c.oid,false) FROM pg_class c "
                    "JOIN pg_namespace n ON n.oid=c.relnamespace WHERE c.relkind IN('v','m')" + userSchemas +
                    " AND has_table_privilege(c.oid,'SELECT,INSERT,UPDATE,DELETE,REFERENCES') ORDER BY n.nspname,c.relname", false);
    readDefinitions("SELECT n.nspname,p.proname," + postgresRoutineType + ","
                    "p.oid::text,pg_get_functiondef(p.oid) FROM pg_proc p JOIN pg_namespace n ON n.oid=p.pronamespace "
                    "WHERE (" + postgresRoutineKind + ") IN('f','p','w')" + userSchemas + " AND has_function_privilege(p.oid,'EXECUTE') "
                    "AND (pg_has_role(p.proowner,'USAGE') OR has_schema_privilege(n.oid,'CREATE')) "
                    "ORDER BY n.nspname,p.proname,p.oid", true);
  } else if (p.driver == DatabaseKind::SQLite) {
    if (std::any_of(out.objects.cbegin(), out.objects.cend(), [](const auto& object) { return object.kind == "view"; }))
      readDefinitions("SELECT 'main',name,'view','',sql FROM main.sqlite_schema WHERE type='view' ORDER BY name", false);
  } else if (p.driver == DatabaseKind::Dameng) {
    const auto scope = searchOnly ? QString{} : " AND owner=" + sch;
    readDefinitions("SELECT owner,view_name,'view',view_name,text FROM all_views WHERE 1=1" +
                    scope + " ORDER BY owner,view_name", false);
    readDefinitions("SELECT owner,name,LOWER(type),name,text FROM all_source "
                    "WHERE type IN('FUNCTION','PROCEDURE')" + scope + " ORDER BY owner,name,type,line", true, true);
  } else if (usesOracleSql(p.driver)) {
    readDefinitions("SELECT owner,view_name,'view',view_name,text FROM all_views WHERE owner=" + sch +
                    " ORDER BY view_name", false);
    readDefinitions("SELECT owner,name,LOWER(type),name,text FROM all_source WHERE owner=" + sch +
                    " AND type IN('FUNCTION','PROCEDURE') ORDER BY name,type,line", true, true);
  } else if (p.driver == DatabaseKind::SQLServer) {
    const QString modules = "CONVERT(varchar(20),o.object_id),m.definition FROM sys.sql_modules m "
                            "JOIN sys.objects o ON o.object_id=m.object_id JOIN sys.schemas s ON s.schema_id=o.schema_id "
                            "WHERE o.is_ms_shipped=0 AND ";
    readDefinitions("SELECT s.name,o.name,'view'," + modules + "o.type='V' ORDER BY s.name,o.name", false);
    readDefinitions("SELECT s.name,o.name,CASE WHEN o.type='P' THEN 'procedure' ELSE 'function' END," + modules +
                    "o.type IN('P','FN','IF','TF') ORDER BY s.name,o.name", true);
  }
  // Optional positive symbols: permission/version failures must not disable
  // independently complete table/column/routine validation. Never read data.
  QString extraObjects;
  if(isMySqlFamily(p.driver)) {
    extraObjects="SELECT '',schema_name,'database','',schema_name,NULL FROM information_schema.schemata UNION ALL "
      "SELECT table_schema,index_name,'index',table_name,CONCAT(table_name,':',index_name),MAX(index_comment) "
      "FROM information_schema.statistics WHERE table_schema="+database+
      " GROUP BY table_schema,table_name,index_name UNION ALL "
      "SELECT trigger_schema,trigger_name,'trigger',event_object_table,trigger_name,NULL "
      "FROM information_schema.triggers WHERE trigger_schema="+database;
    if (p.driver != DatabaseKind::OceanBase || supportsMysqlEventServer(p.driver, out.serverVersion))
      extraObjects += " UNION ALL SELECT event_schema,event_name,'event','',event_name,event_comment "
                      "FROM information_schema.events WHERE event_schema="+database;
    if (p.driver == DatabaseKind::MariaDB)
      extraObjects += " UNION ALL SELECT table_schema,table_name,'sequence','',table_name,table_comment "
                      "FROM information_schema.tables WHERE table_type='SEQUENCE' AND table_schema=" + database;
  } else if(usesNativePostgres(p.driver)) {
    extraObjects="SELECT ''::text,datname::text,'database'::text,''::text,oid::text FROM pg_database WHERE datallowconn AND has_database_privilege(oid,'CONNECT') UNION ALL "+
      QString("SELECT ''::text,nspname::text,'schema','',oid::text FROM pg_namespace n WHERE nspname NOT LIKE 'pg_toast%' AND nspname NOT LIKE 'pg_temp_%' AND has_schema_privilege(oid,'USAGE')")+
      (p.driver==DatabaseKind::PolarDbPostgres ? " AND COALESCE(pg_catalog.to_jsonb(n)->>'nsppkgns','0')='0'" : "")+
      " UNION ALL "
      "SELECT n.nspname,c.relname,CASE WHEN c.relkind='S' THEN 'sequence' ELSE 'index' END,COALESCE(t.relname::text,''),c.oid::text FROM pg_class c JOIN pg_namespace n ON n.oid=c.relnamespace LEFT JOIN pg_index i ON i.indexrelid=c.oid LEFT JOIN pg_class t ON t.oid=i.indrelid WHERE c.relkind IN('S','i','I') AND n.nspname NOT IN('pg_catalog','information_schema') AND n.nspname NOT LIKE 'pg_%' AND has_schema_privilege(n.oid,'USAGE') UNION ALL "
      "SELECT n.nspname,t.tgname,'trigger',c.relname,t.oid::text FROM pg_trigger t JOIN pg_class c ON c.oid=t.tgrelid JOIN pg_namespace n ON n.oid=c.relnamespace WHERE NOT t.tgisinternal AND has_schema_privilege(n.oid,'USAGE') AND has_table_privilege(c.oid,'TRIGGER') UNION ALL "
      "SELECT n.nspname,t.typname,'type','',t.oid::text FROM pg_type t JOIN pg_namespace n ON n.oid=t.typnamespace WHERE t.typtype IN('c','d','e','r','m') AND n.nspname NOT IN('pg_catalog','information_schema') AND n.nspname NOT LIKE 'pg_%' AND has_type_privilege(t.oid,'USAGE')";
  } else if(p.driver==DatabaseKind::SQLite) {
    extraObjects="SELECT 'main',name,type,tbl_name,name FROM main.sqlite_schema WHERE type IN('index','trigger') AND sql IS NOT NULL AND name NOT LIKE 'sqlite_%' UNION ALL SELECT '', 'main','schema','','main'";
  } else if (p.driver == DatabaseKind::YashanDb) {
    const auto scope = schema.isEmpty() && searchOnly ? QString{} : " AND owner=" +
        literal(out.searchPath.value(0),p);
    extraObjects = "SELECT owner,index_name,'index',table_name,owner||':'||index_name FROM SYS.ALL_INDEXES WHERE 1=1" + scope +
        " UNION ALL SELECT sequence_owner,sequence_name,'sequence','',sequence_name FROM SYS.ALL_SEQUENCES" +
        (scope.isEmpty() ? QString{} : " WHERE sequence_owner=" + literal(out.searchPath.value(0),p)) +
        " UNION ALL SELECT owner,trigger_name,'trigger',table_name,trigger_name FROM SYS.ALL_TRIGGERS WHERE 1=1" + scope +
        " UNION ALL SELECT owner,object_name,LOWER(object_type),'',TO_CHAR(object_id) FROM SYS.ALL_OBJECTS "
        "WHERE object_type IN('TYPE','SYNONYM','PACKAGE') AND subobject_name IS NULL" + scope +
        " UNION ALL SELECT '',username,'schema','',username FROM SYS.ALL_USERS" +
        (scope.isEmpty() ? QString{} : " WHERE username=" + literal(out.searchPath.value(0),p));
  } else if(usesSchemaAtConnection(p.driver)) {
    extraObjects="SELECT owner,object_name,LOWER(object_type),'',TO_CHAR(object_id) FROM all_objects WHERE owner="+sch+
      (p.driver == DatabaseKind::Oracle
          ? " AND object_type IN('INDEX','SEQUENCE','TRIGGER','TYPE','PACKAGE')"
          : " AND object_type IN('INDEX','SEQUENCE','TRIGGER','TYPE','SYNONYM','PACKAGE')") +
      " UNION ALL SELECT '',username,'schema','',username FROM all_users";
  } else if(p.driver==DatabaseKind::SQLServer) {
    extraObjects="SELECT '' COLLATE DATABASE_DEFAULT,name COLLATE DATABASE_DEFAULT,'database','',CONVERT(nvarchar(20),database_id) FROM sys.databases WHERE HAS_DBACCESS(name)=1 UNION ALL "
      "SELECT '',name COLLATE DATABASE_DEFAULT,'schema','',CONVERT(nvarchar(20),schema_id) FROM sys.schemas UNION ALL "
      "SELECT s.name COLLATE DATABASE_DEFAULT,i.name COLLATE DATABASE_DEFAULT,'index',o.name COLLATE DATABASE_DEFAULT,CONCAT(o.object_id,':',i.index_id) FROM sys.indexes i JOIN sys.objects o ON o.object_id=i.object_id JOIN sys.schemas s ON s.schema_id=o.schema_id WHERE i.name IS NOT NULL AND o.is_ms_shipped=0 AND i.is_disabled=0 AND i.is_hypothetical=0 UNION ALL "
      "SELECT s.name COLLATE DATABASE_DEFAULT,o.name COLLATE DATABASE_DEFAULT,CASE o.type WHEN 'SO' THEN 'sequence' WHEN 'SN' THEN 'synonym' ELSE 'trigger' END,'',CONVERT(nvarchar(20),o.object_id) FROM sys.objects o JOIN sys.schemas s ON s.schema_id=o.schema_id WHERE o.type IN('SO','SN','TR','TA') AND o.is_ms_shipped=0 UNION ALL "
      "SELECT s.name COLLATE DATABASE_DEFAULT,t.name COLLATE DATABASE_DEFAULT,'type',"
      "CASE WHEN t.is_table_type=1 THEN '" + QString::fromLatin1(metadata_detail::sqlServerTableType) +
      "' ELSE '' END,CONVERT(nvarchar(20),t.user_type_id) FROM sys.types t "
      "JOIN sys.schemas s ON s.schema_id=t.schema_id WHERE t.is_user_defined=1";
  }
  if (p.driver == DatabaseKind::PostgreSQL) {
    extraObjects +=
      " UNION ALL SELECT '',fdwname,'foreignDataWrapper','PostgreSQL foreign-data wrapper',oid::text"
      " FROM pg_catalog.pg_foreign_data_wrapper WHERE pg_catalog.has_foreign_data_wrapper_privilege(oid,'USAGE')"
      " UNION ALL SELECT '',srvname,'foreignServer','PostgreSQL foreign server',oid::text"
      " FROM pg_catalog.pg_foreign_server WHERE pg_catalog.has_server_privilege(oid,'USAGE')"
      " UNION ALL SELECT '',evtname,'eventTrigger','PostgreSQL event trigger',oid::text"
      " FROM pg_catalog.pg_event_trigger";
  }
  if(!extraObjects.isEmpty() && elapsed.elapsed()<12000 && out.objects.size()<20000 && !cancel->load()) {
    try {
      const int limit=std::min(4096,20000-int(out.objects.size()));
      auto rows=query(extraObjects,limit);
      if(rows.truncated || rows.cellTruncated)out.objectWarning="其他对象候选已达到读取上限";
      for(const auto &row:rows.rows) {
        if(row.size()<5)throw std::runtime_error("invalid extra object metadata shape");
        MetadataObject o;o.schema=row[0].toString();o.name=row[1].toString();o.kind=row[2].toString();o.type=row[3].toString();o.database=p.database;
        o.key=metadataObjectFingerprint(o.kind,o.schema,row[4].toString());
        if (mysqlComments) o.comments = row.value(5).toString();
        out.objects.push_back(std::move(o));
      }
    } catch(const std::exception &) {out.objectWarning="其他对象目录未完成；已读取的表、字段和例程仍可使用";}
  } else if(!extraObjects.isEmpty())out.objectWarning="本轮其他对象候选读取已延后";
  if (p.driver == DatabaseKind::MariaDB && elapsed.elapsed() < 12000 && !cancel->load() &&
      std::any_of(out.objects.begin(), out.objects.end(), [](const auto &object) { return object.kind == "sequence"; })) {
    const auto version = compilerServerVersions(p.driver, p.version, p.detectedVersion, out.serverVersion);
    if (version.mariaDbVersion && *version.mariaDbVersion >= std::pair<int, int>{11, 5}) {
      try {
        const auto rows = query("SELECT sequence_name,data_type FROM information_schema.SEQUENCES "
                                "WHERE sequence_schema=" + database + " ORDER BY sequence_name", 4096);
        if (!rows.cellTruncated) {
          QHash<QString, QString> types;
          for (const auto &row : rows.rows)
            if (row.size() == 2) types.insert(row[0].toString(), row[1].toString());
          for (auto &object : out.objects)
            if (object.kind == "sequence")
              object.type = types.value(object.name);
        }
      } catch (const std::exception &) {
        // The sequence names remain usable if typed descriptors are hidden.
      }
    }
  }
  if (p.driver == DatabaseKind::Oracle && elapsed.elapsed() < 12000 && out.objects.size() < 20000 && !cancel->load()) {
    const auto previousBytes = total;
    try {
      const auto rows = query("SELECT owner,synonym_name,table_owner,table_name,"
                              "CASE WHEN db_link IS NULL THEN 0 ELSE 1 END FROM all_synonyms WHERE owner=" + sch +
                              " OR (owner='PUBLIC' AND table_owner=" + sch + ") ORDER BY "
                              "CASE WHEN owner='PUBLIC' THEN 1 ELSE 0 END,owner,synonym_name",
                              std::min(4096, 20000 - int(out.objects.size())));
      QVector<MetadataObject> synonyms;
      synonyms.reserve(rows.rows.size());
      for (const auto &row : rows.rows) {
        if (row.size() != 5) throw std::runtime_error("invalid Oracle synonym metadata shape");
        MetadataObject object;
        object.kind = "synonym";
        object.database = p.database;
        object.schema = row[0].toString();
        object.name = row[1].toString();
        object.key = metadataObjectFingerprint(object.kind, object.schema, object.name);
        MetadataOracleSynonym target{row[2].toString(), row[3].toString(), row[4].toInt() == 1};
        if (!rows.cellTruncated && !target.name.isEmpty() && (!target.schema.isEmpty() || target.remote))
          object.oracleSynonym = std::move(target);
        synonyms.push_back(std::move(object));
      }
      out.objects += synonyms;
      if ((rows.truncated || rows.cellTruncated) && out.objectWarning.isEmpty())
        out.objectWarning = "Oracle 同义词已达到读取上限";
    } catch (const std::exception &) {
      total = previousBytes;
      if (out.objectWarning.isEmpty()) out.objectWarning = "Oracle 同义词目录未完成";
    }
  }
  if (p.driver == DatabaseKind::Oracle && elapsed.elapsed() < 12000 && out.objects.size() < 20000 && !cancel->load()) {
    const auto previousBytes = total;
    try {
      // A link name is sufficient for completion. Do not select remote user
      // names, service descriptors or credential metadata.
      const auto rows = query("SELECT owner,db_link FROM all_db_links WHERE owner IN "
                              "('PUBLIC',SYS_CONTEXT('USERENV','SESSION_USER')) "
                              "ORDER BY CASE WHEN owner='PUBLIC' THEN 1 ELSE 0 END,db_link",
                              std::min(4096, 20000 - int(out.objects.size())));
      QVector<MetadataObject> links;
      links.reserve(rows.rows.size());
      for (const auto &row : rows.rows) {
        if (row.size() != 2) throw std::runtime_error("invalid Oracle database link metadata shape");
        MetadataObject link;
        link.kind = "databaseLink";
        link.database = p.database;
        link.schema = row[0].toString();
        link.name = row[1].toString();
        link.type = "Oracle database link";
        link.key = metadataObjectFingerprint(link.kind, link.schema, link.name);
        links.push_back(std::move(link));
      }
      out.objects += links;
      if ((rows.truncated || rows.cellTruncated) && out.objectWarning.isEmpty())
        out.objectWarning = "Oracle 数据库链接已达到读取上限";
    } catch (const std::exception &) {
      total = previousBytes;
      if (out.objectWarning.isEmpty()) out.objectWarning = "Oracle 数据库链接目录未完成";
    }
  }
  if (const auto profile = compilerProfileFor(p.driver);
      profile && isOceanBase(p.driver) && elapsed.elapsed() < 12000 && out.objects.size() < 20000 && !cancel->load()) {
    using namespace sql::compiler;
    LanguageOptions options;
    options.setServerVersions(compilerServerVersions(p.driver, p.version, p.detectedVersion, out.serverVersion));
    options.extension = profile->extension;
    if (featureStatus(profile->dialect, options, SqlFeature::OceanBaseTableGroupCatalog) == FeatureStatus::Available) {
      const auto previousBytes = total;
      try {
        const auto catalog = p.driver == DatabaseKind::OceanBaseOracle ? "SYS.DBA_OB_TABLEGROUPS"
                                                                      : "oceanbase.DBA_OB_TABLEGROUPS";
        const auto rows = query(QString("SELECT tablegroup_name FROM %1 ORDER BY tablegroup_name").arg(catalog),
                                std::min(4096, 20000 - int(out.objects.size())));
        QVector<MetadataObject> groups;
        groups.reserve(rows.rows.size());
        for (const auto &row : rows.rows) {
          if (row.size() != 1 || row.front().toString().isEmpty())
            throw std::runtime_error("invalid OceanBase table group metadata shape");
          MetadataObject object;
          object.kind = "tableGroup";
          object.database = p.database;
          object.name = row.front().toString();
          object.type = "OceanBase 表组";
          object.key = metadataObjectFingerprint(object.kind, {}, object.name);
          groups.push_back(std::move(object));
        }
        if (!rows.cellTruncated) out.objects += groups;
        if ((rows.truncated || rows.cellTruncated) && out.objectWarning.isEmpty())
          out.objectWarning = "OceanBase 表组候选已达到读取上限";
      } catch (const std::exception &) {
        total = previousBytes;
        if (out.objectWarning.isEmpty()) out.objectWarning = "OceanBase 表组目录未完成";
      }
    }
  }
  if (out.objects.size() > 20000)
    throw std::runtime_error("metadata object limit exceeded");
  if (searchOnly) {
    if (cancel->load()) throw std::runtime_error("metadata refresh cancelled");
    out.refreshedMs = QDateTime::currentMSecsSinceEpoch();
    return out;
  }
  if (p.driver == DatabaseKind::SQLServer && !cancel->load() && elapsed.elapsed() < 12000) {
    QHash<QString, int> indexes, tableTypes;
    for (int i = 0; i < out.objects.size(); ++i) {
      const auto &object = out.objects[i];
      if (object.kind == "index") indexes.insert(object.key, i);
      if (object.kind == "type" && object.type == metadata_detail::sqlServerTableType)
        tableTypes.insert(object.key, i);
    }
    if (!tableTypes.isEmpty()) {
      const auto previousBytes = total;
      try {
        const auto rows = query(QString::fromLatin1(metadata_detail::sqlServerTableTypeColumns), 20000);
        if (rows.truncated || rows.cellTruncated)
          throw std::runtime_error("SQL Server table type fields exceeded the metadata budget");
        QHash<int, QVector<MetadataColumn>> fields;
        for (const auto &row : rows.rows) {
          if (row.size() != 6) throw std::runtime_error("unexpected SQL Server table type column shape");
          const auto key = metadataObjectFingerprint("type", row[0].toString(), row[1].toString());
          const auto object = tableTypes.constFind(key);
          if (object == tableTypes.cend()) continue;
          auto &columns = fields[*object];
          const auto ordinal = row[2].toInt();
          const auto name = row[3].toString();
          const auto type = row[4].toString();
          const auto nullable = row[5].toBool() ? metadata_detail::sqlServerTableTypeNullable :
                                                   metadata_detail::sqlServerTableTypeNotNull;
          if (ordinal != columns.size() + 1 || name.isEmpty() || type.isEmpty() || row[5].isNull())
            throw std::runtime_error("incomplete SQL Server table type column metadata");
          columns.push_back({name, type, QString::fromLatin1(nullable), ordinal});
        }
        for (auto it = fields.begin(); it != fields.end(); ++it)
          out.objects[it.key()].columns = std::move(it.value());
      } catch (const std::exception &) {
        if (cancel->load()) throw;
        total = previousBytes;
        if (out.objectWarning.isEmpty()) out.objectWarning = "SQL Server 表类型的字段目录未完成";
      }
    }
    if (!indexes.isEmpty()) {
      const auto previousBytes = total;
      try {
        const auto found = query(
            "SELECT s.name,CONCAT(i.object_id,':',i.index_id),ic.key_ordinal,c.name "
            "FROM sys.indexes i JOIN sys.objects o ON o.object_id=i.object_id "
            "JOIN sys.schemas s ON s.schema_id=o.schema_id "
            "JOIN sys.index_columns ic ON ic.object_id=i.object_id AND ic.index_id=i.index_id "
            "JOIN sys.columns c ON c.object_id=ic.object_id AND c.column_id=ic.column_id "
            "WHERE i.type IN(1,2) AND i.name IS NOT NULL AND i.is_disabled=0 AND i.is_hypothetical=0 "
            "AND o.is_ms_shipped=0 AND ic.key_ordinal>0 ORDER BY i.object_id,i.index_id,ic.key_ordinal", 20000);
        if (!found.truncated && !found.cellTruncated) {
          QHash<int, QVector<MetadataColumn>> keys;
          for (const auto &row : found.rows) {
            if (row.size() != 4) throw std::runtime_error("unexpected SQL Server index key shape");
            const auto id = indexes.constFind(metadataObjectFingerprint("index", row[0].toString(), row[1].toString()));
            if (id == indexes.cend()) continue;
            auto &columns = keys[*id];
            const auto ordinal = row[2].toInt();
            const auto name = row[3].toString();
            if (ordinal != columns.size() + 1 || name.isEmpty())
              throw std::runtime_error("unexpected SQL Server index key order");
            columns.push_back({name, {}, {}, ordinal});
          }
          for (auto it = keys.begin(); it != keys.end(); ++it)
            out.objects[it.key()].columns = std::move(it.value());
        } else {
          total = previousBytes;
        }
      } catch (const std::exception &) {
        total = previousBytes;
      }
    }
  }
  if (p.driver == DatabaseKind::SQLServer && !cancel->load() && elapsed.elapsed() < 12000 &&
      out.objects.size() < 20000) {
    try {
      const int limit = std::min(2048, 20000 - int(out.objects.size()));
      const auto stats = query(
          "SELECT s.name, st.name, o.name, CONVERT(nvarchar(20), st.object_id) + ':' + "
          "CONVERT(nvarchar(20), st.stats_id) "
          "FROM sys.stats st JOIN sys.objects o ON o.object_id = st.object_id "
          "JOIN sys.schemas s ON s.schema_id = o.schema_id "
          "WHERE o.is_ms_shipped = 0 AND (st.user_created = 1 OR st.auto_created = 1) "
          "ORDER BY st.user_created DESC, st.object_id, st.stats_id", limit);
      for (const auto &row : stats.rows) {
        if (row.size() != 4) continue;
        MetadataObject object;
        object.database = p.database;
        object.schema = row[0].toString();
        object.name = row[1].toString();
        object.type = row[2].toString();
        object.kind = "statistic";
        object.key = metadataObjectFingerprint(object.kind, object.schema, row[3].toString());
        out.objects.push_back(std::move(object));
      }
    } catch (const std::exception &) {
      // Positive completion hints may be absent when the catalog is unavailable.
    }
  }
  // Optional cost metadata must not disable name validation when statistics
  // permissions, server versions or analysis coverage differ.
  if (!cancel->load() && elapsed.elapsed() < 12000) {
    try {
      auto stats = collectPlannerStatistics(db, p, schema, cancel);
      out.statisticsWarning = stats.warning;
      out.statistics =
          std::make_shared<const PlannerStatisticsSnapshot>(std::move(stats));
    } catch (const std::exception &e) {
      out.statisticsWarning = QString::fromUtf8(e.what()).left(1024);
    }
  } else
    out.statisticsWarning = "名称元数据已读取；本轮未继续读取目录统计";
  if (usesNativePostgres(p.driver) && !cancel->load() && elapsed.elapsed()<12000) {
    // A hard proof is independent of ANALYZE and does not read table data.
    // Included columns do not participate in uniqueness.
    constexpr auto uniqueIndexes =
        "SELECT n.nspname,c.relname,pg_catalog.json_agg(a.attname ORDER BY k.ord)::text "
        "FROM pg_catalog.pg_index i JOIN pg_catalog.pg_class c ON c.oid=i.indrelid "
        "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "JOIN pg_catalog.pg_class ind ON ind.oid=i.indexrelid "
        "JOIN pg_catalog.pg_am am ON am.oid=ind.relam AND am.amname='btree' "
        "CROSS JOIN LATERAL pg_catalog.unnest(i.indkey) WITH ORDINALITY AS k(attnum,ord) "
        "JOIN pg_catalog.pg_attribute a ON a.attrelid=c.oid AND a.attnum=k.attnum "
        "JOIN pg_catalog.pg_opclass op ON op.oid=i.indclass[(k.ord-1)::int] "
        "JOIN pg_catalog.pg_namespace ops ON ops.oid=op.opcnamespace AND ops.nspname='pg_catalog' "
        "WHERE c.relkind='r' AND i.indisunique AND NOT i.indisprimary AND i.indimmediate "
        "AND i.indisvalid AND i.indisready AND i.indislive AND NOT i.indcheckxmin "
        "AND i.indpred IS NULL AND i.indexprs IS NULL AND k.ord<=i.indnkeyatts "
        "AND a.attnotnull AND NOT a.attisdropped AND a.attgenerated='' "
        "AND op.opcdefault AND op.opcintype=a.atttypid AND "
        "((a.atttypid='pg_catalog.int2'::pg_catalog.regtype AND op.opcname='int2_ops') OR "
        "(a.atttypid='pg_catalog.int4'::pg_catalog.regtype AND op.opcname='int4_ops') OR "
        "(a.atttypid='pg_catalog.int8'::pg_catalog.regtype AND op.opcname='int8_ops')) "
        "AND n.nspname NOT IN ('pg_catalog','information_schema') AND n.nspname NOT LIKE 'pg_toast%' "
        "AND n.nspname NOT LIKE 'pg_temp_%' AND has_schema_privilege(n.oid,'USAGE') "
        "AND has_table_privilege(c.oid,'SELECT,INSERT,UPDATE,DELETE,REFERENCES') "
        "GROUP BY n.nspname,c.relname,i.indexrelid,i.indnkeyatts "
        "HAVING pg_catalog.count(*)=i.indnkeyatts ORDER BY n.nspname,c.relname,i.indexrelid";
    try {
      auto proofSql=QString::fromLatin1(uniqueIndexes);
      if (p.driver==DatabaseKind::PolarDbPostgres || p.driver==DatabaseKind::OpenTenBase || usesGaussWireCatalog(p.driver))
        proofSql.replace("a.attgenerated","COALESCE(pg_catalog.to_jsonb(a)->>'attgenerated','')");
      if (p.driver==DatabaseKind::OpenTenBase)
        proofSql.replace("i.indnkeyatts","i.indnatts");
      if (usesGaussWireCatalog(p.driver))
        proofSql.replace("i.indnkeyatts","COALESCE((pg_catalog.to_jsonb(i)->>'indnkeyatts')::int,i.indnatts)");
      const auto proofs=query(proofSql,20000);
      for (const auto &row:proofs.rows) {
        if (row.size()!=3) continue;
        const auto owner=relations.constFind({row[0].toString(),row[1].toString()});
        if (owner==relations.cend()) continue;
        auto &known=out.objects[*owner].strictUniqueKeys;
        if (known.size()>=metadata_detail::maxSecondaryKeys) continue;
        auto key=metadata_detail::decodePrimaryKey(row[2].toString());
        if (!key.isEmpty() && key.size()<=metadata_detail::maxSecondaryKeyColumns && !known.contains(key))
          known.push_back(std::move(key));
      }
    } catch (const std::exception &) {
      if (!out.statisticsWarning.isEmpty()) out.statisticsWarning+=" · ";
      out.statisticsWarning+="唯一索引约束信息未读取";
    }
  }
  if (!searchOnly && !oraclePackageRoutines.isEmpty() && out.objects.size() < 20000) {
    const auto previousBytes = total;
    try {
      const auto result = query(oraclePackageRoutines, std::min(6000, 20000 - int(out.objects.size())));
      if (!result.truncated && !result.cellTruncated) {
        QVector<MetadataObject> members;
        QHash<QString, qsizetype> membersById;
        for (const auto &row : result.rows) {
          if (row.size() != 8 || row[1].toString().isEmpty() || row[7].toString().isEmpty()) continue;
          MetadataObject object;
          object.schema = row[0].toString();
          object.name = row[1].toString();
          object.kind = row[2].toString();
          object.type = row[3].toString();
          object.key = metadataObjectFingerprint("package_member", object.schema, row[4].toString());
          object.database = p.database;
          object.minArgs = row[5].toInt();
          object.maxArgs = row[6].toInt();
          object.packageName = row[7].toString();
          using RK = sql::compiler::RoutineKind;
          object.routineKind = object.kind == "package_function" ? RK::Scalar : RK::Procedure;
          membersById.insert(object.key, members.size());
          members.push_back(std::move(object));
        }
        if (!members.isEmpty()) {
          const auto formals = query(oraclePackageParameters, 24000);
          if (!formals.truncated && !formals.cellTruncated)
            for (const auto &row : formals.rows) {
              if (row.size() != 8) continue;
              const auto found = membersById.constFind(metadataObjectFingerprint("package_member", row[0].toString(), row[1].toString()));
              if (found == membersById.cend()) continue;
              MetadataColumn parameter{row[3].toString(), row[4].toString(), row[5].toString(), row[2].toInt()};
              parameter.input = row[6].toBool();
              parameter.hasDefault = row[7].toBool();
              members[*found].columns.push_back(std::move(parameter));
            }
          out.objects += std::move(members);
        }
      }
    } catch (const std::exception &) {
      total = previousBytes; // Optional package signatures must not discard standalone metadata.
    }
  }
  if (!oracleMacros.isEmpty()) {
    const auto previousBytes = total;
    try {
      const auto result = query(oracleMacros, 6000);
      if (!result.truncated && !result.cellTruncated) {
        using Kind = sql::compiler::OracleSqlMacroKind;
        QHash<QString, Kind> macros;
        for (const auto &row : result.rows) {
          if (row.size() != 4) continue;
          const auto kind = row[1].toString().isEmpty() ? "function" : "package_member";
          const auto value = row[3].toString();
          if (value == "TABLE" || value == "SCALAR")
            macros.insert(metadataObjectFingerprint(kind, row[0].toString(), row[2].toString()),
                          value == "TABLE" ? Kind::Table : Kind::Scalar);
        }
        for (auto &object : out.objects) {
          if (object.kind != "function" && object.kind != "package_function") continue;
          const auto found = macros.constFind(object.key);
          if (found != macros.cend()) object.oracleSqlMacro = *found;
        }
      }
    } catch (const std::exception &) {
      total = previousBytes; // Routine names and signatures do not depend on this catalog column.
    }
  }
  if (!searchOnly && !postgresRoutineColumns.isEmpty()) {
    const auto previousBytes = total;
    try {
      const auto result = query(postgresRoutineColumns, 20000);
      if (!result.truncated && !result.cellTruncated)
        for (const auto &row : result.rows) {
          if (row.size() != 5) continue;
          const auto key = metadataObjectFingerprint("function", row[0].toString(), row[1].toString());
          const auto found = routineIds.constFind(key);
          if (found != routineIds.cend())
            out.objects[*found].resultColumns.push_back(
                {row[3].toString(), row[4].toString(), {}, row[2].toInt()});
        }
    } catch (const std::exception &) {
      total = previousBytes; // Result shapes are optional catalog facts.
    }
  }
  if (!searchOnly && usesNativePostgres(p.driver) && out.tablesComplete && out.columnsComplete &&
      std::any_of(out.objects.cbegin(), out.objects.cend(), [](const auto &object) {
        return object.routineKind == sql::compiler::RoutineKind::TriggerFunction;
      })) {
    const auto previousBytes = total;
    try {
      const auto result = query(
          "WITH attached AS (SELECT tgfoid,min(tgrelid) AS relation_id "
          "FROM pg_catalog.pg_trigger WHERE NOT tgisinternal GROUP BY tgfoid "
          "HAVING count(DISTINCT tgrelid)=1 AND bool_and((tgtype & 1)<>0)) "
          "SELECT fn.nspname,p.oid::text,tn.nspname,c.relname FROM attached a "
          "JOIN pg_catalog.pg_proc p ON p.oid=a.tgfoid "
          "JOIN pg_catalog.pg_namespace fn ON fn.oid=p.pronamespace "
          "JOIN pg_catalog.pg_class c ON c.oid=a.relation_id "
          "JOIN pg_catalog.pg_namespace tn ON tn.oid=c.relnamespace "
          "WHERE p.prorettype='pg_catalog.trigger'::regtype "
          "ORDER BY fn.nspname,p.oid", 20000);
      // Functions can share the same source table. Bound the additional
      // serialized metadata, even though their in-memory Qt lists are shared.
      qint64 remaining = 1024 * 1024;
      if (!result.truncated && !result.cellTruncated)
        for (const auto &row : result.rows) {
          if (row.size() != 4) continue;
          const auto routine = routineIds.constFind(metadataObjectFingerprint("function", row[0].toString(), row[1].toString()));
          const auto relation = relations.constFind({row[2].toString(), row[3].toString()});
          if (routine == routineIds.cend() || relation == relations.cend()) continue;
          const auto &fields = out.objects[*relation].columns;
          qint64 bytes = 0;
          for (const auto &field : fields)
            bytes += 2LL * (field.name.size() + field.type.size()) + 64;
          if (bytes > remaining) break;
          out.objects[*routine].resultColumns = fields;
          remaining -= bytes;
        }
    } catch (const std::exception &) {
      total = previousBytes; // Trigger row shapes are optional catalog facts.
    }
  }
  if (p.driver == DatabaseKind::SQLServer && !searchOnly &&
      std::any_of(out.objects.cbegin(), out.objects.cend(), [](const auto &object) {
        return object.routineKind == sql::compiler::RoutineKind::TableFunction;
      })) {
    const auto previousBytes = total;
    try {
      const auto result = query(
          "SELECT s.name,CONVERT(varchar(20),o.object_id),c.column_id,c.name,"
          "CASE WHEN t.is_user_defined=1 THEN QUOTENAME(SCHEMA_NAME(t.schema_id))+'.'+QUOTENAME(t.name) "
          "WHEN t.name IN('char','varchar','nchar','nvarchar','binary','varbinary') "
          "THEN CONCAT(t.name,'(',CASE WHEN c.max_length=-1 THEN 'max' "
          "ELSE CONVERT(varchar(10),c.max_length/CASE WHEN t.name IN('nchar','nvarchar') THEN 2 ELSE 1 END) END,')') "
          "WHEN t.name IN('numeric','decimal') THEN CONCAT(t.name,'(',c.precision,',',c.scale,')') "
          "WHEN t.name IN('time','datetime2','datetimeoffset') THEN CONCAT(t.name,'(',c.scale,')') "
          "ELSE t.name END "
          "FROM sys.objects o JOIN sys.schemas s ON s.schema_id=o.schema_id "
          "JOIN sys.columns c ON c.object_id=o.object_id JOIN sys.types t ON t.user_type_id=c.user_type_id "
          "WHERE o.type IN('IF','TF','FT') AND o.is_ms_shipped=0 ORDER BY o.object_id,c.column_id", 20000);
      if (!result.truncated && !result.cellTruncated)
        for (const auto &row : result.rows) {
          const auto key = metadataObjectFingerprint("function", row[0].toString(), row[1].toString());
          const auto found = routineIds.constFind(key);
          if (found != routineIds.cend())
            out.objects[*found].resultColumns.push_back(
                {row[3].toString(), row[4].toString(), {}, row[2].toInt()});
        }
    } catch (const std::exception &) {
      total = previousBytes; // Return the usable table and routine metadata.
    }
  }
  if (!searchOnly && !cancel->load() && elapsed.elapsed() < 12000)
    if (const auto profile = compilerProfileFor(p.driver);
        profile && sql::compiler::hasFeatureGrammar(*profile, sql::compiler::SqlFeature::PostgresUserTypes)) {
      const auto previousBytes = total;
      try {
        metadata_detail::appendPostgresTypeMetadata(out, {}, query);
      } catch (const std::exception &) {
        total = previousBytes;
        if (out.objectWarning.isEmpty()) out.objectWarning = "复合类型和枚举目录未完成";
      }
    }
  if (p.driver == DatabaseKind::Dameng && !searchOnly && !cancel->load() && elapsed.elapsed() < 12000) {
    // VSYSOBJTABLES.INFO6 distinguishes IDENTITY from AUTO_INCREMENT.
    // The partition root stores the generated column ordinal. The VSYS views
    // limit both joins to objects visible to the current account.
    try {
      const auto identities = query(
          "SELECT DISTINCT owner,object_name,field_name,"
          "CASE WHEN ordinary_kind IN ('0100','0200') THEN ordinary_kind "
          "ELSE SUBSTR(partition_identity,1,4) END FROM ("
          "SELECT o.owner,o.object_name,c.name field_name,BITAND(c.info2,1) identity_bit,"
          "SUBSTR(RAWTOHEX(s.info6),49,4) ordinary_kind,"
          "SUBSTR(RAWTOHEX(s.info6),81,8) partition_identity,"
          "RAWTOHEX(CAST(c.colid AS BINARY(2))) column_hex "
          "FROM all_objects o JOIN sys.vsysobjtables s ON s.id=o.object_id "
          "JOIN sys.vsyscolumns c ON c.id=s.id WHERE o.object_type='TABLE' AND o.owner=" + sch + ") dm_fields "
          "WHERE (ordinary_kind IN ('0100','0200') AND identity_bit=1) OR "
          "(SUBSTR(partition_identity,1,4) IN ('0100','0200') AND "
          "SUBSTR(partition_identity,5,4)=SUBSTR(column_hex,3,2)||SUBSTR(column_hex,1,2))",
          20000);
      if (!identities.truncated && !identities.cellTruncated)
        for (const auto &row : identities.rows) {
          const auto found = relations.constFind({row.value(0).toString(), row.value(1).toString()});
          if (found == relations.cend() || out.objects[*found].kind != "table") continue;
          auto &object = out.objects[*found];
          const auto kind = row.value(3).toString();
          using Identity = sql::compiler::IdentityKind;
          if (kind == "0100" || kind == "0200") {
            object.damengGeneratedColumn = row.value(2).toString();
            object.damengGeneratedKind = kind == "0100" ? Identity::Identity : Identity::AutoIncrement;
          }
        }
    } catch (const std::exception &) {
      if (cancel->load()) throw;
    }
  }
  if(cancel->load())throw std::runtime_error("metadata refresh cancelled");
  prepareMetadataTypeFacts(out,cancel);
  if(cancel->load())throw std::runtime_error("metadata type enrichment cancelled");
  out.refreshedMs = QDateTime::currentMSecsSinceEpoch();
  out.verified = true;
  if (p.http.enabled || !p.advanced.initialSql.trimmed().isEmpty()) {
    out.tablesComplete = out.columnsComplete = out.routinesComplete = false;
  }
  return out;
}
} // namespace quesail
