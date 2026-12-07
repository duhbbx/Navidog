#include "quesail/intersystems.hpp"
#include "h2_objects.hpp"
#include "quesail/redshift_catalog.hpp"
#include "quesail/sundb.hpp"
#include "quesail/oscar.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/access.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/db2_materialized_query.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/source_design.hpp"
#include "jdbc_catalog.hpp"
#include "quesail/postgres_routine.hpp"
#include "quesail/source_design.hpp"
#include "quesail/trigger_design.hpp"
#include "postgres_catalog_names.hpp"
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QVersionNumber>
#include <algorithm>

namespace quesail {
QString verifiedJdbcTableIdentity(Database& db, DatabaseKind kind, const CatalogNode& node,
                                  const Cancellation& cancel) {
    if (kind==DatabaseKind::SunDb) return sunDbTableIdentity(db,node,cancel);
    if (kind==DatabaseKind::Oscar) return oscarTableIdentity(db,node,cancel);
    if (kind==DatabaseKind::Redshift && node.kind=="table" && !node.schema.isEmpty() &&
        !node.object.isEmpty() && !isSystemCatalogNode(kind,node)) {
        const auto relation=db.executeBound(
            "SELECT database_name FROM svv_redshift_tables WHERE database_name=current_database() "
            "AND schema_name=? AND table_name=? AND table_type='TABLE'",
            {node.schema,node.object},{2,8192,1024},cancel);
        if (relation.cancelled || cancel->load()) throw std::runtime_error("操作已停止");
        if (!relation.error.isEmpty() || relation.truncated || relation.cellTruncated || relation.rows.size()!=1)
            return {};
        const auto database=relation.rows.front().value(0).toString();
        if (database.isEmpty() || (!node.database.isEmpty() && node.database!=database)) return {};
        const auto rls=db.executeBound(
            "SELECT 1 FROM svv_rls_relation WHERE datname=? AND relschema=? AND relname=? AND is_rls_on",
            {database,node.schema,node.object},{2,8192,1024},cancel);
        if (rls.cancelled || cancel->load()) throw std::runtime_error("操作已停止");
        if (!rls.error.isEmpty() || rls.truncated || rls.cellTruncated || !rls.rows.isEmpty()) return {};
        const auto identity=db.executeBound(
            "SELECT c.oid::varchar FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n "
            "ON n.oid=c.relnamespace WHERE n.nspname=? AND c.relname=? AND c.relkind='r'",
            {node.schema,node.object},{2,8192,1024},cancel);
        if (identity.cancelled || cancel->load()) throw std::runtime_error("操作已停止");
        if (!identity.error.isEmpty() || identity.truncated || identity.cellTruncated || identity.rows.size()!=1)
            return {};
        const auto oid=identity.rows.front().value(0).toString();
        return oid.isEmpty()?QString{}:database+":"+oid;
    }
    if (kind==DatabaseKind::XuguDb && node.kind=="table" && !node.schema.isEmpty() &&
        !node.object.isEmpty() && !isSystemCatalogNode(kind,node)) {
        const auto result=db.executeBound(
            "SELECT d.DB_NAME,t.DB_ID,t.SCHEMA_ID,t.TABLE_ID,t.CREATE_TIME FROM ALL_TABLES t "
            "JOIN ALL_SCHEMAS s ON s.DB_ID=t.DB_ID AND s.SCHEMA_ID=t.SCHEMA_ID "
            "JOIN ALL_DATABASES d ON d.DB_ID=t.DB_ID "
            "WHERE t.DB_ID=CURRENT_DB_ID AND s.SCHEMA_NAME=? AND t.TABLE_NAME=? "
            "AND t.TABLE_TYPE IN(0,1) AND t.TEMP_TYPE=0 AND t.IS_SYS=FALSE",
            {node.schema,node.object},{2,8192,1024},cancel);
        if (result.cancelled || cancel->load()) throw std::runtime_error("操作已停止");
        if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
        if (result.truncated || result.cellTruncated || result.rows.size()!=1) return {};
        const auto& row=result.rows.front();
        if (row.size()!=5 || (!node.database.isEmpty() && row[0].toString()!=node.database)) return {};
        QStringList identity;
        for (const auto& value:row) {
            if (value.isNull() || value.toString().isEmpty()) return {};
            identity << value.toString();
        }
        return identity.mid(1).join(':');
    }
    return {};
}
QString verifiedJdbcWriteLockSql(DatabaseKind kind,const QString& qualifiedTable,bool exclusive) {
    const auto statement="LOCK TABLE "+qualifiedTable;
    if (kind==DatabaseKind::Redshift) return statement;
    if (kind==DatabaseKind::Oscar) return statement+" IN EXCLUSIVE MODE";
    if (exclusive || kind==DatabaseKind::XuguDb) return statement+" IN EXCLUSIVE MODE NOWAIT";
    return statement+" IN ROW EXCLUSIVE MODE NOWAIT";
}
bool jdbcEditableScalarColumn(const TableColumn& column) {
    // JDBC bindings preserve these scalars without server-side text conversions.
    static const QSet<QString> supported{
        "BOOLEAN","SMALLINT","INTEGER","BIGINT","NATIVE_SMALLINT","NATIVE_INTEGER","NATIVE_BIGINT",
        "REAL","FLOAT","DOUBLE","DOUBLE PRECISION","NATIVE_REAL","NATIVE_DOUBLE",
        "DECIMAL","NUMERIC","NUMBER","CHAR","CHARACTER","VARCHAR","VARCHAR2","CHARACTER VARYING",
        "BINARY","VARBINARY","BINARY VARYING","BYTEA","RAW","VARCHAR BYTE",
        "INT2","INT4","INT8","FLOAT4","FLOAT8","BOOL","TEXT","NVARCHAR","NVARCHAR2","NCHAR"
    };
    const auto type=column.type.toUpper().section('(',0,0).simplified();
    return supported.contains(type);
}

namespace {
class Rows {
public:
    QueryResult result;
    explicit Rows(QueryResult value) : result(std::move(value)) {
        if (!result.error.isEmpty())
            throw std::runtime_error(result.error.toStdString());
        for (int i = 0; i < result.columns.size(); ++i)
            offsets_.insert(result.columns[i].toUpper(), i);
    }
    bool has(const QString& column) const { return offsets_.contains(column); }
    QVariant get(const QVector<QVariant>& row, const QString& column) const {
        return row.value(offsets_.value(column, -1));
    }
private:
    QHash<QString, int> offsets_;
};
sql::compiler::Db2AggregateOptions db2AggregateOptions(Database& db, const Cancellation& cancel) {
    using sql::compiler::Db2AggregateOptions;
    using sql::compiler::Db2DecimalMode;
    const auto result = db.execute(
        "SELECT DISTINCT NAME, VALUE FROM SYSIBMADM.DBCFG "
        "WHERE NAME IN ('large_aggregation','dec_arithmetic')",
        {16, 16384, 1024}, cancel);
    if (!result.error.isEmpty() || result.cancelled || result.truncated || result.cellTruncated)
        return {};
    QHash<QString, QSet<QString>> values;
    for (const auto& row : result.rows) {
        if (row.size() != 2) return {};
        const auto name = row[0].toString().trimmed().toLower();
        values[name].insert(row[1].isNull() ? QString("NULL") : row[1].toString().trimmed().toUpper());
    }
    Db2AggregateOptions options;
    const auto large = values.value("large_aggregation");
    if (large.size() == 1) {
        if (large.contains("YES")) options.largeAggregation = true;
        if (large.contains("NO")) options.largeAggregation = false;
    }
    const auto decimal = values.value("dec_arithmetic");
    if (decimal.size() == 1) {
        const auto mode = *decimal.cbegin();
        if (mode == "NULL" || mode.startsWith("DEC.") || mode.startsWith("DEC,"))
            options.decimalMode = Db2DecimalMode::Default;
        else if (mode == "DEC15" || mode == "15" || mode.startsWith("D15.") || mode.startsWith("D15,"))
            options.decimalMode = Db2DecimalMode::Dec15;
        else if (mode == "DEC31" || mode == "31" || mode.startsWith("D31.") || mode.startsWith("D31,"))
            options.decimalMode = Db2DecimalMode::Dec31;
    }
    return options;
}

void appendHsqlDbTemporalMetadata(Database& db, MetadataSnapshot& snapshot, const QString& schema,
                                 const QHash<QPair<QString, QString>, int>& relations, const Cancellation& cancel) {
    constexpr int maximumRows = 20000;
    QString sql =
        "SELECT t.TABLE_SCHEMA,t.TABLE_NAME,t.TABLE_TYPE,p.START_COLUMN_NAME,p.END_COLUMN_NAME "
        "FROM INFORMATION_SCHEMA.TABLES t LEFT JOIN INFORMATION_SCHEMA.PERIODS p "
        "ON t.TABLE_CATALOG=p.TABLE_CATALOG AND t.TABLE_SCHEMA=p.TABLE_SCHEMA AND t.TABLE_NAME=p.TABLE_NAME "
        "AND p.PERIOD_NAME='SYSTEM_TIME' WHERE t.TABLE_TYPE IN ('BASE TABLE','SYSTEM_VERSIONED')";
    QVector<QVariant> parameters;
    if (schema.isEmpty()) {
        sql += " AND t.TABLE_SCHEMA NOT IN ('INFORMATION_SCHEMA','SYSTEM_LOBS')";
    } else {
        sql += " AND t.TABLE_SCHEMA=?";
        parameters.push_back(schema);
    }
    const auto result = db.executeBound(sql, parameters, {maximumRows, 8 * 1024 * 1024, 1024}, cancel);
    // Servers before HyperSQL 2.5 may not expose this catalog. A truncated
    // cell cannot reliably identify a relation or a period column.
    if (result.cancelled || result.cellTruncated || !result.error.isEmpty()) return;
    QSet<int> visited;
    for (const auto& row : result.rows) {
        if (cancel->load()) return;
        if (row.size() != 5) continue;
        const auto found = relations.constFind({row[0].toString(), row[1].toString()});
        if (found == relations.cend()) continue;
        auto& object = snapshot.objects[*found];
        if (object.kind != "table") continue;
        if (visited.contains(*found)) {
            object.hsqlDbPeriod.reset();
            continue;
        }
        visited.insert(*found);
        const auto type = row[2].toString();
        MetadataHsqlDbPeriod period{row[3].toString(), row[4].toString(), type == "SYSTEM_VERSIONED"};
        if (period.start.isEmpty() != period.end.isEmpty() || period.start.size() > 128 || period.end.size() > 128 ||
            (!period.start.isEmpty() && period.start == period.end))
            continue;
        object.hsqlDbPeriod = std::move(period);
    }
}

QString tableType(QString type) {
    return type.contains("VIEW", Qt::CaseInsensitive) ? "view" : "table";
}
QString columnType(const Rows& rows, const QVector<QVariant>& row) {
    auto type = rows.get(row, "TYPE_NAME").toString();
    const auto size = rows.get(row, "COLUMN_SIZE").toInt();
    const auto scale = rows.get(row, "DECIMAL_DIGITS").toInt();
    if (type.contains('(') || size < 1)
        return type;
    switch (rows.get(row, "DATA_TYPE").toInt()) {
    case 1: case 12: case -15: case -9: case -2: case -3:
        if (size < 1000000000)
            type += QString("(%1)").arg(size);
        break;
    case 2: case 3:
        if (size < 100000)
            type += QString("(%1,%2)").arg(size).arg(scale);
        break;
    default:
        break;
    }
    return type;
}
QString activeSchema(Database& db, DatabaseKind kind, const Cancellation& cancel) {
    if (kind==DatabaseKind::SunDb) return sunDbCurrentSchema(db,cancel);
    if (kind==DatabaseKind::Oscar) return oscarCurrentSchema(db,cancel);
    auto result = (kind==DatabaseKind::GBase8s || kind==DatabaseKind::Informix)
        ? db.execute("SELECT USER FROM systables WHERE tabid=1",{1,8192,1024},cancel)
        : isInterSystems(kind) || isSpanner(kind) || isManualJdbc(kind)
        ? db.jdbcMetadata(JdbcMetadata::CurrentSchema,{}, {},{1,2048,256},cancel)
        : db.execute(kind == DatabaseKind::Db2 ? "VALUES CURRENT SCHEMA" : "SELECT CURRENT_SCHEMA", {}, cancel);
    if (result.cancelled)
        return {};
    if (!result.error.isEmpty())
        throw std::runtime_error(result.error.toStdString());
    return result.rows.value(0).value(0).toString().trimmed();
}
bool systemSchema(const QString& name) {
    return name.startsWith("PG_") || name.startsWith("SYS") || name == "INFORMATION_SCHEMA";
}
Rows query(Database& db, JdbcMetadata kind, const QString& schema, const QString& object,
           int maxRows, const Cancellation& cancel) {
    return Rows(db.jdbcMetadata(kind, schema, object, {maxRows, 8 * 1024 * 1024, 8192}, cancel));
}
}

bool genericJdbcTransactionalProduct(const QString& product) {
    static const QStringList products{"PostgreSQL","Microsoft SQL Server","H2","HSQL Database Engine","Apache Derby"};
    return products.contains(product,Qt::CaseInsensitive);
}

GenericJdbcNames readGenericJdbcNames(Database& db,const Cancellation& cancel) {
    const auto rows=query(db,JdbcMetadata::GenericCapabilities,{}, {},1,cancel);
    if (rows.result.cancelled || cancel->load() || rows.result.truncated || rows.result.cellTruncated ||
        rows.result.rows.size()!=1)
        throw std::runtime_error("无法读取通用 JDBC 连接的目录能力。");
    const auto& row=rows.result.rows.front();
    const auto get=[&](const char* name) { return rows.get(row,name).toString(); };
    GenericJdbcNames names;
    names.catalog=get("CURRENT_CATALOG");
    names.currentSchema=get("CURRENT_SCHEMA");
    names.quote=get("IDENTIFIER_QUOTE").trimmed();
    names.separator=get("CATALOG_SEPARATOR");
    names.product=get("PRODUCT_NAME");
    names.version=get("PRODUCT_VERSION");
    names.catalogFirst=get("CATALOG_FIRST")!="false";
    names.usesCatalog=get("CATALOGS_IN_DML")=="true";
    names.usesSchema=get("SCHEMAS_IN_DML")=="true";
    names.serializable=get("TRANSACTIONS")=="true" && get("SERIALIZABLE")=="true";
    names.writable=get("DRIVER_READ_ONLY")=="false";
    return names;
}

QString GenericJdbcNames::identifier(const QString& name) const {
    static const QRegularExpression bare(R"(\A[A-Za-z_][A-Za-z0-9_]*\z)");
    if (name.isEmpty() || name.size()>512 || name.contains(QChar::Null) ||
        std::any_of(name.begin(),name.end(),[](QChar ch) { return ch.category()==QChar::Other_Control; }))
        throw std::runtime_error("JDBC 标识符无效。");
    if (quote.isEmpty() && bare.match(name).hasMatch()) return name;
    const auto closing=quote=="[" ? QString("]") : quote;
    if (quote!="\"" && quote!="`" && quote!="[")
        throw std::runtime_error("JDBC 驱动未提供受支持的标识符引号。");
    auto escaped=name;
    escaped.replace(closing,closing+closing);
    // Closing-delimiter doubling is interpreted differently on some JDBC backends.
    // Backslashes are safe only when the product's quoting semantics are known.
    if (escaped.contains('\\')) throw std::runtime_error("通用 JDBC 无法安全引用含反斜杠的标识符。");
    return quote+escaped+closing;
}

QString GenericJdbcNames::relation(const CatalogNode& node) const {
    if (node.database!=catalog)
        throw std::runtime_error("JDBC 会话的 Catalog 已变化，请刷新目录。");
    if (!usesSchema && node.schema!=currentSchema)
        throw std::runtime_error("此 JDBC 驱动无法在语句中安全限定所选 Schema。");
    if (usesSchema && node.schema.isEmpty() && !currentSchema.isEmpty())
        throw std::runtime_error("无法通过 SQL 无歧义地访问此空 Schema。");
    QString result=identifier(node.object);
    if (usesSchema && !node.schema.isEmpty()) result=identifier(node.schema)+'.'+result;
    if (usesCatalog && !catalog.isEmpty()) {
        if (separator!="." && separator!=":")
            throw std::runtime_error("JDBC 驱动提供了未知的 Catalog 分隔符。");
        const auto quoted=identifier(catalog);
        result=catalogFirst ? quoted+separator+result : result+separator+quoted;
    }
    return result;
}

DatabaseKind genericJdbcStructuralDialect(const QString& product,const QString& productVersion) {
    const auto version=QVersionNumber::fromString(productVersion);
    if (product.compare("PostgreSQL",Qt::CaseInsensitive)==0 && version.majorVersion()>=12)
        return DatabaseKind::PostgreSQL;
    if (product.compare("H2",Qt::CaseInsensitive)==0 && version.majorVersion()==2)
        return DatabaseKind::H2;
    if (product.compare("HSQL Database Engine",Qt::CaseInsensitive)==0 && version>=QVersionNumber(2,7) &&
        version.majorVersion()==2) return DatabaseKind::HsqlDb;
    return DatabaseKind::Unknown;
}

DatabaseKind genericJdbcTableDesignDialect(const CatalogNode& node) {
    if (node.kind!="table" || (node.detail!="TABLE" && node.detail!="BASE TABLE") ||
        node.schema.isEmpty() || node.object.isEmpty()) return DatabaseKind::Unknown;
    return genericJdbcStructuralDialect(node.tableProperties.value("jdbcTableDesignProduct").toString(),
                                        node.tableProperties.value("jdbcTableDesignVersion").toString());
}

DatabaseKind genericJdbcViewDialect(const CatalogNode& node) {
    if (!QStringList{"view","views","materializedView","materializedViews"}.contains(node.kind) ||
        node.schema.isEmpty()) return DatabaseKind::Unknown;
    const auto dialect=genericJdbcStructuralDialect(node.tableProperties.value("jdbcViewProduct").toString(),
                                                    node.tableProperties.value("jdbcViewVersion").toString());
    if (node.kind.startsWith("materialized") && dialect!=DatabaseKind::PostgreSQL)
        return DatabaseKind::Unknown;
    return dialect!=DatabaseKind::Unknown && !isSystemCatalogNode(dialect,node) ? dialect : DatabaseKind::Unknown;
}

bool genericJdbcPostgresScope(const GenericJdbcNames& names,const CatalogNode& node,bool writable) {
    return names.usesSchema && names.quote=="\"" && !names.catalog.isEmpty() &&
        (node.kind=="connection" || names.catalog==node.database) &&
        (!writable || (names.writable && names.serializable)) &&
        genericJdbcStructuralDialect(names.product,names.version)==DatabaseKind::PostgreSQL &&
        !isSystemCatalogNode(DatabaseKind::PostgreSQL,node);
}

void requireGenericJdbcPostgresScope(Database& db,const CatalogNode& node,const Cancellation& cancel,bool writable) {
    if (!genericJdbcPostgresScope(readGenericJdbcNames(db,cancel),node,writable))
        throw std::runtime_error("此操作需要实际连接到 PostgreSQL 12+，并且当前 Catalog 与所选对象一致。");
}

bool genericJdbcPostgresObject(const CatalogNode& node) {
    return !node.database.isEmpty() && !node.schema.isEmpty() &&
        node.tableProperties.value("jdbcPostgresObject").toBool() &&
        QStringList{"function","procedure","trigger","functions","procedures","triggers"}.contains(node.kind) &&
        !isSystemCatalogNode(DatabaseKind::PostgreSQL,node);
}

namespace {
using M=JdbcMetadata;

void setGenericViewProduct(CatalogNode& node,const GenericJdbcNames& names) {
    node.tableProperties.remove("jdbcViewProduct");
    node.tableProperties.remove("jdbcViewVersion");
    if (!names.writable || !names.usesSchema || names.quote!="\"" || names.catalog!=node.database) return;
    const auto dialect=genericJdbcStructuralDialect(names.product,names.version);
    if (dialect==DatabaseKind::Unknown || isSystemCatalogNode(dialect,node)) return;
    node.tableProperties["jdbcViewProduct"]=names.product;
    node.tableProperties["jdbcViewVersion"]=names.version;
}

void setGenericTableDesignProduct(CatalogNode& node,const GenericJdbcNames& names) {
    node.tableProperties.remove("jdbcTableDesignProduct");
    node.tableProperties.remove("jdbcTableDesignVersion");
    if (!names.writable || !names.usesSchema || names.quote!="\"" || names.catalog!=node.database) return;
    node.tableProperties["jdbcTableDesignProduct"]=names.product;
    node.tableProperties["jdbcTableDesignVersion"]=names.version;
    const auto dialect=genericJdbcTableDesignDialect(node);
    if (dialect==DatabaseKind::Unknown || isSystemCatalogNode(dialect,node)) {
        node.tableProperties.remove("jdbcTableDesignProduct");
        node.tableProperties.remove("jdbcTableDesignVersion");
    }
}

bool genericJdbcScope(const Rows& rows,const QVector<QVariant>& row,const CatalogNode& parent,
                      const char* catalog,const char* schema,const char* object=nullptr) {
    return rows.get(row,catalog).toString()==parent.database &&
        rows.get(row,schema).toString()==parent.schema &&
        (!object || rows.get(row,object).toString()==parent.object);
}

void requireGenericMetadata(const Rows& rows,const Cancellation& cancel) {
    if (rows.result.cancelled || cancel->load()) throw std::runtime_error("JDBC 元数据读取已停止。");
    if (rows.result.truncated || rows.result.cellTruncated)
        throw std::runtime_error("JDBC 元数据未完整返回，请缩小目录范围后重试。");
}

CatalogResult loadGenericJdbcCatalog(Database& db,const CatalogNode& parent,const Cancellation& cancel) {
    CatalogResult out;
    const auto append=[&](QString kind,QString name,QString detail={},bool expandable=true,QString comment={}) -> CatalogNode& {
        auto node=parent;
        node.kind=std::move(kind);
        node.name=std::move(name);
        node.detail=std::move(detail);
        node.comment=std::move(comment);
        node.expandable=expandable;
        out.nodes<<std::move(node);
        return out.nodes.last();
    };
    const auto load=[&](M kind) {
        auto rows=query(db,kind,parent.schema,parent.object,10000,cancel);
        out.cancelled=out.cancelled || rows.result.cancelled || cancel->load();
        out.truncated=out.truncated || rows.result.truncated || rows.result.cellTruncated;
        return rows;
    };
    const auto names=readGenericJdbcNames(db,cancel);
    const auto postgres=genericJdbcPostgresScope(names,parent);
    if (parent.kind=="connection") {
        const auto all=load(M::GenericSchemas);
        QSet<QString> present;
        const auto scope=[&](const QString& schema) {
            if (present.contains(schema)) return;
            present.insert(schema);
            auto& node=append("schema",schema.isEmpty()?QString("默认范围"):schema);
            node.database=names.catalog;
            node.schema=schema;
            node.tableProperties["jdbcPostgresAccounts"]=genericJdbcPostgresScope(names,node);
        };
        if (all.result.cellTruncated) return out;
        for (const auto& row:all.result.rows)
            if (all.get(row,"TABLE_CATALOG").isNull() || all.get(row,"TABLE_CATALOG").toString()==names.catalog)
                scope(all.get(row,"TABLE_SCHEM").toString());
        if (present.isEmpty()) scope(names.currentSchema);
        return out;
    }
    if (parent.database!=names.catalog)
        throw std::runtime_error("JDBC 会话的 Catalog 已变化，请刷新目录。");
    if (parent.kind=="schema") {
        append("tables","表");
        setGenericViewProduct(append("views","视图"),names);
        setGenericViewProduct(append("materializedViews","物化视图"),names);
        const auto routineFolder=[&](const QString& kind,const QString& label) {
            auto& node=append(kind,label);
            node.tableProperties["jdbcPostgresObject"]=postgres;
            node.tableProperties["jdbcPostgresWritable"]=genericJdbcPostgresScope(names,parent,true);
        };
        routineFolder("functions","函数");
        routineFolder("procedures","存储过程");
        if (postgres) routineFolder("triggers","触发器");
    } else if (parent.kind=="tables" || parent.kind=="views" || parent.kind=="materializedViews") {
        // H2 reports its materialized views to JDBC as VIEW.
        if (names.product=="H2" && h2MaterializedViews(names.version) && !parent.schema.isEmpty()) {
            auto native=readH2Relations(db,parent,cancel);
            for (auto& node:native.nodes)
                if (node.kind=="view") setGenericViewProduct(node,names);
                else {
                    node.tableProperties.remove("jdbcViewProduct");
                    node.tableProperties.remove("jdbcViewVersion");
                    if (node.kind=="table") {
                        node.tableProperties["genericJdbcCanWrite"]=names.writable && names.serializable;
                        setGenericTableDesignProduct(node,names);
                    }
                }
            return native;
        }
        const auto records=load(M::GenericRelations);
        if (records.result.cellTruncated) return out;
        QSet<QString> seen;
        for (const auto& row:records.result.rows) {
            if (!genericJdbcScope(records,row,parent,"TABLE_CAT","TABLE_SCHEM")) continue;
            const auto name=records.get(row,"TABLE_NAME").toString();
            const auto type=records.get(row,"TABLE_TYPE").toString().toUpper();
            const auto kind=type=="MATERIALIZED VIEW"?QString("materializedView"):tableType(type);
            if (name.isEmpty() || seen.contains(name) || kind+"s"!=parent.kind) continue;
            seen.insert(name);
            auto& node=append(kind,name,type,true,records.get(row,"REMARKS").toString());
            node.object=name;
            if (kind=="view" || kind=="materializedView") setGenericViewProduct(node,names);
            if (kind=="table") {
                node.tableProperties["genericJdbcCanWrite"]=names.writable && names.serializable &&
                    genericJdbcTransactionalProduct(names.product);
                setGenericTableDesignProduct(node,names);
            }
        }
    } else if (parent.kind=="table" || parent.kind=="view" || parent.kind=="materializedView") {
        append("columns","字段").tableProperties["jdbcRelationKind"]=parent.kind;
        if (parent.kind=="table") {
            append("primaryKeys","主键");
            append("indexes","索引");
            append("foreignKeys","外键");
        }
        if (postgres) {
            auto& folder=append("triggers","触发器");
            folder.tableProperties["jdbcPostgresObject"]=true;
            folder.tableProperties["jdbcPostgresWritable"]=genericJdbcPostgresScope(names,parent,true);
        }
    } else if (parent.kind=="columns") {
        const auto records=load(M::GenericColumns);
        if (records.result.cellTruncated) return out;
        for (const auto& row:records.result.rows) {
            if (!genericJdbcScope(records,row,parent,"TABLE_CAT","TABLE_SCHEM","TABLE_NAME")) continue;
            const auto name=records.get(row,"COLUMN_NAME").toString();
            if (name.isEmpty()) continue;
            append("column",name,columnType(records,row),false,
                   records.get(row,"REMARKS").toString());
        }
    } else if (parent.kind=="primaryKeys" || parent.kind=="indexes" || parent.kind=="foreignKeys") {
        const bool primary=parent.kind=="primaryKeys", foreign=parent.kind=="foreignKeys";
        const auto records=load(primary?M::GenericPrimaryKeys:foreign?M::GenericForeignKeys:M::GenericIndexes);
        if (records.result.cellTruncated) return out;
        QMap<QString,QMap<int,QString>> fields;
        QMap<QString,QVariantMap> properties;
        for (const auto& row:records.result.rows) {
            if (!genericJdbcScope(records,row,parent,foreign?"FKTABLE_CAT":"TABLE_CAT",
                    foreign?"FKTABLE_SCHEM":"TABLE_SCHEM",foreign?"FKTABLE_NAME":"TABLE_NAME")) continue;
            auto key=records.get(row,primary?"PK_NAME":foreign?"FK_NAME":"INDEX_NAME").toString();
            const auto field=records.get(row,foreign?"FKCOLUMN_NAME":"COLUMN_NAME").toString();
            const auto position=records.get(row,primary || foreign?"KEY_SEQ":"ORDINAL_POSITION").toInt();
            if (key.isEmpty() && primary) key="PRIMARY KEY";
            if (key.isEmpty() && foreign && position>0) {
                append("foreignKey",field,
                    field+" → "+records.get(row,"PKTABLE_NAME").toString()+"."+records.get(row,"PKCOLUMN_NAME").toString(),false);
                continue;
            }
            if (key.isEmpty() || field.isEmpty() || position<1) continue;
            fields[key][position]=foreign ? field+" → "+records.get(row,"PKCOLUMN_NAME").toString() : field;
            if (foreign) {
                properties[key]["引用 Catalog"]=records.get(row,"PKTABLE_CAT");
                properties[key]["引用 Schema"]=records.get(row,"PKTABLE_SCHEM");
                properties[key]["引用表"]=records.get(row,"PKTABLE_NAME");
            } else if (!primary) {
                properties[key]["唯一"]=records.get(row,"NON_UNIQUE").toString()=="false"?"是":"否";
                properties[key]["条件"]=records.get(row,"FILTER_CONDITION");
            }
        }
        for (auto it=fields.cbegin();it!=fields.cend();++it)
            append(primary?"primaryKey":foreign?"foreignKey":"index",it.key(),
                QStringList(it.value().values()).join(", "),false).tableProperties=properties.value(it.key());
    } else if (parent.kind=="triggers" && postgres) {
        ConnectionProfile syntax;
        syntax.driver=DatabaseKind::PostgreSQL;
        auto actual=parent;
        actual.tableProperties["jdbcPostgresObject"]=true;
        actual.tableProperties["jdbcPostgresWritable"]=genericJdbcPostgresScope(names,parent,true);
        return loadTriggerCatalog(db,syntax,actual,cancel);
    } else if ((parent.kind=="functions" || parent.kind=="procedures") && postgres) {
        const bool procedure=parent.kind=="procedures";
        const auto searchPath=db.execute("SET search_path = pg_catalog",{},cancel);
        if (searchPath.cancelled || cancel->load()) { out.cancelled=true; return out; }
        if (!searchPath.error.isEmpty()) { out.error=searchPath.error; return out; }
        const auto result=db.executeBound(
            "SELECT p.proname,p.oid::text,pg_catalog.pg_get_function_identity_arguments(p.oid),"
            "pg_catalog.obj_description(p.oid,'pg_proc') "
            "FROM pg_catalog.pg_proc p JOIN pg_catalog.pg_namespace n ON n.oid=p.pronamespace "
            "WHERE n.nspname=? AND p.prokind::text=? ORDER BY p.proname,p.oid",
            {parent.schema,procedure?"p":"f"},{10000,8*1024*1024,8192},cancel);
        if (result.cancelled || cancel->load()) { out.cancelled=true; return out; }
        if (!result.error.isEmpty()) { out.error=result.error; return out; }
        if (result.truncated || result.cellTruncated) { out.truncated=true; return out; }
        for (const auto& row:result.rows) {
            const auto oid=row.value(1).toString();
            if (row.value(0).toString().isEmpty() || !oid.toUInt()) continue;
            auto& node=append(procedure?"procedure":"function",row.value(0).toString(),row.value(2).toString(),
                              true,row.value(3).toString());
            node.object=node.name;
            node.key=oid;
            node.tableProperties["jdbcPostgresObject"]=true;
            node.tableProperties["jdbcPostgresWritable"]=genericJdbcPostgresScope(names,parent,true);
        }
    } else if (parent.kind=="functions" || parent.kind=="procedures") {
        const bool function=parent.kind=="functions";
        const auto records=load(function?M::GenericFunctions:M::GenericProcedures);
        if (records.result.cellTruncated) return out;
        for (const auto& row:records.result.rows) {
            if (!genericJdbcScope(records,row,parent,function?"FUNCTION_CAT":"PROCEDURE_CAT",
                                                   function?"FUNCTION_SCHEM":"PROCEDURE_SCHEM")) continue;
            const auto name=records.get(row,function?"FUNCTION_NAME":"PROCEDURE_NAME").toString();
            if (name.isEmpty()) continue;
            const auto identity=records.get(row,"SPECIFIC_NAME").toString();
            auto& node=append(function?"function":"procedure",name,identity,!identity.isEmpty(),records.get(row,"REMARKS").toString());
            node.object=name;
            node.key=identity;
            node.tableProperties["jdbcFunction"]=function;
        }
    } else if (parent.kind=="function" || parent.kind=="procedure") {
        if (!parent.key.isEmpty())
            append("parameters","参数").tableProperties["jdbcRoutineKind"]=parent.kind;
    } else if (parent.kind=="parameters" && postgres && parent.tableProperties.value("jdbcPostgresObject").toBool()) {
        SourceDefinition definition;
        definition.node=parent;
        definition.node.kind=parent.tableProperties.value("jdbcRoutineKind").toString();
        ConnectionProfile syntax;
        syntax.driver=DatabaseKind::PostgreSQL;
        readPostgresRoutineCall(db,syntax,definition,cancel,true);
        out.nodes=std::move(definition.parameters);
    } else if (parent.kind=="parameters" && !parent.key.isEmpty()) {
        const bool function=parent.tableProperties.value("jdbcFunction").toBool();
        const auto records=load(function?M::GenericFunctionColumns:M::GenericProcedureColumns);
        if (records.result.cellTruncated) return out;
        for (const auto& row:records.result.rows) {
            if (!genericJdbcScope(records,row,parent,function?"FUNCTION_CAT":"PROCEDURE_CAT",
                    function?"FUNCTION_SCHEM":"PROCEDURE_SCHEM",function?"FUNCTION_NAME":"PROCEDURE_NAME") ||
                records.get(row,"SPECIFIC_NAME").toString()!=parent.key) continue;
            const auto position=records.get(row,"ORDINAL_POSITION").toInt();
            auto name=records.get(row,"COLUMN_NAME").toString();
            if (name.isEmpty()) name=position==0?QString("返回值"):QString("参数 %1").arg(position);
            append("parameter",name,records.get(row,"TYPE_NAME").toString(),false);
        }
    }
    return out;
}
}

TableDefinition readGenericJdbcTable(Database& db,const CatalogNode& node,const Cancellation& cancel,bool details) {
    const auto names=readGenericJdbcNames(db,cancel);
    names.relation(node);
    if (names.product=="H2" && h2MaterializedViews(names.version) && node.kind=="materializedView") {
        auto folder=node;
        folder.kind="materializedViews";
        const auto native=readH2Relations(db,folder,cancel);
        if (native.cancelled || cancel->load()) throw std::runtime_error("JDBC 元数据读取已停止。");
        if (!native.error.isEmpty()) throw std::runtime_error(native.error.toStdString());
        if (native.truncated || std::none_of(native.nodes.cbegin(),native.nodes.cend(),[&](const auto& view) {
            return view.object==node.object;
        })) throw std::runtime_error("H2 物化视图已经变化，请刷新目录。");
    }
    const auto relations=query(db,M::GenericRelations,node.schema,node.object,256,cancel);
    requireGenericMetadata(relations,cancel);
    int matches=0;
    TableDefinition table;
    table.node=node;
    for (const auto& row:relations.result.rows) {
        if (!genericJdbcScope(relations,row,node,"TABLE_CAT","TABLE_SCHEM","TABLE_NAME")) continue;
        const auto type=relations.get(row,"TABLE_TYPE").toString().toUpper();
        const auto kind=type=="MATERIALIZED VIEW"?QString("materializedView"):tableType(type);
        const bool h2Materialized = node.kind=="materializedView" && node.detail=="MATERIALIZED VIEW" &&
            names.product=="H2" && h2MaterializedViews(names.version) && kind=="view";
        if (kind!=node.kind && !h2Materialized) continue;
        ++matches;
        table.node.detail=h2Materialized ? QString("MATERIALIZED VIEW") : type;
        table.comment=relations.get(row,"REMARKS").toString();
    }
    if (matches!=1) throw std::runtime_error("无法精确唯一识别当前 JDBC 表或视图，请刷新目录。");
    setGenericTableDesignProduct(table.node,names);
    const auto columns=query(db,M::GenericColumns,node.schema,node.object,1024,cancel);
    requireGenericMetadata(columns,cancel);
    QMap<int,TableColumn> ordered;
    QMap<int,int> sqlTypes;
    QSet<QString> fieldNames;
    for (const auto& row:columns.result.rows) {
        if (!genericJdbcScope(columns,row,node,"TABLE_CAT","TABLE_SCHEM","TABLE_NAME")) continue;
        TableColumn field;
        field.name=field.originalName=columns.get(row,"COLUMN_NAME").toString();
        field.type=columnType(columns,row);
        field.defaultExpression=columns.get(row,"COLUMN_DEF").toString();
        field.comment=columns.get(row,"REMARKS").toString();
        field.nullable=columns.get(row,"NULLABLE").toInt()!=0;
        field.autoIncrement=columns.get(row,"IS_AUTOINCREMENT").toString()=="YES";
        if (field.autoIncrement || columns.get(row,"IS_GENERATEDCOLUMN").toString()=="YES")
            field.protectedReason="JDBC 标识字段或生成字段。";
        const auto position=columns.get(row,"ORDINAL_POSITION").toInt();
        if (field.name.isEmpty() || position<1 || ordered.contains(position) || fieldNames.contains(field.name))
            throw std::runtime_error("JDBC 字段名称或位置不完整。");
        fieldNames.insert(field.name);
        sqlTypes.insert(position,columns.get(row,"DATA_TYPE").toInt());
        ordered.insert(position,std::move(field));
    }
    if (ordered.isEmpty()) throw std::runtime_error("未读取到 JDBC 字段。");
    QVariantList types;
    for (auto entry=ordered.cbegin();entry!=ordered.cend();++entry) {
        table.columns<<entry.value();
        types<<sqlTypes.value(entry.key());
    }
    table.node.tableProperties["jdbcColumnTypes"]=types;
    table.exists=true;
    if (node.kind=="table") {
        const auto keys=query(db,M::GenericPrimaryKeys,node.schema,node.object,1024,cancel);
        requireGenericMetadata(keys,cancel);
        QSet<int> positions;
        for (const auto& row:keys.result.rows) {
            if (!genericJdbcScope(keys,row,node,"TABLE_CAT","TABLE_SCHEM","TABLE_NAME")) continue;
            const auto name=keys.get(row,"COLUMN_NAME").toString();
            const auto position=keys.get(row,"KEY_SEQ").toInt();
            const auto field=std::find_if(table.columns.begin(),table.columns.end(),[&](const auto& col) { return col.name==name; });
            if (field==table.columns.end() || field->primaryKey || position<1 || positions.contains(position))
                throw std::runtime_error("JDBC 主键元数据不完整。");
            positions.insert(position);
            field->primaryKey=position;
            field->nullable=false;
            table.primaryKeyName=keys.get(row,"PK_NAME").toString();
        }
    }
    table.detailsLoaded=details;
    return table;
}

QString requirePostgresJdbcDatabase(Database& db,const QString& expected,const Cancellation& cancel,DatabaseKind kind) {
    const PostgresCatalogNames names(kind);
    const auto result=db.execute("SELECT "+names.builtin("current_database")+"()",{2,8192,1024},cancel);
    if (cancel->load() || result.cancelled) throw std::runtime_error("操作已停止");
    if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
    const auto database=result.rows.value(0).value(0).toString();
    if (result.truncated || result.cellTruncated || result.rows.size()!=1 || database.isEmpty() ||
        (!expected.isEmpty() && database!=expected))
        throw std::runtime_error("JDBC 会话连接到了不同的数据库，请刷新目录。");
    return database;
}

void gaussTransaction(Database& db,TransactionAction action,const Cancellation& cancel) {
    // Oracle transaction compatibility may omit BEGIN when JDBC autocommit is disabled.
    if (cancel->load()) throw std::runtime_error("操作已停止");
    const auto sql=action==TransactionAction::Begin ? "BEGIN" :
        action==TransactionAction::Commit ? "COMMIT" : "ROLLBACK";
    const auto result=db.execute(sql,{},cancel);
    if (result.cancelled) throw std::runtime_error("操作已停止");
    if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
}

CatalogResult loadJdbcCatalog(Database& db, const ConnectionProfile& profile, const CatalogNode& parent, const Cancellation& cancel) {
    if (isGenericJdbc(profile.driver)) return loadGenericJdbcCatalog(db,parent,cancel);
    if (isInterSystems(profile.driver)) {
        if (parent.kind=="connection") return loadInterSystemsNamespaces(profile,cancel);
        if (parent.kind=="database") return loadInterSystemsSchemas(db,profile,parent,cancel);
    }
    if (profile.driver==DatabaseKind::Access) return loadAccessCatalog(db,parent,cancel);
    if (profile.driver==DatabaseKind::H2 && h2MaterializedViews(db.serverVersion()) &&
        QStringList{"tables","views","materializedViews"}.contains(parent.kind))
        return readH2Relations(db,parent,cancel);
    if (profile.driver==DatabaseKind::H2 && parent.kind=="columns" &&
        parent.tableProperties.value("h2MaterializedColumns").toBool()) {
        CatalogResult out;
        const auto fields=readH2MaterializedColumns(db,profile,parent,cancel);
        for (const auto& field:fields.columns) {
            auto node=parent;
            node.kind="column"; node.name=field.name; node.detail=field.type; node.expandable=false;
            out.nodes<<node;
        }
        return out;
    }
    if (profile.driver==DatabaseKind::Teradata && parent.kind!="connection" && parent.schema.isEmpty() && !parent.database.isEmpty()) {
        auto scoped=parent;
        scoped.schema=parent.database;
        if (scoped.kind=="database") scoped.kind="schema";
        auto catalog=loadJdbcCatalog(db,profile,scoped,cancel);
        for (auto& node:catalog.nodes) node.schema.clear();
        return catalog;
    }
    if (profile.driver==DatabaseKind::Snowflake &&
        QStringList{"connection","database","schema","tables","views","materializedViews"}.contains(parent.kind))
        return loadSnowflakeCatalog(db,profile,parent,cancel);
    if (profile.driver==DatabaseKind::DatabricksSql &&
        QStringList{"connection","database","schema","tables","views","materializedViews","functions","procedures"}.contains(parent.kind))
        return loadDatabricksCatalog(db,profile,parent,cancel);
    CatalogResult out;
    auto add = [&](const QString& kind, const QString& name, const QString& detail = {},
                   bool expandable = true, const QString& comment = {}) {
        if (name.isEmpty())
            return;
        auto node = parent;
        node.kind = kind;
        node.name = name;
        node.detail = detail;
        node.comment = comment;
        node.expandable = expandable;
        if (kind == "database") {node.database=name;node.schema.clear();}
        if (kind == "schema")
            node.schema = name;
        else if (kind == "table" || kind == "view" || kind == "materializedView" || kind == "function" || kind == "procedure")
            node.object = name;
        out.nodes << std::move(node);
    };
    auto load = [&](JdbcMetadata kind) {
        auto rows = query(db, kind, parent.schema, parent.object, 10000, cancel);
        out.truncated |= rows.result.truncated || rows.result.cellTruncated;
        out.cancelled |= rows.result.cancelled;
        return rows;
    };
    const auto optionalRenameMetadata = [&](const QString& sql, const QVector<QVariant>& parameters, qint64 maximumBytes) {
        try {
            return db.executeBound(sql, parameters, {10000,maximumBytes,1024}, cancel);
        } catch (const std::exception& error) {
            QueryResult unavailable;
            unavailable.cancelled = cancel->load();
            unavailable.error = QString::fromUtf8(error.what());
            return unavailable;
        }
    };
    if (profile.driver==DatabaseKind::Redshift && (parent.kind=="connection" || parent.kind=="database")) {
        const auto database=redshiftCurrentDatabase(db,parent.database,cancel);
        const auto schemas=db.executeBound("SELECT schema_name FROM svv_redshift_schemas WHERE database_name=? "
            "ORDER BY schema_name",{database},{10000,4*1024*1024,4096},cancel);
        out.error=schemas.error;
        out.truncated=schemas.truncated || schemas.cellTruncated;
        out.cancelled=schemas.cancelled || cancel->load();
        if (!out.error.isEmpty() || out.cancelled) return out;
        for (const auto& row:schemas.rows) {
            if (row.value(0).toString().isEmpty()) continue;
            add("schema",row[0].toString());
            out.nodes.last().database=database;
        }
    } else if (profile.driver==DatabaseKind::XuguDb && (parent.kind=="connection" || parent.kind=="database")) {
        const auto schemas=db.execute(
            "SELECT s.SCHEMA_NAME,d.DB_NAME FROM ALL_SCHEMAS s JOIN ALL_DATABASES d ON d.DB_ID=s.DB_ID "
            "WHERE s.DB_ID=CURRENT_DB_ID ORDER BY s.SCHEMA_NAME",{10000,4*1024*1024,4096},cancel);
        out.error=schemas.error;
        out.truncated=schemas.truncated || schemas.cellTruncated;
        out.cancelled=schemas.cancelled || cancel->load();
        if (!out.error.isEmpty() || out.cancelled) return out;
        for (const auto& row:schemas.rows) {
            if (row.value(0).toString().isEmpty() || row.value(1).toString().isEmpty()) continue;
            if (parent.kind=="database" && !parent.database.isEmpty() && row.value(1).toString()!=parent.database) {
                out.error="虚谷会话所在数据库与选择的数据库不一致。";
                out.nodes.clear();
                return out;
            }
            add("schema",row[0].toString());
            out.nodes.last().database=row[1].toString();
        }
    } else if (parent.kind=="connection" && profile.driver==DatabaseKind::Teradata) {
        const auto rows=db.execute("SELECT TRIM(DatabaseName),CreateTimeStamp FROM DBC.DatabasesV WHERE DBKind='D' ORDER BY 1",
            {10000,4*1024*1024,1024},cancel);
        out.error=rows.error;
        out.cancelled=rows.cancelled;
        out.truncated=rows.truncated || rows.cellTruncated;
        for (const auto& row:rows.rows) {
            if (row.value(0).toString().isEmpty()) continue;
            add("database",row.value(0).toString());
            out.nodes.last().key=row.value(1).toString();
        }
    } else if (parent.kind == "connection" && usesPostgresDatabaseCatalogJdbc(profile.driver)) {
        const PostgresCatalogNames names(profile.driver);
        const auto databases = db.execute("SELECT datname,oid::text FROM "+names.object("database")+
            " WHERE datallowconn AND NOT datistemplate AND "+names.builtin("has_database_privilege")+"(datname,'CONNECT') "
            "ORDER BY datname", {1000,1048576,2048}, cancel);
        out.error=databases.error;
        out.cancelled=databases.cancelled;
        out.truncated=databases.truncated || databases.cellTruncated;
        for (const auto& row:databases.rows) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) continue;
            add("database",name);
            out.nodes.last().database=name;
            out.nodes.last().key=row.value(1).toString();
        }
    } else if (parent.kind == "connection" && profile.driver == DatabaseKind::MogDb) {
        const auto database=requirePostgresJdbcDatabase(db,{},cancel);
        add("database",database);
        out.nodes.last().database=database;
    } else if (parent.kind == "connection" ||
               (parent.kind == "database" && (hasGaussDatabaseNode(profile.driver) || usesPostgresDatabaseCatalogJdbc(profile.driver)))) {
        const bool scoped = hasGaussDatabaseNode(profile.driver) || usesPostgresDatabaseCatalogJdbc(profile.driver);
        const auto database = scoped
            ? requirePostgresJdbcDatabase(db,parent.database,cancel,profile.driver) : parent.database;
        const auto rows = load(JdbcMetadata::Schemas);
        if (profile.driver==DatabaseKind::Phoenix) {
            add("functions","函数");
            add("schema","默认 Schema");
            out.nodes.last().schema.clear();
        }
        for (const auto& row : rows.result.rows) {
            const auto name = rows.get(row, "TABLE_SCHEM").toString();
            if (scoped && name.isEmpty()) continue;
            if (profile.driver==DatabaseKind::Phoenix && name.isEmpty()) continue;
            if (isSpanner(profile.driver) && name.isEmpty()) {
                add("schema","默认 Schema");
                out.nodes.last().schema.clear();
            } else {
                add("schema",name);
                if (scoped) out.nodes.last().database=database;
            }
            if((profile.driver==DatabaseKind::XuguDb || profile.driver==DatabaseKind::Inceptor || profile.driver==DatabaseKind::ArgoDb) && !out.nodes.isEmpty() && out.nodes.last().schema==name) {
                const auto catalog=rows.get(row,"TABLE_CATALOG").toString();
                if(!catalog.isEmpty())out.nodes.last().database=catalog;
            }
        }
    } else if (parent.kind == "schema") {
        if (profile.driver!=DatabaseKind::Ignite2 || parent.schema!="SYS") add("tables", "表");
        add("views", "视图");
        if (!isSpanner(profile.driver) && profile.driver!=DatabaseKind::Phoenix && profile.driver!=DatabaseKind::Ignite2) {
            add("functions", "函数");
            add("procedures", "存储过程");
        }
        if(profile.driver==DatabaseKind::Spanner && !parent.schema.isEmpty())add("functions","函数");
        if(supportsCrossDatabaseTriggers(profile.driver))add("triggers","触发器");
        if ((profile.driver==DatabaseKind::H2 && h2MaterializedViews(db.serverVersion())) ||
            profile.driver==DatabaseKind::Redshift || (profile.driver==DatabaseKind::Oscar && oscarMaterializedCatalogAvailable(db,cancel)))
            add("materializedViews","物化视图");
        if (usesPostgresJdbcBindings(profile.driver))
            add("materializedViews", "物化视图");
        else if (profile.driver == DatabaseKind::Db2)
            add("materializedViews", "物化查询表");
        else if (profile.driver==DatabaseKind::GBase8s) add("materializedViews","物化视图");
    } else if (parent.kind == "materializedViews" && profile.driver == DatabaseKind::Db2) {
        return loadDb2Mqts(db, parent, cancel);
    } else if (parent.kind == "materializedViews" && usesRenamedPostgresCatalog(profile.driver)) {
        const auto sql=PostgresCatalogNames(profile.driver).qualifyCatalogSql(
            "SELECT c.relname,c.oid::text,pg_catalog.obj_description(c.oid,'pg_class') "
            "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
            "WHERE n.nspname=? AND c.relkind='m' ORDER BY c.relname");
        const auto views=db.executeBound(sql,{parent.schema},
            {1000,2097152,8192},cancel);
        out.error=views.error;out.cancelled=views.cancelled;out.truncated=views.truncated||views.cellTruncated;
        for (const auto& row:views.rows) {
            if (row.value(0).toString().isEmpty() || !row.value(1).toUInt()) continue;
            add("materializedView",row.value(0).toString(),{},true,row.value(2).toString());
            out.nodes.last().key=row.value(1).toString();
        }
    } else if (parent.kind == "materializedViews" && usesGaussJdbc(profile.driver)) {
        const auto objects = db.executeBound(
            "SELECT c.relname, c.oid::text, CASE WHEN m.ivm THEN 1 ELSE 0 END, CASE WHEN m.needrefresh THEN 1 ELSE 0 END, obj_description(c.oid,'pg_class') "
            "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
            "JOIN pg_catalog.gs_matview m ON m.matviewid=c.oid "
            "WHERE n.nspname=? AND c.relkind='m' ORDER BY c.relname",
            {parent.schema}, {1000, 4 * 1024 * 1024, 8192}, cancel);
        out.error = objects.error;
        out.cancelled = objects.cancelled;
        out.truncated = objects.truncated || objects.cellTruncated;
        for (const auto& row : objects.rows) {
            if (row.value(0).toString().isEmpty()) continue;
            const bool incremental = row.value(2).toBool();
            add("materializedView", row[0].toString(), incremental ? "增量刷新" : "全量刷新",
                true, row.value(4).toString());
            auto& node = out.nodes.last();
            node.key = row[1].toString();
            node.tableProperties["incremental"] = incremental;
            node.tableProperties["needsRefresh"] = row[3];
        }
    } else if (profile.driver==DatabaseKind::Oscar && parent.kind=="materializedViews") {
        return loadOscarMaterializedViews(db,parent,cancel);
    } else if (profile.driver==DatabaseKind::Redshift &&
               QStringList{"tables","views","materializedViews"}.contains(parent.kind)) {
        return loadRedshiftRelations(db,parent,cancel);
    } else if (profile.driver==DatabaseKind::XuguDb && (parent.kind=="tables" || parent.kind=="views")) {
        const bool views=parent.kind=="views";
        const auto result=db.executeBound(views ?
            "SELECT o.VIEW_NAME,o.VIEW_ID,o.COMMENTS,CASE WHEN o.IS_SYS THEN 1 ELSE 0 END FROM ALL_VIEWS o "
            "JOIN ALL_SCHEMAS s ON s.DB_ID=o.DB_ID AND s.SCHEMA_ID=o.SCHEMA_ID "
            "WHERE o.DB_ID=CURRENT_DB_ID AND s.SCHEMA_NAME=? ORDER BY o.VIEW_NAME" :
            "SELECT o.TABLE_NAME,o.TABLE_ID,o.COMMENTS,CASE WHEN o.IS_SYS THEN 1 ELSE 0 END FROM ALL_TABLES o "
            "JOIN ALL_SCHEMAS s ON s.DB_ID=o.DB_ID AND s.SCHEMA_ID=o.SCHEMA_ID "
            "WHERE o.DB_ID=CURRENT_DB_ID AND s.SCHEMA_NAME=? ORDER BY o.TABLE_NAME",
            {parent.schema},{10000,4*1024*1024,4096},cancel);
        out.error=result.error;
        out.cancelled=result.cancelled || cancel->load();
        out.truncated=result.truncated || result.cellTruncated;
        if (!out.error.isEmpty() || out.cancelled) return out;
        for (const auto& row:result.rows) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) continue;
            add(views?"view":"table",name,views?"VIEW":"TABLE",true,row.value(2).toString());
            if (views) out.nodes.last().key=row.value(1).toString();
            out.nodes.last().tableProperties["xuguSystemObject"]=row.value(3).toBool();
        }
    } else if (parent.kind == "tables" || parent.kind == "views") {
        QSet<QString> queryTables;
        QHash<QString, QVariantList> db2TableIdentities;
        if (profile.driver==DatabaseKind::Oscar && oscarMaterializedCatalogAvailable(db,cancel)) {
            const auto materialized=loadOscarMaterializedViews(db,parent,cancel);
            if (materialized.cancelled || !materialized.error.isEmpty() || materialized.truncated) return materialized;
            for (const auto& object:materialized.nodes) queryTables.insert(object.object);
        }
        if (profile.driver == DatabaseKind::Db2) {
            // JCC can describe materialized query tables with an ordinary table type.
            const auto objects = db.executeBound(
                "SELECT TABNAME FROM SYSCAT.TABLES WHERE TYPE='S' AND TABSCHEMA=?",
                {parent.schema}, {10000, 2 * 1024 * 1024, 1024}, cancel);
            out.cancelled = objects.cancelled || cancel->load();
            if (out.cancelled) return out;
            out.error = objects.error;
            if (out.error.isEmpty() && (objects.truncated || objects.cellTruncated))
                out.error = "物化查询表目录超过可区分上限。";
            if (!out.error.isEmpty()) return out;
            for (const auto& row : objects.rows) queryTables.insert(row.value(0).toString());
            if (parent.kind == "tables") {
                const auto tables = optionalRenameMetadata(
                    "SELECT TABNAME,TABLEID,TBSPACEID,CHAR(CREATE_TIME) FROM SYSCAT.TABLES "
                    "WHERE TYPE='T' AND TABSCHEMA=? ORDER BY TABNAME", {parent.schema}, 8 * 1024 * 1024);
                if (tables.cancelled || cancel->load()) { out.cancelled = true; return out; }
                if (tables.error.isEmpty()) {
                    for (const auto& row : tables.rows)
                        if (row.size() == 4) db2TableIdentities.insert(row[0].toString(), {row[1],row[2],row[3]});
                }
            }
        }
        const auto rows = load(JdbcMetadata::Tables);
        for (const auto& row : rows.result.rows) {
            if (((profile.driver==DatabaseKind::Phoenix || usesVerifiedJdbcBaseTables(profile.driver)) && rows.get(row,"TABLE_SCHEM").toString()!=parent.schema) ||
                (isSpanner(profile.driver) && parent.schema.isEmpty() && !rows.get(row,"TABLE_SCHEM").toString().isEmpty()))
                continue;
            const auto nativeType = rows.get(row, "TABLE_TYPE").toString();
            if (queryTables.contains(rows.get(row, "TABLE_NAME").toString()) ||
                (usesPostgresJdbcBindings(profile.driver) && nativeType.contains("MATERIALIZED", Qt::CaseInsensitive)))
                continue;
            const auto type = tableType(nativeType);
            if ((type == "table" && parent.kind == "tables") || (type == "view" && parent.kind == "views")) {
                const auto name = rows.get(row, "TABLE_NAME").toString();
                if (name.isEmpty()) continue;
                add(type, name, nativeType, true, rows.get(row, "REMARKS").toString());
                if (const auto identity = db2TableIdentities.value(name); type == "table" && !identity.isEmpty())
                    out.nodes.last().tableProperties["db2TableRenameIdentity"] = identity;
            }
        }
    } else if (parent.kind == "materializedView" &&
               (usesPostgresJdbcBindings(profile.driver) || profile.driver == DatabaseKind::Db2 ||
                profile.driver==DatabaseKind::Snowflake || profile.driver==DatabaseKind::DatabricksSql || profile.driver==DatabaseKind::Oscar || profile.driver==DatabaseKind::Redshift || profile.driver==DatabaseKind::H2)) {
        add("columns", "字段");
        if (profile.driver==DatabaseKind::H2) out.nodes.last().tableProperties["h2MaterializedColumns"]=true;
        if (profile.driver==DatabaseKind::DatabricksSql) out.nodes.last().tableProperties["databricksRelationKind"]=parent.kind;
    } else if (parent.kind == "table" || parent.kind == "view") {
        add("columns", "字段");
        if (profile.driver==DatabaseKind::Ignite2 && parent.kind=="table") {
            add("primaryKeys","主键");
            add("indexes","索引");
        }
        if(supportsCrossDatabaseTriggers(profile.driver))add("triggers","触发器");
        if (usesGaussJdbc(profile.driver) && parent.kind == "table")
            add("constraints", "约束");
        if (profile.driver==DatabaseKind::DatabricksSql) {
            out.nodes.last().tableProperties["databricksRelationKind"]=parent.kind;
            if (parent.kind=="table" && parent.database!="hive_metastore") {
                add("indexes","主键");
                add("foreignKeys","外键");
                add("checks","检查");
            }
        }
        if (profile.driver==DatabaseKind::Teradata && parent.kind=="table") {
            add("indexes","索引");
            add("foreignKeys","外键");
            add("checks","检查");
        }
        if (isInterSystems(profile.driver) && parent.kind=="table") {
            add("primaryKeys","主键"); add("indexes","索引");
            add("foreignKeys","外键");
        }
        if (profile.driver==DatabaseKind::Phoenix && parent.kind=="table") add("indexes","索引");
        if ((profile.driver==DatabaseKind::Vertica || profile.driver==DatabaseKind::Exasol) && parent.kind=="table") {
            add("foreignKeys","外键");
            if (profile.driver==DatabaseKind::Vertica) add("checks","检查");
        }
        if ((hasJdbcTableObjects(profile.driver) || profile.driver==DatabaseKind::SapHana || isSpanner(profile.driver) || profile.driver==DatabaseKind::Snowflake) && parent.kind == "table") {
            add("indexes", "索引");
            add("foreignKeys", "外键");
            add("checks", "检查");
        }
    } else if (profile.driver==DatabaseKind::Ignite2 && (parent.kind=="primaryKeys" || parent.kind=="indexes")) {
        auto relation=parent;
        relation.kind="table";
        const auto table=readTableDefinition(db,profile,relation,cancel);
        if (parent.kind=="primaryKeys") {
            if (!table.primaryKeyName.isEmpty()) add("primaryKey",table.primaryKeyName,"PRIMARY KEY",false);
        } else {
            for (const auto& index:table.objects) add("index",index.name,index.expression,false);
        }
    } else if (isInterSystems(profile.driver) && QStringList{"indexes","foreignKeys","primaryKeys"}.contains(parent.kind)) {
        auto relation=parent;
        relation.kind="table";
        const auto table=readInterSystemsTable(db,profile,relation,cancel,true);
        if (parent.kind=="primaryKeys") {
            if (!table.primaryKeyName.isEmpty()) add("primaryKey",table.primaryKeyName,"PRIMARY KEY",false);
        } else {
            const auto kind=parent.kind=="indexes"?TableObjectKind::Index:
                parent.kind=="foreignKeys"?TableObjectKind::ForeignKey:TableObjectKind::Check;
            for (const auto& object:table.objects)
                if (object.kind==kind) add(tableObjectKindKey(kind),object.name,object.expression,false);
        }
    } else if (profile.driver==DatabaseKind::Phoenix && parent.kind=="indexes") {
        auto relation=parent;
        relation.kind="table";
        const auto table=readTableDefinition(db,profile,relation,cancel);
        if (!table.primaryKeyName.isEmpty()) add("primaryKey",table.primaryKeyName,"PRIMARY KEY",false);
        for (const auto& index:table.objects)
            add("index",index.name,index.method+" "+index.comment,false);
    } else if (profile.driver==DatabaseKind::Teradata &&
               (parent.kind=="indexes" || parent.kind=="foreignKeys" || parent.kind=="checks")) {
        auto relation=parent;
        relation.kind="table";
        const auto definition=readTableDefinition(db,profile,relation,cancel);
        const auto kind=parent.kind=="indexes"?TableObjectKind::Index:
            parent.kind=="foreignKeys"?TableObjectKind::ForeignKey:TableObjectKind::Check;
        if (kind==TableObjectKind::Index && !definition.primaryKeyName.isEmpty())
            add("primaryKey",definition.primaryKeyName,"PRIMARY KEY",false);
        for (const auto& object:definition.objects)
            if (object.kind==kind) add(tableObjectKindKey(kind),object.name,object.expression,false);
    } else if ((profile.driver==DatabaseKind::Vertica || profile.driver==DatabaseKind::Exasol) &&
               (parent.kind=="foreignKeys" || parent.kind=="checks")) {
        auto relation=parent;
        relation.kind="table";
        const auto definition=readTableDefinition(db,profile,relation,cancel);
        const auto kind=parent.kind=="foreignKeys"?TableObjectKind::ForeignKey:TableObjectKind::Check;
        for (const auto& object:definition.objects)
            if (object.kind==kind) add(tableObjectKindKey(kind),object.name,object.expression,false);
    } else if ((hasJdbcTableObjects(profile.driver) || profile.driver==DatabaseKind::SapHana || isSpanner(profile.driver) || profile.driver==DatabaseKind::Snowflake || profile.driver==DatabaseKind::DatabricksSql) &&
               (parent.kind == "indexes" || parent.kind == "foreignKeys" || parent.kind == "checks")) {
        auto relation=parent;
        relation.kind="table";
        const auto table = readTableDefinition(db, profile,
            (profile.driver==DatabaseKind::SapHana || isSpanner(profile.driver) || profile.driver==DatabaseKind::Snowflake || profile.driver==DatabaseKind::DatabricksSql) ? relation : parent, cancel);
        const auto kind = parent.kind == "indexes" ? TableObjectKind::Index :
                          parent.kind == "foreignKeys" ? TableObjectKind::ForeignKey : TableObjectKind::Check;
        if (kind == TableObjectKind::Index && !table.primaryKeyName.isEmpty())
            add("primaryKey", table.primaryKeyName, "PRIMARY KEY", false);
        QHash<QString, QVector<QVector<QVariant>>> db2Indexes;
        if (kind == TableObjectKind::Index && profile.driver == DatabaseKind::Db2 &&
            parent.tableProperties.contains("db2TableRenameIdentity")) {
            const auto indexes = optionalRenameMetadata(
                "SELECT INDNAME,INDSCHEMA,IID,INDEX_OBJECTID,CHAR(CREATE_TIME),SYSTEM_REQUIRED "
                "FROM SYSCAT.INDEXES WHERE TABSCHEMA=? AND TABNAME=?", {parent.schema,parent.object}, 2 * 1024 * 1024);
            if (indexes.cancelled || cancel->load()) { out.cancelled = true; return out; }
            if (indexes.error.isEmpty() && !indexes.truncated && !indexes.cellTruncated) {
                for (const auto& row : indexes.rows)
                    if (row.size() == 6) db2Indexes[row[0].toString()] << row;
            }
        }
        for (const auto& object : table.objects) {
            if (object.kind != kind || object.name.isEmpty()) continue;
            add(tableObjectKindKey(kind), object.name, object.expression, false);
            if (profile.driver==DatabaseKind::Snowflake && !object.protectedReason.isEmpty())
                out.nodes.last().tableProperties["snowflakeProtectedReason"]=object.protectedReason;
            const auto matching = db2Indexes.value(object.name);
            if (matching.size() != 1 || matching.front().value(5).isNull() ||
                matching.front().value(5).toInt() != 0) continue;
            const auto& index = matching.front();
            auto indexScope = out.nodes.last();
            indexScope.schema = index[1].toString();
            if (indexScope.schema.isEmpty() || isSystemCatalogNode(profile.driver, indexScope)) continue;
            out.nodes.last().tableProperties["db2IndexRenameSchema"] = index[1];
            out.nodes.last().tableProperties["db2IndexRenameIdentity"] = QVariantList{index[2],index[3],index[4]};
        }
    } else if (parent.kind == "columns") {
        if (profile.driver==DatabaseKind::DatabricksSql) {
            auto relation=parent;
            relation.kind=parent.tableProperties.value("databricksRelationKind","table").toString();
            const auto table=readDatabricksTable(db,profile,relation,cancel,false);
            for (const auto& column:table.columns) add("column",column.name,column.type,false,column.comment);
            return out;
        }
        if (profile.driver==DatabaseKind::Snowflake) {
            const auto description=db.execute("DESCRIBE TABLE "+snowflakeQualifiedName(profile,parent),
                {4096,8*1024*1024,8192},cancel);
            const Rows rows(description);
            out.cancelled=description.cancelled;
            out.truncated=description.truncated || description.cellTruncated;
            for (const auto& row:description.rows)
                add("column",rows.get(row,"NAME").toString(),rows.get(row,"TYPE").toString(),false,
                    rows.get(row,"COMMENT").toString());
            return out;
        }
        const auto rows = load(JdbcMetadata::Columns);
        for (const auto& row : rows.result.rows)
            add("column", rows.get(row, "COLUMN_NAME").toString(), columnType(rows, row), false,
                rows.get(row, "REMARKS").toString());
    } else if(parent.kind=="function" || parent.kind=="procedure") {
        add("parameters","参数");
        out.nodes.last().tableProperties["routineKind"]=parent.kind;
    } else if(parent.kind=="parameters") {
        if (profile.driver==DatabaseKind::DatabricksSql) {
            auto routine=parent;
            routine.kind=routine.tableProperties.value("routineKind","function").toString();
            out.nodes=readDatabricksSource(db,profile,routine,cancel).parameters;
            return out;
        }
        const bool function=parent.tableProperties.value("routineKind").toString()=="function";
        const auto rows=load(function?JdbcMetadata::FunctionColumns:JdbcMetadata::ProcedureColumns);
        for(const auto& row:rows.result.rows) {
            const auto specific=rows.get(row,"SPECIFIC_NAME").toString();
            if(!parent.key.isEmpty() && specific!=parent.key)continue;
            const auto columnType=rows.get(row,"COLUMN_TYPE").toInt();
            const auto mode=columnType==1?QString("IN"):columnType==2?QString("INOUT"):
                columnType==(function?3:4)?QString("OUT"):columnType==(function?4:5)?QString("RETURN"):QString("RESULT");
            auto name=rows.get(row,"COLUMN_NAME").toString();
            if(name.isEmpty())name=mode=="RETURN"?QString("RETURN"):"arg_"+rows.get(row,"ORDINAL_POSITION").toString();
            add("parameter",name,mode+" "+rows.get(row,"TYPE_NAME").toString(),false,rows.get(row,"REMARKS").toString());
        }
    } else if (profile.driver==DatabaseKind::Phoenix && parent.kind=="functions") {
        const auto result=db.execute(
            "SELECT FUNCTION_NAME,RETURN_TYPE FROM SYSTEM.\"FUNCTION\" WHERE TENANT_ID IS NULL AND TYPE IS NULL AND ARG_POSITION IS NULL ORDER BY FUNCTION_NAME",
            {10000,8*1024*1024,8192},cancel);
        out.error=result.error;
        out.cancelled=result.cancelled;
        out.truncated=result.truncated || result.cellTruncated;
        for (const auto& row:result.rows) {
            const auto name=row.value(0).toString();
            if (name.isEmpty()) continue;
            add("function",name,row.value(1).toString(),false);
            out.nodes.last().object=name;
        }
    } else if (parent.kind == "functions" || parent.kind == "procedures") {
        const bool functions = parent.kind == "functions";
        const auto rows = load(functions ? JdbcMetadata::Functions : JdbcMetadata::Procedures);
        for (const auto& row : rows.result.rows) {
            const auto name = rows.get(row, functions ? "FUNCTION_NAME" : "PROCEDURE_NAME").toString();
            if(name.isEmpty())continue;
            const auto specific=rows.get(row,"SPECIFIC_NAME").toString();
            add(functions ? "function" : "procedure", name, specific, true, rows.get(row, "REMARKS").toString());
            if(!out.nodes.isEmpty()) {
                out.nodes.last().key=specific;
                out.nodes.last().tableProperties["routineKind"]=functions?"function":"procedure";
                out.nodes.last().tableProperties["jdbcSpecificName"]=specific;
            }
        }
    }
    return out;
}

