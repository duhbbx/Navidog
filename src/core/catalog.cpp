#include "quesail/intersystems.hpp"
#include "quesail/materialize.hpp"
#include "h2_objects.hpp"
#include "ignite3_objects.hpp"
#include "dremio.hpp"
#include "quesail/informix.hpp"
#include "teradata_source.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/neo4j.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/kyuubi_backend.hpp"
#include <QUrl>
#include "quesail/cql_indexes.hpp"
#include "quesail/consul_commands.hpp"
#include "quesail/nacos_commands.hpp"
#include "quesail/pulsar_commands.hpp"
#include "quesail/consul_acl.hpp"
#include "quesail/cql_views.hpp"
#include "quesail/ivorysql_identifiers.hpp"
#include "quesail/package_members.hpp"
#include "quesail/package_design.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "quesail/catalog.hpp"
#include "quesail/salesforce_commands.hpp"
#include "quesail/vector_service.hpp"
#include "quesail/questdb.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/kwdb.hpp"
#include "databend_table.hpp"
#include "quesail/tablespaces.hpp"
#include "quesail/server_accounts.hpp"
#include "quesail/goldendb.hpp"
#include "quesail/native_wire_profiles.hpp"
#include "quesail/manticore.hpp"
#include "jdbc_catalog.hpp"
#include "quesail/postgres_routine.hpp"
#include "postgres_catalog_names.hpp"
#include "extended_catalog.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/search_index.hpp"
#include "quesail/table_design.hpp"
#include "quesail/source_design.hpp"
#include "quesail/view_design.hpp"
#include "quesail/timescale_design.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLocale>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <limits>
#include <stdexcept>
namespace quesail {
QString catalogNodeLabel(const CatalogNode& n) {
    if(n.kind=="builtin" && n.tableProperties.contains("argumentCount")) {
        const auto count=n.tableProperties.value("argumentCount").toInt();return n.name+"("+(count<0?QString("..."):QString::number(count))+")";
    }
    if(n.kind!="function" && n.kind!="procedure")return n.name;
    const auto specific=n.tableProperties.value("routineSpecificName",n.tableProperties.value("jdbcSpecificName")).toString();
    if(!specific.isEmpty())return n.name+" · "+specific;
    if(n.tableProperties.contains("routineIdentityLabel"))return n.name;
    return n.key.isEmpty()?n.name:n.name+"("+n.detail+")";
}

const QVector<CatalogTableField>& catalogTableFields() {
  using Format = CatalogTableField::Format;
  static const QVector<CatalogTableField> fields{
      {"TABLE_ROWS", "目录行数", Format::Number, 86},
      {"DATA_LENGTH", "数据长度", Format::Bytes, 100},
      {"ENGINE", "存储引擎", Format::Text, 84},
      {"CREATE_TIME", "创建时间", Format::Text, 148},
      {"UPDATE_TIME", "更新时间", Format::Text, 148},
      {"TABLE_COLLATION", "排序规则", Format::Text, 154},
      {"TABLE_COMMENT", "注释", Format::Text, 180},
      {"ROW_FORMAT", "行格式"},
      {"AVG_ROW_LENGTH", "平均行长度", Format::Bytes},
      {"MAX_DATA_LENGTH", "最大数据长度", Format::Bytes},
      {"INDEX_LENGTH", "索引长度", Format::Bytes},
      {"DATA_FREE", "已分配未使用空间", Format::Bytes},
      {"AUTO_INCREMENT", "下一个自增值", Format::Number},
      {"CHECK_TIME", "检查时间"},
      {"CREATE_OPTIONS", "创建选项"},
  };
  return fields;
}

QString catalogTableValue(const CatalogTableField& field, const QVariant& value, bool exactBytes) {
  using Format = CatalogTableField::Format;
  if (!value.isValid() || value.isNull()) return {};
  if (field.format == Format::Text) return value.toString();
  bool ok = false;
  const auto count = value.toULongLong(&ok);
  if (!ok) return {};
  const QLocale locale;
  if (field.format == Format::Number) return locale.toString(count);
  if (count > qulonglong(std::numeric_limits<qint64>::max())) return locale.toString(count) + " B";
  const auto bytes = locale.formattedDataSize(qint64(count), 1, QLocale::DataSizeTraditionalFormat);
  return exactBytes && count >= 1024 ? bytes + "（" + locale.toString(count) + " B）" : bytes;
}

CatalogResult Database::nativeCatalog(const CatalogNode&,const Cancellation&) {
  CatalogResult out;
  out.error = "此驱动没有原生对象目录";
  return out;
}
namespace {
QString sqlLiteral(QString s, const ConnectionProfile &p) {
  if (quesail::isMySqlFamily(p.driver))
    return s.isEmpty()
               ? QString("''")
               : "CONVERT(0x" + QString::fromLatin1(s.toUtf8().toHex()) +
                     " USING utf8mb4)";
  const bool pgLiteral = usesNativePostgres(p.driver) || hasGaussDatabaseNode(p.driver);
  if (pgLiteral)
    s.replace("\\", "\\\\");
  s.replace('\'', "''");
  return (p.driver == quesail::DatabaseKind::SQLServer    ? "N'"
          : pgLiteral ? "E'"
                                                         : "'") +
         s + "'";
}
bool mysql(const ConnectionProfile &p) {
  return quesail::isMySqlFamily(p.driver);
}
CatalogNode child(const CatalogNode &parent, QString kind, QString name,
                  bool expandable = true, QString detail = {}) {
  CatalogNode node = parent;
  node.kind = kind;
  node.name = name;
  node.expandable = expandable;
  node.detail = detail;
  node.tableProperties.clear();
  node.comment.clear();
  if (kind == "database") {
    node.database = name;
    node.schema.clear();
    node.object.clear();
  } else if (kind == "schema") {
    node.schema = name;
    node.object.clear();
  } else if (kind == "table" || kind == "materializedView" || kind == "view" || kind == "function" ||
             kind == "procedure" || kind == "sequence" || kind == "iotdbDevice" || kind == "neoLabel" || kind == "neoType" || kind == "neoIndex" || kind == "neoConstraint" ||
             kind == "timescaleHypertable" || kind == "timescaleAggregate")
    node.object = name;
  return node;
}
QString analyticalObjectName(const CatalogNode &node, DatabaseKind kind) {
  QStringList parts;
  for (const auto &part : {node.database,node.schema,node.object})
    if (!part.isEmpty()) parts << quoteIdentifier(part,kind);
  return parts.join('.');
}

CatalogResult loadAnalyticalCatalog(Database &db, const ConnectionProfile &p, const CatalogNode &parent,
                               const Cancellation &cancel) {
  CatalogResult out;
  if (cancel->load()) { out.cancelled = true; return out; }
  const bool databend = p.driver == DatabaseKind::Databend;
  const bool trino = isTrinoFamily(p.driver);
  if (p.driver==DatabaseKind::PrestoSql && parent.kind=="prestoBuiltins") {
    const auto list=db.execute("SHOW FUNCTIONS",{4096,8*1024*1024,8192},cancel);
    out.error=list.error;
    out.cancelled=list.cancelled;
    out.truncated=list.truncated || list.cellTruncated;
    if (!out.error.isEmpty() || out.cancelled) return out;
    static const QRegularExpression separator(R"(,(?![^(]*\)))");
    for (const auto& row : list.rows) {
      const auto name=row.value(0).toString();
      const auto signature=row.value(2).toString();
      if (name.isEmpty()) continue;
      auto node=child(parent,"builtin",name,false,"("+signature+")");
      node.key=signature;
      node.tableProperties={{"returnType",row.value(1)},{"functionType",row.value(3)},
                            {"deterministic",row.value(4)},{"description",row.value(5)}};
      QStringList arguments;
      bool canCall=row.value(3).toString().compare("scalar",Qt::CaseInsensitive)==0;
      if (!signature.isEmpty())
        for (auto type : signature.split(separator)) {
          type=type.trimmed();
          if (!trinoScalarType(type)) { canCall=false; break; }
          arguments << "CAST(NULL AS "+type+")";
        }
      if (canCall) node.tableProperties["invocationSql"]="SELECT "+quoteIdentifier(name,p.driver)+
        "("+arguments.join(", ")+");";
      out.nodes << node;
    }
    return out;
  }
  if (parent.kind == "schema" || (databend && parent.kind == "database")) {
    out.nodes << child(parent,"tables","表");
    out.nodes << child(parent,"views","视图");
    if (trino || databend) out.nodes << child(parent, "materializedViews", "物化视图");
    return out;
  }
  if (parent.kind == "table" || parent.kind == "view" || parent.kind == "materializedView") {
    out.nodes << child(parent,"columns","字段");
    if (databend && parent.kind=="table") out.nodes << child(parent,"indexes","索引");
    return out;
  }
  if (databend && parent.kind=="indexes") {
    auto table=parent;
    table.kind="table";
    const auto definition=readDatabendTable(db,p,table,cancel,true);
    for (const auto& index:definition.objects)
      out.nodes << child(parent,"index",index.name,false,index.method);
    return out;
  }
  QSet<QString> materialized;
  if (p.driver==DatabaseKind::PrestoSql && parent.kind=="materializedViews") {
    const auto views=readPrestoSqlMaterializedViews(db,parent,{2000,8*1024*1024,8192},cancel);
    out.error=views.error;
    out.cancelled=views.cancelled;
    out.truncated=views.truncated || views.cellTruncated;
    if (out.error.isEmpty() && !out.cancelled)
      for (const auto& row : views.rows)
        out.nodes << child(parent,"materializedView",row.value(0).toString(),true);
    return out;
  }
  if (p.driver==DatabaseKind::Trino && (parent.kind == "tables" || parent.kind == "materializedViews")) {
    const auto views = readTrinoMaterializedViews(db, parent.database, parent.schema, {2000, 8 * 1024 * 1024, 8192}, cancel);
    if (parent.kind == "materializedViews") {
      out.cancelled = views.cancelled;
      out.error = views.error;
      out.truncated = views.truncated || views.cellTruncated;
      if (!out.cancelled && out.error.isEmpty())
        for (const auto &row : views.rows)
          out.nodes << child(parent, "materializedView", row.value(1).toString(), true, row.value(2).toString());
      return out;
    }
    if (views.cancelled) { out.cancelled = true; return out; }
    if (views.error.isEmpty())
      for (const auto &row : views.rows) materialized.insert(row.value(1).toString());
  }
  QString sql, kind;
  if (parent.kind == "connection") {
    if (p.driver==DatabaseKind::PrestoSql)
      out.nodes << child(parent,"prestoBuiltins","内置函数");
    sql = databend ? "SHOW DATABASES" : "SHOW CATALOGS";
    kind = "database";
  } else if (parent.kind == "database") {
    sql = "SHOW SCHEMAS FROM " + quoteIdentifier(parent.database,p.driver);
    kind = "schema";
  } else if (databend && parent.kind=="materializedViews") {
    kind="materializedView";
    sql="SHOW MATERIALIZED VIEWS FROM "+quoteIdentifier(parent.database,p.driver);
  } else if (parent.kind == "tables" || parent.kind == "views") {
    kind = parent.kind == "tables" ? "table" : "view";
    if (databend)
      sql = "SELECT name, engine FROM system.tables WHERE catalog=current_catalog() AND database=" + databendString(parent.database) +
            (kind == "table" ? " AND engine NOT IN ('VIEW','MATERIALIZED VIEW') AND table_type<>'MATERIALIZED VIEW'" : " AND engine='VIEW'") + " ORDER BY name";
    else
      sql = "SELECT table_name, table_type FROM " + quoteIdentifier(parent.database,p.driver) +
            ".information_schema.tables WHERE table_schema=" + sqlLiteral(parent.schema,p) +
            (kind == "table" ? " AND table_type IN ('BASE TABLE','TABLE')" : " AND table_type='VIEW'") +
            (p.driver==DatabaseKind::PrestoSql && kind=="table" ? " AND table_name IN (SELECT table_name FROM "+
                quoteIdentifier(parent.database,p.driver)+".information_schema.columns WHERE table_schema="+sqlLiteral(parent.schema,p)+")" : QString{}) +
            " ORDER BY table_name";
  } else if (parent.kind == "columns") {
    if (p.driver==DatabaseKind::PrestoSql) {
      const auto fields=db.execute("SELECT * FROM "+analyticalObjectName(parent,p.driver)+" LIMIT 0",
          {1,1024*1024,16384},cancel);
      out.error=fields.error;
      out.cancelled=fields.cancelled;
      out.truncated=fields.truncated || fields.cellTruncated;
      if (out.error.isEmpty() && !out.cancelled)
        for (int i=0;i<fields.columns.size();++i)
          out.nodes << child(parent,"column",fields.columns[i],false,fields.columnTypes.value(i));
      return out;
    }
    kind = "column";
    sql = "DESCRIBE " + analyticalObjectName(parent,p.driver);
  } else {
    return out;
  }
  const auto result = db.execute(sql,{2000,8*1024*1024,8192},cancel);
  out.error = result.error;
  out.cancelled = result.cancelled;
  out.truncated = result.truncated || result.cellTruncated;
  if (!out.error.isEmpty() || out.cancelled) return out;
  for (const auto &row : result.rows)
    if (!row.value(0).toString().isEmpty() && !materialized.contains(row.value(0).toString()) &&
        !(p.driver==DatabaseKind::PrestoSql && kind=="table" && isPrestoSqlMaterializedStorage(row.value(0).toString())))
      out.nodes << child(parent,kind,row.value(0).toString(),kind != "column",row.value(1).toString());
  return out;
}

CatalogResult loadNeo4jCatalog(Database &db,const CatalogNode &parent,const Cancellation &cancel) {
  CatalogResult out;
  if (cancel->load()) { out.cancelled = true; return out; }
  if (parent.kind == "database") {
    if (parent.database != "system")
      out.nodes << child(parent,"neoLabels","节点标签") << child(parent,"neoTypes","关系类型")
                << child(parent,"neoIndexes","索引") << child(parent,"neoConstraints","约束");
    return out;
  }
  QString statement,kind;
  if (parent.kind == "connection") {
    statement = "SHOW DATABASES YIELD name, access, type, databaseID, currentStatus ORDER BY name";
    kind = "database";
  } else if (parent.kind == "neoLabels") {
    statement = "CALL db.labels() YIELD label RETURN label ORDER BY label";
    kind = "neoLabel";
  } else if (parent.kind == "neoTypes") {
    statement = "CALL db.relationshipTypes() YIELD relationshipType RETURN relationshipType ORDER BY relationshipType";
    kind = "neoType";
  } else if (parent.kind == "neoIndexes") {
    statement = "SHOW INDEXES YIELD name, type, owningConstraint ORDER BY name";
    kind = "neoIndex";
  } else if (parent.kind == "neoConstraints") {
    statement = "SHOW CONSTRAINTS YIELD name, type ORDER BY name";
    kind = "neoConstraint";
  } else {
    return out;
  }
  const auto rows = db.execute(statement,{2000,4*1024*1024,8192},cancel);
  out.error = rows.error;
  out.cancelled = rows.cancelled;
  out.truncated = rows.truncated || rows.cellTruncated;
  if (out.cancelled || !out.error.isEmpty()) return out;
  QSet<QString> known;
  for (const auto &row : rows.rows) {
    const auto name=row.value(0).toString();
    if (name.isEmpty() || known.contains(name)) continue;
    known.insert(name);
    auto node=child(parent,kind,name,kind=="database",row.value(1).toString());
    if (kind=="database") {
      node.key=row.value(3).toString();
      node.tableProperties["neoType"]=row.value(2);
      node.tableProperties["neoStatus"]=row.value(4);
    }
    if (kind=="neoIndex") node.tableProperties["neoOwner"]=row.value(2);
    out.nodes<<node;
  }
  return out;
}

CatalogResult loadCassandraCatalog(Database &db, DatabaseKind driver, const CatalogNode &parent, const Cancellation &cancel) {
  CatalogResult out;
  if (cancel->load()) { out.cancelled = true; return out; }
  if (parent.kind == "schema") {
    out.nodes << child(parent,"tables","表") << child(parent,"views","物化视图");
    return out;
  }
  if (parent.kind == "table" || parent.kind == "view") {
    out.nodes << child(parent,"columns","字段与主键");
    if (parent.kind == "table") out.nodes << child(parent,"indexes","索引");
    return out;
  }
  if (parent.kind == "indexes") return loadCqlIndexes(db, parent, cancel);
  QString query,kind;
  QVector<QVariant> params;
  if (parent.kind == "connection") {
    query = "SELECT keyspace_name FROM system_schema.keyspaces";
    kind = "schema";
  } else if (parent.kind == "tables") {
    query = "SELECT table_name,comment,id FROM system_schema.tables WHERE keyspace_name=?";
    params = {parent.schema};
    kind = "table";
  } else if (parent.kind == "views") {
    query = "SELECT view_name,base_table_name,id FROM system_schema.views WHERE keyspace_name=?";
    params = {parent.schema};
    kind = "view";
  } else if (parent.kind == "columns") {
    query = "SELECT column_name,type,kind,position,clustering_order FROM system_schema.columns "
            "WHERE keyspace_name=? AND table_name=?";
    params = {parent.schema,parent.object};
    kind = "column";
  } else {
    return out;
  }
  const auto rows = db.executeBound(query,params,{3000,8*1024*1024,8192},cancel);
  out.error = rows.error;
  out.cancelled = rows.cancelled;
  out.truncated = rows.truncated || rows.cellTruncated;
  if (out.cancelled || !out.error.isEmpty()) return out;
  QSet<QString> indexViews;
  bool indexViewsComplete = true;
  if (driver == DatabaseKind::ScyllaDb && parent.kind == "views" &&
      std::any_of(rows.rows.cbegin(), rows.rows.cend(), [](const auto& row) {
        return row.value(0).toString().endsWith("_index");
      })) {
    const auto indexes = db.executeBound("SELECT index_name FROM system_schema.indexes WHERE keyspace_name=?",
                                         {parent.schema}, {3000, 1024*1024, 8192}, cancel);
    if (indexes.cancelled || cancel->load()) { out.cancelled = true; return out; }
    indexViewsComplete = indexes.error.isEmpty() && !indexes.truncated && !indexes.cellTruncated;
    for (const auto& index : indexes.rows) indexViews.insert(index.value(0).toString() + "_index");
  }
  for (const auto &row : rows.rows) {
    auto detail = row.value(1).toString();
    const auto role = row.value(2).toString();
    const auto position = row.value(3).toInt()+1;
    if (kind == "column" && role == "partition_key")
      detail += QString(" · 分区键 %1").arg(position);
    if (kind == "column" && role == "clustering")
      detail += QString(" · 聚簇键 %1 %2").arg(position).arg(row.value(4).toString().toUpper());
    auto node = child(parent, kind, row.value(0).toString(), kind != "column",
                      kind == "table" ? QString{} : detail);
    if (kind == "table")
      node.comment = detail;
    if (kind == "table" || kind == "view")
      node.key = row.value(2).toString();
    if (kind == "column") {
      node.tableProperties.insert("cqlColumnKind", role);
      node.tableProperties.insert("cqlColumnPosition", row.value(3));
      node.tableProperties.insert("cqlColumnType", row.value(1));
      node.tableProperties.insert("cqlColumnOrder", row.value(4));
    }
    if (kind == "table" && driver == DatabaseKind::ScyllaDb && node.object.endsWith("_scylla_cdc_log")) {
      auto folder = node;
      folder.kind = "columns";
      const auto fields = loadCassandraCatalog(db, driver, folder, cancel);
      if (fields.cancelled || cancel->load()) { out.cancelled = true; return out; }
      if (fields.truncated || !fields.error.isEmpty() || fields.nodes.isEmpty() ||
          isScyllaCdcLog(driver, node.object, fields.nodes)) {
        node.tableProperties.insert("scyllaCdcLog", true);
        node.detail = "CDC";
      }
    }
    if (kind == "view" && (indexViews.contains(node.name) ||
        (!indexViewsComplete && node.name.endsWith("_index")))) {
      node.tableProperties.insert("indexStorageView", true);
    }
    out.nodes << std::move(node);
  }
  std::sort(out.nodes.begin(),out.nodes.end(),[](const auto &a,const auto &b) { return a.name < b.name; });
  return out;
}

CatalogResult loadHiveCatalog(Database &db,const ConnectionProfile &p,const CatalogNode &parent,
                              const Cancellation &cancel) {
  CatalogResult out;
  if (cancel->load()) { out.cancelled = true; return out; }
  if (parent.kind == "schema") {
    out.nodes << child(parent,"tables","表") << child(parent,"views","视图");
    return out;
  }
  if (parent.kind == "view") {
    out.nodes << child(parent,"columns","字段");
    return out;
  }

  constexpr QueryLimits limits{2000,8*1024*1024,8192};
  const auto name = analyticalObjectName(parent,p.driver);
  QueryResult rows;
  if (parent.kind == "connection")
    rows = db.execute("SHOW DATABASES",limits,cancel);
  else if (parent.kind == "tables" || parent.kind == "views")
    rows = db.jdbcMetadata(JdbcMetadata::Tables,parent.schema,{},limits,cancel);
  else if (parent.kind == "table" || parent.kind == "columns")
    rows = db.execute("DESCRIBE " + name,limits,cancel);
  else if (parent.kind == "hivePartitions")
    rows = db.execute("SHOW PARTITIONS " + name,limits,cancel);
  else
    return out;

  out.error = rows.error;
  out.cancelled = rows.cancelled;
  out.truncated = rows.truncated || rows.cellTruncated;
  if (out.cancelled || !out.error.isEmpty()) return out;
  if (parent.kind == "tables" || parent.kind == "views") {
    const auto schema = rows.columns.indexOf("TABLE_SCHEM");
    const auto table = rows.columns.indexOf("TABLE_NAME");
    const auto type = rows.columns.indexOf("TABLE_TYPE");
    const auto remarks = rows.columns.indexOf("REMARKS");
    if (schema < 0 || table < 0 || type < 0) {
      out.error = "Thrift Server 返回的表目录缺少字段";
      return out;
    }
    for (const auto &row : rows.rows) {
      // Spark's JDBC catalog includes local temporary views with a null namespace.
      if (row.value(schema).toString() != parent.schema) continue;
      const auto nativeType = row.value(type).toString();
      const auto view = nativeType.contains("VIEW",Qt::CaseInsensitive);
      if (view == (parent.kind == "views")) {
        auto node = child(parent, view ? "view" : "table", row.value(table).toString(), true, nativeType);
        if (remarks >= 0)
          node.comment = row.value(remarks).toString();
        out.nodes << std::move(node);
      }
    }
    return out;
  }
  if (parent.kind == "table") {
    out.nodes << child(parent,"columns","字段");
    const auto partitioned = std::any_of(rows.rows.cbegin(),rows.rows.cend(),[](const auto &row) {
      return row.value(0).toString().trimmed() == "# Partition Information";
    });
    if (partitioned) out.nodes << child(parent,"hivePartitions","分区");
    return out;
  }
  for (const auto &row : rows.rows) {
    const auto value = row.value(0).toString().trimmed();
    if (value.isEmpty()) continue;
    if (parent.kind == "columns") {
      if (value.startsWith('#')) break;
      auto node = child(parent, "column", value, false, row.value(1).toString());
      node.comment = row.value(2).toString();
      out.nodes << std::move(node);
    } else if (parent.kind == "connection") {
      out.nodes << child(parent,"schema",value);
    } else {
      out.nodes << child(parent,"hivePartition",value,false);
    }
  }
  return out;
}

CatalogResult loadIgniteCatalog(Database &db,const CatalogNode &parent,const Cancellation &cancel) {
  CatalogResult out;
  if (cancel->load()) { out.cancelled=true; return out; }
  if (parent.kind=="schema") {
    if (parent.schema=="SYSTEM") out.nodes << child(parent,"views","系统视图");
    else out.nodes << child(parent,"tables","表");
    return out;
  }
  if (parent.kind=="table" || parent.kind=="view") {
    out.nodes << child(parent,"columns","字段");
    if (parent.kind=="table")
      out.nodes << child(parent,"primaryKeys","主键") << child(parent,"indexes","索引");
    return out;
  }
  QString statement,kind;
  QVector<QVariant> parameters;
  if (parent.kind=="connection") {
    statement="SELECT SCHEMA_NAME,SCHEMA_ID FROM SYSTEM.SCHEMAS ORDER BY SCHEMA_NAME";
    kind="schema";
  } else if (parent.kind=="tables") {
    statement="SELECT TABLE_NAME,TABLE_ID,ZONE_NAME,STORAGE_PROFILE FROM SYSTEM.TABLES WHERE SCHEMA_NAME=? ORDER BY TABLE_NAME";
    parameters={parent.schema};
    kind="table";
  } else if (parent.kind=="views" && parent.schema=="SYSTEM") {
    statement="SELECT VIEW_NAME,VIEW_ID,VIEW_TYPE FROM SYSTEM.SYSTEM_VIEWS WHERE SCHEMA_NAME=? ORDER BY VIEW_NAME";
    parameters={parent.schema};
    kind="view";
  } else if (parent.kind=="columns" && parent.schema=="SYSTEM") {
    statement="SELECT c.VIEW_NAME,c.COLUMN_TYPE,c.COLUMN_PRECISION,c.COLUMN_SCALE,c.COLUMN_LENGTH "
              "FROM SYSTEM.SYSTEM_VIEW_COLUMNS c JOIN SYSTEM.SYSTEM_VIEWS v ON v.VIEW_ID=c.VIEW_ID "
              "WHERE v.SCHEMA_NAME=? AND v.VIEW_NAME=?";
    parameters={parent.schema,parent.object};
    kind="column";
  } else if (parent.kind=="columns") {
    statement="SELECT COLUMN_NAME,COLUMN_TYPE,COLUMN_PRECISION,COLUMN_SCALE,COLUMN_LENGTH,PK_COLUMN_ORDINAL FROM SYSTEM.TABLE_COLUMNS "
              "WHERE SCHEMA_NAME=? AND TABLE_NAME=? ORDER BY COLUMN_ORDINAL";
    parameters={parent.schema,parent.object};
    kind="column";
  } else if (parent.kind=="primaryKeys" || parent.kind=="indexes") {
    const bool primary=parent.kind=="primaryKeys";
    statement="SELECT i.INDEX_NAME,i.INDEX_ID,i.INDEX_TYPE,i.INDEX_COLUMNS,i.INDEX_STATE "
              "FROM SYSTEM.INDEXES i JOIN SYSTEM.TABLES t ON t.TABLE_ID=i.TABLE_ID "
              "WHERE t.SCHEMA_NAME=? AND t.TABLE_NAME=? AND i.INDEX_ID "+
              QString(primary?"=":"<>")+" t.TABLE_PK_INDEX_ID ORDER BY i.INDEX_NAME";
    parameters={parent.schema,parent.object};
    kind=primary?"primaryKey":"index";
  } else {
    return out;
  }
  const auto result=db.executeBound(statement,parameters,{2000,8*1024*1024,8192},cancel);
  out.error=result.error;
  out.cancelled=result.cancelled;
  out.truncated=result.truncated||result.cellTruncated;
  if (!out.error.isEmpty() || out.cancelled) return out;
  for (const auto &row:result.rows) {
    auto detail=row.value(2).toString();
    if (kind=="column") {
      detail=ignite3ColumnType(row.value(1).toString(),row.value(2).toInt(),row.value(3).toInt(),row.value(4).toInt());
      if (row.value(5).isValid() && !row.value(5).isNull()) detail+=" · PK";
    } else if (kind=="primaryKey" || kind=="index") {
      detail+=" · "+row.value(3).toString()+" · "+row.value(4).toString();
    }
    const auto expands=kind=="schema" || kind=="table" || kind=="view";
    auto node=child(parent,kind,row.value(0).toString(),expands,detail);
    if (kind!="column") node.key=row.value(1).toString();
    if (kind=="table") node.tableProperties["ignite3StorageProfile"]=row.value(3).toString();
    out.nodes << std::move(node);
  }
  return out;
}

QString zooCommand(const QString &operation,const QString &path) {
  return QString::fromUtf8(QJsonDocument(QJsonObject{{"operation",operation},{"path",path}})
                           .toJson(QJsonDocument::Compact));
}

CatalogResult loadZooKeeperCatalog(Database &db,const ConnectionProfile &profile,const CatalogNode &parent,
                                   const Cancellation &cancel) {
  CatalogResult out;
  if (cancel->load()) { out.cancelled = true; return out; }
  if (parent.kind == "connection") {
    const auto path = profile.database.isEmpty() ? QString("/") : profile.database;
    auto root = child(parent,"zooNode",path);
    root.object = path;
    out.nodes << std::move(root) << child(parent,"zooStatus","服务状态",false);
    return out;
  }
  if (parent.kind != "zooNode") return out;
  const auto result = db.execute(zooCommand("children",parent.object),{1000,4*1024*1024,4096},cancel);
  out.error = result.error;
  out.cancelled = result.cancelled;
  out.truncated = result.truncated || result.cellTruncated;
  if (out.cancelled || !out.error.isEmpty()) return out;
  for (const auto &row : result.rows) {
    auto node = child(parent,"zooNode",row.value(0).toString());
    if (node.name.isEmpty() || node.name.contains('/')) continue;
    node.object = (parent.object=="/" ? QString{} : parent.object) + '/' + node.name;
    out.nodes << std::move(node);
  }
  return out;
}

QString rocketMqCommand(const CatalogNode &node) {
  QJsonObject request{{"op","topics"}};
  if (node.kind == "rocketBrokers") request["op"] = "status";
  else if (node.kind == "rocketGroups") request["op"] = "groups";
  else if (node.kind == "rocketTopic" || node.kind == "rocketQueues") request = {{"op","queues"},{"topic",node.object}};
  else if (node.kind == "rocketQueue") request = {{"op","preview"},{"topic",node.object},
    {"broker",node.tableProperties.value("broker").toString()},{"queue",node.tableProperties.value("queue").toInt()},{"offset","earliest"}};
  else if (node.kind == "rocketOffsets") request = {{"op","offsets"},{"topic",node.object}};
  else if (node.kind == "rocketGroup") request = {{"op","offsets"},{"group",node.object}};
  return QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact));
}

