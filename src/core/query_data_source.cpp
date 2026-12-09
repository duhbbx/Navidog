#include "quesail/intersystems.hpp"
#include "quesail/materialize.hpp"
#include "h2_objects.hpp"
#include "hsql_objects.hpp"
#include "derby_objects.hpp"
#include "ignite3_objects.hpp"
#include "ignite2_objects.hpp"
#include <QCryptographicHash>
#include "dremio.hpp"
#include "quesail/informix.hpp"
#include "quesail/questdb.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/kwdb.hpp"
#include "quesail/spanner.hpp"
#include "quesail/hana.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/access.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "quesail/warehouse_data_edit.hpp"
#include <QDataStream>
#include <QIODevice>
#include "quesail/view_design.hpp"
#include "quesail/query_data_source.hpp"
#include "quesail/manticore.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/sql.hpp"
#include "quesail/tdsql_table.hpp"
#include "quesail/goldendb.hpp"
#include "quesail/ivorysql_identifiers.hpp"
#include "dolt_catalog.hpp"
#include "jdbc_catalog.hpp"
#include "postgres_catalog_names.hpp"
#include <QCryptographicHash>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>
#include <QVersionNumber>
#include <algorithm>

namespace quesail {
namespace {
struct Relation {
    QStringList names;
    QStringList identifiers;
    QString filter;
};

bool portableFilter(const QByteArray& bytes, const std::vector<sql::Token>& tokens,
                    std::size_t begin, std::size_t end) {
    // Do not replay user functions, session variables, dialect-specific escapes,
    // or clauses that change which rows the original statement returns.
    static const QSet<QByteArray> clauses{
        "GROUP", "HAVING", "WINDOW", "QUALIFY", "ORDER", "LIMIT", "OFFSET",
        "FETCH", "FOR", "LOCK", "OPTION", "PROCEDURE", "COLLATE"
    };
    for (std::size_t i = begin; i < end; ++i) {
        const auto& token = tokens[i];
        const auto raw = bytes.mid(token.begin, token.end - token.begin);
        if (raw.contains('\\'))
            return false;
        if (token.kind == sql::TokenKind::Word && clauses.contains(raw.toUpper()))
            return false;
        if (token.kind != sql::TokenKind::Symbol)
            continue;
        if ((raw.size() != 1 || !QByteArray("().,=<>!+-").contains(raw.front())))
            return false;
        if (raw == "(" && i > begin) {
            const auto& previous = tokens[i - 1];
            if (previous.kind == sql::TokenKind::Identifier)
                return false;
            if (previous.kind == sql::TokenKind::Word) {
                const auto word = bytes.mid(previous.begin, previous.end - previous.begin).toUpper();
                if (word != "IN" && word != "NOT" && word != "AND" && word != "OR")
                    return false;
            }
        }
    }
    return true;
}

std::optional<Relation> simpleSelect(const QString& text, DatabaseKind kind, bool iotdbTable = true) {
    const auto bytes = text.toUtf8();
    if (bytes.isEmpty() || bytes.size() >= 4096 || bytes.contains('\0'))
        return {};
    const auto lexed = sql::lex({bytes.constData(), std::size_t(bytes.size())}, scriptDialect(kind,iotdbTable));
    const auto& tokens = lexed.tokens;
    if (!lexed.diagnostics.empty() || tokens.size() < 4)
        return {};
    const auto raw = [&](std::size_t i) {
        return bytes.mid(tokens[i].begin, tokens[i].end - tokens[i].begin);
    };
    if (raw(0).toUpper() != "SELECT" || raw(1) != "*" || raw(2).toUpper() != "FROM")
        return {};
    std::size_t end = tokens.size();
    if (raw(end - 1) == ";") --end;
    Relation relation;
    std::size_t i = 3;
    while (i < end) {
        const auto part = raw(i);
        if (tokens[i].kind != sql::TokenKind::Identifier && tokens[i].kind != sql::TokenKind::Word)
            return {};
        auto identifier = QString::fromUtf8(part);
        auto name = identifier;
        const bool unicodeDelimited = (kind==DatabaseKind::IvorySql || kind==DatabaseKind::HighGo) &&
            identifier.startsWith("U&\"",Qt::CaseInsensitive);
        if (unicodeDelimited) name=decodeIvorySqlIdentifier(identifier);
        else if (tokens[i].kind == sql::TokenKind::Identifier) {
            const QChar close = identifier.startsWith('[') ? QChar(']') : identifier.front();
            name = identifier.mid(1, identifier.size() - 2);
            name.replace(QString(2, close), QString(close));
        }
        if (name.isEmpty() || (!unicodeDelimited && part.contains('\\')) || name.startsWith('#') ||
            relation.names.size() == (kind==DatabaseKind::Dremio || (kind==DatabaseKind::IoTDb && !iotdbTable) ? 128 : (isGenericJdbc(kind) || isTrinoFamily(kind) || kind==DatabaseKind::KwDb || kind==DatabaseKind::Snowflake || kind==DatabaseKind::DatabricksSql || kind==DatabaseKind::BigQuery || kind==DatabaseKind::DuckDb || kind==DatabaseKind::Materialize) ? 3 : 2))
            return {};
        relation.names << name;
        relation.identifiers << identifier;
        ++i;
        if (i == end || raw(i) != ".") break;
        if (++i == end) return {};
    }
    if (kind==DatabaseKind::BigQuery && relation.names.size()==1 && relation.names.front().contains('.')) {
        const auto parts=relation.names.front().split('.');
        if (parts.size()>3 || parts.contains(QString{})) return {};
        relation.names=parts;
    }
    if (i == end)
        return relation;
    if (raw(i).toUpper() != "WHERE" || ++i == end || !portableFilter(bytes, tokens, i, end))
        return {};
    relation.filter = dataWhereExpression(kind,
        QString::fromUtf8(bytes.mid(tokens[i].begin, tokens[end - 1].end - tokens[i].begin)));
    return relation;
}

const QString yashanEditableTable =
    " FROM SYS.ALL_TABLES t JOIN SYS.ALL_OBJECTS o ON o.owner=t.owner AND o.object_name=t.table_name "
    "WHERE o.object_type='TABLE' AND o.subobject_name IS NULL AND t.table_type='HEAP' "
    "AND t.temporary='N' AND t.database_maintained='N' AND t.nested='N' "
    "AND NOT EXISTS (SELECT 1 FROM SYS.ALL_MVIEWS m WHERE m.owner=t.owner AND m.mview_name=t.table_name) ";

std::optional<QueryDataSource> catalogTable(Database& database, const ConnectionProfile& profile,
                                            const Relation& relation, const Cancellation& cancel) {
    using K = DatabaseKind;
    const auto kind = profile.driver;
    if (kind==K::DuckDb) {
        const auto count=relation.names.size();
        if (count<1 || count>3) return {};
        const auto context=database.execute("SELECT current_database(), current_schema()",{1,4096,1024},cancel);
        if (context.cancelled || !context.error.isEmpty() || context.rows.size()!=1) return {};
        const auto actual= context.rows.front().value(0).toString();
        if (actual.isEmpty() || (count==3 && actual.compare(relation.names.front(),Qt::CaseInsensitive)!=0)) return {};
        const auto schema=count>=2 ? relation.names.value(count-2) : context.rows.front().value(1).toString();
        if (schema.isEmpty()) return {};
        QVector<QVariant> args{relation.names.back()};
        auto filter=QString(" WHERE lower(name)=lower($1)");
        if (count>=2) {
            args<<schema;
            filter+=" AND lower(schema_name)=lower($2)";
        }
        if (count==3) {
            args<<actual;
            filter+=" AND database_name=$3";
        } else if (count==2) {
            // DuckDB accepts catalog.table and schema.table, so reject ambiguous prefixes.
            filter+=" AND NOT EXISTS (SELECT 1 FROM duckdb_databases() WHERE lower(database_name)=lower($2))";
        }
        const auto result=database.executeBound("SELECT database_name,schema_name,name,editable "
            "FROM (SELECT database_name,schema_name,table_name AS name,NOT internal AND NOT temporary AS editable FROM duckdb_tables() "
            "UNION ALL SELECT database_name,schema_name,view_name AS name,false FROM duckdb_views()) relations"+filter,
            args,{2,8192,1024},cancel);
        if (!result.error.isEmpty() || result.cancelled || result.truncated || result.cellTruncated || result.rows.size()!=1)
            return {};
        const auto& candidate=result.rows.front();
        if (candidate.value(0).toString()!=actual || candidate.value(1).toString().compare(schema,Qt::CaseInsensitive)!=0 ||
            !candidate.value(3).toBool()) return {};
        return QueryDataSource{actual,candidate.value(1).toString(),candidate.value(2).toString(),relation.filter};
    }
    if (kind==K::Impala) {
        if (relation.names.size()>2) return {};
        CatalogNode node;
        node.kind="table";
        node.database=relation.names.size()==2 ? relation.names.front() :
            database.execute("SELECT current_database()",{1,8192,1024},cancel).rows.value(0).value(0).toString();
        node.object=relation.names.last();
        if (node.database.isEmpty()) return {};
        const auto table=readImpalaTable(database,profile,node,cancel,false);
        if (!impalaWritableTable(table)) return {};
        return QueryDataSource{node.database,{},node.object,relation.filter};
    }
    if (usesSparkObjectDialect(kind)) {
        if (!kyuubiSparkSession(database,profile,cancel)) return {};
        const auto current=database.execute("SELECT current_catalog(), current_database()",{1,8192,1024},cancel);
        if (!current.error.isEmpty() || current.rows.size()!=1) return {};
        const auto row=current.rows.front();
        CatalogNode node;
        node.kind="table";
        node.database=relation.names.size()==3 ? relation.names.front() : row.value(0).toString();
        node.schema=relation.names.size()>=2 ? relation.names[relation.names.size()-2] : row.value(1).toString();
        node.object=relation.names.last();
        if (node.database.isEmpty() || node.schema.isEmpty()) return {};
        const auto table=readSparkTable(database,profile,node,cancel,false);
        if (!sparkWritableTable(table)) return {};
        return QueryDataSource{node.database,node.schema,node.object,relation.filter};
    }
    if (usesTranswarpWarehouse(kind)) {
        if (relation.names.size()>2) return {};
        const auto schema=relation.names.size()==2 ? relation.names.front() :
            database.execute("SELECT current_database()",{1,8192,1024},cancel).rows.value(0).value(0).toString();
        if (schema.isEmpty()) return {};
        CatalogNode node;
        node.kind="table";
        node.database=node.schema=schema;
        node.object=relation.names.last();
        const auto table=readTranswarpTable(database,profile,node,cancel,false);
        if (transwarpTransactionType(kind,table).isEmpty() || table.node.key.isEmpty() || primaryKeyColumns(table).isEmpty()) return {};
        return QueryDataSource{schema,schema,node.object,relation.filter};
    }
    if (kind==K::Hive) {
        const auto schema=relation.names.size()==2 ? relation.names.front() :
            database.execute("SELECT current_database()",{1,8192,1024},cancel).rows.value(0).value(0).toString();
        if (schema.isEmpty()) return {};
        CatalogNode node;
        node.kind="table";
        node.schema=schema;
        node.object=relation.names.last();
        const auto table=readHiveTable(database,profile,node,cancel,false);
        if (!hiveWritableTable(table)) return {};
        return QueryDataSource{profile.database,table.node.schema,table.node.object,relation.filter};
    }
    if (kind==K::Snowflake || kind==K::DatabricksSql) {
        const bool databricks=kind==K::DatabricksSql;
        const auto assigned=database.execute(databricks ? "SELECT current_catalog(),current_schema()" :
            "SELECT CURRENT_DATABASE(),CURRENT_SCHEMA()",{2,8192,1024},cancel);
        if (assigned.cancelled || !assigned.error.isEmpty() || assigned.rows.size()!=1) return {};
        const auto identifier=[&](int index) {
            if (databricks) return relation.names.value(index).toLower();
            return relation.identifiers.value(index).startsWith('"') ? relation.names.value(index)
                : relation.names.value(index).toUpper();
        };
        const auto count=relation.names.size();
        CatalogNode node;
        node.kind="table";
        node.database=count==3 ? identifier(0) : assigned.rows.front().value(0).toString();
        node.schema=count>=2 ? identifier(count-2) : assigned.rows.front().value(1).toString();
        node.object=identifier(count-1);
        const auto object=databricks ? readDatabricksObject(database,profile,node,cancel) :
            readSnowflakeObject(database,profile,node,cancel);
        if (databricks ? !databricksManagedTable(object) : !snowflakeWritableTable(object)) return {};
        return QueryDataSource{object.database,object.schema,object.object,relation.filter};
    }
    if (profile.database.isEmpty() && kind!=K::HsqlDb && kind!=K::Derby && kind!=K::Ignite3 && kind!=K::Ignite2 && !isH2Family(kind) && !usesInformixObjectCatalog(kind) && kind != K::OceanBaseOracle && !usesVerifiedJdbcBaseTables(kind) && !usesSchemaOnlyJdbc(kind)) return {};
    const bool qualified = relation.names.size() == 2;
    constexpr QueryLimits limits{3, 16384, 4096};
    bool foldLower = usesInformixObjectCatalog(kind) || kind==K::Redshift;
    bool foldUpper = !foldLower;
    if (isH2Family(kind)) {
        const auto settings = database.execute("SELECT SETTING_NAME, SETTING_VALUE FROM INFORMATION_SCHEMA.SETTINGS "
            "WHERE SETTING_NAME IN ('DATABASE_TO_UPPER','DATABASE_TO_LOWER','CASE_INSENSITIVE_IDENTIFIERS')", {8, 16384, 4096}, cancel);
        if (!settings.error.isEmpty() || settings.cancelled || settings.truncated || settings.cellTruncated)
            return {};
        for (const auto& entry : settings.rows) {
            const auto enabled = entry.value(1).toString().compare("TRUE", Qt::CaseInsensitive) == 0;
            const auto key = entry.value(0).toString();
            if (key == "DATABASE_TO_UPPER") foldUpper = enabled;
            if (key == "DATABASE_TO_LOWER") foldLower = enabled;
            if (key == "CASE_INSENSITIVE_IDENTIFIERS" && enabled) return {};
        }
    }
    static const QRegularExpression regularName("^[A-Za-z_][A-Za-z_0-9$]*$");
    QStringList names;
    for (int i = 0; i < relation.names.size(); ++i) {
        const auto& spelling = relation.identifiers[i];
        const auto& name = relation.names[i];
        if (spelling.startsWith('"')) names << name;
        else {
            if (spelling != name || !regularName.match(name).hasMatch()) return {};
            names << (foldLower ? name.toLower() : foldUpper ? name.toUpper() : name);
        }
    }
    const auto table = names.last();
    const auto owner = qualified ? names.first() : QString{};
    QVector<QVariant> bindings{table};
    if (qualified) bindings << owner;
    QueryResult result;
    if (usesInformixObjectCatalog(kind)) {
        result = database.executeBound(QString("SELECT TRIM(owner),tabname FROM systables "
            "WHERE tabid>=100 AND tabtype='T' AND tabname=? AND BITAND(flags,16)=0") +
            (qualified ? " AND owner=?" : " AND owner=USER"), bindings, limits, cancel);
    } else if (kind==K::Oscar) {
        result=database.executeBound(QString("SELECT n.nspname,c.relname FROM INFO_SCHEM.V_SYS_CLASS c "
            "JOIN SYS_NAMESPACE n ON n.oid=c.relnamespace WHERE c.relname=? AND c.relkind='r' "
            "AND n.nspname=")+(qualified ? "?" : "CURRENT_SCHEMA()"),
            bindings,limits,cancel);
    } else if (kind==K::Redshift) {
        // Explicit schema avoids resolving a temporary table or another
        // search-path entry while preparing edits for a permanent table.
        if (!qualified) return {};
        result=database.executeBound("SELECT schema_name,table_name FROM svv_redshift_tables "
            "WHERE database_name=current_database() AND table_name=? AND schema_name=? AND table_type='TABLE'",
            bindings,limits,cancel);
    } else if (kind==K::XuguDb) {
        result=database.executeBound(QString("SELECT s.SCHEMA_NAME,t.TABLE_NAME FROM ALL_TABLES t "
            "JOIN ALL_SCHEMAS s ON s.DB_ID=t.DB_ID AND s.SCHEMA_ID=t.SCHEMA_ID "
            "WHERE t.DB_ID=CURRENT_DB_ID AND t.TABLE_NAME=? AND t.TABLE_TYPE IN(0,1) "
            "AND t.TEMP_TYPE=0 AND t.IS_SYS=FALSE AND s.SCHEMA_NAME=")+(qualified ? "?" : "CURRENT_SCHEMA()"),
            bindings,limits,cancel);
    } else if (kind == K::SunDb) {
        result=database.executeBound(QString("SELECT TABLE_SCHEMA,TABLE_NAME FROM INFORMATION_SCHEMA.TABLES "
            "WHERE TABLE_NAME=? AND TABLE_TYPE='BASE TABLE' AND TABLE_SCHEMA=")+
            (qualified ? "?" : "CURRENT_SCHEMA"),bindings,limits,cancel);
    } else if (kind == K::Firebird) {
        if (qualified) return {};
        result = database.executeBound("SELECT '', TRIM(TRAILING FROM RDB$RELATION_NAME) FROM RDB$RELATIONS "
            "WHERE RDB$RELATION_NAME=? AND RDB$RELATION_TYPE=0 AND COALESCE(RDB$SYSTEM_FLAG,0)=0", bindings, limits, cancel);
    } else if (kind == K::Db2) {
        result = database.executeBound(QString("SELECT TABSCHEMA, TABNAME FROM SYSCAT.TABLES "
            "WHERE TABNAME=? AND TABSCHEMA NOT IN ('SESSION','SYSIBM','SYSCAT','SYSSTAT') AND TYPE='T' "
            "AND OWNERTYPE<>'S' AND TABSCHEMA=") + (qualified ? "?" : "CURRENT SCHEMA"), bindings, limits, cancel);
    } else if (kind==K::Ignite2) {
        if (!qualified) return {};
        result=database.executeBound("SELECT SCHEMA_NAME,TABLE_NAME FROM SYS.TABLES WHERE TABLE_NAME=? AND SCHEMA_NAME=?",
            bindings,limits,cancel);
    } else if (kind==K::Ignite3) {
        if (!qualified) return {};
        result=database.executeBound("SELECT SCHEMA_NAME,TABLE_NAME FROM SYSTEM.TABLES "
            "WHERE TABLE_NAME=? AND SCHEMA_NAME=?",bindings,limits,cancel);
    } else if (kind==K::Derby) {
        if (!qualified) return {};
        result=database.executeBound("SELECT s.SCHEMANAME,t.TABLENAME FROM SYS.SYSTABLES t "
            "JOIN SYS.SYSSCHEMAS s ON s.SCHEMAID=t.SCHEMAID "
            "WHERE t.TABLENAME=? AND s.SCHEMANAME=? AND t.TABLETYPE='T'",bindings,limits,cancel);
    } else if (kind==K::HsqlDb) {
        if (!qualified) return {};
        result=database.executeBound("SELECT TABLE_SCHEM,TABLE_NAME FROM INFORMATION_SCHEMA.SYSTEM_TABLES "
            "WHERE TABLE_NAME=? AND TABLE_SCHEM=? AND TABLE_TYPE='TABLE' AND HSQLDB_TYPE IN ('MEMORY','CACHED') "
            "AND NOT READ_ONLY AND COMMIT_ACTION IS NULL",bindings,limits,cancel);
    } else if (isH2Family(kind)) {
        result = database.executeBound(QString("SELECT TABLE_SCHEMA, TABLE_NAME, TABLE_TYPE, STORAGE_TYPE "
            "FROM INFORMATION_SCHEMA.TABLES WHERE TABLE_NAME=? AND (TABLE_TYPE='LOCAL TEMPORARY' OR "
            "(TABLE_SCHEMA<>'INFORMATION_SCHEMA' AND TABLE_SCHEMA=") + (qualified ? "?))" : "CURRENT_SCHEMA))"),
            bindings, limits, cancel);
        if (result.rows.size() != 1) return {};
        const auto& row = result.rows.front();
        const auto storage = row.value(3).toString();
        if (row.value(2).toString() != "BASE TABLE" || (storage != "MEMORY" && storage != "CACHED")) return {};
        CatalogNode base;
        base.kind="table";
        base.schema=row.value(0).toString();
        base.object=row.value(1).toString();
        if (!h2WritableBaseTable(database,base,cancel)) return {};
    } else if (kind == K::Dameng) {
        result = database.executeBound(QString("SELECT t.owner,t.table_name FROM SYS.ALL_TABLES t "
            "JOIN SYS.ALL_OBJECTS o ON o.owner=t.owner AND o.object_name=t.table_name AND o.object_type='TABLE' "
            "WHERE t.table_name=? AND NVL(t.temporary,'N') IN ('N','NO') "
            "AND SUBSTR(t.table_name,1,6)<>'MTAB$_' AND t.owner=") +
            (qualified ? "?" : "SF_GET_SCHEMA_NAME_BY_ID(CURRENT_SCHID())"),
            bindings, limits, cancel);
    } else if (kind == K::YashanDb) {
        result = database.executeBound("SELECT t.owner,t.table_name" + yashanEditableTable +
            "AND t.table_name=? AND t.owner=" + (qualified ? "?" : "SYS_CONTEXT('USERENV','CURRENT_SCHEMA')"),
            bindings, limits, cancel);
    } else if (kind == K::OceanBaseOracle) {
        result = database.executeBound(QString("SELECT o.owner,o.object_name FROM SYS.ALL_OBJECTS o "
            "JOIN SYS.ALL_TABLES t ON o.owner=t.owner AND o.object_name=t.table_name "
            "WHERE o.object_name=? AND o.object_type='TABLE' AND o.subobject_name IS NULL "
            "AND t.temporary='N' AND NVL(t.external,'NO')='NO' "
            "AND UPPER(o.owner) NOT IN ('SYS','SYSTEM','OCEANBASE') AND o.owner=") +
            (qualified ? "?" : "SYS_CONTEXT('USERENV','CURRENT_SCHEMA')") +
            " AND NOT EXISTS (SELECT 1 FROM SYS.ALL_OBJECTS m WHERE m.owner=o.owner "
            "AND m.object_name=o.object_name AND m.object_type='MATERIALIZED VIEW')", bindings, limits, cancel);
    } else if (kind == K::Oracle) {
        if (profile.oracle.addressKind != OracleAddressKind::ServiceName) return {};
        result = database.executeBound(QString("SELECT t.owner,t.table_name FROM all_tables t "
            "WHERE t.table_name=:1 AND t.owner<>'SYS' AND t.temporary='N' AND t.nested='NO' "
            "AND t.secondary='N' AND t.tablespace_name IS NOT NULL "
            "AND t.owner=") + (qualified ? ":2" : "SYS_CONTEXT('USERENV','CURRENT_SCHEMA')") +
            " AND LOWER(SYS_CONTEXT('USERENV','SERVICE_NAME'))=LOWER(:" + (qualified ? "3)" : "2)") +
            " AND NOT EXISTS (SELECT 1 FROM all_mviews v WHERE v.owner=t.owner AND v.mview_name=t.table_name) "
            "AND NOT EXISTS (SELECT 1 FROM all_external_tables e WHERE e.owner=t.owner AND e.table_name=t.table_name)",
            bindings << profile.database, limits, cancel);
    }
    if (!result.error.isEmpty() || result.cancelled || result.truncated || result.cellTruncated || result.rows.size() != 1)
        return {};
    const auto& row = result.rows.front();
    const auto name = row.value(1).toString();
    if (name.isEmpty() || name != table) return {};
    const auto current = usesInformixObjectCatalog(kind) ? informixDatabase(database,cancel) : profile.database;
    if (usesInformixObjectCatalog(kind) && current.isEmpty()) return {};
    return QueryDataSource{current, row.value(0).toString(), name, relation.filter};
}
}

bool supportsCachedQueryEditing(DatabaseKind driver) {
    if (isGenericJdbc(driver) || isStreamingSql(driver) || isInterSystems(driver)) return true;
    if (driver==DatabaseKind::Ignite3 || driver==DatabaseKind::Ignite2) return true;
    return isH2Family(driver) || driver==DatabaseKind::HsqlDb || driver==DatabaseKind::Derby || driver==DatabaseKind::Dremio || isTrinoFamily(driver) || usesInformixObjectCatalog(driver) || usesVerifiedJdbcBaseTables(driver) || driver == DatabaseKind::Firebird || driver == DatabaseKind::KwDb || driver == DatabaseKind::CnosDb || driver == DatabaseKind::IoTDb || driver == DatabaseKind::Tdengine || driver == DatabaseKind::QuestDb || driver == DatabaseKind::SQLite || driver == DatabaseKind::DuckDb || isMySqlFamily(driver) || usesPostgresResultValues(driver) || driver == DatabaseKind::SQLServer ||
        driver == DatabaseKind::Db2 || driver==DatabaseKind::Access || driver==DatabaseKind::ManticoreSearch || driver==DatabaseKind::BigQuery || isSpanner(driver) || driver==DatabaseKind::SapHana || driver==DatabaseKind::Vertica || driver==DatabaseKind::Teradata || driver==DatabaseKind::Exasol || driver==DatabaseKind::GBase8a || driver==DatabaseKind::Phoenix ||
        usesOracleSql(driver) || usesSchemaOnlyJdbc(driver) || driver==DatabaseKind::Snowflake || driver==DatabaseKind::DatabricksSql || driver==DatabaseKind::Hive || usesTranswarpWarehouse(driver) || usesSparkObjectDialect(driver) || driver==DatabaseKind::Impala;
}
QString queryEditTableIdentity(Database& database, const CatalogNode& node, const Cancellation& cancel,
                                 DatabaseKind driver) {
    if (isInterSystems(driver)) {
        ConnectionProfile profile;
        profile.driver=driver; profile.database=node.database;
        const auto table=readInterSystemsTable(database,profile,node,cancel,false);
        return table.node.tableProperties.value("interSystemsWritable").toBool()?table.node.key:QString{};
    }
    if (driver==DatabaseKind::Derby) return derbyTableId(database,node,cancel);
    if (driver==DatabaseKind::Ignite3) return ignite3TableId(database,node,cancel);
    if (driver==DatabaseKind::Ignite2) return ignite2TableIdentity(database,node,cancel);
    if (driver==DatabaseKind::HsqlDb) {
        if (!hsqlWritableBaseTable(database,node,cancel)) return {};
        const auto current=database.execute("VALUES (DATABASE_NAME(),DATABASE(),CURRENT_CATALOG)",{2,16384,4096},cancel);
        if (current.cancelled || !current.error.isEmpty() || current.truncated || current.cellTruncated ||
            current.rows.size()!=1 || current.rows.front().size()!=3) return {};
        const auto values=current.rows.front();
        if (values.value(0).toString().isEmpty() || values.value(1).toString().isEmpty() ||
            values.value(2).toString().isEmpty()) return {};
        QByteArray bytes;
        QDataStream stream(&bytes,QIODevice::WriteOnly);
        // HyperSQL exposes a persistent database identifier and native DDL
        // but no public table identifier. Match the exact structure on save.
        stream<<values<<node.schema<<node.object<<readHsqlStructure(database,node,cancel);
        return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
    }
    if (isH2Family(driver)) {
        if (!h2WritableBaseTable(database,node,cancel)) return {};
        const auto row=database.executeBound(
            "SELECT CURRENT_CATALOG,DATABASE_PATH(),DB_OBJECT_ID('TABLE',?,?)",
            {node.schema,node.object},{2,8192,1024},cancel);
        if (!row.error.isEmpty() || row.cancelled || row.truncated || row.cellTruncated ||
            row.rows.size()!=1 || row.rows.front().value(0).toString().isEmpty()) return {};
        bool valid=false;
        const auto id=row.rows.front().value(2).toInt(&valid);
        if (!valid || id<=0) return {};
        const auto signature=row.rows.front().value(0).toByteArray()+'\0'+row.rows.front().value(1).toByteArray()+'\0'+QByteArray::number(id);
        return QString::fromLatin1(QCryptographicHash::hash(signature,QCryptographicHash::Sha256).toHex());
    }
    if (usesInformixObjectCatalog(driver)) return informixTableIdentity(database,node,cancel,driver);
    if (usesVerifiedJdbcBaseTables(driver)) return verifiedJdbcTableIdentity(database,driver,node,cancel);
    if (driver==DatabaseKind::Teradata) return teradataWritableTableId(database,node,cancel);
    if (driver==DatabaseKind::Exasol) return exasolWritableTableId(database,node,cancel);
    if (driver==DatabaseKind::Phoenix) return phoenixWritableTableId(database,node,cancel);
    if (driver==DatabaseKind::GBase8a) return gbaseWritableTableId(database,node,cancel);
    if (driver==DatabaseKind::Vertica) return verticaWritableTableId(database,node,cancel);
    if (driver==DatabaseKind::SapHana) return hanaTableIdentity(database,node,cancel);
    if (driver==DatabaseKind::DuckDb) {
        if (node.database.isEmpty() || node.schema.isEmpty() || node.object.isEmpty()) return {};
        const auto rows=database.executeBound(
            "SELECT database_oid,schema_oid,table_oid,sql FROM duckdb_tables() WHERE database_name=current_database() "
            "AND database_name=$1 AND schema_name=$2 AND table_name=$3 AND NOT temporary AND NOT internal",
            {node.database,node.schema,node.object},{2,524288,262144},cancel);
        if (!rows.error.isEmpty() || rows.cancelled || rows.truncated || rows.cellTruncated || rows.rows.size()!=1 ||
            rows.rows.front().size()!=4 || rows.rows.front().value(3).toString().isEmpty()) return {};
        QCryptographicHash hash(QCryptographicHash::Sha256);
        QByteArray serialized;
        QDataStream stream(&serialized,QIODevice::WriteOnly);
        stream<<rows.rows.front();
        hash.addData(serialized);
        return QString::fromLatin1(hash.result().toHex());
    }
    if (driver == DatabaseKind::SQLite) {
        if (node.schema != "main" || node.object.isEmpty() || node.object.startsWith("sqlite_", Qt::CaseInsensitive))
            return {};
        const auto version = database.execute("PRAGMA main.schema_version", {2, 4096, 256}, cancel);
        if (!version.error.isEmpty() || version.cancelled || version.rows.size() != 1 ||
            version.rows.front().size() != 1 || version.rows.front().front().isNull()) return {};
        const auto result = database.executeBound(
            "SELECT d.file,s.rootpage,s.sql FROM pragma_database_list() AS d "
            "JOIN main.sqlite_schema AS s ON s.type='table' AND s.name=? COLLATE NOCASE "
            "WHERE d.name='main' AND s.rootpage>0",
            {node.object}, {2, 512*1024, 256*1024}, cancel);
        if (!result.error.isEmpty() || result.cancelled || result.truncated || result.cellTruncated ||
            result.rows.size() != 1 || result.rows.front().size() != 3) return {};
        const auto& row = result.rows.front();
        if (row[0].toString().isEmpty() || row[2].toString().isEmpty()) return {};
        QByteArray data;
        QDataStream identity(&data, QIODevice::WriteOnly);
        identity << row[0].toString() << row[1].toLongLong() << row[2].toString() <<
            version.rows.front().front().toLongLong();
        return QString::fromLatin1(QCryptographicHash::hash(data, QCryptographicHash::Sha256).toHex());
    }
    if (driver==DatabaseKind::Firebird) {
        if (!node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(driver,node)) return {};
        const auto result=database.executeBound(
            "SELECT d.MON$DATABASE_NAME,CAST(d.MON$CREATION_DATE AS VARCHAR(40)),r.RDB$RELATION_ID,r.RDB$FORMAT "
            "FROM RDB$RELATIONS r CROSS JOIN MON$DATABASE d WHERE r.RDB$RELATION_NAME=? "
            "AND r.RDB$RELATION_TYPE=0 AND r.RDB$VIEW_BLR IS NULL AND r.RDB$EXTERNAL_FILE IS NULL "
            "AND COALESCE(r.RDB$SYSTEM_FLAG,0)=0",{node.object},{2,8192,2048},cancel);
        if (!result.error.isEmpty() || result.cancelled || result.truncated || result.cellTruncated || result.rows.size()!=1)
            return {};
        const auto& row=result.rows.front();
        if (row.value(0).toString().trimmed().isEmpty() || row.value(1).toString().isEmpty() ||
            row.value(2).isNull() || row.value(3).isNull()) return {};
        QByteArray bytes;
        QDataStream identity(&bytes,QIODevice::WriteOnly);
        identity << row.value(0).toString().trimmed() << row.value(1).toString() <<
            row.value(2).toInt() << row.value(3).toInt();
        return QString::fromLatin1(QCryptographicHash::hash(bytes,QCryptographicHash::Sha256).toHex());
    }
    if (driver==DatabaseKind::Db2) {
        if (node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(driver,node)) return {};
        const auto result = database.executeBound(
            "SELECT CURRENT SERVER,TABLEID,TBSPACEID,CHAR(CREATE_TIME) FROM SYSCAT.TABLES "
            "WHERE TABSCHEMA=? AND TABNAME=? AND TYPE='T' AND OWNERTYPE<>'S'",
            {node.schema,node.object},{2,8192,1024},cancel);
        if (!result.error.isEmpty() || result.cancelled || result.truncated || result.cellTruncated ||
            result.rows.size()!=1 || result.rows.front().size()!=4) return {};
        const auto& row=result.rows.front();
        if (row.value(0).toString().trimmed().isEmpty() || row.value(1).isNull() ||
            row.value(2).isNull() || row.value(3).toString().isEmpty()) return {};
        return row.value(0).toString().trimmed()+'/'+row.value(1).toString()+'/'+
            row.value(2).toString()+'/'+row.value(3).toString();
    }
    if (driver==DatabaseKind::Impala) {
        ConnectionProfile profile;
        profile.driver=driver;
        const auto table=readImpalaTable(database,profile,node,cancel,false);
        return impalaWritableTable(table) ? table.node.key : QString{};
    }
    if (usesSparkObjectDialect(driver)) {
        ConnectionProfile profile;
        profile.driver=driver;
        const auto table=readSparkTable(database,profile,node,cancel,false);
        return sparkWritableTable(table) ? table.node.key : QString{};
    }
    if (usesTranswarpWarehouse(driver)) {
        ConnectionProfile profile;
        profile.driver=driver;
        profile.database=node.schema;
        const auto table=readTranswarpTable(database,profile,node,cancel,false);
        return !transwarpTransactionType(driver,table).isEmpty() && !primaryKeyColumns(table).isEmpty() ? table.node.key : QString{};
    }
    if (driver==DatabaseKind::Hive) {
        ConnectionProfile profile;
        profile.driver=driver;
        profile.database=node.schema;
        const auto table=readHiveTable(database,profile,node,cancel,false);
        return hiveWritableTable(table) ? table.node.key : QString{};
    }
    if (driver==DatabaseKind::DatabricksSql) {
        ConnectionProfile profile;
        profile.driver=driver;
        const auto exact=readDatabricksObject(database,profile,node,cancel);
        return databricksManagedTable(exact) ? exact.key : QString{};
    }
    if (driver==DatabaseKind::Snowflake) {
        ConnectionProfile profile;
        profile.driver=driver;
        const auto exact=readSnowflakeObject(database,profile,node,cancel);
        return snowflakeWritableTable(exact) ? exact.key : QString{};
    }
    if (driver==DatabaseKind::Doltgres) {
        if (node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(driver,node)) return {};
        const auto branch=doltgresWorkingBranch(database,node.database,cancel);
        if (branch.isEmpty()) return {};
        const auto result=database.executeBound(
            "SELECT c.oid::text,dolt_hashof_db() FROM pg_catalog.pg_class c "
            "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
            "WHERE n.nspname=$1 AND c.relname=$2 AND c.relkind='r'",
            {node.schema,node.object},{2,8192,1024},cancel);
        if (result.cancelled || result.truncated || result.cellTruncated || !result.error.isEmpty() ||
            result.rows.size()!=1 || result.rows.front().size()!=2) return {};
        bool valid=false;
        const auto oid=result.rows.front().value(0).toUInt(&valid);
        const auto hash=result.rows.front().value(1).toString();
        static const QRegularExpression version(R"(\A[0-9a-v]{32}\z)");
        return valid && oid && version.match(hash).hasMatch() ? branch+'/'+QString::number(oid)+'/'+hash : QString{};
    }
    if (isDistributedPostgres(driver)) {
        if (node.database.isEmpty() || node.schema.isEmpty() || node.object.isEmpty() ||
            isSystemCatalogNode(driver,node)) return {};
        const auto result=database.executeBound(
            "SELECT d.oid::text,n.oid::text,c.oid::text "
            "FROM pg_catalog.pg_class c JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
            "JOIN pg_catalog.pg_database d ON d.datname=current_database() "
            "WHERE d.datname=$1 AND n.nspname=$2 AND c.relname=$3 AND c.relkind='r' AND c.relpersistence='p'",
            {node.database,node.schema,node.object},{2,8192,1024},cancel);
        if (!result.error.isEmpty() || result.cancelled || result.truncated || result.cellTruncated ||
            result.rows.size()!=1 || result.rows.front().size()!=3) return {};
        QStringList verified;
        for (const auto& column:result.rows.front()) {
            bool ok=false;
            const auto id=column.toUInt(&ok);
            if (!ok || id==0) return {};
            verified << QString::number(id);
        }
        return verified.join('/');
    }
    if (usesPostgresJdbcBindings(driver) || usesPostgresCatalogDdl(driver)) {
        if (node.database.isEmpty() || node.schema.isEmpty() || node.object.isEmpty() ||
            isSystemCatalogNode(driver,node)) return {};
        const PostgresCatalogNames names(driver);
        const auto result = database.executeBound(
            "SELECT d.oid::text,n.oid::text,c.oid::text,"+names.object("relation_filenode")+"(c.oid)::text,c.reltype::text "
            "FROM "+names.object("class")+" c JOIN "+names.object("namespace")+" n ON n.oid=c.relnamespace "
            "JOIN "+names.object("database")+" d ON d.datname="+names.builtin("current_database")+"() " +
            QString(usesPostgresJdbcBindings(driver)
                ? "WHERE d.datname=? AND n.nspname=? AND c.relname=? AND c.relkind='r' "
                : "WHERE d.datname=$1 AND n.nspname=$2 AND c.relname=$3 AND c.relkind='r' ") +
            "AND c.relpersistence IN ('p','u') " +
            QString(driver==DatabaseKind::Cloudberry
                ? "AND c.relam=(SELECT oid FROM pg_catalog.pg_am WHERE amname='heap' AND amtype='t') " : "") +
            QString((hasGaussDatabaseNode(driver) || usesGaussWireCatalog(driver))
                ? "AND c.parttype='n' AND NOT c.relisshared "
                  "AND NOT EXISTS (SELECT 1 FROM pg_catalog.unnest(c.reloptions) AS setting(value) "
                  "WHERE setting.value LIKE 'orientation=%' AND setting.value<>'orientation=row') "
                : (usesPostgresDatabaseCatalogJdbc(driver) || driver==DatabaseKind::HighGo || usesPostgresCoordinator(driver)) ? "AND NOT c.relisshared AND NOT c.relispartition " : "") +
            "AND (NOT EXISTS (SELECT 1 FROM "+names.object("inherits")+" i WHERE i.inhparent=c.oid OR i.inhrelid=c.oid)" +
            QString(driver == DatabaseKind::TimescaleDb ? " OR EXISTS (SELECT 1 FROM timescaledb_information.hypertables h "
                "WHERE h.hypertable_schema=n.nspname AND h.hypertable_name=c.relname)" : "") + ")",
            {node.database,node.schema,node.object}, {2,8192,1024}, cancel);
        if (!result.error.isEmpty() || result.cancelled || result.truncated || result.cellTruncated ||
            result.rows.size()!=1 || result.rows.front().size()!=5) return {};
        QStringList identity;
        for (const auto& value : result.rows.front()) {
            bool ok = false;
            const auto id = value.toUInt(&ok);
            if (!ok || id == 0) return {};
            identity << QString::number(id);
        }
        return identity.join('/');
    }
    if (driver == DatabaseKind::SQLServer) {
        if (node.database.isEmpty() || node.schema.isEmpty() || node.object.isEmpty() ||
            isSystemCatalogNode(driver,node)) return {};
        const auto result = database.executeBound(
            "SELECT DB_NAME(),s.name,t.name,CONVERT(varchar(36),r.database_guid),t.object_id,"
            "CONVERT(varchar(33),t.create_date,126) FROM sys.tables t "
            "JOIN sys.schemas s ON s.schema_id=t.schema_id "
            "CROSS JOIN sys.database_recovery_status r WHERE r.database_id=DB_ID() "
            "AND t.is_ms_shipped=0 AND s.name=? AND t.name=?",
            {node.schema,node.object},{2,8192,1024},cancel);
        if (!result.error.isEmpty() || result.cancelled || result.truncated || result.cellTruncated ||
            result.rows.size()!=1) return {};
        const auto& row=result.rows.front();
        const auto guid=row.value(3).toString();
        if (row.value(0).toString()!=node.database || row.value(1).toString()!=node.schema ||
            row.value(2).toString()!=node.object || QUuid(guid).isNull() ||
            row.value(4).toInt()<=0 || row.value(5).toString().isEmpty()) return {};
        return guid + '/' + row.value(4).toString() + '/' + row.value(5).toString();
    }
    if (driver == DatabaseKind::TdSql) return tdSqlTableIdentity(database,node,cancel);
    if (driver == DatabaseKind::GoldenDb) return goldenDbTableIdentity(database,node,cancel);
    if (driver == DatabaseKind::Dolt) {
        if (node.database.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(driver,node))
            return {};
        const auto branch = doltWorkingBranch(database,node.database,cancel);
        if (branch.isEmpty()) return {};
        const auto result = database.executeBound(
            "SELECT DOLT_HASHOF('HEAD'), DOLT_HASHOF_TABLE(?)", {node.object}, {2,8192,1024}, cancel);
        if (result.rows.size() != 1 || !result.error.isEmpty() || result.cancelled ||
            result.truncated || result.cellTruncated)
            return {};
        const auto head = result.rows.front().value(0).toByteArray();
        const auto table = result.rows.front().value(1).toByteArray();
        if (head.isEmpty() || table.isEmpty()) return {};
        return QString::fromLatin1(QCryptographicHash::hash(
            branch.toUtf8() + '\0' + head + '\0' + table, QCryptographicHash::Sha256).toHex());
    }
    if (isMySqlFamily(driver) && driver != DatabaseKind::OceanBase &&
        driver != DatabaseKind::TiDB && driver != DatabaseKind::PolarDbX) {
        if (isSystemCatalogNode(driver, node) || node.database.isEmpty() || node.object.isEmpty())
            return {};
        const bool maria = driver == DatabaseKind::MariaDB;
        const auto version = QVersionNumber::fromString(database.serverVersion());
        const auto minimum = driver == DatabaseKind::PolarDbMySql ? QVersionNumber(5,6) : QVersionNumber(5,7);
        if (maria ? !mariaDbVersionNumbers(database.serverVersion()) : version < minimum) return {};
        const QString dictionary = !maria && version >= QVersionNumber(8, 0) ? "INNODB_TABLES" : "INNODB_SYS_TABLES";
        const auto result = database.executeBound(
            "SELECT " + mySqlServerIdentityExpression(driver) + ", i.TABLE_ID FROM information_schema." + dictionary + " i "
            "JOIN information_schema.TABLES t ON BINARY t.TABLE_SCHEMA=? AND BINARY t.TABLE_NAME=? "
            "WHERE t.TABLE_TYPE='BASE TABLE' AND t.ENGINE='InnoDB' "
            "AND BINARY i.NAME=CONCAT(CAST(CONVERT(t.TABLE_SCHEMA USING filename) AS BINARY),"
            "'/',CAST(CONVERT(t.TABLE_NAME USING filename) AS BINARY))",
            {node.database, node.object}, {2,8192,1024}, cancel);
        if (!result.error.isEmpty() || result.cancelled || result.truncated ||
            result.cellTruncated || result.rows.size() != 1) return {};
        const auto& row = result.rows.front();
        bool valid = false;
        const auto id = row.value(1).toULongLong(&valid);
        const auto instance = row.value(0).toString();
        return valid && id && !instance.isEmpty() ? instance + '/' + QString::number(id) : QString{};
    }
    if (driver == DatabaseKind::TiDB) {
        if (isSystemCatalogNode(driver, node) || node.database.isEmpty() || node.object.isEmpty() ||
            distributedMySqlVersionNumber(driver, database.serverVersion()).isEmpty())
            return {};
        const auto table = database.executeBound(
            "SELECT TIDB_TABLE_ID FROM information_schema.TABLES "
            "WHERE BINARY TABLE_SCHEMA=? AND BINARY TABLE_NAME=? AND TABLE_TYPE='BASE TABLE'",
            {node.database, node.object}, {2, 8192, 1024}, cancel);
        if (table.rows.size() != 1 || table.cancelled || table.truncated || table.cellTruncated ||
            !table.error.isEmpty()) return {};
        bool valid = false;
        const auto id = table.rows.front().value(0).toULongLong(&valid);
        if (!valid || !id) return {};
        // TiDB table IDs are cluster-wide. Route changes between SQL nodes are
        // allowed while the same set of Placement Driver endpoints is visible.
        const auto cluster = database.execute(
            "SELECT STATUS_ADDRESS FROM information_schema.CLUSTER_INFO WHERE TYPE='pd' ORDER BY STATUS_ADDRESS",
            {128, 65536, 1024}, cancel);
        if (cluster.rows.isEmpty() || cluster.cancelled || cluster.truncated ||
            cluster.cellTruncated || !cluster.error.isEmpty()) return {};
        QByteArray input;
        for (const auto &row : cluster.rows) {
            const auto address = row.value(0).toByteArray();
            if (address.isEmpty()) return {};
            input += address + '\n';
        }
        return QString::fromLatin1(QCryptographicHash::hash(input, QCryptographicHash::Sha256).toHex()) +
               '/' + QString::number(id);
    }
    if (driver == DatabaseKind::PolarDbX) {
        if (node.database.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(driver,node)) return {};
        const auto catalog = readPolarDbXRelations(database,node.database,cancel);
        if (catalog.cancelled || catalog.truncated || catalog.cellTruncated || !catalog.error.isEmpty() ||
            std::none_of(catalog.rows.cbegin(),catalog.rows.cend(),[&](const auto& row) {
                return row.value(0).toString()==node.object && row.value(1).toString()=="table";
            })) return {};
        ConnectionProfile profile;
        profile.driver = driver;
        const auto topology = database.execute("SHOW TOPOLOGY FROM " + tableQualifiedName(profile,node),
                                               {4096,4*1024*1024,4096},cancel);
        if (topology.cancelled || topology.truncated || topology.cellTruncated ||
            !topology.error.isEmpty() || topology.rows.isEmpty()) return {};
        const auto column = [&](const QString& name) {
            for (int i=0; i<topology.columns.size(); ++i)
                if (topology.columns[i].compare(name,Qt::CaseInsensitive)==0) return i;
            return -1;
        };
        const int physicalTable = column("TABLE_NAME");
        const int physicalDatabase = column("PHY_DB_NAME");
        const int dataNode = column("DN_ID");
        if (physicalTable<0 || physicalDatabase<0 || dataNode<0) return {};
        QList<QByteArray> physicalNames;
        for (const auto& row : topology.rows) {
            const auto table = row.value(physicalTable).toByteArray();
            const auto owner = row.value(physicalDatabase).toByteArray();
            const auto server = row.value(dataNode).toByteArray();
            if (table.isEmpty() || owner.isEmpty() || server.isEmpty()) return {};
            physicalNames << server + '\0' + owner + '\0' + table;
        }
        std::sort(physicalNames.begin(),physicalNames.end());
        QCryptographicHash hash(QCryptographicHash::Sha256);
        for (const auto& entry : physicalNames) hash.addData(entry+'\0');
        return QString::fromLatin1(hash.result().toHex());
    }
    if (driver == DatabaseKind::OceanBase) {
        if (isSystemCatalogNode(driver,node) || node.database.isEmpty() || node.object.isEmpty())
            return {};
        const auto identity = database.executeBound(
            "SELECT DISTINCT t.TENANT_ID,t.TENANT_NAME,UNIX_TIMESTAMP(t.CREATE_TIME),l.TABLE_ID,l.TABLET_ID "
            "FROM oceanbase.DBA_OB_TENANTS t CROSS JOIN oceanbase.DBA_OB_TABLE_LOCATIONS l "
            "WHERE t.TENANT_TYPE='USER' AND t.COMPATIBILITY_MODE='MYSQL' "
            "AND BINARY l.DATABASE_NAME=? AND BINARY l.TABLE_NAME=? AND l.TABLE_TYPE='USER TABLE' "
            "ORDER BY l.TABLET_ID",
            {node.database,node.object}, {4096,1024*1024,1024}, cancel);
        if (identity.rows.isEmpty() || identity.cancelled || identity.truncated ||
            identity.cellTruncated || !identity.error.isEmpty()) return {};
        const auto& first = identity.rows.front();
        if (first.value(0).toULongLong() == 0 || first.value(1).toString().isEmpty() ||
            first.value(2).toString().isEmpty() || first.value(3).toULongLong() == 0) return {};
        QCryptographicHash fingerprint(QCryptographicHash::Sha256);
        for (int column = 0; column < 4; ++column)
            fingerprint.addData(first.value(column).toByteArray() + '\0');
        for (const auto& row : identity.rows) {
            for (int column = 0; column < 4; ++column)
                if (row.value(column) != first.value(column)) return {};
            if (row.value(4).toULongLong() == 0) return {};
            fingerprint.addData(row.value(4).toByteArray() + '\0');
        }
        return QString::fromLatin1(fingerprint.result().toHex());
    }
    if (driver == DatabaseKind::Dameng) {
        if (isSystemCatalogNode(driver, node)) return {};
        const auto result = database.executeBound(
            "SELECT o.object_id FROM SYS.ALL_OBJECTS o JOIN SYS.ALL_TABLES t "
            "ON t.owner=o.owner AND t.table_name=o.object_name WHERE o.owner=? AND o.object_name=? "
            "AND o.object_type='TABLE' AND NVL(t.temporary,'N') IN ('N','NO') "
            "AND SUBSTR(t.table_name,1,6)<>'MTAB$_'",
            {node.schema,node.object}, {2,8192,1024}, cancel);
        if (!result.error.isEmpty() || result.cancelled || result.truncated ||
            result.cellTruncated || result.rows.size() != 1) return {};
        bool valid = false;
        const auto id = result.rows.front().value(0).toULongLong(&valid);
        return valid && id ? QString("dameng/") + QString::number(id) : QString{};
    }
    if (driver == DatabaseKind::YashanDb) {
        const auto result = database.executeBound("SELECT o.object_id" + yashanEditableTable +
            "AND t.owner=? AND t.table_name=?", {node.schema, node.object}, {2, 8192, 1024}, cancel);
        if (!result.error.isEmpty() || result.cancelled || result.truncated ||
            result.cellTruncated || result.rows.size() != 1) return {};
        bool valid = false;
        const auto id = result.rows.front().value(0).toULongLong(&valid);
        return valid && id ? QString("yashandb/") + QString::number(id) : QString{};
    }
    if (driver == DatabaseKind::OceanBaseOracle) {
        const auto result = database.executeBound(
            "SELECT o.object_id FROM SYS.ALL_OBJECTS o JOIN SYS.ALL_TABLES t "
            "ON o.owner=t.owner AND o.object_name=t.table_name "
            "WHERE o.owner=? AND o.object_name=? AND o.object_type='TABLE' "
            "AND o.subobject_name IS NULL AND t.temporary='N' AND NVL(t.external,'NO')='NO' "
            "AND UPPER(o.owner) NOT IN ('SYS','SYSTEM','OCEANBASE') "
            "AND NOT EXISTS (SELECT 1 FROM SYS.ALL_OBJECTS v WHERE v.owner=o.owner "
            "AND v.object_name=o.object_name AND v.object_type IN ('MATERIALIZED VIEW','EXTERNAL TABLE'))",
            {node.schema, node.object}, {2, 8192, 1024}, cancel);
        if (!result.error.isEmpty() || result.cancelled || result.truncated ||
            result.cellTruncated || result.rows.size() != 1)
            return {};
        bool valid = false;
        const auto id = result.rows.front().value(0).toULongLong(&valid);
        return valid && id ? QString("oceanbase/") + QString::number(id) : QString{};
    }
    const auto result = database.executeBound(
        "SELECT SYS_CONTEXT('USERENV','DB_UNIQUE_NAME'), SYS_CONTEXT('USERENV','CON_ID'), o.object_id "
        "FROM all_objects o JOIN all_tables t ON o.owner=t.owner AND o.object_name=t.table_name "
        "WHERE o.owner=:1 AND o.object_name=:2 AND o.object_type='TABLE' AND o.subobject_name IS NULL "
        "AND t.temporary='N' AND t.nested='NO' AND t.secondary='N' AND t.tablespace_name IS NOT NULL "
        "AND NOT EXISTS (SELECT 1 FROM all_mviews v WHERE v.owner=t.owner AND v.mview_name=t.table_name) "
        "AND NOT EXISTS (SELECT 1 FROM all_external_tables e WHERE e.owner=t.owner AND e.table_name=t.table_name)",
        {node.schema, node.object}, {2, 8192, 1024}, cancel);
    if (!result.error.isEmpty() || result.cancelled || result.truncated || result.cellTruncated ||
        result.rows.size() != 1)
        return {};
    const auto& row = result.rows.front();
    bool validId = false;
    const auto id = row.value(2).toULongLong(&validId);
    const auto databaseId = row.value(0).toString();
    if (!validId || !id || databaseId.isEmpty()) return {};
    return databaseId + '/' + row.value(1).toString() + '/' + QString::number(id);
}

static std::shared_ptr<const EditableQuerySnapshot> editSnapshot(
    Database& db, const ConnectionProfile& profile, const QueryDataSource& source,
    const QueryResult& snapshot, const Cancellation& cancel) {
    if (profile.http.enabled || snapshot.cellTruncated || !snapshot.error.isEmpty() || snapshot.cancelled)
        return {};
    CatalogNode node;
    node.kind = "table";
    node.database = source.database;
    node.schema = source.schema;
    node.name = node.object = source.object;
    if (profile.driver == DatabaseKind::Dolt) {
        const auto branch = doltWorkingBranch(db,node.database,cancel);
        if (branch.isEmpty()) return {};
        node.tableProperties["doltWorkingBranch"] = branch;
    } else if (profile.driver==DatabaseKind::Doltgres) {
        const auto branch=doltgresWorkingBranch(db,node.database,cancel);
        if (branch.isEmpty()) return {};
        node.database=branch;
    }
    const auto identity = queryEditTableIdentity(db, node, cancel, profile.driver);
    if (identity.isEmpty()) return {};
    if (usesTypedPgwireValues(profile.driver) && profile.driver!=DatabaseKind::Doltgres) {
        const auto oid = identity.section('/', 2, 2).toUInt();
        if (snapshot.columnTableOids.size() != snapshot.columns.size() || snapshot.columnTableOids.isEmpty() ||
            std::any_of(snapshot.columnTableOids.cbegin(), snapshot.columnTableOids.cend(),
                [oid](quint32 sourceOid) { return sourceOid != oid; })) return {};
    }
    node.tableProperties["queryEditIdentity"] = identity;
    auto schema = readTableDefinition(db, profile, node, cancel, false);
    if (profile.driver==DatabaseKind::Ignite3) {
        if (snapshot.truncated || schema.node.key!=identity ||
            !std::all_of(schema.columns.cbegin(),schema.columns.cend(),ignite3WritableColumn)) return {};
        schema.node.tableProperties["ignite3Transactional"]=true;
    }
    if (profile.driver==DatabaseKind::Ignite2) {
        if (snapshot.truncated || schema.node.key!=identity ||
            !std::all_of(schema.columns.cbegin(),schema.columns.cend(),ignite2ScalarColumn) ||
            !ignite2TransactionalTable(db,schema.node,cancel)) return {};
        schema.node.tableProperties["ignite2Transactional"]=true;
    }
    if (profile.driver==DatabaseKind::Derby) {
        if (snapshot.truncated || schema.node.key!=identity ||
            !std::all_of(schema.columns.cbegin(),schema.columns.cend(),jdbcEditableScalarColumn)) return {};
        schema.node.tableProperties["derbyTransactional"]=true;
    }
    if (profile.driver==DatabaseKind::HsqlDb) {
        if (snapshot.truncated || queryEditTableIdentity(db,node,cancel,profile.driver)!=identity ||
            !std::all_of(schema.columns.cbegin(),schema.columns.cend(),jdbcEditableScalarColumn)) return {};
        schema.node.tableProperties["hsqlTransactional"]=true;
    }
    if (isH2Family(profile.driver)) {
        if (snapshot.truncated || queryEditTableIdentity(db,node,cancel,profile.driver)!=identity)
            return {};
        schema.node.tableProperties["h2Transactional"]=true;
    }
    if (usesVerifiedJdbcBaseTables(profile.driver) && (snapshot.truncated || schema.node.key!=identity ||
            !std::all_of(schema.columns.cbegin(),schema.columns.cend(),jdbcEditableScalarColumn))) return {};
    if (profile.driver==DatabaseKind::Phoenix && (snapshot.truncated || schema.node.key!=identity ||
            !std::all_of(schema.columns.cbegin(),schema.columns.cend(),phoenixScalarColumn))) return {};
    if (profile.driver==DatabaseKind::GBase8a && (snapshot.truncated || schema.node.key!=identity ||
            !std::all_of(schema.columns.cbegin(),schema.columns.cend(),gbaseScalarColumn) ||
            !gbaseStandardTransactions(db,cancel))) return {};
    if (profile.driver==DatabaseKind::Exasol && (snapshot.truncated || schema.node.key!=identity ||
            !std::all_of(schema.columns.cbegin(),schema.columns.cend(),exasolScalarColumn))) return {};
    if (profile.driver==DatabaseKind::Teradata && (snapshot.truncated || schema.node.key!=identity ||
            !std::all_of(schema.columns.cbegin(),schema.columns.cend(),teradataScalarColumn))) return {};
    if (profile.driver==DatabaseKind::Vertica && (snapshot.truncated || schema.node.key!=identity ||
            !std::all_of(schema.columns.cbegin(),schema.columns.cend(),verticaScalarColumn))) return {};
    if (profile.driver==DatabaseKind::DatabricksSql && !schema.node.tableProperties.value("databricksCatalogCommits").toBool())
        return {};
    QStringList columns;
    for (const auto& column : schema.columns) columns << column.name;
    if (!schema.exists || columns!=snapshot.columns) return {};
    if (profile.driver==DatabaseKind::Firebird && snapshot.truncated) return {};
    if (usesInformixObjectCatalog(profile.driver) &&
        (snapshot.truncated || schema.node.key != identity ||
         !informixLoggedDatabase(db,schema.node.database,cancel) ||
         !std::all_of(schema.columns.cbegin(),schema.columns.cend(),informixScalarColumn))) return {};
    if (profile.driver==DatabaseKind::DuckDb) {
        if (snapshot.truncated || schema.node.database!=node.database ||
            snapshot.columnTypes.size()!=columns.size() || snapshot.columnTypes.contains(QString{})) return {};
        if (queryEditTableIdentity(db,node,cancel,profile.driver)!=identity) return {};
    }
    if (profile.driver == DatabaseKind::SQLite &&
        queryEditTableIdentity(db, node, cancel, profile.driver) != identity) return {};
    if (profile.driver==DatabaseKind::Hive || usesSparkObjectDialect(profile.driver) || profile.driver==DatabaseKind::Impala) {
        const bool spark=usesSparkObjectDialect(profile.driver);
        const bool impala=profile.driver==DatabaseKind::Impala;
        if (snapshot.rows.isEmpty() || snapshot.rows.size()>250 || snapshot.truncated ||
            !(spark ? sparkWritableTable(schema) : impala ? impalaWritableTable(schema) : hiveWritableTable(schema))) return {};
        QStringList quoted;
        for (const auto& column:columns) quoted<<quoteIdentifier(column,profile.driver);
        const auto statement="SELECT "+quoted.join(", ")+", "+(spark ? sparkRowIdentitySql() : impala ? impalaRowIdentitySql() : hiveRowIdentitySql())+" FROM "+
            tableQualifiedName(profile,schema.node)+(source.filter.isEmpty() ? QString{} : " WHERE "+source.filter)+
            " LIMIT "+QString::number(snapshot.rows.size()+1);
        const auto current=db.execute(statement,{int(snapshot.rows.size())+1,12*1024*1024,65536},cancel);
        if (!current.error.isEmpty() || current.cancelled || current.truncated || current.cellTruncated ||
            current.rows.size()!=snapshot.rows.size() || current.columns.mid(0,columns.size())!=columns) return {};
        const auto key=[](const QVector<QVariant>& values) {
            QByteArray bytes;
            QDataStream stream(&bytes,QIODevice::WriteOnly);
            stream<<values;
            return bytes;
        };
        QHash<QByteArray,QString> versionsByValue;
        for (auto row:current.rows) {
            if (row.size()!=columns.size()+1) return {};
            const auto version=row.takeLast().toString();
            const auto values=key(row);
            if (version.isEmpty() || versionsByValue.contains(values)) return {};
            versionsByValue.insert(values,version);
        }
        QVector<QString> versions;
        for (const auto& row:snapshot.rows) {
            const auto version=versionsByValue.take(key(row));
            if (version.isEmpty()) return {};
            versions<<version;
        }
        return std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{std::move(schema),std::move(versions)});
    }
    const auto keys = primaryKeyColumns(schema);
    if (keys.isEmpty()) return {};
    for (const auto& row : snapshot.rows) {
        if (row.size() != columns.size()) return {};
        for (const auto key : keys)
            if ((!row[key].isValid() || row[key].isNull()) &&
                (profile.driver!=DatabaseKind::Phoenix || !schema.columns[key].nullable)) return {};
    }
    return std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{std::move(schema),{}});
}