TableDefinition readJdbcTable(Database& db, const CatalogNode& node, const Cancellation& cancel, bool readPrimaryKeys, bool exactScope) {
    TableDefinition out;
    out.node = node;
    out.exists = true;
    const auto columns = query(db, JdbcMetadata::Columns, node.schema, node.object, 512, cancel);
    const auto keys = readPrimaryKeys ? query(db, JdbcMetadata::PrimaryKeys, node.schema, node.object, 512, cancel) : Rows(QueryResult{});
    for (auto result : {&columns.result, &keys.result})
        if (result->truncated || result->cellTruncated || result->cancelled)
            throw std::runtime_error("JDBC 表结构读取不完整");
    if (columns.result.rows.isEmpty())
        throw std::runtime_error("未读取到表字段");
    QHash<QString, int> primary;
    for (const auto& row : keys.result.rows) {
        if (exactScope && (keys.get(row,"TABLE_SCHEM").toString()!=node.schema ||
            (keys.has("TABLE_NAME") && keys.get(row,"TABLE_NAME").toString()!=node.object))) continue;
        primary.insert(keys.get(row, "COLUMN_NAME").toString(), keys.get(row, "KEY_SEQ").toInt());
        out.primaryKeyName = keys.get(row, "PK_NAME").toString();
    }
    for (const auto& row : columns.result.rows) {
        if (exactScope && (columns.get(row,"TABLE_SCHEM").toString()!=node.schema ||
            (columns.has("TABLE_NAME") && columns.get(row,"TABLE_NAME").toString()!=node.object))) continue;
        TableColumn field;
        field.originalName = field.name = columns.get(row, "COLUMN_NAME").toString();
        field.type = columnType(columns, row);
        field.primaryKey = primary.value(field.name);
        field.nullable = !field.primaryKey && columns.get(row, "NULLABLE").toInt() != 0;
        field.defaultExpression = columns.get(row, "COLUMN_DEF").toString();
        field.comment = columns.get(row, "REMARKS").toString();
        field.autoIncrement = columns.get(row, "IS_AUTOINCREMENT").toString() == "YES";
        if (field.autoIncrement || columns.get(row, "IS_GENERATEDCOLUMN").toString() == "YES")
            field.protectedReason = "已有标识或生成字段请通过 SQL 编辑";
        out.columns << std::move(field);
    }
    if (out.columns.isEmpty()) throw std::runtime_error("未读取到所选 Schema 的字段");
    out.detailsLoaded = true;
    return out;
}