CatalogResult loadRocketMqCatalog(Database &db, const CatalogNode &parent, const Cancellation &cancel) {
  CatalogResult out;
  if (cancel->load()) { out.cancelled = true; return out; }
  if (parent.kind == "connection") {
    out.nodes << child(parent,"rocketBrokers","Broker",false)
              << child(parent,"rocketTopics","Topic")
              << child(parent,"rocketGroups","消费组");
    return out;
  }
  if (parent.kind == "rocketTopic") {
    out.nodes << child(parent,"rocketQueues","队列",false)
              << child(parent,"rocketOffsets","位点",true);
    return out;
  }
  const bool topics = parent.kind == "rocketTopics";
  const bool offsets = parent.kind == "rocketOffsets";
  if (!topics && !offsets && parent.kind != "rocketGroups") return out;
  const auto result = db.execute(rocketMqCommand(parent),{2000,4*1024*1024,4096},cancel);
  out.error = result.error;
  out.cancelled = result.cancelled;
  out.truncated = result.truncated || result.cellTruncated;
  if (out.cancelled || !out.error.isEmpty()) return out;
  QSet<QString> names;
  for (const auto &row : result.rows) {
    if (offsets) {
      const auto broker=row.value(0).toString();
      bool valid=false;
      const auto queue=row.value(2).toInt(&valid);
      if (broker.isEmpty() || !valid || queue<0 || row.value(1).toString()!=parent.object) continue;
      auto node=child(parent,"rocketQueue",broker+" / "+QString::number(queue),false,
        row.value(3).toString()+"–"+row.value(4).toString());
      node.key=node.name;
      node.tableProperties["broker"]=broker;
      node.tableProperties["queue"]=queue;
      out.nodes<<node;
      continue;
    }
    const auto name = row.value(0).toString();
    if (names.contains(name)) continue;
    names.insert(name);
    auto node = child(parent,topics ? "rocketTopic" : "rocketGroup",name,topics);
    node.object = name;
    out.nodes << std::move(node);
  }
  return out;
}

QString kafkaCommand(const CatalogNode &node) {
  QJsonObject request;
  if (node.kind == "kafkaBrokers") request["operation"] = "status";
  else if (node.kind == "kafkaTopic") request = {{"operation","partitions"},{"topic",node.object}};
  else if (node.kind == "kafkaPartition") request = {{"operation","preview"},{"topic",node.object},
    {"partition",node.name.toInt()},{"offset","earliest"}};
  else if (node.kind == "kafkaGroups") request["operation"] = "groups";
  else if (node.kind == "kafkaGroup") request = {{"operation","lag"},{"group",node.object}};
  else request["operation"] = "topics";
  return QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact));
}

CatalogResult loadKafkaCatalog(Database &db, const CatalogNode &parent, const Cancellation &cancel) {
  CatalogResult out;
  if (cancel->load()) { out.cancelled = true; return out; }
  if (parent.kind == "connection") {
    out.nodes << child(parent,"kafkaBrokers","Broker",false)
              << child(parent,"kafkaTopics","Topic")
              << child(parent,"kafkaGroups","消费组");
    return out;
  }
  const bool topics = parent.kind == "kafkaTopics";
  const bool partitions = parent.kind == "kafkaTopic";
  if (!topics && !partitions && parent.kind != "kafkaGroups") return out;
  const auto result = db.execute(kafkaCommand(parent),{1000,4*1024*1024,4096},cancel);
  out.error = result.error;
  out.cancelled = result.cancelled;
  out.truncated = result.truncated || result.cellTruncated;
  if (out.cancelled || !out.error.isEmpty()) return out;
  for (const auto &row : result.rows) {
    auto node = child(parent,topics ? "kafkaTopic" : partitions ? "kafkaPartition" : "kafkaGroup",
                      row.value(0).toString(),topics,row.value(1).toString());
    node.object = partitions ? parent.object : node.name;
    out.nodes << std::move(node);
  }
  return out;
}

QString etcdCommand(const CatalogNode &node, bool keysOnly = false) {
  QJsonObject request;
  if (node.kind == "etcdKey") {
    request["operation"] = "get";
    if (node.key.isEmpty()) request["key"] = node.object;
    else request["key_b64"] = node.key;
  } else if (node.kind == "etcdKeys" || node.kind == "etcdDirectory") {
    request["operation"] = keysOnly ? "keys" : "prefix";
    request["prefix"] = node.schema;
  } else {
    request["operation"] = "status";
  }
  return QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact));
}

CatalogResult loadEtcdCatalog(Database &db, const ConnectionProfile &profile, const CatalogNode &parent,
                              const Cancellation &cancel) {
  CatalogResult out;
  if (cancel->load()) { out.cancelled = true; return out; }
  if (parent.kind == "connection") {
    auto keys = child(parent, "etcdKeys", "键");
    keys.schema = profile.database;
    out.nodes << child(parent, "etcdStatus", "服务状态", false) << keys;
    return out;
  }
  if (parent.kind != "etcdKeys" && parent.kind != "etcdDirectory") return out;
  const auto result = db.execute(etcdCommand(parent, true), {1000, 4 * 1024 * 1024, 4096}, cancel);
  out.error = result.error;
  out.cancelled = result.cancelled;
  out.truncated = result.truncated || result.cellTruncated;
  if (out.cancelled || result.cellTruncated || !out.error.isEmpty()) return out;
  for (const auto &row : result.rows) {
    const auto key = row.value(0);
    const bool binary = key.userType() == QMetaType::QByteArray;
    const auto display = binary ? "0x" + QString::fromLatin1(key.toByteArray().toHex()) : key.toString();
    const bool directory = profile.driver == DatabaseKind::EtcdV2 && row.value(2).toBool();
    auto node = child(parent, directory ? "etcdDirectory" : "etcdKey", display, directory);
    node.object = key.toString();
    if (binary) node.key = QString::fromLatin1(key.toByteArray().toBase64());
    if (directory) node.schema = node.object;
    out.nodes << std::move(node);
  }
  return out;
}

QString rabbitMqCommand(const CatalogNode &node) {
  QJsonObject query;
  if (node.kind == "rabbitVhosts" || node.kind == "rabbitVhost") {
    query["resource"] = "vhosts";
    if (node.kind == "rabbitVhost") query["name"] = node.schema;
  } else if (node.kind == "rabbitQueues" || node.kind == "rabbitQueue" ||
             node.kind == "rabbitExchanges" || node.kind == "rabbitExchange" ||
             node.kind == "rabbitBindings" || node.kind == "rabbitConsumers") {
    query["resource"] = node.kind == "rabbitQueue" || node.kind == "rabbitQueues" ? "queues" :
                        node.kind == "rabbitBindings" ? "bindings" :
                        node.kind == "rabbitConsumers" ? "consumers" : "exchanges";
    query["vhost"] = node.schema;
    if (node.kind == "rabbitQueue" || node.kind == "rabbitExchange") query["name"] = node.object;
  } else {
    query["resource"] = "overview";
  }
  return QString::fromUtf8(QJsonDocument(query).toJson(QJsonDocument::Compact));
}