std::optional<QueryDataSource> queryDataSource(Database& database, const ConnectionProfile& profile,
                                               const QString& text, const Cancellation& cancel,
                                               const QueryResult* snapshot) {
    using K = DatabaseKind;
    const auto kind = profile.driver;
    const bool directCatalog = kind == K::Firebird || kind == K::Db2 || isH2Family(kind) ||
        (supportsCachedQueryEditing(kind) && kind != K::SQLite && !isMySqlFamily(kind) &&
         kind != K::SQLServer && !usesPostgresResultValues(kind));
    if (profile.readOnly || cancel->load() ||
        (kind != K::SQLite && kind != K::SQLServer && !isMySqlFamily(kind) &&
         !usesPostgresJdbcBindings(kind) && !directCatalog && !usesNativePostgres(kind)))
        return {};
    try {
        if (kind==K::GBase8s) {
            static const QRegularExpression alternateMode(R"((?:[:;])SQLMODE=(?:ORACLE|MYSQL)(?:;|$))",
                QRegularExpression::CaseInsensitiveOption);
            if (alternateMode.match(profile.jdbcConnectionUrl.trimmed()).hasMatch()) return {};
        }
        const auto relation = simpleSelect(text, kind,profile.iotdbTable);
        if (!relation)
            return {};
        if (isGenericJdbc(kind)) {
            // Only a fully qualified SELECT * produced from the same catalog rules
            // can attach an editable snapshot to an arbitrary query result.
            const auto names=readGenericJdbcNames(database,cancel);
            if (!snapshot || !relation->filter.isEmpty() || snapshot->truncated || snapshot->cellTruncated ||
                snapshot->cancelled || !snapshot->error.isEmpty() || !snapshot->moreResults.isEmpty()) return {};
            CatalogNode node;
            node.kind="table";
            node.name=node.object=relation->names.last();
            node.database=names.catalog;
            node.schema=names.currentSchema;
            const auto size=relation->names.size();
            if (names.usesSchema && size>=2)
                node.schema=relation->names.value(names.usesCatalog && !names.catalogFirst && size==3?0:size-2);
            if (names.usesCatalog && !names.catalogFirst && size>=2) {
                node.object=node.name=relation->names.value(size-2);
                if (relation->names.last()!=names.catalog) return {};
            }
            if (relation->identifiers.join('.')!=names.relation(node)) return {};
            auto table=readGenericJdbcTable(database,node,cancel);
            if (!genericJdbcTableCanEdit(profile,names,table)) return {};
            QStringList fields;
            for (const auto& field:table.columns) fields<<field.name;
            if (snapshot->columns!=fields) return {};
            const auto keys=primaryKeyColumns(table);
            for (const auto& row:snapshot->rows) {
                if (row.size()!=fields.size()) return {};
                for (const auto key:keys)
                    if (row[key].isNull()) return {};
            }
            QueryDataSource source{node.database,node.schema,node.object,{}};
            source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{std::move(table),{}});
            return source;
        }
        if (isInterSystems(kind)) {
            if (relation->names.size()>2) return {};
            CatalogNode node;
            node.kind="table"; node.database=profile.database;
            node.object=node.name=relation->names.last();
            if (relation->names.size()==2) node.schema=relation->names.front();
            else {
                // Older Caché JDBC does not guarantee that getSchema reports the SQL default.
                if (kind==K::Cache) return {};
                const auto current=database.jdbcMetadata(JdbcMetadata::CurrentSchema,{},{},{1,8192,1024},cancel);
                if (!current.error.isEmpty() || current.cancelled || current.rows.size()!=1) return {};
                node.schema=current.rows.front().value(0).toString();
            }
            if (node.schema.isEmpty() || isSystemCatalogNode(kind,node)) return {};
            auto table=readInterSystemsTable(database,profile,node,cancel,false);
            QueryDataSource source{table.node.database,table.node.schema,table.node.object,relation->filter};
            if (snapshot && !profile.http.enabled && !table.node.key.isEmpty() &&
                table.node.tableProperties.value("interSystemsWritable").toBool() &&
                std::all_of(table.columns.cbegin(),table.columns.cend(),interSystemsScalar))
                source.editableSnapshot=editSnapshot(database,profile,source,*snapshot,cancel);
            return source;
        }
        if (isStreamingSql(kind)) {
            CatalogNode node;
            node.kind="table";
            node.database=profile.database;
            const auto identifier=[&](int index) {
                return relation->identifiers[index].startsWith('"') ? relation->names[index] : relation->names[index].toLower();
            };
            node.object=node.name=identifier(relation->names.size()-1);
            if (relation->names.size()>=2) node.schema=identifier(relation->names.size()-2);
            else {
                const auto current=database.execute("SELECT current_schema()",{2,8192,1024},cancel);
                if (!current.error.isEmpty() || current.cancelled || current.rows.size()!=1) return {};
                node.schema=current.rows.front().value(0).toString();
                if (node.schema.isEmpty()) return {};
            }
            if (relation->names.size()==3) node.database=identifier(0);
            if (isSystemCatalogNode(kind,node)) return {};
            auto table=readTableDefinition(database,profile,node,cancel,false);
            QueryDataSource source{table.node.database,table.node.schema,node.object,relation->filter};
            const bool writable=kind==K::RisingWave ? canInsertRisingWaveRows(profile,table) :
                canEditMaterializeRows(profile,table);
            if (!snapshot || !writable || snapshot->truncated ||
                snapshot->cellTruncated || snapshot->cancelled || !snapshot->error.isEmpty()) return source;
            QStringList fields;
            for (const auto& field : table.columns) fields<<field.name;
            if (snapshot->columns!=fields) return source;
            source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{std::move(table),{}});
            return source;
        }
        if (kind==K::Dremio) {
            if (relation->names.size()<2) return {};
            auto parts=relation->names;
            CatalogNode node;
            node.kind="table";
            node.object=node.name=parts.takeLast();
            node.schema=dremioQualifiedPath(parts);
            if (isSystemCatalogNode(kind,node)) return {};
            QueryDataSource source{{},node.schema,node.object,relation->filter};
            if (!snapshot || snapshot->truncated || snapshot->cellTruncated || snapshot->cancelled ||
                !snapshot->error.isEmpty() || profile.http.enabled || snapshot->rows.size()>250 ||
                !dremioIcebergTable(database,node,cancel)) return source;
            auto table=readDremioTable(database,node,cancel,false);
            QStringList names;
            for (const auto& column:table.columns) {
                if (!dremioScalarType(column.type)) return source;
                names<<column.name;
            }
            if (names!=snapshot->columns || names.size()>64 || names.isEmpty()) return source;
            table.node.tableProperties["dremioIceberg"]=true;
            const auto version=dremioIcebergSnapshot(database,node,cancel);
            if (!version.isEmpty()) {
                const auto comparison=database.execute("SELECT * FROM "+dremioObjectName(node)+
                    (relation->filter.isEmpty() ? QString{} : " WHERE "+relation->filter)+
                    " LIMIT "+QString::number(snapshot->rows.size()+1),
                    {int(snapshot->rows.size())+1,12*1024*1024,65536},cancel);
                if (!comparison.cancelled && comparison.error.isEmpty() && !comparison.truncated &&
                    !comparison.cellTruncated && comparison.columns==snapshot->columns &&
                    comparison.rows.size()==snapshot->rows.size() && version==dremioIcebergSnapshot(database,node,cancel)) {
                    const auto key=[](const QVector<QVariant>& row) {
                        QByteArray bytes;
                        QDataStream stream(&bytes,QIODevice::WriteOnly);
                        stream<<row;
                        return bytes;
                    };
                    QSet<QByteArray> distinct;
                    for (const auto& row:comparison.rows) distinct.insert(key(row));
                    const auto matches=distinct.size()==comparison.rows.size() &&
                        std::all_of(snapshot->rows.cbegin(),snapshot->rows.cend(),[&](const auto& row) {
                            return distinct.remove(key(row));
                        });
                    if (matches) table.node.tableProperties["dremioSnapshot"]=version;
                }
            }
            source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{table,{}});
            return source;
        }
        if (isTrinoFamily(kind)) {
            const auto namespaces=database.execute("SELECT current_catalog,current_schema",{1,8192,1024},cancel);
            if (namespaces.cancelled || !namespaces.error.isEmpty() || namespaces.rows.size()!=1) return {};
            CatalogNode node;
            const auto count=relation->names.size();
            node.kind="table";
            node.database=count==3?relation->names[0].toLower():namespaces.rows[0].value(0).toString();
            node.schema=count>=2?relation->names[count-2].toLower():namespaces.rows[0].value(1).toString();
            node.object=node.name=relation->names.back().toLower();
            if (node.database.isEmpty() || node.schema.isEmpty() || isSystemCatalogNode(kind,node)) return {};
            QueryDataSource source{node.database,node.schema,node.object,relation->filter};
            if (snapshot) {
                if (auto proof=trinoEditableQuerySnapshot(database,profile,node,relation->filter,*snapshot,cancel))
                    source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(std::move(*proof));
            }
            return source;
        }
        if (kind==K::KwDb) {
            CatalogNode node;
            node.kind="table";
            node.database=relation->names.size()==3?relation->names.front():profile.database;
            node.object=node.name=relation->names.back();
            if (relation->names.size()>=2) node.schema=relation->names.at(relation->names.size()-2);
            else {
                const auto current=database.execute("SELECT current_schema()",{1,8192,1024},cancel);
                if (!current.error.isEmpty() || current.cancelled || current.rows.size()!=1) return {};
                node.schema=current.rows.front().value(0).toString();
            }
            if (node.database.isEmpty() || node.schema.isEmpty() || isSystemCatalogNode(kind,node)) return {};
            const auto table=readKwDbTable(database,profile,node,cancel,false);
            QueryDataSource source{table.node.database,table.node.schema,node.object,relation->filter};
            if (!snapshot || profile.http.enabled || kwdbTimeSeries(table.node) || table.node.key.isEmpty() ||
                snapshot->truncated || snapshot->cellTruncated || snapshot->cancelled || !snapshot->error.isEmpty() ||
                primaryKeyColumns(table).isEmpty()) return source;
            QStringList fields;
            for (const auto& field:table.columns) fields<<field.name;
            if (snapshot->columns!=fields) return source;
            source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{table,{}});
            return source;
        }
        if (kind==K::CnosDb) {
            CatalogNode node;
            node.kind="table";
            node.database=relation->names.size()==2?relation->names.front():profile.database;
            if (node.database.isEmpty()) node.database="public";
            node.object=node.name=relation->names.back();
            auto table=readCnosDbTable(database,profile,node,cancel,false);
            QueryDataSource source{node.database,{},node.object,relation->filter};
            if (!snapshot || !cnosDbCanWrite(profile,table) || snapshot->truncated || snapshot->cellTruncated ||
                snapshot->cancelled || !snapshot->error.isEmpty()) return source;
            QStringList fields;
            for (const auto& field:table.columns) fields<<field.name;
            if (snapshot->columns!=fields) return source;
            source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{std::move(table),{}});
            return source;
        }
        if (kind==K::IoTDb) {
            CatalogNode node;
            node.kind=profile.iotdbTable?"table":"iotdbDevice";
            if (profile.iotdbTable) {
                node.database=relation->names.size()==2?relation->names.front():profile.database;
                node.object=node.name=relation->names.back();
                if (node.database.isEmpty()) return {};
            } else node.object=node.name=iotdbPath(relation->identifiers.join('.'));
            auto table=readIoTDbTable(database,profile,node,cancel,false);
            QueryDataSource source{table.node.database,{},node.object,relation->filter};
            if (!snapshot || !iotdbCanWrite(profile,table) || snapshot->truncated || snapshot->cellTruncated ||
                snapshot->cancelled || !snapshot->error.isEmpty()) return source;
            auto columns=*snapshot;
            columns.rows.clear();
            iotdbNormalizeResult(profile,table,columns);
            source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{std::move(table),{}});
            return source;
        }
        if (kind==K::Tdengine) {
            if (relation->names.empty() || relation->names.size()>2) return {};
            CatalogNode node;
            node.kind="table";
            node.database=relation->names.size()==2 ? relation->names.front() : profile.database;
            node.object=node.name=relation->names.back();
            if (node.database.isEmpty()) return {};
            auto table=readTdengineTable(database,node,cancel,false);
            QueryDataSource source{node.database,{},node.object,relation->filter};
            if (!snapshot || !tdengineCanWrite(profile,table) || snapshot->truncated ||
                snapshot->cellTruncated || snapshot->cancelled || !snapshot->error.isEmpty()) return source;
            QStringList fields;
            for (const auto& field:table.columns) fields << field.name;
            if (fields!=snapshot->columns) {
                table.columns.erase(std::remove_if(table.columns.begin(),table.columns.end(),tdengineTag),table.columns.end());
                fields.clear();
                for (const auto& field:table.columns) fields<<field.name;
                if (fields!=snapshot->columns) return source;
            }
            table.node.tableProperties["tdengineDataGrid"] = true;
            source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{std::move(table),{}});
            return source;
        }
        if (kind==K::QuestDb) {
            if (relation->names.size()!=1) return {};
            CatalogNode node;
            node.kind="table";
            node.database=profile.database;
            node.object=node.name=relation->names.front();
            auto table=readQuestDbTable(database,node,cancel,false);
            QueryDataSource source{profile.database,{},node.object,relation->filter};
            if (!snapshot || !canInsertQuestDbRows(profile,table) || snapshot->truncated ||
                snapshot->cellTruncated || snapshot->cancelled || !snapshot->error.isEmpty()) return source;
            QStringList fields;
            for (const auto& field:table.columns) fields << field.name;
            if (fields!=snapshot->columns) return source;
            source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{std::move(table),{}});
            return source;
        }
        if (kind==K::Phoenix) {
            if (relation->names.empty() || relation->names.size()>2) return {};
            auto identifiers=relation->names;
            for (qsizetype i=0;i<identifiers.size();++i)
                if (!relation->identifiers[i].startsWith('"')) identifiers[i]=identifiers[i].toUpper();
            QString schema;
            if (identifiers.size()==2) schema=identifiers.front();
            else {
                const auto scope=database.jdbcMetadata(JdbcMetadata::CurrentSchema,{},{},{2,8192,1024},cancel);
                if (scope.cancelled || scope.truncated || scope.cellTruncated || !scope.error.isEmpty() || scope.rows.size()>1)
                    return {};
                schema=scope.rows.value(0).value(0).toString();
            }
            const auto name=identifiers.back();
            const auto scope=schema.isEmpty()?QString("TABLE_SCHEM IS NULL"):"TABLE_SCHEM=?";
            QVector<QVariant> bindings{name};
            if (!schema.isEmpty()) bindings<<schema;
            const auto result=database.executeBound("SELECT TABLE_SCHEM,TABLE_NAME FROM SYSTEM.CATALOG "
                "WHERE TABLE_NAME=? AND "+scope+" AND TENANT_ID IS NULL AND TABLE_TYPE='u' "
                "AND COLUMN_NAME IS NULL AND COLUMN_FAMILY IS NULL",bindings,{2,8192,1024},cancel);
            if (result.cancelled || result.truncated || result.cellTruncated || !result.error.isEmpty() ||
                result.rows.size()!=1 || result.rows.front().value(1).toString()!=name)
                return {};
            QueryDataSource source{profile.database,schema,name,relation->filter};
            if (snapshot) source.editableSnapshot=editSnapshot(database,profile,source,*snapshot,cancel);
            return source;
        }
        if (kind==K::GBase8a) {
            if (relation->names.empty() || relation->names.size()>2) return {};
            auto scope=relation->names.size()==2?relation->names.front():QString{};
            if (scope.isEmpty()) {
                const auto active=database.execute("SELECT DATABASE()",{2,8192,1024},cancel);
                if (active.cancelled || active.truncated || active.cellTruncated || !active.error.isEmpty() || active.rows.size()!=1)
                    return {};
                scope=active.rows.front().value(0).toString();
            }
            if (scope.isEmpty()) return {};
            const auto match=database.executeBound(
                "SELECT table_schema,table_name FROM information_schema.tables "
                "WHERE table_schema=? AND table_name=? AND table_type='BASE TABLE' AND UPPER(engine)='EXPRESS'",
                {scope,relation->names.back()},{2,8192,1024},cancel);
            if (match.cancelled || match.truncated || match.cellTruncated || !match.error.isEmpty() || match.rows.size()!=1)
                return {};
            QueryDataSource source{match.rows.front().value(0).toString(),{},match.rows.front().value(1).toString(),relation->filter};
            if (snapshot) source.editableSnapshot=editSnapshot(database,profile,source,*snapshot,cancel);
            return source;
        }
        if (kind==K::Exasol) {
            if (relation->names.size()!=2) return {};
            const auto match=database.executeBound(
                "SELECT table_schema,table_name FROM EXA_ALL_TABLES WHERE table_schema=? AND table_name=? AND NOT table_is_virtual",
                {relation->identifiers.front().startsWith('"')?relation->names.front():relation->names.front().toUpper(),
                 relation->identifiers.back().startsWith('"')?relation->names.back():relation->names.back().toUpper()},
                {2,8192,1024},cancel);
            if (match.cancelled || match.truncated || match.cellTruncated || !match.error.isEmpty() || match.rows.size()!=1)
                return {};
            QueryDataSource source{profile.database,match.rows.front().value(0).toString(),match.rows.front().value(1).toString(),relation->filter};
            if (snapshot) source.editableSnapshot=editSnapshot(database,profile,source,*snapshot,cancel);
            return source;
        }
        if (kind==K::Teradata) {
            if (relation->names.size()!=2) return {};
            const auto match=database.executeBound(
                "SELECT DatabaseName,TableName FROM DBC.TablesVX WHERE DatabaseName=? "
                "AND TableName=? AND TableKind IN ('T','O') AND CommitOpt='N'",
                {relation->names.front(),relation->names.back()},{2,8192,1024},cancel);
            if (match.cancelled || match.truncated || match.cellTruncated || !match.error.isEmpty() || match.rows.size()!=1)
                return {};
            QueryDataSource source{match.rows.front().value(0).toString(),{},match.rows.front().value(1).toString(),relation->filter};
            if (snapshot) source.editableSnapshot=editSnapshot(database,profile,source,*snapshot,cancel);
            return source;
        }
        if (kind==K::Vertica) {
            // Require an explicit schema so an earlier search-path entry cannot shadow the write target.
            if (relation->names.size()!=2) return {};
            const auto match=database.executeBound(
                "SELECT table_schema,table_name FROM v_catalog.tables WHERE LOWER(table_schema)=LOWER(?) "
                "AND LOWER(table_name)=LOWER(?) AND NOT is_system_table AND NOT is_temp_table",
                {relation->names.front(),relation->names.back()},{2,8192,1024},cancel);
            if (match.cancelled || match.truncated || match.cellTruncated || !match.error.isEmpty() || match.rows.size()!=1)
                return {};
            QueryDataSource source{profile.database,match.rows.front().value(0).toString(),
                                   match.rows.front().value(1).toString(),relation->filter};
            if (snapshot) source.editableSnapshot=editSnapshot(database,profile,source,*snapshot,cancel);
            return source;
        }
        if (kind==K::SapHana) {
            if (relation->names.size()>2) return {};
            CatalogNode node;
            node.kind="table";
            node.database=profile.database;
            const auto name=[&](int index) {
                return relation->identifiers.at(index).startsWith('"') ?
                    relation->names.at(index) : relation->names.at(index).toUpper();
            };
            node.object=node.name=name(relation->names.size()-1);
            if (relation->names.size()==2) node.schema=name(0);
            auto table=readHanaTable(database,profile,node,cancel,false);
            QueryDataSource source{table.node.database,table.node.schema,table.node.object,relation->filter};
            if (!snapshot || table.node.key.isEmpty() || primaryKeyColumns(table).isEmpty() ||
                snapshot->truncated || snapshot->cellTruncated || snapshot->cancelled || !snapshot->error.isEmpty() ||
                !std::all_of(table.columns.cbegin(),table.columns.cend(),hanaScalarColumn)) return source;
            QStringList fields;
            for (const auto& column : table.columns) fields<<column.name;
            if (fields!=snapshot->columns) return source;
            source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{std::move(table),{}});
            return source;
        }
        if (kind==K::BigQuery || isSpanner(kind)) {
            const bool bigquery=kind==K::BigQuery;
            CatalogNode node;
            node.kind="table";
            node.database=bigquery ? profile.database.section('.',0,0) : profile.database;
            if (relation->names.size()==3 && relation->names.front()!=node.database) return {};
            node.schema=relation->names.size()>=2 ? relation->names[relation->names.size()-2] :
                bigquery ? profile.database.section('.',1,1) : kind==K::SpannerPostgres ? QString("public") : QString{};
            node.name=node.object=relation->names.last();
            if (bigquery && node.schema.isEmpty()) return {};
            auto table=bigquery ? readBigQueryTable(database,profile,node,cancel,false) :
                readSpannerTable(database,profile,node,cancel,false);
            QueryDataSource source{node.database,node.schema,node.object,relation->filter};
            const auto keys=primaryKeyColumns(table);
            if (!snapshot || table.node.kind!="table" ||
                (bigquery && (table.node.detail!="TABLE" || table.node.key.isEmpty())) ||
                (!bigquery && table.node.detail!="BASE TABLE") ||
                keys.isEmpty() || snapshot->truncated || snapshot->cellTruncated || snapshot->cancelled ||
                !snapshot->error.isEmpty() || !std::all_of(table.columns.cbegin(),table.columns.cend(),
                    bigquery ? bigQueryScalarColumn : kind==K::SpannerPostgres ? spannerPostgresScalarColumn : spannerScalarColumn))
                return source;
            QStringList fields;
            for (const auto& column : table.columns) fields<<column.name;
            if (fields!=snapshot->columns) return source;
            for (const auto& row : snapshot->rows) {
                if (row.size()!=fields.size()) return source;
                for (const auto field : keys) if (row[field].isNull()) return source;
            }
            source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{std::move(table),{}});
            return source;
        }
        if (kind==K::Access) {
            if (relation->names.size()!=1) return {};
            CatalogNode node;
            node.kind="table";
            node.name=node.object=relation->names.front();
            auto table=readAccessTable(database,node,cancel,false);
            QueryDataSource source{{},{},node.object,relation->filter};
            if (!snapshot || !accessLocalTable(table.node) || primaryKeyColumns(table).isEmpty() ||
                snapshot->truncated || snapshot->cellTruncated || snapshot->cancelled || !snapshot->error.isEmpty() ||
                !std::all_of(table.columns.cbegin(),table.columns.cend(),accessWritableColumn)) return source;
            QStringList names;
            for (const auto& column : table.columns) names<<column.name;
            if (names!=snapshot->columns) return source;
            for (const auto& row : snapshot->rows) {
                if (row.size()!=names.size()) return source;
                for (const auto key : primaryKeyColumns(table))
                    if (row[key].isNull()) return source;
            }
            source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{std::move(table),{}});
            return source;
        }
        if (kind==K::ManticoreSearch) {
            if (relation->names.size()!=1) return {};
            CatalogNode node;
            node.kind="table";
            node.name=node.object=relation->names.front();
            auto schema=readManticoreTable(database,node,cancel,false);
            QueryDataSource source{{},{},schema.node.object,relation->filter};
            if (!snapshot || snapshot->cancelled || snapshot->cellTruncated || snapshot->truncated || !snapshot->error.isEmpty() ||
                !manticoreLocalRt(schema.node) || schema.rawSql.isEmpty() ||
                !std::all_of(schema.columns.cbegin(),schema.columns.cend(),manticoreWritableColumn)) return source;
            QStringList names;
            for (const auto& field : schema.columns) names<<field.name;
            const auto id=names.indexOf("id");
            if (names!=snapshot->columns || id<0) return source;
            QSet<QString> unique;
            for (const auto& row : snapshot->rows) {
                const auto value=row.value(id).toString();
                if (row.size()!=names.size() || value.isEmpty() || unique.contains(value)) return source;
                unique.insert(value);
            }
            source.editableSnapshot=std::make_shared<const EditableQuerySnapshot>(EditableQuerySnapshot{std::move(schema),{}});
            return source;
        }
        if (directCatalog) {
            auto source = catalogTable(database, profile, *relation, cancel);
            if (source && supportsCachedQueryEditing(kind) && snapshot) {
                try {
                    source->editableSnapshot=editSnapshot(database,profile,*source,*snapshot,cancel);
                } catch (const std::exception&) {
                    if (cancel->load()) return {};
                    if (kind!=K::HsqlDb) throw;
                }
            }
            return source;
        }
        const auto name = relation->names.last();
        const auto owned = relation->names.size() == 2;
        const auto target = relation->identifiers.join('.');
        constexpr QueryLimits limits{2, 16384, 4096};
        if (kind == K::SQLite) {
            if (name.startsWith("sqlite_", Qt::CaseInsensitive) || name.compare("harbor_meta", Qt::CaseInsensitive) == 0 ||
                (owned && relation->names.first().compare("main", Qt::CaseInsensitive) != 0))
                return {};
            const auto match = database.executeBound(
                "SELECT schema, name, type FROM pragma_table_list() "
                "WHERE name = ? COLLATE NOCASE AND schema IN ('main', 'temp') "
                "AND (schema = 'main' OR ? = 0) ORDER BY schema = 'temp' DESC LIMIT 1",
                {name, owned ? 1 : 0}, limits, cancel);
            if (!match.error.isEmpty() || match.cancelled || match.rows.size() != 1)
                return {};
            const auto& row = match.rows.front();
            if (row.value(0).toString() != "main" || row.value(2).toString() != "table")
                return {};
            QueryDataSource source{"main", "main", row.value(1).toString(), relation->filter};
            if (snapshot) source.editableSnapshot = editSnapshot(database, profile, source, *snapshot, cancel);
            return source;
        }
        if (isMySqlFamily(kind)) {
            QString sessionDatabase;
            if (!owned || kind == K::Dolt) {
                const auto current = database.execute("SELECT DATABASE()", limits, cancel);
                if (!current.error.isEmpty() || current.cancelled || current.rows.size() != 1)
                    return {};
                sessionDatabase = current.rows.front().value(0).toString();
            }
            const auto db = owned ? relation->names.first() : sessionDatabase;
            if (db.isEmpty())
                return {};
            // SHOW CREATE sees the same temporary-table shadowing as the SELECT.
            const auto definition = database.execute("SHOW CREATE TABLE " + target, limits, cancel);
            if (!definition.error.isEmpty() || definition.cancelled || definition.truncated ||
                definition.cellTruncated || definition.rows.size() != 1 ||
                definition.columns.value(1) != "Create Table")
                return {};
            const auto& row = definition.rows.front();
            if (!row.value(1).toString().startsWith("CREATE TABLE ", Qt::CaseInsensitive) ||
                row.value(0).toString().isEmpty())
                return {};
            QueryDataSource source{db, {}, row.value(0).toString(), relation->filter};
            if (kind == K::Dolt) {
                CatalogNode node;
                node.kind = "table";
                node.database = db;
                node.object = source.object;
                if (isSystemCatalogNode(kind,node)) return {};
                const auto branch = doltWorkingBranch(database,db,cancel);
                // An unqualified SELECT uses the selected database and branch.
                // A qualified SELECT may address a different revision of that repository.
                if (branch.isEmpty() || (owned && db != sessionDatabase)) snapshot = nullptr;
            }
            if (supportsCachedQueryEditing(kind) && snapshot) {
                // PROCESS may be withheld from otherwise editable tables. Keep the
                // normal table data page available if the stronger check fails.
                try {
                    source.editableSnapshot = editSnapshot(database, profile, source, *snapshot, cancel);
                } catch (const std::exception&) {
                    if (cancel->load()) return {};
                }
            }
            return source;
        }
        QueryResult match;
        if (kind == K::SQLServer) {
            match = database.executeBound(
                "SELECT DB_NAME(), SCHEMA_NAME(t.schema_id), t.name FROM sys.tables t "
                "WHERE t.object_id = OBJECT_ID(CAST(? AS nvarchar(776)), 'U') AND t.is_ms_shipped = 0",
                {target}, limits, cancel);
        } else {
            const PostgresCatalogNames names(kind);
            const auto catalog =
                "SELECT "+names.builtin("current_database")+"(), n.nspname, c.relname FROM "+names.object("class")+" c "
                "JOIN "+names.object("namespace")+" n ON n.oid = c.relnamespace "
                "WHERE c.relkind IN ('r','p') AND c.relpersistence IN ('p','u') "
                "AND n.nspname NOT IN ('pg_catalog','sys_catalog','ux_catalog','information_schema')";
            if (usesRenamedPostgresCatalog(kind)) {
                match = database.executeBound(catalog+" AND c.oid = CAST(? AS regclass)",
                                              {target},limits,cancel);
            } else if (usesGaussJdbc(kind)) {
                const auto identifier = [&](int index) {
                    const auto name = relation->names[index];
                    return relation->identifiers[index].startsWith('"') ? name
                        : QString::fromUtf8(name.toUtf8().toLower());
                };
                const auto requested = owned ? QVector<QVariant>{identifier(1), identifier(0)}
                                             : QVector<QVariant>{identifier(0)};
                match = database.executeBound(catalog + " AND c.relname=? AND " +
                    (owned ? "n.nspname=?" : "pg_catalog.pg_table_is_visible(c.oid)"),
                    requested, limits, cancel);
            } else if (kind==K::IvorySql) {
                // A wire-protocol result OID is the exact object resolved by the query's own parser.
                const auto oid=snapshot ? snapshot->columnTableOids.value(0) : 0;
                if (oid && snapshot->columnTableOids.size()==snapshot->columns.size() &&
                    std::all_of(snapshot->columnTableOids.cbegin(),snapshot->columnTableOids.cend(),
                                [oid](quint32 value) { return value==oid; })) {
                    match=database.executeBound(catalog+" AND c.oid=$1::oid",
                                                {QString::number(oid)},limits,cancel);
                } else {
                    const auto settings=database.execute(
                        "SELECT current_setting('ivorysql.compatible_mode',true),"
                        "current_setting('ivorysql.enable_case_switch',true),"
                        "current_setting('ivorysql.identifier_case_switch',true)",limits,cancel);
                    if (!settings.error.isEmpty() || settings.cancelled || settings.rows.size()!=1 ||
                        settings.rows.front().size()!=3) return {};
                    const auto row=settings.rows.front();
                    const auto mode=row.value(0).toString()=="oracle" && row.value(1).toString()=="on"
                        ? row.value(2).toString() : QString("normal");
                    QStringList names;
                    for (qsizetype index=0;index<relation->names.size();++index) {
                        auto name=relation->names.at(index);
                        const auto& spelling=relation->identifiers.at(index);
                        if (spelling.startsWith('"')) {
                            if (mode=="interchange" || (mode=="lowercase" && name==name.toUpper()))
                                name=ivorySqlIdentifierCase(name);
                        } else if (!spelling.startsWith("U&\"",Qt::CaseInsensitive)) name=name.toLower();
                        names << quoteIdentifier(name,K::PostgreSQL);
                    }
                    match=database.executeBound(catalog+" AND c.oid=pg_catalog.to_regclass($1)",
                                                {names.join('.')},limits,cancel);
                }
            } else {
                match = database.executeBound(catalog + " AND c.oid=pg_catalog.to_regclass($1)",
                                              {target}, limits, cancel);
            }
        }
        if (!match.error.isEmpty() || match.cancelled || match.rows.size() != 1)
            return {};
        const auto& row = match.rows.front();
        QueryDataSource source{row.value(0).toString(), row.value(1).toString(),
                               row.value(2).toString(), relation->filter};
        if (source.database.isEmpty() || source.schema.isEmpty() || source.object.isEmpty() ||
            (kind==K::IvorySql && source.schema=="sys"))
            return {};
        // DoltgreSQL reports zero table OIDs in the wire result; an explicit
        // schema is required to rule out search-path or temporary shadows.
        if ((kind==K::SQLServer || usesPostgresResultValues(kind)) && snapshot &&
            (kind!=K::Doltgres || owned)) {
            try {
                source.editableSnapshot=editSnapshot(database,profile,source,*snapshot,cancel);
            } catch (const std::exception&) {
                if (cancel->load()) return {};
            }
        }
        return source;
    } catch (const std::exception&) {
        // Missing catalog privileges or old server versions only remove the shortcut.
        return {};
    }
}
}