bool isPrestoSqlMaterializedStorage(const QString& name) {
    static const QRegularExpression storage(R"(\Ast_[0-9a-f]{32}\z)",QRegularExpression::CaseInsensitiveOption);
    return storage.match(name).hasMatch();
}

QueryResult readPrestoSqlMaterializedViews(Database& db,const CatalogNode& node,
                                          QueryLimits limits,const Cancellation& cancel) {
    using K=DatabaseKind;
    QueryResult result;
    result.columns=QStringList{"name"};
    if (node.database.isEmpty() || node.schema.isEmpty()) {
        result.error="请选择完整的 Catalog 与 Schema。";
        return result;
    }
    const auto catalog=quoteIdentifier(node.database,K::PrestoSql);
    const auto schema=quoteIdentifier(node.schema,K::PrestoSql);
    // Release 350 lists Iceberg materializations among base tables without a
    // typed materialized-view catalog. Inspect only entries with no table columns.
    const auto directory=db.executeBound("SELECT table_name FROM "+catalog+
        ".information_schema.tables WHERE table_schema=? AND table_type='BASE TABLE' AND table_name NOT IN "
        "(SELECT table_name FROM "+catalog+".information_schema.columns WHERE table_schema=?) ORDER BY table_name",
        {node.schema,node.schema},limits,cancel);
    if (!directory.error.isEmpty() || directory.cancelled || directory.truncated || directory.cellTruncated) return directory;
    for (const auto& row : directory.rows) {
        if (cancel->load()) { result.cancelled=true; return result; }
        const auto name=row.value(0).toString();
        if (name.isEmpty() || isPrestoSqlMaterializedStorage(name)) continue;
        const auto ddl=db.execute("SHOW CREATE MATERIALIZED VIEW "+catalog+"."+schema+"."+
            quoteIdentifier(name,K::PrestoSql),{2,4*1024*1024,1048576},cancel);
        if (ddl.cancelled) { result.cancelled=true; return result; }
        if (!ddl.error.isEmpty()) {
            if (ddl.error.contains("not a materialized view",Qt::CaseInsensitive) ||
                ddl.error.contains("does not exist",Qt::CaseInsensitive)) continue;
            result.error=ddl.error;
            return result;
        }
        if (ddl.rows.size()!=1 || ddl.truncated || ddl.cellTruncated) { result.truncated=true; return result; }
        if (ddl.rows.front().value(0).toString().startsWith("CREATE MATERIALIZED VIEW ",Qt::CaseInsensitive))
            result.rows << QVector<QVariant>{name};
    }
    return result;
}