CatalogResult loadRabbitMqCatalog(Database &db, const CatalogNode &parent, const Cancellation &cancel) {
  CatalogResult out;
  if (cancel->load()) { out.cancelled = true; return out; }
  if (parent.kind == "connection") {
    out.nodes << child(parent, "rabbitOverview", "集群概览", false)
              << child(parent, "rabbitVhosts", "虚拟主机");
    return out;
  }
  if (parent.kind == "rabbitVhost") {
    out.nodes << child(parent, "rabbitQueues", "队列")
              << child(parent, "rabbitExchanges", "交换机")
              << child(parent, "rabbitBindings", "绑定", false)
              << child(parent, "rabbitConsumers", "消费者", false);
    return out;
  }
  const bool vhosts = parent.kind == "rabbitVhosts", queues = parent.kind == "rabbitQueues";
  if (!vhosts && !queues && parent.kind != "rabbitExchanges") return out;
  const auto result = db.execute(rabbitMqCommand(parent), {5000, 8 * 1024 * 1024, 4096}, cancel);
  out.error = result.error;
  out.cancelled = result.cancelled;
  out.truncated = result.truncated || result.cellTruncated;
  if (!out.error.isEmpty() || out.cancelled) return out;
  for (const auto &row : result.rows) {
    const auto name = row.value(0).toString();
    if ((vhosts || queues) && name.isEmpty()) continue;
    auto node = child(parent, vhosts ? "rabbitVhost" : queues ? "rabbitQueue" : "rabbitExchange",
                      name.isEmpty() ? QString("默认交换机") : name, vhosts, row.value(1).toString());
    if (vhosts) node.schema = name;
    else node.object = name;
    out.nodes << std::move(node);
  }
  return out;
}
} // namespace
QString quoteIdentifier(QString name, quesail::DatabaseKind driver) {
  if (driver==DatabaseKind::BigQuery) return bigQueryIdentifier(std::move(name));
  if (driver == DatabaseKind::IvorySql || driver == DatabaseKind::HighGo) {
    // The Oracle parser applies its session case rules only to ordinary quoted identifiers.
    name.replace("\\", "\\\\").replace("\"", "\"\"");
    return "U&\"" + name + "\"";
  }
  if (driver == DatabaseKind::ClickHouse) {
    name.replace("\\", "\\\\").replace("`", "\\`");
    return "`" + name + "`";
  }
  if (driver == quesail::DatabaseKind::SQLServer || driver == quesail::DatabaseKind::Access) {
    name.replace("]", "]]");
    return "[" + name + "]";
  }
  auto q = (driver==DatabaseKind::GBase8a || quesail::isMySqlFamily(driver) || driver == DatabaseKind::ManticoreSearch || isAnalyticalMySql(driver) || driver == DatabaseKind::Databend || driver == DatabaseKind::Tdengine || quesail::isGraphDatabase(driver) || driver == DatabaseKind::Spanner || driver == DatabaseKind::BigQuery || isHiveThrift(driver) || usesTranswarpWarehouse(driver) || usesSparkObjectDialect(driver) || driver==DatabaseKind::DatabricksSql || driver==DatabaseKind::Impala) ? QString("`") : QString("\"");
  name.replace(q, q + q);
  return q + name + q;
}
static QString qualified(const ConnectionProfile &p, const CatalogNode &node) {
  if (p.driver==DatabaseKind::Dremio) return dremioObjectName(node);
  if (p.driver==DatabaseKind::Kylin && !node.object.isEmpty()) return kylinQualifiedName(node);
  if (usesTranswarpWarehouse(p.driver) && !node.object.isEmpty()) return transwarpQualifiedName(p,node);
  if (p.driver==DatabaseKind::Snowflake) return snowflakeQualifiedName(p,node);
  if (p.driver==DatabaseKind::DatabricksSql) return databricksQualifiedName(p,node);
  if (p.driver==DatabaseKind::SparkSql || (p.driver==DatabaseKind::Kyuubi &&
      node.tableProperties.value("kyuubiSparkCatalog").toBool())) return sparkQualifiedName(p,node);
  const auto quoteKind=p.driver==DatabaseKind::Kyuubi && configuredKyuubiEngine(p)!="HIVE_SQL" &&
      configuredKyuubiEngine(p)!="FLINK_SQL" && configuredKyuubiEngine(p)!="JDBC" ? DatabaseKind::Unknown : p.driver;
  QStringList parts;
  if (mysql(p))
    parts << node.database;
  else if (!node.schema.isEmpty())
    parts << node.schema;
  parts << node.object;
  QStringList quoted;
  for (const auto &part : parts)
    if (!part.isEmpty())
      quoted << quoteIdentifier(part, quoteKind);
  return quoted.join('.');
}
QString previewSql(const ConnectionProfile &p, const CatalogNode &node) {
  if (supportsVectorService(p.driver))
    return vectorServiceCommandText(vectorServiceCommand(p.driver, node));
  if (p.driver==DatabaseKind::Nacos)
    return QString::fromUtf8(QJsonDocument(nacosNodeCommand(node)).toJson(QJsonDocument::Compact));
  if (p.driver==DatabaseKind::Consul) {
    const auto command=node.kind=="consulAcl" || !consulAclResource(node).isEmpty() ?
        consulAclCommand(node) : consulKvCommand(node);
    return QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact));
  }
  if (usesInformixObjectCatalog(p.driver) && (node.kind=="table" || isSourceRelation(node.kind)))
    return "SELECT FIRST 100 * FROM "+tableQualifiedName(p,node);
  if (p.driver == DatabaseKind::QuestDb) {
    if (node.kind == "table" || node.kind == "view" || node.kind == "materializedView")
      return "SELECT * FROM " + questDbName(node) + " LIMIT 100";
    return "SELECT build()";
  }
  if (p.driver==DatabaseKind::Teradata && (node.kind=="table" || node.kind=="view"))
    return "SELECT TOP 100 * FROM "+analyticalJdbcName(p,node);
  if ((p.driver==DatabaseKind::GBase8a || p.driver==DatabaseKind::Phoenix) && (node.kind=="table" || isSourceRelation(node.kind)))
    return "SELECT * FROM "+analyticalJdbcName(p,node)+" LIMIT 100";
  if (p.driver==DatabaseKind::ManticoreSearch) return manticorePreview(node);
  if (p.driver==DatabaseKind::HighGo && isSourceRelation(node.kind))
    return "SELECT * FROM " + viewQualifiedName(p,node) + " LIMIT 100";
  if(node.kind=="view" && viewSqlKind(p.driver)!=p.driver){auto sqlProfile=p;sqlProfile.driver=viewSqlKind(p.driver);return previewSql(sqlProfile,node);}
  if(node.kind=="sequence")return sequenceDetailsSql(p,node);
  if(node.kind=="sequences")return sequenceListSql(p,node);
  if (p.driver==DatabaseKind::Materialize) {
    if (node.kind=="streamSink") return materializeDefinitionSql(node);
    if (node.kind=="connection" || node.kind=="database" || node.kind=="schema") return "SHOW SCHEMAS";
    if (node.kind=="table" || isSourceRelation(node.kind) || node.kind=="streamSource")
      return "SELECT * FROM "+materializeQualifiedName(node)+" LIMIT 100";
  }
  if (p.driver==DatabaseKind::RisingWave) {
    const auto schema = quoteIdentifier(node.schema, p.driver);
    if (node.kind == "streamSchemas" || node.kind == "connection") return "SHOW SCHEMAS";
    if (node.kind == "streamTables") return "SHOW TABLES FROM " + schema;
    if (node.kind == "streamViews") return "SHOW MATERIALIZED VIEWS FROM " + schema;
    if (node.kind == "streamSources") return "SHOW SOURCES FROM " + schema;
    if (node.kind == "streamSinks") return "SHOW SINKS FROM " + schema;
    if (node.kind == "streamSource") return "SHOW CREATE SOURCE " + qualified(p, node);
    if (node.kind == "streamSink") return "SHOW CREATE SINK " + qualified(p, node);
    return "SELECT * FROM " + qualified(p, node) + " LIMIT 100";
  }
  if (p.driver == DatabaseKind::TimescaleDb) {
    if (node.kind == "timescaleHypertables")
      return "SELECT hypertable_name, num_chunks FROM timescaledb_information.hypertables WHERE hypertable_schema = " +
             sqlLiteral(node.schema, p) + " ORDER BY hypertable_name";
    if (node.kind == "timescaleAggregates")
      return "SELECT view_name FROM timescaledb_information.continuous_aggregates WHERE view_schema = " +
             sqlLiteral(node.schema, p) + " ORDER BY view_name";
    if (node.kind == "timescaleChunk")
      return "SELECT * FROM " + qualified(p,node) + " LIMIT 100";
    if (node.kind == "timescaleChunks")
      return "SELECT chunk_schema, chunk_name, is_compressed, "
             "COALESCE(range_start::text,range_start_integer::text),COALESCE(range_end::text,range_end_integer::text) "
             "FROM timescaledb_information.chunks WHERE hypertable_schema = " +
             sqlLiteral(node.schema, p) + " AND hypertable_name = " + sqlLiteral(node.object, p) + " ORDER BY chunk_name";
  }
  if (p.driver==DatabaseKind::KwDb) {
    if (node.kind=="table" || node.kind=="view" || node.kind=="materializedView")
      return "SELECT * FROM " + kwdbQualifiedName(node) + " LIMIT 100";
    if (node.kind=="connection") return "SHOW DATABASES";
    return kwdbDefinitionSql(node);
  }
  if (nativeWireProfile(p.driver) && !usesPostgresCatalogDdl(p.driver) && !isMySqlFamily(p.driver) && !isAnalyticalMySql(p.driver)) {
    return p.driver==DatabaseKind::QuestDb ? "SELECT build()" : "SELECT version()";
  }
  if (p.driver==DatabaseKind::Pulsar) return pulsarPreviewSql(node);
  if (isHttpMessageBrowser(p.driver) && !node.key.isEmpty()) {
    QJsonObject request{{"operation",node.key}};
    if (node.kind=="messageResource" || node.kind=="artemisQueue" || node.kind=="artemisAddress" || node.kind=="sqsQueue" || node.kind=="serviceBusQueue" || node.kind=="pubSubTopic" ||
        node.kind=="pubSubSubscription") request["resource"]=node.object;
    if (node.kind == "serviceBusTopic") request = {{"operation","subscriptions"},{"topic",node.object.section('/',-1)}};
    if (node.kind == "serviceBusSubscription") request = {{"operation","subscriptions"},{"topic",node.schema.section('/',-1)},{"resource",node.object}};
    return QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact));
  }
  if (p.driver == DatabaseKind::Nats) {
    if (node.kind == "natsStreams") return R"({"operation":"streams"})";
    if (node.kind=="natsConsumer")
      return QString::fromUtf8(QJsonDocument(QJsonObject{{"operation","consumer"},{"stream",node.object},
          {"consumer",node.name}}).toJson(QJsonDocument::Compact));
    if (node.kind=="natsStream")
      return QString::fromUtf8(QJsonDocument(QJsonObject{{"operation","consumers"},{"stream",node.object}}).toJson(QJsonDocument::Compact));
    return R"({"operation":"info"})";
  }
  if (p.driver==DatabaseKind::DynamoDb) {
    if (node.kind=="dynamoTables") return R"({"operation":"tables"})";
    if (node.kind=="dynamoTable")
      return QString::fromUtf8(QJsonDocument(QJsonObject{{"operation","scan"},{"table",node.object}}).toJson(QJsonDocument::Compact));
    return R"({"operation":"info"})";
  }
  if (p.driver==DatabaseKind::CouchDb || p.driver==DatabaseKind::HBase) {
    QJsonObject command{{"operation","info"}};
    if (node.kind=="couchdbDatabases") command["operation"]="databases";
    else if (node.kind=="couchdbDatabase") command={{"operation","documents"},{"database",node.object}};
    else if (node.kind=="hbaseTables") command["operation"]="tables";
    else if (node.kind=="hbaseTable") command={{"operation","rows"},{"table",node.object}};
    return QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact));
  }
  if (p.driver == DatabaseKind::CosmosDb || p.driver == DatabaseKind::RavenDb) {
    QJsonObject request{{"operation","info"}};
    if (node.kind == "cosmosDatabases") request["operation"] = "databases";
    else if (node.kind == "cosmosDatabase") request = {{"operation","containers"},{"database",node.database}};
    else if (node.kind == "cosmosContainer") request = {{"operation","documents"},{"database",node.database},{"container",node.object}};
    else if (node.kind == "ravenCollections") request["operation"] = "collections";
    else if (node.kind == "ravenCollection") request = {{"operation","documents"},{"collection",node.object}};
    return QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact));
  }
  if (p.driver == DatabaseKind::Firestore) {
    if (node.kind == "firestoreCollections") return R"({"operation":"collections"})";
    if (node.kind == "firestoreCollection")
      return QString::fromUtf8(QJsonDocument(QJsonObject{{"operation","documents"},{"collection",node.object}}).toJson(QJsonDocument::Compact));
    return R"({"operation":"info"})";
  }
  if (p.driver == DatabaseKind::Couchbase) {
    QJsonObject command;
    if (node.kind == "couchbaseBuckets") command["operation"] = "buckets";
    else if (node.kind == "couchbaseBucket") command = {{"operation","scopes"},{"bucket",node.database}};
    else if (node.kind == "couchbaseScope") command = {{"operation","collections"},{"bucket",node.database},{"scope",node.schema}};
    else if (node.kind == "couchbaseCollection")
      command = {{"operation","documents"},{"bucket",node.database},{"scope",node.schema},{"collection",node.object}};
    else command["operation"] = "info";
    return QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact));
  }
  if (supportsSearchIndexManagement(p.driver)) {
    if (node.kind == "searchIndexes") return R"({"operation":"indices"})";
    if (node.kind == "searchAliases") return R"({"operation":"aliases"})";
    if (node.kind == "searchIndex" || node.kind == "searchAlias") {
      QJsonObject command{{"operation","search"},{"index",node.object}};
      const auto idField=node.tableProperties.value("primaryKey").toString();
      if (p.driver==DatabaseKind::Meilisearch && !idField.isEmpty()) command["idField"]=idField;
      return QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact));
    }
  }
  if (usesRemoteSqliteDialect(p.driver) && (node.kind=="table" || node.kind=="view"))
    return "SELECT * FROM main." + quoteIdentifier(node.object, p.driver) + " LIMIT 200";
  if (p.driver==DatabaseKind::Salesforce) return salesforcePreviewCommand(node);
  if (p.driver==DatabaseKind::Mqtt && node.kind=="mqttTopics")
    return R"({"operation":"topics","filter":"#","seconds":3})";
  if (p.driver==DatabaseKind::Mqtt && node.kind=="mqttTopic")
    return QString::fromUtf8(QJsonDocument(QJsonObject{{"operation","subscribe"},{"filter",node.object},
        {"retainedOnly",true},{"count",1},{"seconds",3}}).toJson(QJsonDocument::Compact));
  if (isHttpMetadataService(p.driver) || p.driver==DatabaseKind::Mqtt) return R"({"operation":"info"})";
  if (p.driver == DatabaseKind::RabbitMq) return rabbitMqCommand(node);
  if (isEtcd(p.driver)) return etcdCommand(node);
  if (p.driver == DatabaseKind::BigQuery) {
    return "SELECT * FROM " + bigQueryRelationName(p,node) + " LIMIT 100";
  }
  if (p.driver == DatabaseKind::RocketMq) return rocketMqCommand(node);
  if (p.driver == DatabaseKind::Kafka) return kafkaCommand(node);
  if (p.driver == DatabaseKind::ZooKeeper)
    return zooCommand(node.kind=="zooStatus" ? "service" : "get",
                      node.object.isEmpty() ? (p.database.isEmpty() ? QString("/") : p.database) : node.object);
  if (p.driver == DatabaseKind::NebulaGraph) {
    if (node.database.contains('`') || node.object.contains('`')) return {};
    const auto space = quoteIdentifier(node.database,p.driver);
    const auto label = quoteIdentifier(node.object,p.driver);
    if (node.kind == "nebulaEdge") return "USE " + space + "; MATCH p=()-[r:" + label + "]->() RETURN p LIMIT 100";
    if (node.kind == "nebulaTag") return "USE " + space + "; MATCH (n:" + label + ") RETURN n LIMIT 100";
    return {};
  }
  if (p.driver == DatabaseKind::Neo4j) {
    const auto label = quoteIdentifier(node.object,p.driver);
    return node.kind == "neoType" ? "MATCH p=()-[r:" + label + "]->() RETURN p LIMIT 100" :
                                    "MATCH (n:" + label + ") RETURN n LIMIT 100";
  }
  if (p.driver == DatabaseKind::IoTDb)
    return iotdbPreviewSql(p,node);
  if (p.driver==DatabaseKind::CnosDb) return "SELECT * FROM " + cnosDbName(node) + " LIMIT 100";
  if (p.driver==DatabaseKind::Tdengine) {
    if (node.kind=="table" || node.kind=="view")
      return "SELECT * FROM "+tdengineName(node)+" LIMIT 100";
    if (node.kind=="tdStream") return "SELECT stream_name, db_name, status, message "
        "FROM information_schema.ins_streams WHERE db_name = " + tdengineLiteral(node.database) +
        " AND stream_name = " + tdengineLiteral(node.object);
    if (node.kind=="tdRsma") return tdengineDefinitionSql(node);
    return "SHOW DATABASES";
  }
  if (isTrinoFamily(p.driver) || p.driver==DatabaseKind::Databend) return "SELECT * FROM " + analyticalObjectName(node,p.driver) + " LIMIT 100";
  if (usesExtendedCatalog(p.driver) || isMongoFamily(p.driver))
    return extendedPreview(p,node);
  if (isRedisFamily(p.driver))
    return "TYPE " + quoteRedisArgument(QByteArray::fromBase64(node.key.toLatin1()));
  auto name = qualified(p, node);
  if (p.driver==DatabaseKind::Impala && node.kind=="impalaPartition") {
    const auto values=node.tableProperties.value("impalaPartitionValues").toMap();
    if (values.isEmpty()) return {};
    QStringList predicates;
    for (auto it=values.cbegin();it!=values.cend();++it) {
      const auto field=quoteIdentifier(it.key(),p.driver);
      const auto value=it.value().toString();
      if (it.value().isNull() || value=="NULL" || value=="__HIVE_DEFAULT_PARTITION__") predicates<<field+" IS NULL";
      else predicates<<"CAST("+field+" AS STRING)="+hiveSqlLiteral(value);
    }
    return "SELECT * FROM "+impalaQualifiedName(p,node)+" WHERE "+predicates.join(" AND ")+" LIMIT 100";
  }
  if ((p.driver==DatabaseKind::Hive || usesTranswarpWarehouse(p.driver) || usesSparkObjectDialect(p.driver)) && node.kind=="hivePartition") {
    QStringList predicates;
    QSet<QString> names;
    for (const auto& component:node.name.split('/')) {
      const auto equal=component.indexOf('=');
      if (equal<=0) return {};
      const auto field=QUrl::fromPercentEncoding(component.left(equal).toUtf8());
      const auto value=QUrl::fromPercentEncoding(component.mid(equal+1).toUtf8());
      if (field.isEmpty() || field.contains(QChar(0)) || value.contains(QChar(0)) || names.contains(field)) return {};
      names.insert(field);
      const auto column=quoteIdentifier(field,p.driver);
      if (value=="__HIVE_DEFAULT_PARTITION__") predicates<<column+" IS NULL";
      else predicates<<"CAST("+column+" AS STRING)="+hiveSqlLiteral(value);
    }
    return predicates.isEmpty() ? QString{} : "SELECT * FROM "+name+" WHERE "+predicates.join(" AND ")+" LIMIT 100";
  }
  if (p.driver == DatabaseKind::Ignite2 || isCqlFamily(p.driver) || isHiveThrift(p.driver))
    return "SELECT * FROM " + name + " LIMIT 100";
  if (isSpanner(p.driver)) return "SELECT * FROM " + name + " LIMIT 100";
  if (p.driver == DatabaseKind::Access || isInterSystems(p.driver))
    return "SELECT TOP 100 * FROM " + name;
  if (p.driver == quesail::DatabaseKind::SQLServer)
    return "SELECT TOP (100) * FROM " + name + ";";
  if (quesail::usesSchemaAtConnection(p.driver) && !usesPostgresCompatibleSql(p.driver))
    return "SELECT * FROM " + name + " FETCH FIRST 100 ROWS ONLY";
  return "SELECT * FROM " + name + " LIMIT 100;";
}
QString definitionSql(const ConnectionProfile &p, const CatalogNode &n) {
  if (isInterSystems(p.driver) && n.kind=="schema")
    return "SELECT SCHEMA_NAME,SCHEMA_OWNER FROM INFORMATION_SCHEMA.SCHEMATA WHERE SCHEMA_NAME="+sqlLiteral(n.schema,p);
  if (p.driver==DatabaseKind::Materialize && n.kind=="database")
    return "SELECT d.name,r.name AS owner FROM mz_catalog.mz_databases d LEFT JOIN mz_catalog.mz_roles r"
           " ON r.id=d.owner_id WHERE d.name="+sqlLiteral(n.database,p);
  if (p.driver==DatabaseKind::Materialize && n.kind=="schema")
    return "SELECT s.name,r.name AS owner FROM mz_catalog.mz_schemas s LEFT JOIN mz_catalog.mz_roles r"
           " ON r.id=s.owner_id LEFT JOIN mz_catalog.mz_databases d ON d.id=s.database_id"
           " WHERE (d.name=current_database() OR s.database_id IS NULL) AND s.name="+sqlLiteral(n.schema,p);
  if (p.driver==DatabaseKind::Materialize && (n.kind=="table" || n.kind=="index" || materializeSourceKind(n.kind)))
    return materializeDefinitionSql(n);
  if (p.driver==DatabaseKind::RisingWave && n.kind=="schema")
    return "SELECT s.name,u.name AS owner FROM rw_catalog.rw_schemas s LEFT JOIN rw_catalog.rw_users u ON u.id=s.owner "
           "WHERE s.name="+sqlLiteral(n.schema,p);
  if (p.driver==DatabaseKind::RisingWave && n.kind=="database")
    return "SELECT d.name,u.name AS owner FROM rw_catalog.rw_databases d LEFT JOIN rw_catalog.rw_users u ON u.id=d.owner "
           "WHERE d.name="+sqlLiteral(n.database,p);
  if (p.driver==DatabaseKind::RisingWave && QStringList{"table","view","materializedView","streamSource","streamSink"}.contains(n.kind))
    return risingWaveDefinitionSql(n);
  if (supportsVectorService(p.driver))
    return vectorServiceCommandText(vectorServiceCommand(p.driver, n, true));
  if (p.driver==DatabaseKind::Dremio) {
    const auto name=dremioObjectName(n);
    if (n.kind=="function") return "DESCRIBE FUNCTION "+name;
    if (n.kind=="table") return "SHOW CREATE TABLE "+name;
    if (n.kind=="view") return "SHOW CREATE VIEW "+name;
    if (n.kind=="column") return "DESCRIBE TABLE "+name;
    if (n.kind=="schema") return "SELECT * FROM INFORMATION_SCHEMA.SCHEMATA WHERE SCHEMA_NAME="+dremioString(dremioPathParts(n.schema).join('.'));
  }
  if (p.driver==DatabaseKind::Derby && n.kind=="table")
    return "SELECT c.COLUMNNAME,c.COLUMNDATATYPE,c.COLUMNDEFAULT FROM SYS.SYSCOLUMNS c "
      "JOIN SYS.SYSTABLES t ON t.TABLEID=c.REFERENCEID JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=t.SCHEMAID "
      "WHERE s.SCHEMANAME="+sqlLiteral(n.schema,p)+" AND t.TABLENAME="+sqlLiteral(n.object,p)+" ORDER BY c.COLUMNNUMBER";
  if (p.driver==DatabaseKind::HsqlDb && n.kind=="table")
    return "SELECT COLUMN_NAME,DATA_TYPE,IS_NULLABLE,COLUMN_DEFAULT FROM INFORMATION_SCHEMA.COLUMNS WHERE TABLE_SCHEMA="+
      sqlLiteral(n.schema,p)+" AND TABLE_NAME="+sqlLiteral(n.object,p)+" ORDER BY ORDINAL_POSITION";
  if (p.driver == DatabaseKind::QuestDb) return questDbDefinitionSql(n);
  if ((isH2Family(p.driver) && n.kind=="table") || (p.driver==DatabaseKind::H2 && n.kind=="materializedView"))
    return h2ScriptSql(p,n,false);
  if (p.driver==DatabaseKind::Phoenix && n.kind=="function") {
    auto name=n.object;
    name.replace("'","''");
    return "SELECT TYPE,CLASS_NAME,JAR_PATH,RETURN_TYPE,NUM_ARGS,IS_ARRAY,IS_CONSTANT,DEFAULT_VALUE,MIN_VALUE,MAX_VALUE "
        "FROM SYSTEM.\"FUNCTION\" WHERE TENANT_ID IS NULL AND FUNCTION_NAME='"+name+"' ORDER BY ARG_POSITION";
  }
  if (p.driver==DatabaseKind::HBase && n.kind=="hbaseTable")
    return QString::fromUtf8(QJsonDocument(QJsonObject{{"operation","schema"},{"table",n.object}}).toJson(QJsonDocument::Compact));
  if (hasAnalyticalJdbcWorkbench(p.driver)) {
    const auto definition=analyticalJdbcDefinitionSql(p,n);
    if (!definition.isEmpty()) return definition;
  }
  if (p.driver==DatabaseKind::SapHana) {
    if (n.kind=="schema") return "SELECT SCHEMA_NAME,SCHEMA_OWNER FROM SYS.SCHEMAS WHERE SCHEMA_NAME="+sqlLiteral(n.schema,p);
    if (n.kind=="table") return "SELECT COLUMN_NAME,DATA_TYPE_NAME,LENGTH,SCALE,IS_NULLABLE,DEFAULT_VALUE "
      "FROM SYS.TABLE_COLUMNS WHERE SCHEMA_NAME="+sqlLiteral(n.schema,p)+" AND TABLE_NAME="+sqlLiteral(n.object,p)+" ORDER BY POSITION";
    if (n.kind=="view") return "SELECT DEFINITION FROM SYS.VIEWS WHERE SCHEMA_NAME="+sqlLiteral(n.schema,p)+
      " AND VIEW_NAME="+sqlLiteral(n.object,p);
  }
  if (p.driver==DatabaseKind::NebulaGraph) {
    if (n.database.contains('`') || n.object.contains('`')) return {};
    if (n.kind=="nebulaSpace") return "SHOW CREATE SPACE "+quoteIdentifier(n.database,p.driver);
    if (n.kind=="nebulaTag" || n.kind=="nebulaEdge")
      return "USE "+quoteIdentifier(n.database,p.driver)+"; SHOW CREATE "+
        QString(n.kind=="nebulaTag"?"TAG ":"EDGE ")+quoteIdentifier(n.object,p.driver);
  }
  if (p.driver==DatabaseKind::Neo4j) {
    if (n.kind=="database") return "SHOW DATABASE "+neo4jIdentifier(n.database)+" YIELD *";
    if (n.kind=="neoIndex" || n.kind=="neoConstraint") {
      const auto encoded=QJsonDocument(QJsonArray{n.object}).toJson(QJsonDocument::Compact);
      return QString(n.kind=="neoIndex"?"SHOW INDEXES":"SHOW CONSTRAINTS")+
        " YIELD name,createStatement WHERE name="+QString::fromUtf8(encoded.mid(1,encoded.size()-2))+
        " RETURN createStatement";
    }
  }
  if (p.driver==DatabaseKind::BigQuery) {
    if (QStringList{"table","view","materializedView"}.contains(n.kind))
      return "SELECT ddl FROM "+bigQueryInfo(p,n,"TABLES")+" WHERE table_name = "+bigQueryString(n.object);
    if (isRoutineObject(n.kind))
      return "SELECT ddl FROM "+bigQueryInfo(p,n,"ROUTINES")+" WHERE routine_name = "+bigQueryString(n.object);
  }
  if (p.driver==DatabaseKind::DynamoDb && n.kind=="dynamoTable")
    return QString::fromUtf8(QJsonDocument(QJsonObject{{"operation","describe"},{"table",n.object}}).toJson(QJsonDocument::Compact));
  if (p.driver==DatabaseKind::ManticoreSearch) return manticorePreview(n,true);
  if (p.driver==DatabaseKind::Snowflake &&
      QStringList{"database","schema","table","view","materializedView"}.contains(n.kind))
    return snowflakeDefinitionSql(p,n);
  if (p.driver==DatabaseKind::DatabricksSql &&
      QStringList{"database","schema","table","view","materializedView","function","procedure"}.contains(n.kind))
    return databricksDefinitionSql(p,n);
  if (p.driver==DatabaseKind::HighGo && isSourceRelation(n.kind))
    return "SELECT pg_catalog.pg_get_viewdef(c.oid,true) AS definition FROM pg_catalog.pg_class c "
           "JOIN pg_catalog.pg_namespace s ON s.oid=c.relnamespace WHERE s.nspname="+sqlLiteral(n.schema,p)+
           " AND c.relname="+sqlLiteral(n.object,p)+(n.kind=="materializedView" ? " AND c.relkind='m'" : " AND c.relkind='v'");
  if(n.kind=="view" && viewSqlKind(p.driver)!=p.driver){auto sqlProfile=p;sqlProfile.driver=viewSqlKind(p.driver);return definitionSql(sqlProfile,n);}
  if(isPackageObject(n.kind))return packageDefinitionSql(p,n);
  if (p.driver==DatabaseKind::Doltgres && n.kind=="table")
    return "SHOW CREATE TABLE "+qualified(p,n);
  if (p.driver==DatabaseKind::OpenTenBase && n.kind=="table")
    return "SELECT pg_catalog.pg_get_tabledef("+sqlLiteral(qualified(p,n),p)+"::regclass) AS definition";
  if (p.driver == DatabaseKind::OceanBase && n.kind == "materializedView")
    return "SHOW CREATE TABLE " + viewQualifiedName(p,n);
  if (p.driver == DatabaseKind::PolarDbMySql && n.kind == "materializedView")
    return "SHOW CREATE VIEW " + viewQualifiedName(p,n);
  if (p.driver == DatabaseKind::GoldenDb && n.kind == "materializedView")
    return "SELECT query FROM all_mviews WHERE owner=" + sqlLiteral(n.database,p) + " AND mview_name=" + sqlLiteral(n.object,p);
  if (p.driver == DatabaseKind::GreatSql && n.kind == "materializedView")
    return "SHOW CREATE MATERIALIZED VIEW " + viewQualifiedName(p,n);
  if(n.kind=="sequence")return sequenceDetailsSql(p,n);
  if (supportsSearchIndexManagement(p.driver) && (n.kind == "searchIndex" || n.kind == "searchAlias")) {
    QJsonObject command{{"operation","mapping"},{"index",n.object}};
    if (p.driver==DatabaseKind::Solr && n.kind=="searchAlias") command["alias"]=true;
    return QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact));
  }
  if (p.driver == DatabaseKind::RabbitMq) return rabbitMqCommand(n);
  if (p.driver == DatabaseKind::IoTDb)
    return iotdbDefinitionSql(p,n);
  if (p.driver==DatabaseKind::KwDb) return kwdbDefinitionSql(n);
  if (p.driver==DatabaseKind::CnosDb) return cnosDbDefinitionSql(n);
  if (p.driver==DatabaseKind::Tdengine) return tdengineDefinitionSql(n);
  if (isCqlFamily(p.driver))
    return "SELECT column_name, type, kind, position, clustering_order FROM system_schema.columns WHERE keyspace_name=" +
           sqlLiteral(n.schema,p) + " AND table_name=" + sqlLiteral(n.object,p);
  if (p.driver==DatabaseKind::Impala) {
    if (n.kind=="database" || n.kind=="schema") return "DESCRIBE DATABASE EXTENDED "+impalaQualifiedName(p,n);
    if (n.kind=="function")
      return QString(n.tableProperties.value("impalaAggregate").toBool() ? "SHOW CREATE AGGREGATE FUNCTION " : "SHOW CREATE FUNCTION ")+impalaQualifiedName(p,n);
    return QString(n.kind=="view" ? "SHOW CREATE VIEW " : "SHOW CREATE TABLE ")+impalaQualifiedName(p,n);
  }
  if (p.driver==DatabaseKind::SparkSql || (p.driver==DatabaseKind::Kyuubi &&
      n.tableProperties.value("kyuubiSparkCatalog").toBool())) {
    if (n.kind=="schema") return "DESCRIBE NAMESPACE EXTENDED "+sparkNamespaceSql(p,n);
    if (n.kind=="function") return "DESCRIBE FUNCTION EXTENDED "+sparkQualifiedName(p,n);
    return "SHOW CREATE TABLE "+sparkQualifiedName(p,n);
  }
  if (isHiveThrift(p.driver)) return "SHOW CREATE TABLE " + analyticalObjectName(n,p.driver);
  if (isTrinoFamily(p.driver) && n.kind=="schema")
    return "SHOW CREATE SCHEMA " + quoteIdentifier(n.database,p.driver) + "." + quoteIdentifier(n.schema,p.driver);
  if (isTrinoFamily(p.driver) && n.kind == "materializedView")
    return "SHOW CREATE MATERIALIZED VIEW " + analyticalObjectName(n, p.driver);
  if (p.driver==DatabaseKind::Databend && n.kind=="database")
    return "SELECT name, database_id, engine, owner, comment FROM system.databases WHERE name="+databendString(n.database);
  if (p.driver==DatabaseKind::Databend && n.kind=="materializedView")
    return "SHOW CREATE MATERIALIZED VIEW "+databendTableName(p,n);
  if (isTrinoFamily(p.driver) || p.driver == DatabaseKind::Databend)
    return QString(n.kind == "view" && p.driver != DatabaseKind::Databend ? "SHOW CREATE VIEW " : "SHOW CREATE TABLE ") + analyticalObjectName(n,p.driver);
  if(p.driver==DatabaseKind::CockroachDb && isRoutineObject(n.kind)) {
    if(!QRegularExpression("^[1-9][0-9]{0,9}$").match(n.key).hasMatch())throw std::runtime_error("请刷新目录并选择带精确 OID 的例程");
    const auto type=n.kind=="procedure"?QString("procedure"):QString("function");
    // CockroachDB pg_proc OIDs are descriptor IDs plus 100000. Its
    // pg_get_functiondef(procedure) returns only the body, unlike PostgreSQL.
    return "SELECT c.create_statement FROM crdb_internal.create_"+type+"_statements c JOIN pg_proc p ON p.oid::INT8=c."+type+"_id+100000 WHERE p.oid="+n.key+
        " AND c.database_name=current_database() AND c.schema_name="+sqlLiteral(n.schema,p)+" AND c."+type+"_name="+sqlLiteral(n.object,p);
  }
  if (usesRenamedPostgresCatalog(p.driver) && isRoutineObject(n.kind)) {
    if (!QRegularExpression("^[1-9][0-9]{0,9}$").match(n.key).hasMatch())
      throw std::runtime_error("请从目录重新选择带精确签名的例程");
    const PostgresCatalogNames names(p.driver);
    return "SELECT "+names.object("get_functiondef")+"(p.oid) FROM "+names.object("proc")+" p "
      "JOIN "+names.object("namespace")+" s ON s.oid=p.pronamespace WHERE p.oid="+n.key+
      " AND s.nspname="+sqlLiteral(n.schema,p)+" AND p.proname="+sqlLiteral(n.object,p)+
      " AND p.prokind="+QString(n.kind=="procedure"?"'p'":"'f'");
  }
  if(usesGaussRoutines(p.driver) && isRoutineObject(n.kind)) {
    if(!QRegularExpression("^[1-9][0-9]{0,9}$").match(n.key).hasMatch())throw std::runtime_error("请刷新目录并选择带精确 OID 的例程");
    return "SELECT definition FROM pg_get_functiondef("+n.key+") WHERE EXISTS (SELECT 1 FROM pg_proc p JOIN pg_namespace s ON s.oid=p.pronamespace WHERE p.oid="+n.key+" AND s.nspname="+sqlLiteral(n.schema,p)+" AND p.proname="+sqlLiteral(n.object,p)+" AND p.prokind="+QString(n.kind=="procedure"?"'p'":"'f'")+")";
  }
  if ((isRoutineObject(n.kind) || (n.kind=="trigger" && routineSqlKind(p.driver)==DatabaseKind::MySQL)) && routineSqlKind(p.driver)!=p.driver && !usesSchemaOnlyJdbc(p.driver) && p.driver!=DatabaseKind::HighGo) {
    auto sqlProfile=p;sqlProfile.driver=routineSqlKind(p.driver);
    return definitionSql(sqlProfile,n);
  }
  if(n.kind=="view" && p.driver==DatabaseKind::SQLite)
    return "SELECT sql FROM "+quoteIdentifier(n.schema.isEmpty()?QString("main"):n.schema,p.driver)+
        ".sqlite_schema WHERE type='view' AND name="+sqlLiteral(n.object,p);
  if(n.kind=="view" || (p.driver == DatabaseKind::Db2 && n.kind == "materializedView")) {
    const auto schema=sqlLiteral(n.schema,p), name=sqlLiteral(n.object,p);
    if(isH2Family(p.driver) || p.driver==DatabaseKind::HsqlDb)
      return "SELECT VIEW_DEFINITION"+QString(p.driver==DatabaseKind::HsqlDb ? ",CHECK_OPTION" : "")+
        " FROM INFORMATION_SCHEMA.VIEWS WHERE TABLE_SCHEMA="+schema+" AND TABLE_NAME="+name;
    if(p.driver==DatabaseKind::Derby)
      return "SELECT v.VIEWDEFINITION,t.TABLEID,c.SCHEMANAME FROM SYS.SYSVIEWS v "
        "JOIN SYS.SYSTABLES t ON t.TABLEID=v.TABLEID JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=t.SCHEMAID "
        "LEFT JOIN SYS.SYSSCHEMAS c ON c.SCHEMAID=v.COMPILATIONSCHEMAID "
        "WHERE s.SCHEMANAME="+schema+" AND t.TABLENAME="+name+" AND t.TABLETYPE='V'";
    if(p.driver==DatabaseKind::Db2)
      return "SELECT TEXT FROM SYSCAT.VIEWS WHERE VIEWSCHEMA="+schema+" AND VIEWNAME="+name;
    if(p.driver==DatabaseKind::Dameng)
      return "SELECT DBMS_METADATA.GET_DDL('VIEW',"+name+","+schema+") FROM dual";
    if(p.driver==DatabaseKind::CockroachDb)
      return "SHOW CREATE VIEW "+qualified(p,n);
    if (usesRenamedPostgresCatalog(p.driver))
      return "SELECT "+PostgresCatalogNames(p.driver).object("get_viewdef")+
        '('+sqlLiteral(qualified(p,n),p)+"::regclass,true) AS definition";
    if(usesPostgresCompatibleSql(p.driver) && !usesNativePostgres(p.driver))
      return "SELECT pg_get_viewdef("+sqlLiteral(qualified(p,n),p)+"::regclass, true) AS definition";
  }
  if ((p.driver == DatabaseKind::OpenGauss || p.driver==DatabaseKind::YugabyteDb) && n.kind == "materializedView")
    return "SELECT pg_catalog.pg_get_viewdef(c.oid, true) FROM pg_catalog.pg_class c "
           "JOIN pg_catalog.pg_namespace s ON s.oid=c.relnamespace WHERE c.relkind='m' AND s.nspname=" +
           sqlLiteral(n.schema, p) + " AND c.relname=" + sqlLiteral(n.object, p);
  if (p.driver==DatabaseKind::CockroachDb) {
    if (n.kind=="table" || n.kind=="materializedView")
      return "SELECT create_statement FROM [SHOW CREATE " + qualified(p,n) + "]";
    if (n.kind=="database")
      return "SELECT database_name, owner, primary_region, regions, survival_goal FROM [SHOW DATABASES] "
             "WHERE database_name=" + sqlLiteral(n.database,p);
  }
  if (p.driver==DatabaseKind::GBase8a && n.kind=="trigger") {
    const auto binary=[](const QString& value) {
      return "X'"+QString::fromLatin1(value.toUtf8().toHex())+"'";
    };
    return "SELECT TRIGGER_NAME,EVENT_OBJECT_TABLE,ACTION_TIMING,EVENT_MANIPULATION,DEFINER,SQL_MODE,"
           "ACTION_STATEMENT AS definition FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA="+binary(n.database)+
           " AND COALESCE(TRIGGER_VC,'')="+binary(n.tableProperties.value("gbaseTriggerCluster").toString())+
           " AND EVENT_OBJECT_TABLE="+binary(n.tableProperties.value("gbaseTriggerTable").toString())+
           " AND TRIGGER_NAME="+binary(n.object);
  }
  if(n.kind=="trigger" && supportsCrossDatabaseTriggers(p.driver))return triggerDefinitionSql(p,n);
  if (usesExtendedCatalog(p.driver) || isMongoFamily(p.driver) ||
      p.driver == DatabaseKind::OpenGauss)
    return extendedDefinition(p,n);
  auto literal = [&p](QString s) { return sqlLiteral(s, p); };
  if (n.kind == "database") {
    const auto name = literal(n.database);
    if (mysql(p))
      return "SELECT SCHEMA_NAME, DEFAULT_CHARACTER_SET_NAME, "
             "DEFAULT_COLLATION_NAME FROM information_schema.SCHEMATA WHERE "
             "SCHEMA_NAME = " +
             name + ";";
    if (usesNativePostgres(p.driver) || usesPostgresJdbcBindings(p.driver)) {
      const PostgresCatalogNames names(p.driver);
      return "SELECT datname, " + names.object("get_userbyid") + "(datdba) AS owner, " +
             names.object("encoding_to_char") + "(encoding) AS encoding, datcollate, datctype, "
             "datconnlimit" + QString(p.driver==DatabaseKind::OpenTenBase
                 ? ", CASE datsqlmode WHEN 'o' THEN 'Oracle' WHEN 'p' THEN 'PostgreSQL' END AS \"SQL 模式\""
                 : p.driver==DatabaseKind::GBase8c ? ", pg_catalog.to_jsonb(d)->>'datcompatibility' AS \"SQL 兼容模式\"" : "") +
             " FROM " + names.object("database") + " d WHERE datname = " + name + ";";
    }
    if (p.driver == DatabaseKind::SQLServer)
      return "SELECT name, state_desc, collation_name, recovery_model_desc, "
             "compatibility_level, is_read_only FROM sys.databases WHERE name "
             "= " +
             name + ";";
  }
  if (n.kind == "schema") {
    const auto name = literal(n.schema);
    if (usesNativePostgres(p.driver) || usesPostgresJdbcBindings(p.driver)) {
      const PostgresCatalogNames names(p.driver);
      return "SELECT nspname, " + names.object("get_userbyid") + "(nspowner) AS owner FROM " +
             names.object("namespace") + " WHERE nspname = " + name + ";";
    }
    if (p.driver == DatabaseKind::SQLServer)
      return "SELECT name, USER_NAME(principal_id) AS owner FROM sys.schemas "
             "WHERE name = " +
             name + ";";
    if (p.driver==DatabaseKind::Derby)
      return "SELECT SCHEMANAME, AUTHORIZATIONID, SCHEMAID FROM SYS.SYSSCHEMAS WHERE SCHEMANAME="+name;
    if (p.driver == DatabaseKind::Db2)
      return "SELECT SCHEMANAME, OWNER, OWNERTYPE, CREATE_TIME, REMARKS FROM SYSCAT.SCHEMATA WHERE SCHEMANAME=" + name;
    if (isH2Family(p.driver) || p.driver==DatabaseKind::HsqlDb)
      return "SELECT SCHEMA_NAME, SCHEMA_OWNER, DEFAULT_CHARACTER_SET_NAME, DEFAULT_COLLATION_NAME "
             "FROM INFORMATION_SCHEMA.SCHEMATA WHERE SCHEMA_NAME=" + name;
    if (p.driver == DatabaseKind::Dameng)
      return "SELECT s.NAME AS schema_name,u.USERNAME AS owner,s.CRTDATE AS created "
             "FROM SYS.VSYSOBJECTS s LEFT JOIN SYS.ALL_USERS u ON u.USER_ID=s.PID "
             "WHERE s.TYPE$='SCH' AND s.NAME=" + name;
    if (quesail::usesSchemaAtConnection(p.driver))
      return "SELECT username, user_id, created FROM all_users WHERE username "
             "= " +
             name + ";";
  }
  if (p.driver == quesail::DatabaseKind::SQLite)
    return "SELECT sql FROM sqlite_schema WHERE name = " + literal(n.name) +
           ";";
  if (mysql(p))
    return "SHOW CREATE " +
           QString(isSourceRelation(n.kind)? "VIEW "
                   : n.kind == "function"  ? "FUNCTION "
                   : n.kind == "procedure" ? "PROCEDURE "
                   : n.kind == "trigger"   ? "TRIGGER "
                                           : "TABLE ") +
           qualified(p, n) + ";";
  if (p.driver == quesail::DatabaseKind::SQLServer) {
    if (n.kind == "table")
      return "SELECT c.name AS column_name, TYPE_NAME(c.user_type_id) AS "
             "data_type, c.max_length, c.is_nullable, d.definition AS "
             "default_value FROM sys.columns c LEFT JOIN "
             "sys.default_constraints d ON d.object_id=c.default_object_id "
             "WHERE c.object_id=OBJECT_ID(" +
             literal(qualified(p, n)) + ") ORDER BY c.column_id;";
    return "SELECT OBJECT_DEFINITION(OBJECT_ID(" + literal(qualified(p, n)) +
           ")) AS definition;";
  }
  if (p.driver == DatabaseKind::Dameng) {
    const auto owner = literal(n.schema), name = literal(n.object);
    if (n.kind == "view")
      return "SELECT text FROM all_views WHERE owner=" + owner + " AND view_name=" + name;
    if (n.kind == "function" || n.kind == "procedure")
      return "SELECT DBMS_METADATA.GET_DDL("+literal(n.kind.toUpper())+","+name+","+owner+") FROM dual";
    if (n.kind == "sequence")
      return "SELECT sequence_name, min_value, max_value, increment_by, cycle_flag, cache_size, last_number "
             "FROM all_sequences WHERE sequence_owner=" + owner + " AND sequence_name=" + name;
    return "SELECT t.column_name,t.data_type,t.nullable,t.data_default,c.COMMENT$ AS column_comment,"
           "a.comments AS table_comment FROM SYS.ALL_TAB_COLUMNS t "
           "LEFT JOIN SYS.VSYSCOLUMNCOMMENTS c ON c.SCHNAME=t.owner AND c.TVNAME=t.table_name AND c.COLNAME=t.column_name "
           "LEFT JOIN SYS.ALL_TAB_COMMENTS a ON a.owner=t.owner AND a.table_name=t.table_name WHERE t.owner=" +
           owner + " AND t.table_name=" + name + " ORDER BY t.column_id";
  }
  if (p.driver == DatabaseKind::YashanDb && (isSourceRelation(n.kind) || isRoutineObject(n.kind) || n.kind == "table" || n.kind == "index"))
    return "SELECT SYS.DBMS_METADATA.GET_DDL(" + literal(n.kind == "materializedView" ? "MATERIALIZED VIEW" : n.kind.toUpper()) +
        ", " + literal(n.kind == "index" ? n.name : n.object) + ", " + literal(n.schema) + ") AS definition FROM dual";
  if (quesail::usesOracleSql(p.driver))
    return "SELECT DBMS_METADATA.GET_DDL(" + literal(n.kind == "materializedView" ? "MATERIALIZED_VIEW" : n.kind.toUpper()) + ", " +
           literal(n.object) + ", " + literal(n.schema) +
           ") AS definition FROM dual";
  if (isRoutineObject(n.kind)) {
    if (!QRegularExpression("^[0-9]{1,10}$").match(n.key).hasMatch())
      throw std::runtime_error("无法定位例程，请从导航树刷新并重新选择");
    return "SELECT pg_get_functiondef(p.oid) AS definition FROM pg_proc p "
           "JOIN pg_namespace n ON n.oid=p.pronamespace WHERE p.oid=" + n.key +
           "::oid AND n.nspname=" + literal(n.schema) + " AND p.proname=" + literal(n.object) +
           postgresRoutineKindFilter(p.driver, n.kind == "procedure");
  }
  if (isSourceRelation(n.kind))
    return "SELECT pg_get_viewdef(" + literal(p.driver==DatabaseKind::IvorySql ? ivorySqlCatalogRelationName(n) : qualified(p,n)) +
           "::regclass, true) AS definition;";
  return "SELECT column_name, data_type, is_nullable, column_default FROM "
         "information_schema.columns WHERE table_schema = " +
         literal(n.schema) + " AND table_name = " + literal(n.object) +
         " ORDER BY ordinal_position;";
}
static CatalogResult loadBaseCatalog(Database &db, const ConnectionProfile &p,
                                      const CatalogNode &n, const Cancellation &cancel,
                                      std::optional<TableDefinition> &definition) {
  if (p.driver==DatabaseKind::ManticoreSearch) return loadManticoreCatalog(db,n,cancel);
  if(p.driver!=DatabaseKind::GBase8a && !usesJdbcCatalog(p.driver) && viewSqlKind(p.driver)!=p.driver && (n.kind=="views" || n.kind=="view" || n.kind=="columns")){auto sqlProfile=p;sqlProfile.driver=viewSqlKind(p.driver);return loadBaseCatalog(db,sqlProfile,n,cancel,definition);}
  if(p.driver==DatabaseKind::Doltgres && (n.kind=="functions" || n.kind=="procedures")) {
    CatalogResult out;const auto c=sqlLiteral(n.schema,p);
    const auto rows=db.execute("SELECT p.proname,p.oid::text,p.pronargs FROM pg_proc p JOIN pg_namespace s ON s.oid=p.pronamespace WHERE s.nspname="+c+" AND p.prokind="+QString(n.kind=="procedures"?"'p'":"'f'")+" ORDER BY p.proname,p.oid",{1000,4*1024*1024,32768},cancel);
    out.error=rows.error;out.cancelled=rows.cancelled;out.truncated=rows.truncated || rows.cellTruncated;
    if(!out.error.isEmpty() || out.cancelled || rows.cellTruncated || rows.rows.isEmpty())return out;
    QStringList ids;for(const auto& row:rows.rows){const auto id=row[1].toString();if(!QRegularExpression("^[1-9][0-9]{0,9}$").match(id).hasMatch())throw std::runtime_error("例程 OID 无效");ids<<id;}
    const auto args=db.execute("SELECT p.oid::text,COALESCE(p.proargmodes[p.i],'i'),format_type(t.oid,NULL) FROM (SELECT p.*,generate_series(1,COALESCE(array_length(p.proallargtypes,1),p.pronargs)) i FROM pg_proc p WHERE p.oid IN ("+ids.join(',')+")) p JOIN pg_type t ON t.oid=COALESCE(p.proallargtypes[p.i],p.proargtypes[p.i]) ORDER BY p.oid,p.i",{32768,4*1024*1024,32768},cancel);
    if(!args.error.isEmpty())throw std::runtime_error(args.error.toStdString());if(args.cancelled){out.cancelled=true;return out;}if(args.truncated || args.cellTruncated)throw std::runtime_error("例程参数目录超过完整读取上限");
    QMap<QString,QStringList> types;
    for(const auto& row:args.rows)if(row[1].toString()!="o" && row[1].toString()!="t")types[row[0].toString()]<<row[2].toString();
    for(const auto& row:rows.rows) {
        if(types[row[1].toString()].size()!=row[2].toInt())throw std::runtime_error("未能完整读取例程参数签名");
        auto item=child(n,n.kind=="procedures"?"procedure":"function",row[0].toString());item.key=row[1].toString();item.detail=types[item.key].join(", ");out.nodes<<item;
    }
    return out;
  }
  if (usesRenamedPostgresCatalog(p.driver) && (n.kind=="functions" || n.kind=="procedures")) {
    const bool procedure=n.kind=="procedures";
    const PostgresCatalogNames names(p.driver);
    const auto packageFilter=p.driver==DatabaseKind::Kingbase ?
      " AND NOT EXISTS(SELECT 1 FROM sys_catalog.sys_package k WHERE k.pkgnamespace=s.oid "
      "AND (p.oid=ANY(k.pkgspecfuncs) OR p.oid=ANY(k.pkgbodyfuncs)))" : "";
    const auto rows=db.executeBound("SELECT p.proname,p.oid::text,"+names.object("get_function_identity_arguments")+
      "(p.oid) FROM "+names.object("proc")+" p JOIN "+names.object("namespace")+" s ON s.oid=p.pronamespace "
      "WHERE s.nspname=? AND p.prokind=?"+packageFilter+" ORDER BY p.proname,p.oid",
      {n.schema,procedure?"p":"f"},{1000,4*1024*1024,32768},cancel);
    CatalogResult result;
    result.error=rows.error; result.cancelled=rows.cancelled; result.truncated=rows.truncated||rows.cellTruncated;
    for (const auto& row:rows.rows) {
      auto node=child(n,procedure?"procedure":"function",row.value(0).toString(),true,row.value(2).toString());
      node.key=row.value(1).toString();
      result.nodes<<node;
    }
    return result;
  }
  if (usesRenamedPostgresCatalog(p.driver) && n.kind=="parameters") {
    auto routine=n;
    routine.kind=n.tableProperties.value("routineKind").toString();
    if (routine.kind.isEmpty()) {
      const auto type=db.executeBound("SELECT prokind::text FROM "+PostgresCatalogNames(p.driver).object("proc")+" WHERE oid=CAST(? AS oid)",
                                      {n.key},{2,8192,1024},cancel);
      if (!type.error.isEmpty() || type.cancelled || type.rows.size()!=1)
        throw std::runtime_error("未能定位例程参数目录");
      routine.kind=type.rows.front().value(0).toString()=="p" ? "procedure" : "function";
    }
    SourceDefinition source;
    source.node=routine;
    readPostgresRoutineCall(db,p,source,cancel);
    CatalogResult result;
    result.nodes=source.parameters;
    return result;
  }
  if (usesGaussRoutines(p.driver) &&
      (n.kind=="functions" || n.kind=="procedures")) {
    // JDBC names alone lose overloaded routine identity. Preserve the exact OID.
    CatalogResult out;
    auto literal=sqlLiteral(n.schema,p);
    auto result=db.execute("SELECT p.proname,p.oid::text,pg_get_function_identity_arguments(p.oid) "
      "FROM pg_proc p JOIN pg_namespace s ON s.oid=p.pronamespace WHERE s.nspname="+
      literal+" AND p.prokind="+QString(n.kind=="procedures"?"'p'":"'f'")+
      (usesGaussCatalog(p.driver) ? " AND p.propackageid=0" : "")+" ORDER BY p.proname,p.oid",{1000,4*1024*1024,32768},cancel);
    out.error=result.error;out.cancelled=result.cancelled;out.truncated=result.truncated || result.cellTruncated;
    for(const auto& row:result.rows){auto routine=n;routine.kind=n.kind=="procedures"?"procedure":"function";
      routine.object=row[0].toString();routine.name=routine.object;
      routine.key=row[1].toString();routine.detail=row[2].toString();routine.expandable=true;out.nodes<<routine;}
    return out;
  }
  if((usesGaussRoutines(p.driver) || p.driver==DatabaseKind::Doltgres) && n.kind=="parameters") {
    if(!QRegularExpression("^[1-9][0-9]{0,9}$").match(n.key).hasMatch())throw std::runtime_error("例程 OID 无效");
    const bool dolt=p.driver==DatabaseKind::Doltgres;
    const auto argumentType=dolt?QString("t.oid"):QString("CASE WHEN p.proallargtypes IS NULL THEN p.proargtypes[p.i-1] ELSE p.proallargtypes[p.i] END");
    const auto r=db.execute("SELECT COALESCE(p.proargnames[p.i],'arg_'||p.i),"
        "CASE COALESCE(p.proargmodes[p.i],'i') WHEN 'o' THEN 'OUT' WHEN 'b' THEN 'INOUT' WHEN 'v' THEN 'VARIADIC' WHEN 't' THEN 'OUT' ELSE 'IN' END || ' ' || "
        "format_type("+argumentType+",NULL) "
        "FROM (SELECT p.*,generate_series(1,COALESCE(array_length(p.proallargtypes,1),p.pronargs)) i FROM pg_proc p WHERE p.oid="+n.key+") p"+
        (dolt?QString(" JOIN pg_type t ON t.oid=COALESCE(p.proallargtypes[p.i],p.proargtypes[p.i])"):QString{})+" ORDER BY p.i",{1000,4*1024*1024,32768},cancel);
    CatalogResult out;out.error=r.error;out.cancelled=r.cancelled;out.truncated=r.truncated||r.cellTruncated;
    for(const auto& row:r.rows)out.nodes<<child(n,"parameter",row.value(0).toString(),false,row.value(1).toString());
    return out;
  }
  if (hasSpecializedRoutineDesign(p.driver) && (isRoutineObject(n.kind) || n.kind=="functions" || n.kind=="procedures" || n.kind=="parameters"))
    return loadRoutineCatalog(db,p,n,cancel);
  if ((isRoutineObject(n.kind) || n.kind=="functions" || n.kind=="procedures" || n.kind=="parameters" ||
       (n.kind=="triggers" && supportsSourceDesign(p.driver,"trigger") &&
        (routineSqlKind(p.driver)==DatabaseKind::MySQL || p.driver==DatabaseKind::Dolt))) &&
      routineSqlKind(p.driver)!=p.driver && p.driver!=DatabaseKind::HighGo) {
    auto sqlProfile=p;sqlProfile.driver=routineSqlKind(p.driver);
    return loadBaseCatalog(db,sqlProfile,n,cancel,definition);
  }
  if(n.kind=="triggers" && p.driver==DatabaseKind::Teradata) return loadTeradataSources(db,n,cancel);
  if(n.kind=="triggers" && supportsCrossDatabaseTriggers(p.driver))return loadTriggerCatalog(db,p,n,cancel);
  if (p.driver == DatabaseKind::RabbitMq) return loadRabbitMqCatalog(db, n, cancel);
  if (isEtcd(p.driver)) return loadEtcdCatalog(db, p, n, cancel);
  if (p.driver == DatabaseKind::RocketMq) return loadRocketMqCatalog(db,n,cancel);
  if (p.driver == DatabaseKind::RisingWave) return loadRisingWaveCatalog(db,p,n,cancel);
  if (p.driver==DatabaseKind::Materialize) return loadMaterializeCatalog(db,p,n,cancel);
  if (p.driver == DatabaseKind::QuestDb) return loadQuestDbCatalog(db, p, n, cancel);
  if (p.driver == DatabaseKind::KwDb) return loadKwDbCatalog(db,p,n,cancel);
  if (nativeWireProfile(p.driver) && !usesPostgresCatalogDdl(p.driver) && !isMySqlFamily(p.driver) && !isAnalyticalMySql(p.driver)) {
    CatalogResult result;
    result.cancelled = cancel->load();
    if (!result.cancelled && n.kind == "connection")
      result.nodes << child(n,"nativeWireInfo","服务信息",false,db.serverVersion());
    return result;
  }
  if (p.driver==DatabaseKind::BigQuery && n.kind=="indexes") {
    CatalogResult result;
    try {
      for (const auto& index : readBigQueryIndexes(db,p,n,cancel)) {
        auto child=n;
        child.kind="index";
        child.name=index.name;
        child.detail=index.method;
        child.expandable=false;
        result.nodes<<std::move(child);
      }
    } catch (const std::exception& error) {
      result.error=QString::fromUtf8(error.what());
      result.cancelled=cancel->load();
    }
    return result;
  }
  if (p.driver == DatabaseKind::BigQuery || p.driver == DatabaseKind::NebulaGraph || p.driver == DatabaseKind::Nats || isHttpMetadataService(p.driver) || p.driver==DatabaseKind::Mqtt) return db.nativeCatalog(n,cancel);
  if (p.driver == DatabaseKind::Kafka) return loadKafkaCatalog(db,n,cancel);
  if (p.driver == DatabaseKind::Neo4j) return loadNeo4jCatalog(db,n,cancel);
  if (p.driver == DatabaseKind::IoTDb) return loadIoTDbCatalog(db,p,n,cancel);
  if (isCqlFamily(p.driver)) return loadCassandraCatalog(db,p.driver,n,cancel);
  if (p.driver==DatabaseKind::Kylin) return loadKylinCatalog(db,p,n,cancel);
  if (usesTranswarpWarehouse(p.driver)) return loadTranswarpCatalog(db,p,n,cancel);
  if (p.driver==DatabaseKind::Hive) return loadHiveObjectCatalog(db,p,n,cancel);
  if (usesSparkObjectDialect(p.driver)) {
    if (kyuubiSparkSession(db,p,cancel)) return loadSparkCatalog(db,p,n,cancel);
    if (n.tableProperties.value("kyuubiSparkCatalog").toBool()) {
      CatalogResult result;
      result.cancelled=cancel->load();
      if (!result.cancelled) result.error="Kyuubi 后端已变化，请刷新连接目录。";
      return result;
    }
  }
  if (p.driver==DatabaseKind::Impala) return loadImpalaCatalog(db,p,n,cancel);
  if (isHiveThrift(p.driver)) return loadHiveCatalog(db,p,n,cancel);
  if (p.driver == DatabaseKind::Ignite3) return loadIgniteCatalog(db,n,cancel);
  if (p.driver == DatabaseKind::Dremio) return loadDremioCatalog(db,n,cancel);
  if (p.driver == DatabaseKind::Tdengine) return loadTdengineCatalog(db,p,n,cancel);
  if (p.driver == DatabaseKind::ZooKeeper) return loadZooKeeperCatalog(db,p,n,cancel);
  if (p.driver==DatabaseKind::CnosDb) return loadCnosDbCatalog(db,p,n,cancel);
  if (isTrinoFamily(p.driver) || p.driver==DatabaseKind::Databend) return loadAnalyticalCatalog(db,p,n,cancel);
  if (isRedisFamily(p.driver)) {
    CatalogResult out;
    if (n.kind == "connection") return db.nativeCatalog(n, cancel);
    else if (n.kind == "redisKeys") {
      QueryLimits limits;
      limits.maxCellBytes = 1024;
      const auto keys = db.redisKeys(limits, cancel);
      out.error = keys.error;
      out.truncated = keys.truncated;
      out.cancelled = keys.cancelled;
      for (const auto& row : keys.rows) {
        const auto bytes = row.first().toByteArray();
        const auto decoded = QString::fromUtf8(bytes);
        const bool printable = decoded.toUtf8() == bytes && !decoded.trimmed().isEmpty() &&
          std::none_of(decoded.cbegin(), decoded.cend(), [](QChar ch) { return ch.category() == QChar::Other_Control; });
        auto node = child(n, "redisKey", printable ? decoded : quoteRedisArgument(bytes), false);
        node.key = QString::fromLatin1(bytes.toBase64());
        out.nodes << node;
      }
    }
    return out;
  }
  const bool distributedRoutine=isDistributedPostgres(p.driver) &&
      (isRoutineObject(n.kind) || n.kind=="functions" || n.kind=="procedures" || n.kind=="parameters");
  if (p.driver==DatabaseKind::GBase8a || (usesExtendedCatalog(p.driver) && !distributedRoutine) || isMongoFamily(p.driver) ||
      (usesGaussJdbc(p.driver) && n.kind == "constraints"))
    return loadExtendedCatalog(db,p,n,cancel);
  if (usesInformixObjectCatalog(p.driver) &&
      (n.kind=="tables" || n.kind=="views" || n.kind=="columns" || n.kind=="triggers" ||
       n.kind=="table" || n.kind=="view" ||
       (p.driver==DatabaseKind::GBase8s && (n.kind=="materializedViews" || n.kind=="materializedView")))) return loadInformixObjects(db,p,n,cancel);
  if (usesJdbcCatalog(p.driver) || (isManualJdbc(p.driver) && p.driver!=DatabaseKind::YashanDb) || p.driver==DatabaseKind::Access)
    return loadJdbcCatalog(db, p, n, cancel);
  CatalogResult out;
  auto literal = [&p](QString s) { return sqlLiteral(s, p); };
  auto folder = [&](QString kind, QString name) {
    out.nodes.push_back(child(n, kind, name));
  };
  auto query = [&](QString sql, QString kind, bool expandable = true) {
    QueryLimits limits;
    limits.maxRows = 1000;
    auto r = db.execute(sql, limits, cancel);
    out.truncated |= r.truncated;
    out.cancelled |= r.cancelled;
    if (!r.error.isEmpty())
      throw std::runtime_error(r.error.toStdString());
    const auto commentColumn = std::find_if(r.columns.cbegin(), r.columns.cend(), [](const auto &column) {
      return column.compare("quesail_comment", Qt::CaseInsensitive) == 0;
    });
    const auto commentIndex = int(commentColumn - r.columns.cbegin());
    for (const auto &row : r.rows) {
      auto node = child(n, kind, row[0].toString(), expandable,
                        row.size() > 1 ? row[1].toString() : QString{});
      if (row.size() > 2)
        node.key = row[2].toString();
      if (commentColumn != r.columns.cend())
        node.comment = row.value(commentIndex).toString();
      out.nodes.push_back(node);
    }
  };
  auto sch = literal(n.schema), obj = literal(n.object),
       database = literal(n.database);
  if (p.driver == DatabaseKind::TimescaleDb) {
    if (n.kind == "timescaleHypertables") {
      query(previewSql(p,n), "table");
      for (auto& node : out.nodes) node.tableProperties["timescaleHypertable"] = true;
      return out;
    }
    if (n.kind == "timescaleAggregates") {
      query("SELECT a.view_name, CASE WHEN a.materialized_only THEN '已物化' ELSE '实时' END, c.oid::text "
            "FROM timescaledb_information.continuous_aggregates a JOIN pg_catalog.pg_namespace s ON s.nspname=a.view_schema "
            "JOIN pg_catalog.pg_class c ON c.relnamespace=s.oid AND c.relname=a.view_name "
            "WHERE a.view_schema=" + sch + " ORDER BY a.view_name", "materializedView", false);
      for (auto& node : out.nodes) node.tableProperties["timescaleContinuous"] = true;
      return out;
    }
    if (n.kind == "timescaleHypertable") {
      folder("timescaleChunks", "分块");
      return out;
    }
    if (n.kind == "timescaleChunks") {
      const auto chunks = db.execute(previewSql(p,n), {5000,8*1024*1024,8192}, cancel);
      out.error=chunks.error;
      out.truncated=chunks.truncated || chunks.cellTruncated;
      out.cancelled=chunks.cancelled;
      for (const auto& row : chunks.rows) {
        auto node=child(n,"timescaleChunk",row.value(1).toString(),false);
        node.schema=row.value(0).toString();
        node.object=node.name;
        node.detail=row.value(3).toString()+" → "+row.value(4).toString();
        node.tableProperties["timescaleCompressed"]=QStringList{"1","true","t"}.contains(row.value(2).toString());
        out.nodes << std::move(node);
      }
      return out;
    }
    if (n.kind == "table" && n.tableProperties.value("timescaleHypertable").toBool())
      folder("timescaleChunks", "分块");

  }
  if (n.kind == "connection") {
    if (p.driver == quesail::DatabaseKind::SQLite) {
      auto node = child(n, "database", "main");
      node.schema = "main";
      out.nodes << node;
    } else if (mysql(p))
      query("SELECT schema_name FROM information_schema.schemata ORDER BY "
            "schema_name",
            "database");
    else if (p.driver==DatabaseKind::HighGo || p.driver==DatabaseKind::CustomPostgres || usesGaussWireCatalog(p.driver) ||
             usesPostgresCoordinator(p.driver) || p.driver==DatabaseKind::Doltgres)
      query("SELECT datname, '' AS detail, oid::text FROM pg_catalog.pg_database WHERE datallowconn "
            "AND NOT datistemplate AND pg_catalog.has_database_privilege(datname,'CONNECT') ORDER BY datname", "database");
    else if (usesNativePostgres(p.driver))
      query("SELECT datname FROM pg_database WHERE datallowconn AND "
            "has_database_privilege(datname, 'CONNECT') ORDER BY datname",
            "database");
    else if (p.driver == quesail::DatabaseKind::SQLServer)
      query("SELECT name FROM sys.databases WHERE HAS_DBACCESS(name)=1 ORDER "
            "BY name",
            "database");
    else if (p.driver == DatabaseKind::Dameng) {
      query("SELECT NAME FROM SYS.VSYSOBJECTS WHERE TYPE$='SCH' ORDER BY NAME", "schema");
      for (auto& schema : out.nodes) schema.database.clear();
    } else if (p.driver == DatabaseKind::YashanDb) {
      query("SELECT username FROM SYS.ALL_USERS ORDER BY username", "schema");
      for (auto& schema : out.nodes) schema.database.clear();
    } else if (quesail::usesSchemaAtConnection(p.driver))
      query("SELECT username FROM all_users ORDER BY username", "schema");
  } else if (n.kind == "database") {
    if (mysql(p) || p.driver == quesail::DatabaseKind::SQLite) {
      folder("tables", "表");
      folder("views", "视图");
      if(p.driver==DatabaseKind::SQLite || supportsRoutineDesign(p.driver,"function"))folder("functions", "函数");
      if(p.driver==DatabaseKind::SQLite)folder("triggers","触发器");
      if (mysql(p)) {
        if (!isSystemCatalogNode(p.driver,n) &&
            (p.driver == DatabaseKind::PolarDbX || (usesStandardMySqlDialect(p.driver) && mysqlHeatWaveAvailable(db,cancel)) ||
             (p.driver == DatabaseKind::OceanBase && oceanBaseMySqlMaterializedViewsAvailable(db,cancel)) ||
             (p.driver == DatabaseKind::PolarDbMySql && polarDbMySqlMaterializedViewsAvailable(db,cancel)) ||
             (p.driver == DatabaseKind::GreatSql && greatSqlMaterializedViewsAvailable(db,cancel)) ||
             (p.driver == DatabaseKind::GoldenDb && goldenDbMaterializedViewsAvailable(db,cancel))))
          folder("materializedViews", "物化视图");
        if(supportsSourceDesign(p.driver,"procedure"))folder("procedures", "存储过程");
        if (supportsSourceDesign(p.driver,"trigger")) folder("triggers", "触发器");
      }
    } else if (p.driver==DatabaseKind::PolarDbPostgres)
      query("SELECT s.schema_name FROM information_schema.schemata s JOIN pg_catalog.pg_namespace n "
            "ON n.nspname=s.schema_name WHERE COALESCE(pg_catalog.to_jsonb(n)->>'nsppkgns','0')='0' "
            "ORDER BY s.schema_name","schema");
    else if (p.driver==DatabaseKind::OpenTenBase)
      query("SELECT s.schema_name FROM information_schema.schemata s JOIN pg_catalog.pg_namespace n "
            "ON n.nspname=s.schema_name WHERE NOT EXISTS(SELECT 1 FROM pg_catalog.pg_package k "
            "WHERE k.pkgcrrspndingns=n.oid) ORDER BY s.schema_name","schema");
    else if (usesNativePostgres(p.driver))
      query("SELECT schema_name FROM information_schema.schemata ORDER BY "
            "schema_name",
            "schema");
    else if (p.driver == quesail::DatabaseKind::SQLServer)
      query("SELECT name FROM sys.schemas ORDER BY name", "schema");
  } else if (n.kind == "schema") {
    if (p.driver == DatabaseKind::TimescaleDb && !isSystemCatalogNode(p.driver,n) &&
        !timescaleExtensionSchema(db,cancel,false).isEmpty()) {
      folder("timescaleHypertables", "超表");
      folder("timescaleAggregates", "连续聚合");
    }
    folder("tables", "表");
    folder("views", "视图");
    folder("functions", "函数");
    folder("procedures", "存储过程");
    if(supportsCrossDatabaseTriggers(p.driver))folder("triggers","触发器");
    if (p.driver == DatabaseKind::Dameng) folder("sequences", "序列");
    if (p.driver==DatabaseKind::SQLServer) folder("materializedViews","索引视图");
    else if (supportsSourceDesign(p.driver, "materializedView")) folder("materializedViews", "物化视图");
  } else if (n.kind == "table" || isSourceRelation(n.kind)) {
    folder("columns", "字段");
    if(n.kind=="view" && p.driver!=DatabaseKind::Cloudberry && supportsCrossDatabaseTriggers(p.driver))folder("triggers","触发器");
    if (n.kind == "table") {
      folder("indexes", "索引");
      if (p.driver != DatabaseKind::TdSql) folder("foreignKeys", "外键");
      if(supportsSourceDesign(p.driver,"trigger"))folder("triggers", "触发器");
      folder("checks", "检查");
    }
  } else if (n.kind=="triggers" && supportsSourceDesign(p.driver,"trigger")) {
    const auto result=db.execute("SELECT TRIGGER_NAME,EVENT_OBJECT_TABLE,ACTION_TIMING,EVENT_MANIPULATION "
        "FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA="+database+
        (n.object.isEmpty()?QString{}:" AND EVENT_OBJECT_TABLE="+obj)+
        " ORDER BY EVENT_OBJECT_TABLE,ACTION_TIMING,EVENT_MANIPULATION,TRIGGER_NAME",
        {1000,4*1024*1024,32768},cancel);
    if(!result.error.isEmpty())throw std::runtime_error(result.error.toStdString());
    out.truncated=result.truncated || result.cellTruncated;out.cancelled=result.cancelled;
    for(const auto& row:result.rows){auto trigger=child(n,"trigger",row[0].toString(),false,
        row[1].toString()+" · "+row[2].toString()+" "+row[3].toString());
        trigger.object=trigger.name;trigger.key=row[1].toString();out.nodes<<trigger;}
  } else if (QStringList{"indexes", "foreignKeys", "checks", "triggers"}
                 .contains(n.kind)) {
    if (!definition)
      definition = readTableDefinition(db, p, n, cancel);
    auto type = n.kind == "indexes"       ? TableObjectKind::Index
                : n.kind == "foreignKeys" ? TableObjectKind::ForeignKey
                : n.kind == "checks"      ? TableObjectKind::Check
                                          : TableObjectKind::Trigger;
    if (type == TableObjectKind::Index && !definition->primaryKeyName.isEmpty())
      out.nodes << child(n, "primaryKey", definition->primaryKeyName, false,
                         "PRIMARY KEY");
    for (const auto &o : definition->objects)
      if (o.kind == type) {
        auto detail = type == TableObjectKind::ForeignKey
                          ? formatIdentifierList(o.columns, p.driver) + " → " +
                                o.referenceSchema + "." + o.referenceTable
                      : !o.expression.isEmpty() ? o.expression
                                                : o.sql.left(200);
        out.nodes << child(n, tableObjectKindKey(type), o.name, false, detail);
      }
  } else if (n.kind == "function" || n.kind == "procedure") {
    if (p.driver != DatabaseKind::Dameng) {
      folder("parameters", "参数");
      if (mysql(p) && p.driver != DatabaseKind::TiDB)
        out.nodes.back().tableProperties["routineType"] = n.kind.toUpper();
    }
    auto note = child(n, "note", "局部变量需查看例程定义", false);
    note.detail = "数据库目录通常不记录例程内部局部变量。右键查看定义。";
    out.nodes << note;
  } else if (p.driver == quesail::DatabaseKind::SQLite) {
    if (n.kind == "tables")
      query("SELECT name FROM main.sqlite_schema WHERE type='table' "
            "AND name NOT LIKE 'sqlite_%' AND name <> 'harbor_meta' ORDER BY name", "table");
    else if (n.kind == "views") {
      const auto definitions = db.execute(
          "SELECT name,sql,rowid FROM main.sqlite_schema WHERE type='view' "
          "AND name NOT LIKE 'sqlite_%' ORDER BY name", {1000,16*1024*1024,256*1024},cancel);
      if (!definitions.error.isEmpty()) throw std::runtime_error(definitions.error.toStdString());
      out.cancelled = definitions.cancelled || cancel->load();
      out.truncated = definitions.truncated || definitions.cellTruncated;
      if (out.cancelled) return out;
      const auto version = db.execute("PRAGMA main.schema_version", {2,4096,256}, cancel);
      const auto verified = version.error.isEmpty() && !version.cancelled &&
          !version.truncated && version.rows.size() == 1 && !version.rows.front().value(0).isNull();
      for (const auto& row : definitions.rows) {
        auto view = child(n, "view", row.value(0).toString());
        view.schema = "main";
        if (verified && !definitions.cellTruncated && !row.value(1).toString().isEmpty()) {
          view.key = row.value(2).toString();
          view.tableProperties["sqliteViewDefinition"] = row.value(1);
          view.tableProperties["sqliteViewSchemaVersion"] = version.rows.front().value(0);
        }
        out.nodes << std::move(view);
      }
    }
    else if (n.kind == "columns")
      query("SELECT name, type || CASE WHEN pk THEN ' · PRIMARY KEY' ELSE '' "
            "END FROM pragma_table_xinfo(" +
                obj + ") ORDER BY cid",
            "column", false);
    else if (n.kind == "indexes")
      query("SELECT name, CASE WHEN [unique] THEN 'UNIQUE' ELSE '' END FROM "
            "pragma_index_list(" +
                obj + ")",
            "index", false);
    else if (n.kind == "functions") {
      const auto rows=db.execute("SELECT name,narg,builtin,type,enc,flags FROM pragma_function_list ORDER BY name,narg,builtin DESC,type,enc",{4096,8*1024*1024,8192},cancel);
      if(!rows.error.isEmpty())throw std::runtime_error(rows.error.toStdString());
      out.cancelled=rows.cancelled;out.truncated=rows.truncated || rows.cellTruncated;
      for(const auto& row:rows.rows) {
        auto entry=child(n,"builtin",row[0].toString(),false,"args="+row[1].toString()+" · "+row[3].toString());
        entry.object=entry.name;entry.key=row[1].toString()+":"+row[2].toString()+":"+row[3].toString()+":"+row[4].toString();
        entry.tableProperties={{"argumentCount",row[1]},{"builtin",row[2]},{"functionType",row[3]},{"encoding",row[4]},{"flags",row[5]}};out.nodes<<entry;
      }
    }
  } else if (mysql(p)) {
    auto filter = " WHERE table_schema = " + database;
    if (n.kind == "tables") {
      if (p.driver == DatabaseKind::PolarDbXStandard) filter += " AND COALESCE(engine, '') <> 'Sequence'";
      if (p.driver == DatabaseKind::GreatSql && greatSqlMaterializedViewsAvailable(db,cancel))
        filter += " AND NOT EXISTS (SELECT 1 FROM information_schema.MATERIALIZED_VIEWS mv WHERE mv.VIEW_SCHEMA=" +
                  database + " AND BINARY mv.VIEW_NAME=BINARY information_schema.tables.table_name)";
      if (p.driver == DatabaseKind::GoldenDb && goldenDbMaterializedViewsAvailable(db,cancel))
        filter += " AND NOT EXISTS (SELECT 1 FROM all_mviews mv WHERE mv.owner=" +
                  database + " AND BINARY mv.mview_name=BINARY information_schema.tables.table_name)";
      // Compatible servers differ in which statistics columns they expose.
      const auto rows = db.execute("SELECT * FROM information_schema.tables" + filter +
          " AND table_type = 'BASE TABLE' ORDER BY table_name", {1000, 8 * 1024 * 1024, 4096}, cancel);
      out.truncated = rows.truncated || rows.cellTruncated;
      out.cancelled = rows.cancelled;
      if (!rows.error.isEmpty()) throw std::runtime_error(rows.error.toStdString());
      auto columns = rows.columns;
      for (auto& column : columns) column = column.toUpper();
      const auto name = columns.indexOf("TABLE_NAME");
      if (name < 0 && !rows.rows.isEmpty()) throw std::runtime_error("目录结果缺少表名");
      QVector<QPair<int, QString>> fields;
      for (const auto& field : catalogTableFields()) {
        const auto index = columns.indexOf(field.key);
        if (index >= 0) fields.append(qMakePair(int(index), QString::fromLatin1(field.key)));
      }
      QSet<QString> materialized;
      if (p.driver == DatabaseKind::PolarDbX) {
        const auto relations = readPolarDbXRelations(db,n.database,cancel);
        if (relations.cancelled || cancel->load()) { out.cancelled=true; return out; }
        if (!relations.error.isEmpty()) { out.error=relations.error; return out; }
        out.truncated |= relations.truncated || relations.cellTruncated;
        for (const auto& item : relations.rows)
          if (item.value(1).toString()=="materializedView") materialized.insert(item.value(0).toString());
      }
      const auto containers = p.driver==DatabaseKind::OceanBase
          ? oceanBaseMaterializedContainers(db, n.database, cancel) : QHash<QString, QString>{};
      for (const auto& row : rows.rows) {
        if (materialized.contains(row.value(name).toString())) continue;
        auto table = child(n, "table", row.value(name).toString(), true, "BASE TABLE");
        for (const auto& field : fields) {
          const auto value = row.value(field.first);
          if (value.isValid() && !value.isNull()) table.tableProperties.insert(field.second, value);
        }
        if (containers.contains(table.name)) table.tableProperties["oceanbaseContainerView"] = containers.value(table.name);
        out.nodes.push_back(std::move(table));
      }
    } else if (p.driver == DatabaseKind::PolarDbX &&
               (n.kind == "views" || n.kind == "materializedViews")) {
      const auto relations = readPolarDbXRelations(db,n.database,cancel);
      out.error = relations.error;
      out.cancelled = relations.cancelled || cancel->load();
      out.truncated = relations.truncated || relations.cellTruncated;
      const auto kind = n.kind == "views" ? "view" : "materializedView";
      if (!out.cancelled && out.error.isEmpty())
        for (const auto& row : relations.rows)
          if (row.value(1).toString()==kind) out.nodes << child(n,kind,row.value(0).toString());
    } else if (p.driver == DatabaseKind::GoldenDb && n.kind == "materializedViews") {
      query("SELECT mview_name FROM all_mviews WHERE owner=" + database + " ORDER BY mview_name",
            "materializedView");
    } else if (p.driver == DatabaseKind::GoldenDb && n.kind == "views" &&
               goldenDbMaterializedViewsAvailable(db,cancel)) {
      query("SELECT v.table_name FROM information_schema.views v WHERE v.table_schema=" +
            database + " AND NOT EXISTS (SELECT 1 FROM all_mviews mv WHERE mv.owner=" + database +
            " AND BINARY mv.mview_name=BINARY v.table_name) ORDER BY v.table_name","view");
    } else if (p.driver == DatabaseKind::GreatSql && n.kind == "materializedViews") {
      query("SELECT VIEW_NAME, CASE FLUSH_MODE WHEN 1 THEN 'FAST' ELSE 'COMPLETE' END "
            "FROM information_schema.MATERIALIZED_VIEWS WHERE VIEW_SCHEMA=" + database +
            " ORDER BY VIEW_NAME", "materializedView");
    } else if (p.driver == DatabaseKind::OceanBase && n.kind == "materializedViews") {
      query("SELECT MVIEW_NAME, REFRESH_MODE FROM oceanbase.DBA_MVIEWS WHERE OWNER=" +
            database + " ORDER BY MVIEW_NAME","materializedView");
    } else if ((n.kind == "views" || n.kind == "materializedViews") && !isSystemCatalogNode(p.driver,n) &&
               ((usesStandardMySqlDialect(p.driver) && mysqlHeatWaveAvailable(db,cancel)) ||
                (p.driver == DatabaseKind::PolarDbMySql && polarDbMySqlMaterializedViewsAvailable(db,cancel)))) {
      // Materialized views can appear as ordinary VIEW rows in INFORMATION_SCHEMA.
      // PolarDB exposes a named catalog when the account has access to it.
      QSet<QString> knownMaterialized;
      bool listedMaterialized = false;
      if (p.driver == DatabaseKind::PolarDbMySql) {
        QueryResult names;
        try {
          names = db.executeBound(
              "SELECT TABLE_NAME,REFRESH_STRATEGY,ID FROM mysql.view_materialized_info "
              "WHERE BINARY TABLE_SCHEMA=? AND IS_DROPPED=0 ORDER BY TABLE_NAME",
              {n.database}, {1000,1024 * 1024,1024}, cancel);
        } catch (const std::exception& error) {
          names.error = QString::fromUtf8(error.what());
        }
        if (names.cancelled || cancel->load()) { out.cancelled = true; return out; }
        if (names.error.isEmpty()) {
          listedMaterialized = !names.truncated && !names.cellTruncated;
          for (const auto& row : names.rows) {
            const auto name = row.value(0).toString();
            if (name.isEmpty()) continue;
            knownMaterialized.insert(name);
            if (n.kind == "materializedViews") {
              auto view = child(n,"materializedView",name,true,row.value(1).toString());
              view.key = row.value(2).toString();
              out.nodes.push_back(std::move(view));
            }
          }
          if (n.kind == "materializedViews") { out.truncated = !listedMaterialized; return out; }
        }
      }
      const auto views = db.execute("SELECT table_name FROM information_schema.views" + filter + " ORDER BY table_name",
                                    {1000,1024 * 1024,1024},cancel);
      if (!views.error.isEmpty()) throw std::runtime_error(views.error.toStdString());
      out.truncated = views.truncated || views.cellTruncated;
      const bool materialized = n.kind == "materializedViews";
      for (const auto& row : views.rows) {
        if (cancel->load()) break;
        auto view = child(n,"view",row.value(0).toString(),true,"VIEW");
        const auto storage = listedMaterialized ? std::optional<bool>{knownMaterialized.contains(view.object)}
                                               : mysqlViewMaterialization(db,p,view,cancel);
        if (!storage.has_value()) out.truncated |= materialized;
        if (storage.value_or(false)) {
          view.kind = "materializedView";
          view.detail = usesStandardMySqlDialect(p.driver) ? "HeatWave" : "PolarDB";
        }
        if (materialized == (view.kind == "materializedView")) out.nodes.push_back(std::move(view));
      }
      out.cancelled = cancel->load() || views.cancelled;
    } else if (n.kind == "views")
      query("SELECT table_name, table_type FROM information_schema.tables" +
                filter + " AND table_type = 'VIEW' ORDER BY table_name", "view");
    else if (n.kind == "columns")
      query("SELECT column_name, CONCAT(column_type, ' ', is_nullable, ' ', "
            "column_key), NULL, column_comment AS quesail_comment FROM information_schema.columns" +
                filter + " AND table_name = " + obj +
                " ORDER BY ordinal_position",
            "column", false);
    else if (n.kind == "indexes")
      query("SELECT DISTINCT index_name, CASE WHEN non_unique=0 THEN 'UNIQUE' "
            "ELSE '' END, NULL, index_comment AS quesail_comment FROM information_schema.statistics" +
                filter + " AND table_name = " + obj + " ORDER BY index_name",
            "index", false);
    else if (n.kind == "functions" || n.kind == "procedures")
      query("SELECT routine_name, data_type, NULL, routine_comment AS quesail_comment FROM information_schema.routines "
            "WHERE routine_schema = " +
                database + " AND routine_type = " +
                (n.kind == "functions" && p.driver == DatabaseKind::YashanDb ? QString("'UDF'")
                    : literal(n.kind == "functions" ? "FUNCTION" : "PROCEDURE")) +
                " ORDER BY routine_name",
            n.kind == "functions" ? "function" : "procedure");
    else if (n.kind == "parameters") {
      const auto type = n.tableProperties.value("routineType").toString();
      const bool maria = p.driver == DatabaseKind::MariaDB;
      const auto routineType = (p.driver != DatabaseKind::TiDB) && (type == "FUNCTION" || type == "PROCEDURE")
        ? " AND routine_type = " + literal(type) : QString{};
      const auto version = maria ? mariaDbVersionNumbers(db.serverVersion()) : std::nullopt;
      const bool defaultCatalog = version && *version >= std::make_pair(12,2);
      query("SELECT COALESCE(parameter_name,'RETURN'), "
            "CONCAT(COALESCE(parameter_mode,'RETURN'), ' ', dtd_identifier)" +
                QString(defaultCatalog ? ", PARAMETER_DEFAULT IS NOT NULL" : "") +
                " FROM information_schema.parameters WHERE specific_schema = " +
                database + " AND specific_name = " + obj + routineType +
                " ORDER BY ordinal_position",
            "parameter", false);
      if (defaultCatalog) {
        for (auto& parameter : out.nodes) {
          parameter.tableProperties["defaulted"] = parameter.key == "1";
          parameter.key.clear();
        }
      }
    }
  } else if (usesNativePostgres(p.driver)) {
    if (usesGaussWireCatalog(p.driver) && n.kind=="materializedViews") {
      query("SELECT c.relname,CASE WHEN m.ivm THEN '增量刷新' ELSE '全量刷新' END,c.oid::text,"
            "obj_description(c.oid,'pg_class') AS quesail_comment FROM pg_catalog.gs_matview m "
            "JOIN pg_catalog.pg_class c ON c.oid=m.matviewid JOIN pg_catalog.pg_namespace s ON s.oid=c.relnamespace "
            "WHERE s.nspname="+sch+" AND c.relkind='m' ORDER BY c.relname", "materializedView");
      for (auto& view:out.nodes) view.tableProperties["incremental"]=view.detail=="增量刷新";
    } else if (p.driver==DatabaseKind::Cloudberry && n.kind=="materializedViews") {
      query("SELECT c.relname,CASE WHEN COALESCE((pg_catalog.to_jsonb(c)->>'relisivm')::bool,false) "
            "THEN '增量刷新' WHEN c.relispopulated THEN '已填充' ELSE '未填充' END,c.oid::text,"
            "pg_catalog.obj_description(c.oid,'pg_class') AS quesail_comment "
            "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
            "WHERE n.nspname="+sch+" AND c.relkind='m' "
            "AND NOT COALESCE((pg_catalog.to_jsonb(c)->>'relisdynamic')::bool,false) ORDER BY c.relname",
            "materializedView");
    } else if (n.kind == "materializedViews")
      query("SELECT matviewname, CASE WHEN ispopulated THEN '已填充' ELSE '未填充' END, c.oid::text, "
            "obj_description(c.oid, 'pg_class') AS quesail_comment FROM pg_matviews v "
            "JOIN pg_namespace s ON s.nspname=v.schemaname "
            "JOIN pg_class c ON c.relnamespace=s.oid AND c.relname=v.matviewname "
            "WHERE v.schemaname=" + sch + " ORDER BY matviewname", "materializedView");
    else if (n.kind == "tables" || n.kind == "views") {
      const bool extension=p.driver==DatabaseKind::TimescaleDb &&
                           !timescaleExtensionSchema(db,cancel,false).isEmpty();
      const auto hypertable = extension && n.kind=="tables"
            ? "EXISTS (SELECT 1 FROM timescaledb_information.hypertables h WHERE h.hypertable_schema=t.table_schema "
              "AND h.hypertable_name=t.table_name)::int" : "NULL";
      const auto excludeAggregates = extension && n.kind=="views"
            ? " AND NOT EXISTS (SELECT 1 FROM timescaledb_information.continuous_aggregates a "
              "WHERE a.view_schema=t.table_schema AND a.view_name=t.table_name)" : "";
      // HighGo's information_schema.tables can return one row per column comment.
      const QString select = p.driver == DatabaseKind::HighGo ? "SELECT DISTINCT " : "SELECT ";
      query(select + "t.table_name, t.table_type, " + hypertable + ", obj_description(c.oid, 'pg_class') AS quesail_comment "
            "FROM information_schema.tables t "
            "JOIN pg_namespace s ON s.nspname=t.table_schema "
            "JOIN pg_class c ON c.relnamespace=s.oid AND c.relname=t.table_name "
            "WHERE t.table_schema = " +
                sch + " AND table_type = " +
                literal(n.kind == "tables" ? "BASE TABLE" : "VIEW") + excludeAggregates +
                " ORDER BY table_name",
            n.kind == "tables" ? "table" : "view");
      if (extension && n.kind=="tables") for (auto& table:out.nodes) {
        if (table.key=="1") table.tableProperties["timescaleHypertable"]=true;
        table.key.clear();
      }
    } else if (n.kind == "columns")
      query("SELECT a.attname, format_type(a.atttypid,a.atttypmod) || "
            "CASE WHEN a.attnotnull THEN ' · NOT NULL' ELSE '' END, NULL, "
            "col_description(c.oid,a.attnum) AS quesail_comment FROM pg_attribute a JOIN pg_class c ON c.oid=a.attrelid "
            "JOIN pg_namespace n ON n.oid=c.relnamespace WHERE n.nspname=" +
                sch + " AND c.relname=" + obj +
                " AND a.attnum>0 AND NOT a.attisdropped ORDER BY a.attnum", "column", false);
    else if (n.kind == "indexes")
      query("SELECT indexname, indexdef FROM pg_indexes WHERE schemaname = " +
                sch + " AND tablename = " + obj + " ORDER BY indexname",
            "index", false);
    else if (n.kind == "functions" || n.kind == "procedures")
      query("SELECT p.proname, pg_get_function_identity_arguments(p.oid), "
            "p.oid::text, obj_description(p.oid, 'pg_proc') AS quesail_comment FROM pg_proc p JOIN pg_namespace s ON "
            "s.oid=p.pronamespace WHERE s.nspname=" +
                sch + postgresRoutineKindFilter(p.driver, n.kind == "procedures") +
                " ORDER BY p.proname,p.oid",
            n.kind == "functions" ? "function" : "procedure");
    else if (n.kind == "parameters") {
      if (!QRegularExpression("^[0-9]+$").match(n.key).hasMatch())
        throw std::runtime_error("例程 OID 无效");
      query(
          "SELECT COALESCE(p.proargnames[a.ordinality],'arg_'||a.ordinality), "
          "CASE COALESCE(p.proargmodes[a.ordinality],'i') WHEN 'o' THEN 'OUT' "
          "WHEN 'b' THEN 'INOUT' WHEN 'v' THEN 'VARIADIC' WHEN 't' THEN 'OUT' "
          "ELSE 'IN' END || ' ' || format_type(a.type,NULL) FROM pg_proc p "
          "CROSS JOIN LATERAL "
          "unnest(COALESCE(p.proallargtypes,p.proargtypes::oid[])) WITH "
          "ORDINALITY AS a(type,ordinality) WHERE p.oid=" +
              n.key + " ORDER BY a.ordinality",
          "parameter", false);
    }
  } else if (p.driver == quesail::DatabaseKind::SQLServer) {
    const QString objectComment =
        "SELECT o.name, o.type_desc, NULL, CONVERT(nvarchar(4000), ep.value) AS quesail_comment "
        "FROM sys.objects o LEFT JOIN sys.extended_properties ep ON "
        "ep.class=1 AND ep.major_id=o.object_id AND ep.minor_id=0 AND ep.name=N'MS_Description' "
        "WHERE o.schema_id=SCHEMA_ID(";
    if (n.kind == "views" || n.kind=="materializedViews") {
      query("SELECT v.name, CASE WHEN i.index_id IS NOT NULL THEN N'索引视图' "
            "WHEN m.is_schema_bound=1 THEN N'架构绑定视图' ELSE v.type_desc END, "
            "v.object_id, CONVERT(nvarchar(4000),ep.value) AS quesail_comment "
            "FROM sys.views v LEFT JOIN sys.sql_modules m ON m.object_id=v.object_id "
            "LEFT JOIN sys.indexes i ON i.object_id=v.object_id AND i.index_id=1 "
            "LEFT JOIN sys.extended_properties ep ON ep.class=1 AND ep.major_id=v.object_id "
            "AND ep.minor_id=0 AND ep.name=N'MS_Description' WHERE v.schema_id=SCHEMA_ID(" +
            sch + ") AND i.index_id IS " + QString(n.kind=="materializedViews" ? "NOT NULL" : "NULL") +
            " ORDER BY v.name", "view");
      for (auto& view : out.nodes) {
        view.tableProperties["sqlServerIndexed"] = view.detail == "索引视图";
        view.tableProperties["sqlServerSchemaBound"] = view.detail == "架构绑定视图" || view.detail == "索引视图";
      }
    } else if (n.kind == "tables")
      query(
          objectComment +
              sch + ") AND o.type='U' ORDER BY o.name", "table");
    else if (n.kind == "columns")
      query("SELECT c.name, TYPE_NAME(c.user_type_id), NULL, CONVERT(nvarchar(4000), ep.value) AS quesail_comment "
            "FROM sys.columns c LEFT JOIN sys.extended_properties ep ON "
            "ep.class=1 AND ep.major_id=c.object_id AND ep.minor_id=c.column_id AND ep.name=N'MS_Description' "
            "WHERE c.object_id=OBJECT_ID(" +
                literal(qualified(p, n)) + ") ORDER BY c.column_id",
            "column", false);
    else if (n.kind == "indexes")
      query("SELECT name, type_desc FROM sys.indexes WHERE name IS NOT NULL "
            "AND object_id=OBJECT_ID(" +
                literal(qualified(p, n)) + ") ORDER BY name",
            "index", false);
    else if (n.kind == "functions" || n.kind == "procedures")
      query(
          objectComment +
              sch + ") AND o.type IN " +
              QString(n.kind == "functions" ? "('FN','IF','TF','FS','FT')"
                                            : "('P','PC')") +
              " ORDER BY o.name",
          n.kind == "functions" ? "function" : "procedure");
    else if (n.kind == "parameters")
      query("SELECT name, TYPE_NAME(user_type_id) FROM sys.parameters WHERE "
            "object_id=OBJECT_ID(" +
                literal(qualified(p, n)) +
                ") AND parameter_id>0 ORDER BY parameter_id",
            "parameter", false);
  } else if (quesail::usesSchemaAtConnection(p.driver)) {
    if (p.driver == DatabaseKind::Dameng && n.kind == "sequences")
      query("SELECT sequence_name FROM all_sequences WHERE sequence_owner=" + sch + " ORDER BY sequence_name",
            "sequence", false);
    else if (n.kind == "materializedViews" && p.driver == DatabaseKind::Dameng)
      query("SELECT object_name,status,object_id FROM sys.all_objects WHERE owner=" + sch +
            " AND object_type='MATERIALIZED VIEW' ORDER BY object_name", "materializedView");
    else if (n.kind == "materializedViews" && (p.driver == DatabaseKind::OceanBaseOracle || p.driver == DatabaseKind::YashanDb))
      query("SELECT object_name,status,object_id FROM sys.all_objects WHERE owner=" + sch +
            " AND object_type='MATERIALIZED VIEW' AND subobject_name IS NULL ORDER BY object_name",
            "materializedView");
    else if (n.kind == "materializedViews" && p.driver == DatabaseKind::Oracle)
      query("SELECT m.mview_name,m.staleness,o.object_id,cm.comments AS quesail_comment FROM all_mviews m "
            "LEFT JOIN all_objects o ON o.owner=m.owner AND o.object_name=m.mview_name "
            "AND o.object_type='MATERIALIZED VIEW' AND o.subobject_name IS NULL "
            "LEFT JOIN all_mview_comments cm ON cm.owner=m.owner AND cm.mview_name=m.mview_name "
            "WHERE m.owner=" + sch + " ORDER BY m.mview_name", "materializedView");
    else if (n.kind == "materializedViews")
      query("SELECT m.mview_name, m.staleness, NULL, cm.comments AS quesail_comment FROM all_mviews m "
            "LEFT JOIN all_mview_comments cm ON cm.owner=m.owner AND cm.mview_name=m.mview_name "
            "WHERE m.owner=" + sch + " ORDER BY m.mview_name", "materializedView");
    else if (n.kind == "tables" || n.kind == "views")
      query("SELECT o.object_name, o.object_type, " +
            QString(p.driver == DatabaseKind::OceanBaseOracle && n.kind == "views" ? "o.object_id" : "NULL") +
            ", cm.comments AS quesail_comment FROM all_objects o "
            "LEFT JOIN all_tab_comments cm ON cm.owner=o.owner AND cm.table_name=o.object_name "
            "WHERE o.owner=" + sch + " AND o.object_type=" +
                literal(n.kind == "tables" ? "TABLE" : "VIEW") +
                (p.driver == DatabaseKind::YashanDb ? " AND o.subobject_name IS NULL" : "") +
                (n.kind != "tables" ? "" : p.driver == DatabaseKind::Dameng ?
                    " AND SUBSTR(o.object_name,1,6) NOT IN ('MTAB$_','MLOG$_')" :
                    p.driver == DatabaseKind::OceanBaseOracle || p.driver == DatabaseKind::YashanDb ?
                    " AND NOT EXISTS (SELECT 1 FROM sys.all_objects m WHERE m.owner=o.owner AND m.object_name=o.object_name AND m.object_type='MATERIALIZED VIEW')" :
                    supportsSourceDesign(p.driver,"materializedView") ?
                    " AND NOT EXISTS (SELECT 1 FROM all_mviews m WHERE m.owner=o.owner AND m.mview_name=o.object_name)" : "") +
                " ORDER BY object_name",
            n.kind == "tables" ? "table" : "view");
    else if (n.kind == "columns" && p.driver == DatabaseKind::Dameng)
      query("SELECT c.column_name,c.data_type,NULL,cm.COMMENT$ AS quesail_comment FROM SYS.ALL_TAB_COLUMNS c "
            "LEFT JOIN SYS.VSYSCOLUMNCOMMENTS cm ON cm.SCHNAME=c.owner AND cm.TVNAME=c.table_name "
            "AND cm.COLNAME=c.column_name WHERE c.owner=" + sch +
            " AND c.table_name=" + obj + " ORDER BY c.column_id", "column", false);
    else if (n.kind == "columns")
      query("SELECT c.column_name, c.data_type, NULL, cm.comments AS quesail_comment FROM all_tab_columns c "
            "LEFT JOIN all_col_comments cm ON cm.owner=c.owner AND cm.table_name=c.table_name "
            "AND cm.column_name=c.column_name WHERE c.owner=" +
                sch + " AND c.table_name=" + obj + " ORDER BY c.column_id",
            "column", false);
    else if (n.kind == "indexes")
      query(
          "SELECT index_name, uniqueness FROM all_indexes WHERE table_owner=" +
              sch + " AND table_name=" + obj + " ORDER BY index_name",
          "index", false);
    else if ((n.kind == "functions" || n.kind == "procedures") && p.driver == DatabaseKind::YashanDb)
      query("SELECT object_name,status,object_id FROM SYS.ALL_OBJECTS WHERE owner=" + sch +
            " AND subobject_name IS NULL AND object_type IN " +
            (n.kind == "functions" ? "('FUNCTION','UDF')" : "('PROCEDURE')") + " ORDER BY object_name",
            n.kind == "functions" ? "function" : "procedure");
    else if (n.kind == "functions" || n.kind == "procedures")
      query("SELECT object_name, object_type FROM all_objects WHERE owner=" +
                sch + " AND object_type=" +
                (n.kind == "functions" && p.driver == DatabaseKind::YashanDb ? QString("'UDF'")
                    : literal(n.kind == "functions" ? "FUNCTION" : "PROCEDURE")) +
                " ORDER BY object_name",
            n.kind == "functions" ? "function" : "procedure");
    else if (n.kind == "parameters") {
      query("SELECT NVL(argument_name,'RETURN'), in_out || ' ' || CASE WHEN "
            "type_owner IS NULL THEN data_type ELSE '\"' || "
            "REPLACE(type_owner,'\"','\"\"') || '\".\"' || "
            "REPLACE(type_name,'\"','\"\"') || '\"' || CASE WHEN type_subname "
            "IS NULL THEN '' ELSE '.\"' || REPLACE(type_subname,'\"','\"\"') "
            "|| '\"' END END" + QString(usesOracleSql(p.driver) || usesSchemaOnlyJdbc(p.driver) ? ", defaulted" : "") +
                " FROM all_arguments WHERE owner=" +
                sch + " AND object_name=" + obj +
                " AND package_name IS NULL AND data_level=0 ORDER BY sequence",
            "parameter", false);
      if (usesOracleSql(p.driver) || usesSchemaOnlyJdbc(p.driver))
        for (auto& parameter : out.nodes) {
          parameter.tableProperties["defaulted"] = parameter.key == "Y";
          parameter.key.clear();
        }
    }
  }
  return out;
}
static CatalogResult loadCatalogNodes(Database& db, const ConnectionProfile& p,
                                      const CatalogNode& n, const Cancellation& cancel,
                                      std::optional<TableDefinition>& definition, bool includeColumnKeys = true) {
  if(isPackageMember(n) || (n.kind=="parameters" && n.tableProperties.contains("packageName")))return loadPackageMembers(db,p,n,cancel);
  if (n.kind == "packages" || isPackageObject(n.kind)) {
    auto result=loadPackageCatalog(db,p,n,cancel);
    if(n.kind=="package" && supportsPackageMembers(p.driver) && result.error.isEmpty()){
      const auto members = loadPackageMembers(db, p, n, cancel);
      result.nodes += members.nodes;
      result.cancelled |= members.cancelled;
      result.truncated |= members.truncated;
      if (p.driver != DatabaseKind::MariaDB)
        result.error = members.error;
      else
        result.truncated |= !members.error.isEmpty();
    }
    return result;
  }
  if (n.kind == "sequences") return loadSequenceCatalog(db,p,n,cancel);
  if (n.kind == "sequence") return {};
  if (n.kind == "tablespaces") {
    auto scoped=p;
    if (p.driver == DatabaseKind::GBase8a) {
      if (n.database.isEmpty()) {
        auto root = n;
        root.kind = "connection";
        auto result = loadBaseCatalog(db, p, root, cancel, definition);
        QVector<CatalogNode> scopes;
        for (const auto& database : result.nodes)
          if (database.kind == "database" && !isSystemCatalogNode(p.driver, database))
            scopes << child(database, "tablespaces", database.name);
        result.nodes = std::move(scopes);
        return result;
      }
      scoped.database=n.database;
    }
    return loadTablespaces(db,scoped,cancel);
  }
  if (n.kind == "tablespace") return {};
  CatalogResult result;
  if(usesTranswarpWarehouse(p.driver) && n.kind=="connection") {
    const auto databases=db.execute("SELECT database_name FROM system.databases_v ORDER BY database_name",{1000,1024*1024,8192},cancel);
    result.error=databases.error;result.cancelled=databases.cancelled;result.truncated=databases.truncated||databases.cellTruncated;
    for(const auto &row:databases.rows){auto namespaceNode=child(n,"schema",row.value(0).toString());namespaceNode.schema=namespaceNode.database=namespaceNode.name;result.nodes<<namespaceNode;}
  } else result=loadBaseCatalog(db,p,n,cancel,definition);
  if (cancel->load() || result.cancelled || !result.error.isEmpty()) return result;
  bool packageFolder=packageFolderParent(p,n);
  if(packageFolder && p.driver==DatabaseKind::PolarDbPostgres) {
    const auto available=db.execute("SELECT CASE WHEN to_regclass('all_source') IS NOT NULL THEN 1 ELSE 0 END",{1,8192,1024},cancel);
    packageFolder=available.error.isEmpty() && !available.cancelled && available.rows.size()==1 && available.rows[0].value(0).toInt()==1;
  } else if(packageFolder && p.driver==DatabaseKind::HighGo) {
    packageFolder=highGoPackageCatalog(db,cancel).has_value();
  } else if(packageFolder && p.driver==DatabaseKind::IvorySql) {
    packageFolder=ivorySqlPackageMode(db,cancel);
  } else if(packageFolder && p.driver==DatabaseKind::MogDb) {
    packageFolder=mogDbPackageMode(db,cancel);
  } else if(packageFolder && p.driver==DatabaseKind::OpenTenBase) {
    const auto mode=db.execute("SHOW sql_mode",{1,8192,1024},cancel);
    packageFolder=mode.error.isEmpty() && !mode.cancelled &&
      mode.rows.value(0).value(0).toString().compare("opentenbase_ora",Qt::CaseInsensitive)==0;
  } else if(packageFolder && p.driver==DatabaseKind::GoldenDb) {
    try {
      const auto available=db.execute("SELECT owner FROM all_source WHERE 1=0",{1,8192,1024},cancel);
      packageFolder=available.error.isEmpty() && !available.cancelled;
    }catch(const std::exception&){packageFolder=false;}
  }
  if(cancel->load()){result.cancelled=true;return result;}
  if(packageFolder){auto folder=child(n,"packages","包");folder.object.clear();folder.key.clear();result.nodes<<folder;}
  if (includeColumnKeys && n.kind == "columns" && !n.object.isEmpty() && !result.nodes.isEmpty()) {
    QSet<QString> primary;
    if (isCqlFamily(p.driver)) {
      // CQL table definitions are built from this catalog. Its columns already carry the key kind.
      for (const auto& field : result.nodes) {
        const auto role=field.tableProperties.value("cqlColumnKind").toString();
        if (role=="partition_key" || role=="clustering") primary.insert(field.name);
      }
    } else {
      try {
        auto table = n;
        table.kind = "table";
        const auto columns = definition ? *definition : readTableDefinition(db, p, table, cancel, false);
        for (const auto& field : columns.columns)
          if (field.primaryKey > 0) primary.insert(field.name);
      } catch (const std::exception&) {
        // Catalog-only and read-only drivers can still list columns.
      }
    }
    for (auto& field : result.nodes)
      if (field.kind == "column" && (primary.contains(field.name) ||
          field.detail.contains("PRIMARY KEY", Qt::CaseInsensitive)))
        field.tableProperties["primaryKeyColumn"] = true;
  }
  const auto appendFolder = [&](const QString& kind,const QString& title) {
    if(std::none_of(result.nodes.cbegin(),result.nodes.cend(),[&](const auto& item){return item.kind==kind;}))
      result.nodes<<child(n,kind,title);
  };
  if (n.kind == "connection") {
    const auto accounts = accountEngine(p.driver);
    if (accounts != AccountEngine::None && accounts != AccountEngine::File)
      result.nodes << child(n, "serverAccounts", "用户与权限", false);
  }
  const bool routineScope=p.driver!=DatabaseKind::KwDb && (n.kind=="schema" || (n.kind=="database" &&
      (isMySqlFamily(p.driver) || routineSqlKind(p.driver)==DatabaseKind::MySQL || p.driver==DatabaseKind::Firebird || p.driver==DatabaseKind::Teradata)));
  if (n.kind == "connection" && tablespaceFamily(p.driver) != TablespaceFamily::Unsupported &&
      (p.driver != DatabaseKind::GoldenDb || goldenDbTablespacesAvailable(db,cancel))) {
    auto folder = child(n, "tablespaces", "表空间");
    folder.database.clear();
    folder.schema.clear();
    if (p.driver == DatabaseKind::OceanBase && oceanBaseCommunityTablespaceDdlUnavailable(db, cancel)) {
      folder.tableProperties["tablespaceDdlUnavailable"] = true;
      folder.detail = "OceanBase 社区版未开放表空间 DDL";
    }
    result.nodes << folder;
  }
  if(p.driver==DatabaseKind::Databend && n.kind=="connection"){appendFolder("functions","函数（租户）");appendFolder("procedures","存储过程（租户）");}
  if(p.driver==DatabaseKind::ClickHouse && n.kind=="connection")appendFolder("functions","SQL 函数（服务器）");
  if(routineScope) {
    if(supportsSourceDesign(p.driver,"function") && !(p.driver==DatabaseKind::Spanner && n.schema.isEmpty()))appendFolder("functions","函数");
    if(supportsSourceDesign(p.driver,"procedure"))appendFolder("procedures","存储过程");
    if(supportsSourceDesign(p.driver,"trigger"))appendFolder("triggers","触发器");
  }
  if(supportsViewDesign(p.driver) && (n.kind=="schema" || (n.kind=="database" && (isMySqlFamily(viewSqlKind(p.driver)) || isAnalyticalMySql(viewSqlKind(p.driver))))))appendFolder("views","视图");
  if(p.driver!=DatabaseKind::KwDb && n.kind=="table" && supportsSourceDesign(p.driver,"trigger"))appendFolder("triggers","触发器");
  // Protocol presets formerly exposed only service information. Add namespaces
  // for sequence browsing without pretending every preset supports PG tables.
  if (p.driver != DatabaseKind::KwDb && p.driver != DatabaseKind::QuestDb && nativeWireProfile(p.driver) && !usesPostgresCatalogDdl(p.driver) && !isMySqlFamily(p.driver) && !isAnalyticalMySql(p.driver) && n.kind == "connection" &&
      (supportsPackages(p.driver) || supportsSequences(p.driver) || supportsSourceDesign(p.driver,"function") || supportsSourceDesign(p.driver,"procedure") || supportsSourceDesign(p.driver,"view"))) {
    const auto protocol=nativeWireProfile(p.driver)->protocol;
    const bool mysql=protocol==DatabaseKind::MySQL;
    const auto rows=db.execute("SELECT schema_name FROM information_schema.schemata ORDER BY schema_name",{1000,1024*1024,8192},cancel);
    result.error=rows.error;result.cancelled=rows.cancelled;result.truncated=rows.truncated||rows.cellTruncated;
    if(!rows.error.isEmpty())return result;
    for(const auto& row:rows.rows){
      auto node=child(n,mysql?"database":"schema",row.value(0).toString());
      if(!mysql)node.database=p.database;
      result.nodes<<node;
    }
  }
  if(supportsSequences(p.driver) && sequenceFolderParent(p,n) && std::none_of(result.nodes.cbegin(),result.nodes.cend(),[](const auto& item){return item.kind=="sequences";}))
    result.nodes<<child(n,"sequences","序列");
  return result;
}