bool trinoScalarType(const QString& type) {
    static const QRegularExpression scalar(
        R"(\A(?:tinyint|smallint|integer|bigint|real|double|boolean|date|uuid|ipaddress|varbinary|decimal\([0-9]{1,2},\s*[0-9]{1,2}\)|(?:varchar|char)(?:\([0-9]{1,10}\))?|(?:time|timestamp)(?:\([0-9]{1,2}\))?(?: with time zone)?)\z)",
        QRegularExpression::CaseInsensitiveOption);
    return scalar.match(type).hasMatch();
}

QueryResult readTrinoMaterializedViews(Database& db, const QString& catalog, const QString& schema,
                                       QueryLimits limits, const Cancellation& cancel) {
    const auto literal = [](QString value) { return "'" + value.replace('\'', "''") + "'"; };
    try {
        return db.execute("SELECT schema_name, name, comment FROM system.metadata.materialized_views "
                          "WHERE catalog_name = " + literal(catalog) +
                          (schema.isEmpty() ? QString{} : " AND schema_name = " + literal(schema)) +
                          " ORDER BY schema_name, name", limits, cancel);
    } catch (const std::exception& error) {
        QueryResult result;
        result.cancelled = cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(error.what());
        return result;
    }
}

MetadataSnapshot collectTrinoMetadata(Database& db, const ConnectionProfile& profile, const QString& schema,
                                     const Cancellation& cancel, bool allSchemas) {
    MetadataSnapshot out;
    out.profileId = profile.id;
    out.identity = metadataIdentity(profile);
    out.database = profile.database;
    out.schema = schema;
    out.driver = profile.driver;
    out.key = metadataKey(profile, profile.database, schema);
    out.serverVersion = db.serverVersion();
    out.caseSensitive = false;

    const auto execute = [&](const QString& statement, int rows) {
        auto result = db.execute(statement, {rows, 8 * 1024 * 1024, 8192}, cancel);
        if (result.cancelled || cancel->load()) throw std::runtime_error("Trino metadata refresh cancelled");
        if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
        return result;
    };
    const auto sessionNamespace = [&](JdbcMetadata kind) {
        const auto result = db.jdbcMetadata(kind, {}, {}, {1, 2048, 512}, cancel);
        if (result.cancelled || cancel->load()) throw std::runtime_error("Trino metadata refresh cancelled");
        if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
        if (result.truncated || result.cellTruncated) throw std::runtime_error("Trino session namespace was truncated");
        return result.rows.value(0).value(0).toString();
    };
    const auto actualCatalog = profile.database.isEmpty() ? sessionNamespace(JdbcMetadata::CurrentCatalog) : profile.database;
    const auto active = schema.isEmpty() ? sessionNamespace(JdbcMetadata::CurrentSchema) : schema;
    if (actualCatalog.isEmpty() || (!allSchemas && active.isEmpty())) return out;
    if (!active.isEmpty()) out.searchPath << active;

    auto schemaLiteral = active;
    schemaLiteral.replace('\'', "''");
    const auto scopeFilter = allSchemas ? QString{} : " WHERE table_schema = '" + schemaLiteral + "'";
    const auto prefix = quoteIdentifier(actualCatalog, profile.driver) + ".information_schema.";
    const auto addNamespace = [&](const QString &kind, const QString &catalog, const QString &owner, const QString &name) {
        if (name.isEmpty()) return;
        MetadataObject entry;
        entry.kind = kind;
        entry.database = catalog;
        entry.schema = owner;
        entry.name = name;
        entry.key = kind + ':' + name;
        out.objects.push_back(std::move(entry));
    };
    const auto catalogs = db.execute("SHOW CATALOGS", {2000, 256 * 1024, 8192}, cancel);
    const auto schemas = db.execute("SELECT schema_name FROM " + prefix + "schemata ORDER BY schema_name",
                                    {2000, 256 * 1024, 8192}, cancel);
    if (cancel->load() || catalogs.cancelled || schemas.cancelled)
        throw std::runtime_error("Trino metadata refresh cancelled");
    QSet<QString> catalogNames{actualCatalog}, schemaNames;
    if (!active.isEmpty()) schemaNames.insert(active);
    if (catalogs.error.isEmpty())
        for (const auto &row : catalogs.rows) catalogNames.insert(row.value(0).toString());
    if (schemas.error.isEmpty())
        for (const auto &row : schemas.rows) schemaNames.insert(row.value(0).toString());
    const auto tables = execute("SELECT table_schema, table_name, table_type FROM " + prefix + "tables" +
                                 scopeFilter + " ORDER BY table_schema, table_name", 20000);
    const auto columns = execute("SELECT table_schema, table_name, column_name, data_type, ordinal_position FROM " +
                                 prefix + "columns" + scopeFilter + " ORDER BY table_schema, table_name, ordinal_position", 50000);
    QHash<QPair<QString,QString>, QString> viewComments;
    bool materializationsComplete = false;
    if (profile.driver == DatabaseKind::Trino) {
        const auto views = readTrinoMaterializedViews(db, actualCatalog, allSchemas ? QString{} : active,
                                                     {20000, 8 * 1024 * 1024, 8192}, cancel);
        if (views.cancelled || cancel->load()) throw std::runtime_error("Trino metadata refresh cancelled");
        if (views.error.isEmpty()) {
            materializationsComplete = !views.truncated && !views.cellTruncated;
            for (const auto &row : views.rows)
                viewComments.insert({row.value(0).toString(), row.value(1).toString()}, row.value(2).toString());
        }
    }
    QHash<QPair<QString,QString>, int> relations;
    for (const auto &row : tables.rows) {
        if (cancel->load()) throw std::runtime_error("Trino metadata refresh cancelled");
        MetadataObject object;
        object.database = actualCatalog;
        object.schema = row.value(0).toString();
        schemaNames.insert(object.schema);
        object.name = row.value(1).toString();
        object.kind = tableType(row.value(2).toString());
        const auto materialized = viewComments.constFind({object.schema, object.name});
        if (materialized != viewComments.cend()) {
            object.kind = "materializedView";
            object.type = "MATERIALIZED VIEW";
            object.comments = materialized.value();
        } else if (object.kind == "view" || materializationsComplete) {
            object.type = row.value(2).toString();
        }
        object.key = object.kind + ':' + object.schema + ':' + object.name;
        relations.insert({object.schema, object.name}, out.objects.size());
        out.objects << std::move(object);
    }
    for (const auto &row : columns.rows) {
        if (cancel->load()) throw std::runtime_error("Trino metadata refresh cancelled");
        const auto found = relations.constFind({row.value(0).toString(), row.value(1).toString()});
        if (found != relations.cend())
            out.objects[*found].columns << MetadataColumn{row.value(2).toString(), row.value(3).toString(),
                                                          {}, row.value(4).toInt()};
    }
    auto sortedCatalogs = catalogNames.values(), sortedSchemas = schemaNames.values();
    std::sort(sortedCatalogs.begin(), sortedCatalogs.end());
    std::sort(sortedSchemas.begin(), sortedSchemas.end());
    for (const auto &name : sortedCatalogs) addNamespace("database", name, {}, name);
    for (const auto &name : sortedSchemas) addNamespace("schema", actualCatalog, name, name);
    const bool customSession = profile.http.enabled || !profile.advanced.initialSql.trimmed().isEmpty();
    out.tablesComplete = !customSession && !tables.truncated && !tables.cellTruncated;
    out.columnsComplete = !customSession && !columns.truncated && !columns.cellTruncated;
    prepareMetadataTypeFacts(out, cancel);
    if (cancel->load()) throw std::runtime_error("Trino metadata refresh cancelled");
    out.refreshedMs = QDateTime::currentMSecsSinceEpoch();
    out.verified = true;
    return out;
}

MetadataSnapshot collectJdbcMetadata(Database& db, const ConnectionProfile& p, const QString& schema,
                                    const Cancellation& cancel, bool allSchemas) {
    MetadataSnapshot out;
    out.profileId = p.id;
    out.identity = metadataIdentity(p);
    const bool scopedPostgres=hasGaussDatabaseNode(p.driver) || usesPostgresDatabaseCatalogJdbc(p.driver);
    const PostgresCatalogNames names(p.driver);
    out.database = scopedPostgres ? requirePostgresJdbcDatabase(db,p.database,cancel,p.driver) : p.database;
    out.schema = schema;
    out.driver = p.driver;
    out.key = metadataKey(p, p.database, schema);
    out.serverVersion = db.serverVersion();
    const bool manualSearch=allSchemas && (isInterSystems(p.driver) || isManualJdbc(p.driver) || scopedPostgres);
    const auto current = schema.isEmpty() && !manualSearch ? activeSchema(db, p.driver, cancel) : schema;
    if ((current.isEmpty() && !manualSearch && !isSpanner(p.driver)) || cancel->load())
        return out;
    if (!current.isEmpty()) out.searchPath = QStringList{current};
    out.caseSensitive = p.driver == DatabaseKind::Db2 || p.driver == DatabaseKind::HsqlDb || p.driver == DatabaseKind::Derby;
    if (p.driver == DatabaseKind::OpenGauss) {
        try {
            const auto settings = db.execute("SELECT version(), current_setting('sql_compatibility')",
                                             {1, 8192, 4096}, cancel);
            if (settings.error.isEmpty() && !settings.cancelled && !settings.truncated && !settings.cellTruncated &&
                settings.rows.size() == 1 && settings.rows.front().size() == 2) {
                const auto version = settings.rows.front()[0].toString();
                if (!openGaussVersionNumber(version).isEmpty()) out.serverVersion = version;
                out.openGaussMode = sql::compiler::parseOpenGaussMode(
                    settings.rows.front()[1].toString().trimmed().toStdString());
            }
        } catch (const std::exception&) {
            if (cancel->load()) throw;
        }
    }
    if (p.driver == DatabaseKind::Db2 || scopedPostgres) {
        const auto addSchema = [&](const QString& name) {
            MetadataObject object;
            object.database = out.database;
            object.schema = object.name = name;
            object.kind = "schema";
            object.key = "schema:" + name;
            out.objects << std::move(object);
        };
        if (!current.isEmpty()) addSchema(current);
        try {
            if (!scopedPostgres) out.db2Aggregates = db2AggregateOptions(db, cancel);
            const auto schemas = query(db, JdbcMetadata::Schemas, {}, {}, 5000, cancel);
            for (const auto& row : schemas.result.rows) {
                const auto name = schemas.get(row, "TABLE_SCHEM").toString();
                if (!name.isEmpty() && name != current)
                    addSchema(name);
            }
        } catch (const std::exception&) {
            if (cancel->load()) throw;
        }
    }
    const auto scope = p.driver==DatabaseKind::Teradata && !p.database.isEmpty()?p.database:allSchemas ? QString{} : current;
    auto tables = query(db, JdbcMetadata::Tables, scope, {}, 20000, cancel);
    QSet<QPair<QString,QString>> h2Views,h2Storage;
    if (p.driver==DatabaseKind::H2 && h2MaterializedViews(out.serverVersion)) {
        const auto views=db.executeBound("SELECT TABLE_SCHEMA,TABLE_NAME FROM INFORMATION_SCHEMA.TABLES "
            "WHERE TABLE_CLASS='org.h2.table.MaterializedView'"+QString(scope.isEmpty()?"":" AND TABLE_SCHEMA=?"),
            scope.isEmpty()?QVector<QVariant>{}:QVector<QVariant>{scope},{10000,4*1024*1024,8192},cancel);
        if (views.cancelled || cancel->load()) throw std::runtime_error("H2 metadata refresh cancelled");
        if (!views.error.isEmpty() || views.truncated || views.cellTruncated)
            throw std::runtime_error("无法完整区分 H2 表和物化视图。");
        for (const auto& row:views.rows) {
            const auto owner=row.value(0).toString(),name=row.value(1).toString();
            h2Views.insert({owner,name});
            h2Storage.insert({owner,name+"$1"});
        }
    }
    // H2 2.3's broad JDBC getColumns dereferences a null column array
    // for the wrapper. Read only exact relations when wrappers exist.
    const auto columns = h2Views.isEmpty() ? query(db, JdbcMetadata::Columns, scope, {}, 50000, cancel) :
        Rows{QueryResult{}};
    out.tablesComplete = !tables.result.truncated && !tables.result.cancelled && !tables.result.cellTruncated;
    out.columnsComplete = !columns.result.truncated && !columns.result.cancelled && !columns.result.cellTruncated;
    QHash<QPair<QString, QString>, int> relations;
    for (const auto& row : tables.result.rows) {
        MetadataObject object;
        object.database = out.database;
        object.schema = tables.get(row, "TABLE_SCHEM").toString();
        const auto upperSchema = object.schema.toUpper();
        if (allSchemas && !isInterSystems(p.driver) && systemSchema(upperSchema) &&
            upperSchema != current.toUpper())
            continue;
        object.name = tables.get(row, "TABLE_NAME").toString();
        const auto nativeType=tables.get(row,"TABLE_TYPE").toString();
        if (h2Storage.contains({object.schema,object.name})) continue;
        object.kind = h2Views.contains({object.schema,object.name}) ||
            (scopedPostgres && nativeType.contains("MATERIALIZED",Qt::CaseInsensitive))
            ? QString("materializedView") : tableType(nativeType);
        object.key = object.kind + ":" + object.schema + ":" + object.name;
        object.comments = tables.get(row,"REMARKS").toString();
        relations.insert({object.schema, object.name}, out.objects.size());
        out.objects << std::move(object);
    }
    if (scopedPostgres) {
        const auto views=db.executeBound(
            "SELECT n.nspname,c.relname FROM " +
            (hasGaussDatabaseNode(p.driver) ? "pg_catalog.gs_matview m JOIN pg_catalog.pg_class c ON c.oid=m.matviewid" : names.object("class") + " c") +
            " JOIN " + names.object("namespace") + " n ON n.oid=c.relnamespace WHERE c.relkind='m'" +
            QString(scope.isEmpty() ? "" : " AND n.nspname=?")+" ORDER BY n.nspname,c.relname",
            scope.isEmpty() ? QVector<QVariant>{} : QVector<QVariant>{scope},{2000,2097152,2048},cancel);
        if (!views.error.isEmpty() || views.truncated || views.cellTruncated) out.tablesComplete=false;
        for (const auto& row:views.rows) {
            const auto owner=row.value(0).toString();
            const auto name=row.value(1).toString();
            if (owner.isEmpty() || name.isEmpty()) continue;
            const auto existing=relations.constFind({owner,name});
            if (existing!=relations.cend()) {
                auto& object=out.objects[*existing];
                object.kind="materializedView";
                object.key=metadataObjectFingerprint(object.kind,owner,name);
                continue;
            }
            MetadataObject object;
            object.database=out.database;
            object.kind="materializedView";
            object.schema=owner;
            object.name=name;
            object.key=metadataObjectFingerprint(object.kind,owner,name);
            relations.insert({owner,name},out.objects.size());
            out.objects<<std::move(object);
        }
    }
    for (const auto& row : columns.result.rows) {
        const auto location = relations.constFind({columns.get(row, "TABLE_SCHEM").toString(),
                                                   columns.get(row, "TABLE_NAME").toString()});
        if (location != relations.cend()) {
            auto &object = out.objects[*location];
            MetadataColumn field{columns.get(row, "COLUMN_NAME").toString(),
                columnType(columns, row), {}, columns.get(row, "ORDINAL_POSITION").toInt()};
            if (p.driver == DatabaseKind::Derby && object.kind == "table") {
                field.nonNullKnown = columns.get(row, "IS_NULLABLE").toString() == "NO";
                if (columns.get(row, "IS_GENERATEDCOLUMN").toString() == "YES") {
                    field.derbyGeneration = DerbyColumnGeneration::Expression;
                } else if (columns.get(row, "IS_AUTOINCREMENT").toString() == "YES") {
                    const auto defaultValue = columns.get(row, "COLUMN_DEF").toString();
                    // Derby's JDBC driver reports a descriptor only for identity columns.
                    if (defaultValue.startsWith("AUTOINCREMENT:"))
                        field.derbyGeneration = DerbyColumnGeneration::IdentityAlways;
                    else if (defaultValue == "GENERATED_BY_DEFAULT")
                        field.derbyGeneration = DerbyColumnGeneration::IdentityByDefault;
                }
            }
            field.comments=columns.get(row,"REMARKS").toString();
            object.columns.push_back(std::move(field));
        }
    }
    if (!h2Views.isEmpty()) {
        qsizetype count=0;
        for (auto& object:out.objects) {
            if (!(object.kind=="table" || object.kind=="view" || object.kind=="materializedView")) continue;
            if (++count>2000) { out.columnsComplete=false; break; }
            CatalogNode node;
            node.kind=object.kind;node.object=object.name;node.schema=object.schema;
            try {
                const auto definition=object.kind=="materializedView" ?
                    readH2MaterializedColumns(db,p,node,cancel) : readJdbcTable(db,node,cancel);
                for (const auto& field:definition.columns)
                    object.columns<<MetadataColumn{field.name,field.type,field.comment,int(object.columns.size())};
            } catch (const std::exception&) {
                if (cancel->load()) throw;
                out.columnsComplete=false;
            }
        }
    }
    if (p.driver == DatabaseKind::HsqlDb && !cancel->load()) {
        try {
            appendHsqlDbTemporalMetadata(db, out, scope, relations, cancel);
        } catch (const std::exception&) {
            if (cancel->load()) throw;
        }
    }
    // Driver support for routine metadata varies. Include positive results without
    // making missing-routine claims in an incomplete catalog.
    QSet<QString> routineKeys;
    if (scopedPostgres) {
        const auto routines=db.executeBound(
            "SELECT n.nspname,p.proname,p.prokind::text,p.oid::text,p.pronargs,p.pronargdefaults,"
            "CASE WHEN p.provariadic<>0 THEN 1 ELSE 0 END FROM " + names.object("proc") + " p "
            "JOIN " + names.object("namespace") + " n ON n.oid=p.pronamespace "
            "WHERE p.prokind IN ('f','p') AND " +
            (p.driver==DatabaseKind::Kingbase
                ? "NOT EXISTS(SELECT 1 FROM sys_catalog.sys_package k WHERE k.pkgnamespace=n.oid "
                  "AND (p.oid=ANY(k.pkgspecfuncs) OR p.oid=ANY(k.pkgbodyfuncs)))"
                : p.driver==DatabaseKind::UxDb ? "TRUE" : "p.propackageid=0") +
            " AND LOWER(n.nspname) NOT IN ('" + names.schema + "','information_schema')" +
            QString(scope.isEmpty() ? "" : " AND n.nspname=?")+" ORDER BY n.nspname,p.proname,p.oid",
            scope.isEmpty() ? QVector<QVariant>{} : QVector<QVariant>{scope},{5000,4194304,2048},cancel);
        out.routinesComplete=routines.error.isEmpty() && !routines.truncated && !routines.cellTruncated && !routines.cancelled;
        for (const auto& row:routines.rows) {
            if (!row.value(3).toUInt()) continue;
            MetadataObject object;
            object.database=out.database;
            object.schema=row.value(0).toString();
            object.name=row.value(1).toString();
            object.kind=row.value(2).toString()=="p" ? "procedure" : "function";
            object.key=metadataObjectFingerprint(object.kind,object.schema,row.value(3).toString());
            object.maxArgs=row.value(4).toInt();
            object.minArgs=qMax(0,object.maxArgs-row.value(5).toInt());
            object.variadic=row.value(6).toBool();
            out.objects<<std::move(object);
        }
    } else if (p.driver!=DatabaseKind::Kylin) for (auto kind : {JdbcMetadata::Functions, JdbcMetadata::Procedures}) {
        try {
            const auto rows = query(db, kind, scope, {}, 5000, cancel);
            const bool function = kind == JdbcMetadata::Functions;
            for (const auto& row : rows.result.rows) {
                MetadataObject object;
                object.database = out.database;
                object.kind = function ? "function" : "procedure";
                object.schema = rows.get(row, function ? "FUNCTION_SCHEM" : "PROCEDURE_SCHEM").toString();
                object.name = rows.get(row, function ? "FUNCTION_NAME" : "PROCEDURE_NAME").toString();
                const auto specific=rows.get(row,"SPECIFIC_NAME").toString();
                object.key = object.kind + ":" + object.schema + ":" + (specific.isEmpty()?object.name:specific);
                if(routineKeys.contains(object.key))continue;
                routineKeys.insert(object.key);
                object.variadic = true;
                object.maxArgs = 2147483647;
                out.objects << std::move(object);
            }
        } catch (const std::exception&) {
            out.objectWarning = "JDBC 驱动未提供完整的例程目录";
        }
    }
    if (p.driver==DatabaseKind::Teradata)
        for (auto& object:out.objects) {
            object.database=object.schema;
            object.schema.clear();
        }
    if (cancel->load()) throw std::runtime_error("JDBC metadata refresh cancelled");
    prepareMetadataTypeFacts(out, cancel);
    if (cancel->load()) throw std::runtime_error("JDBC metadata type enrichment cancelled");
    out.refreshedMs = QDateTime::currentMSecsSinceEpoch();
    out.verified = true;
    if (p.http.enabled || !p.advanced.initialSql.trimmed().isEmpty()) {
        out.tablesComplete = false;
        out.columnsComplete = false;
    }
    return out;
}
}