CatalogResult loadCatalog(Database &db, const ConnectionProfile &profile,
                          const CatalogNode &node, const Cancellation &cancel) {
  std::optional<TableDefinition> definition;
  return loadCatalogNodes(db, profile, node, cancel, definition);
}

QVector<CatalogChildCount> countCatalogChildren(Database &db, const ConnectionProfile &profile,
                                               const QVector<CatalogNode> &folders,
                                               bool showSystemObjects, const Cancellation &cancel) {
  QVector<CatalogChildCount> counts(folders.size());
  std::optional<TableDefinition> definition;
  // The caller may stop between folders without interrupting the existing session.
  const auto readToken = cancellation();
  for (int i = 0; i < folders.size() && !cancel->load(); ++i) {
    const auto &folder = folders.at(i);
    const auto &first = folders.first();
    const bool sameObject = folder.database == first.database && folder.schema == first.schema &&
                            folder.object == first.object;
    try {
      std::optional<TableDefinition> otherDefinition;
      const auto result = loadCatalogNodes(db, profile, folder, readToken,
                                           sameObject ? definition : otherDefinition, false);
      if (result.cancelled || !result.error.isEmpty())
        continue;
      const auto count = std::count_if(result.nodes.cbegin(), result.nodes.cend(), [&](const CatalogNode &node) {
        return node.kind != "note" && (showSystemObjects || !isSystemCatalogNode(profile.driver, node));
      });
      counts[i] = {int(count), result.truncated};
    } catch (const std::exception &) {
      // Optional counts can be unavailable even when the parent directory loads.
    }
  }
  return counts;
}
} // namespace quesail
