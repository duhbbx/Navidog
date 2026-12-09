#include "quesail/materialize.hpp"
#include "quesail/intersystems.hpp"
#include "quesail/firebird_schema_export.hpp"
#include "quesail/kwdb.hpp"
#include "quesail/http_documents.hpp"
#include "quesail/questdb.hpp"
#include "quesail/tdengine.hpp"
#include "quesail/iotdb.hpp"
#include "quesail/cnosdb.hpp"
#include "quesail/view_design.hpp"
#include "quesail/analytical_jdbc.hpp"
#include "quesail/statement_templates.hpp"
#include "quesail/spanner.hpp"
#include "quesail/risingwave.hpp"
#include "quesail/hana.hpp"
#include "quesail/neo4j.hpp"
#include "quesail/nebula_design.hpp"
#include "quesail/bigquery.hpp"
#include "quesail/result_export.hpp"
#include "quesail/cql_indexes.hpp"
#include "quesail/cql_schema_export.hpp"
#include "quesail/cql_values.hpp"
#include "quesail/cql_views.hpp"
#include "quesail/sqlite_view_rename.hpp"
#include "quesail/remote_sqlite.hpp"
#include "quesail/search_index.hpp"
#include "quesail/http_services.hpp"
#include "../src/drivers/timeseries_http.hpp"
#include "quesail/meilisearch.hpp"
#include "quesail/manticore.hpp"
#include "quesail/access.hpp"
#include "quesail/dynamodb.hpp"
#include "quesail/solr.hpp"
#include "quesail/oracle_schema_export.hpp"
#include "quesail/manual_jdbc_profiles.hpp"
#include "../src/core/jdbc_catalog.hpp"
#include "quesail/sqlserver_dependency_drop.hpp"
#include "quesail/sqlserver_schema_export.hpp"
#include "quesail/postgres_routine.hpp"
#include "quesail/timescale_design.hpp"
#include "quesail/pgwire_export.hpp"
#include "quesail/cockroach_schema_export.hpp"
#include "quesail/cockroach_materialized_view.hpp"
#include "quesail/dameng_schema_export.hpp"
#include "quesail/jdbc_routine_call.hpp"
#include "quesail/mysql_accounts.hpp"
#include "quesail/mysql_event_design.hpp"
#include "quesail/server_accounts.hpp"
#include "quesail/table_actions.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/document_commands.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/tablespaces.hpp"
#include "quesail/result_filter.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/debugger.hpp"
#include "quesail/bulk_tables.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/connection_options.hpp"
#include "quesail/transwarp_catalog.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/tdsql_table.hpp"
#include "quesail/goldendb.hpp"
#include "quesail/package_design.hpp"
#include "quesail/package_members.hpp"
#include "quesail/trigger_design.hpp"
#include "../src/core/dolt_catalog.hpp"
#include "quesail/query_data_source.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/innodb_tablespace_transport.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/object_management.hpp"
#include "quesail/view_design.hpp"
#include "quesail/snowflake_catalog.hpp"
#include "quesail/databricks_catalog.hpp"
#include "quesail/hive_catalog.hpp"
#include "quesail/spark_catalog.hpp"
#include "quesail/impala_catalog.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/warehouse_data_edit.hpp"
#include "quesail/server_accounts.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/source_design.hpp"
#include <QBuffer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QTest>
#include <limits>

using namespace quesail;

namespace {
QueryResult mockRows(const QVector<QVector<QVariant>>& rows) {
    QueryResult result;
    result.rows = rows;
    return result;
}

class BigQueryObjectMock final : public Database {
public:
    QString selected,lastStatement;
    QVector<QVariant> lastBindings;
    QString identity="1740000000123";
    QueryResult response;
    void setQuerySchema(const QString& schema,const Cancellation&) override { selected=schema; }
    QueryResult execute(const QString& sql,QueryLimits limits,const Cancellation& cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString& sql,const QVector<QVariant>& parameters,QueryLimits,const Cancellation&) override {
        lastStatement=sql;
        lastBindings=parameters;
        if (sql.startsWith("BEGIN TRANSACTION")) return response;
        if (sql.startsWith("SELECT ddl")) return mockRows({{"CREATE TABLE `sample-project.ds.entries` (id INT64 NOT NULL, value STRING)"}});
        return {};
    }
    CatalogResult nativeCatalog(const CatalogNode& node,const Cancellation&) override {
        CatalogResult result;
        if (node.kind!="bigQueryTableDetails") return result;
        auto table=node;
        table.kind="table";
        table.database="sample-project";
        table.detail="TABLE";
        table.key=identity;
        const QJsonArray fields{QJsonObject{{"name","id"},{"type","INTEGER"},{"mode","REQUIRED"}},
            QJsonObject{{"name","value"},{"type","STRING"},{"defaultValueExpression","'new'"}}};
        const QJsonObject properties{
            {"schema",QJsonObject{{"fields",fields}}},
            {"tableConstraints",QJsonObject{{"primaryKey",QJsonObject{{"columns",QJsonArray{"id"}}}}}}
        };
        table.tableProperties=properties.toVariantMap();
        result.nodes<<table;
        return result;
    }
    QStringList tables() override { return {"entries"}; }
    QString serverVersion() override { return "BigQuery REST v2"; }
};

class AccessFileCatalog final : public Database {
public:
    QStringList calls;
    QString fileIdentity="sample-page-21";
    QString title="Original";
    bool rejectUpdate=false;
    bool linked=false;
    QStringList tables() override { return {"Order Items"}; }
    QString serverVersion() override { return "V2010"; }
    QueryResult transaction(TransactionAction action,const Cancellation&) override {
        calls<<(action==TransactionAction::Begin ? "BEGIN" :
            action==TransactionAction::Commit ? "COMMIT" : "ROLLBACK");
        return {};
    }
    QueryResult jdbcMetadata(JdbcMetadata kind,const QString& schema,const QString& object,
                             QueryLimits,const Cancellation&) override {
        if (!schema.isEmpty()) throw std::runtime_error("unexpected Access schema");
        QueryResult result;
        switch (kind) {
        case JdbcMetadata::AccessTables:
            if (object.isEmpty() || object=="Order Items")
                result.rows={{"Order Items",linked ? "LINKED" : "LOCAL", linked ? "1" : "0",fileIdentity}};
            return result;
        case JdbcMetadata::AccessQueries:
            result.rows={{"Active Orders","SELECT","701","SELECT * FROM [Order Items] WHERE [Amount] > 0;",""}};
            return result;
        default: break;
        }
        if (object!="Order Items") throw std::runtime_error("unexpected Access table");
        switch (kind) {
        case JdbcMetadata::AccessProperties:
            result.rows={{"","","fixture orders","","",""},
                         {"ID","LONG","","","",""},
                         {"Display Name","TEXT","fixture label","'draft'","",""},
                         {"Amount","MONEY","","0",">=0","Amount must be valid"}};
            return result;
        case JdbcMetadata::Columns:
            result.columns={"COLUMN_NAME","TYPE_NAME","DATA_TYPE","COLUMN_SIZE","DECIMAL_DIGITS","NULLABLE","COLUMN_DEF","REMARKS","IS_AUTOINCREMENT"};
            result.rows={{"ID","INTEGER",4,10,0,0,"","","NO"},
                         {"Display Name","VARCHAR",12,80,0,1,"","","NO"},
                         {"Amount","DECIMAL",3,19,4,1,"","","NO"}};
            return result;
        case JdbcMetadata::PrimaryKeys:
            result.columns={"COLUMN_NAME","KEY_SEQ","PK_NAME"};
            result.rows={{"ID",1,"PrimaryKey"}};
            return result;
        case JdbcMetadata::ImportedKeys:
            return {};
        case JdbcMetadata::Indexes:
            result.columns={"TABLE_NAME","INDEX_NAME","COLUMN_NAME","NON_UNIQUE","ORDINAL_POSITION","ASC_OR_DESC"};
            result.rows={{"Order Items","by_amount","Amount",true,1,"D"}};
            return result;
        default: throw std::runtime_error("unexpected Access metadata request");
        }
    }
    QueryResult execute(const QString& sql,QueryLimits limits,const Cancellation& cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString& sql,const QVector<QVariant>& values,QueryLimits,const Cancellation&) override {
        calls<<sql;
        if (sql=="SELECT [ID], [Display Name], [Amount] FROM [Order Items] WHERE [ID] = ?" &&
            values==QVector<QVariant>{7}) return mockRows({{7,title,"12.3400"}});
        if (sql.startsWith("UPDATE [Order Items] SET ")) {
            QueryResult result;
            if (rejectUpdate) result.error="simulated Access write rejection";
            else result.affectedRows=1;
            return result;
        }
        throw std::runtime_error(("unexpected Access fixture query: "+sql).toStdString());
    }
};

class ManticoreCatalog final : public Database {
public:
    QStringList calls;
    QString title="Original";
    bool rejectReplacement=false;
    bool changedDefinition=false;
    QStringList tables() override { return {"articles"}; }
    QString serverVersion() override { return "27.1.5"; }
    QueryResult executeBound(const QString& sql,const QVector<QVariant>& values,QueryLimits limits,
                             const Cancellation& cancel) override {
        if (!values.isEmpty()) throw std::runtime_error("unexpected Manticore parameters");
        return execute(sql,limits,cancel);
    }
    QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
        calls<<sql;
        if (sql=="SHOW TABLES" || sql=="SHOW TABLES LIKE 'articles'")
            return mockRows({{"articles","rt"}});
        if (sql=="DESCRIBE `articles`")
            return mockRows({{"id","bigint",""},{"title","text","indexed stored"},{"score","integer",""}});
        if (sql=="SHOW CREATE TABLE `articles`")
            return mockRows({{"articles",changedDefinition ? "CREATE TABLE articles(title text, score int, region string)" :
                "CREATE TABLE articles(title text, score int)"}});
        if (sql=="SHOW TABLE `articles` INDEXES")
            return mockRows({{"score","secondary","1"}});
        if (sql=="SHOW PLUGINS")
            return mockRows({{"udf","points","score.so",0,"INT"},{"ranker","rank","score.so",0,""}});
        if (sql=="SHOW MV `ingest`")
            return mockRows({{"ingest","CREATE MATERIALIZED VIEW ingest TO articles AS SELECT id FROM feed",0}});
        if (sql=="SELECT `id`, `title`, `score` FROM `articles` WHERE `id` = 7 LIMIT 2")
            return mockRows({{7,title,10}});
        if (sql.startsWith("REPLACE INTO ")) {
            if (rejectReplacement) {
                QueryResult error;
                error.error="simulated replacement rejection";
                return error;
            }
            return {};
        }
        if (QStringList{"BEGIN","COMMIT","ROLLBACK"}.contains(sql)) return {};
        throw std::runtime_error(("unexpected Manticore fixture query: "+sql).toStdString());
    }
};

class DuckDbQueryCatalog final : public Database {
public:
    bool shadowed=false;
    bool changedIdentity=false;
    int identityReads=0;

    QueryResult execute(const QString& sql,QueryLimits limits,const Cancellation& cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString& sql,const QVector<QVariant>&,QueryLimits,const Cancellation&) override {
        const QString ddl="CREATE TABLE items (id HUGEINT PRIMARY KEY, payload BLOB)";
        if (sql.startsWith("SELECT current_database()")) return mockRows({{"audit","main"}});
        if (sql.startsWith("SELECT database_name,schema_name,name,editable")) {
            if (shadowed) return mockRows({{"temp","main","items",false},{"audit","main","items",true}});
            return mockRows({{"audit","main","items",true}});
        }
        if (sql.startsWith("SELECT database_oid,schema_oid,table_oid,sql"))
            return mockRows({{200,201,changedIdentity?++identityReads:202,ddl}});
        if (sql.startsWith("SELECT sql,comment FROM duckdb_tables()")) return mockRows({{ddl,""}});
        if (sql.startsWith("SELECT column_name,data_type,is_nullable,column_default,comment"))
            return mockRows({{"id","HUGEINT",false,QVariant{},""},{"payload","BLOB",true,QVariant{},""}});
        if (sql.startsWith("SELECT constraint_index,UNNEST(")) return mockRows({{0,"id",1}});
        if (sql.startsWith("SELECT constraint_name,constraint_type")) return mockRows({{"items_pkey","PRIMARY KEY","PRIMARY KEY(id)","",0}});
        QueryResult out;
        out.error="Unexpected DuckDB catalog statement: "+sql;
        return out;
    }
    QStringList tables() override { return {"items"}; }
    QString serverVersion() override { return "v1.4.0"; }
};

class SqliteResultCatalog final : public Database {
public:
    bool shadowed = false;
    bool versionChanges = false;
    int reads = 0;

    QueryResult execute(const QString& sql, QueryLimits bounds, const Cancellation& cancel) override {
        return executeBound(sql, {}, bounds, cancel);
    }
    QueryResult executeBound(const QString& sql, const QVector<QVariant>&, QueryLimits, const Cancellation&) override {
        if (sql.startsWith("SELECT schema, name, type FROM pragma_table_list"))
            return mockRows({{shadowed ? "temp" : "main", "items", "table"}});
        if (sql == "PRAGMA main.schema_version") return mockRows({{versionChanges ? ++reads : 41}});
        if (sql.startsWith("SELECT d.file,s.rootpage,s.sql"))
            return mockRows({{"/sqlite/mock.sqlite", 2, "CREATE TABLE items (id integer primary key, note text)"}});
        if (sql.startsWith("SELECT name,type,[notnull],dflt_value,pk,hidden"))
            return mockRows({{"id", "INTEGER", 1, QVariant{}, 1, 0}, {"note", "TEXT", 0, QVariant{}, 0, 0}});
        QueryResult result;
        result.error = "Unexpected SQLite catalog request: " + sql;
        return result;
    }
    QStringList tables() override { return {"items"}; }
    QString serverVersion() override { return "3.51.0"; }
};

class CqlImportCatalog final : public Database {
public:
    const QString identity = "bcf11754-ed86-4dce-a7c9-c85e1eb60ca8";
    QStringList mutations;
    bool uncertain = false;

    QueryResult execute(const QString& sql, QueryLimits bounds, const Cancellation& cancel) override {
        return executeBound(sql, {}, bounds, cancel);
    }
    QueryResult executeBound(const QString& sql, const QVector<QVariant>&, QueryLimits, const Cancellation&) override {
        if (sql.startsWith("SELECT id FROM system_schema.tables")) return mockRows({{identity}});
        if (sql.startsWith("SELECT column_name,type,kind,position,clustering_order"))
            return mockRows({{"tenant", "text", "partition_key", 0, "none"},
                             {"id", "int", "clustering", 0, "asc"}, {"note", "text", "regular", -1, "none"}});
        if (sql.startsWith("BEGIN BATCH") || sql.startsWith("INSERT INTO")) {
            mutations << sql;
            auto result = mockRows({{mutations.size() == 1}});
            result.columns << "[applied]";
            if (uncertain && mutations.size() == 2) result.error = "connection lost";
            return result;
        }
        auto result = QueryResult{};
        result.error = "Unexpected CQL: " + sql;
        return result;
    }
    QStringList tables() override { return {"sample"}; }
    QString serverVersion() override { return "5.0.0"; }
};

class MySqlCatalog final : public Database {
public:
    bool canReadIdentity = true, temporary = false, heatWave = true;
    quint64 id = 42;
    QString version = "9.5.0", pdAddress = "pd-a:2379";
    quint64 tablet = 900;
    QString tenant = "dev";
    QString physicalSuffix = "4oB9";
    QString distributedTableDdl;
    QString currentDatabase = "sample", branch = "main", head = "head", workingTable = "table";
    bool dolt() const { return version.contains("Dolt"); }
    bool tdSql() const { return version.contains("TDSQL"); }
    bool goldenDb() const { return version.contains("GoldenDB"); }
    bool showMaterialized = false;
    bool tiDb() const { return version.contains("TiDB"); }
    bool oceanBase() const { return version.contains("OceanBase"); }

    QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
        if (sql == "SELECT @@SESSION.sql_mode")
            return mockRows({{"STRICT_TRANS_TABLES"}});
        if (version.contains("PolarDB-X")) {
            if (sql == "SHOW FULL TABLES FROM `sample`") {
                if (showMaterialized) return mockRows({{"items","BASE TABLE"},{"items_Materialized","VIEW"}});
                return mockRows({{"items","BASE TABLE"}});
            }
            if (sql == "SHOW TOPOLOGY FROM `sample`.`items`") {
                auto topology = mockRows({{"items_"+physicalSuffix,"sample_001","node-1"},
                                          {"items_"+physicalSuffix+"2","sample_002","node-2"}});
                topology.columns = {"TABLE_NAME","PHY_DB_NAME","DN_ID"};
                return topology;
            }
            if (!distributedTableDdl.isEmpty() && sql.startsWith("SHOW CREATE TABLE "))
                return mockRows({{"items", distributedTableDdl}});
            if (sql.startsWith("SELECT engine,table_collation,row_format,table_comment"))
                return mockRows({{"InnoDB","utf8mb4_bin","Compact",""}});
            if (sql.startsWith("SELECT index_name,non_unique"))
                return mockRows({{"PRIMARY",0,1,"id",QVariant{},"A","BTREE",""}});
            if (sql.contains("information_schema.referential_constraints")) return {};
        }
        if (tiDb()) {
            if (sql.contains("information_schema.CLUSTER_INFO"))
                return canReadIdentity ? mockRows({{pdAddress},{"pd-b:2379"}}) : QueryResult{};
        }
        if (tiDb() || oceanBase()) {
            if (sql.startsWith("SELECT engine,table_collation,row_format,table_comment"))
                return mockRows({{"InnoDB","utf8mb4_bin","Compact",""}});
            if (sql.startsWith("SELECT index_name,non_unique"))
                return mockRows({{"PRIMARY",0,1,"id",QVariant{},"A","BTREE",""}});
            if (sql.startsWith("SELECT TIDB_PK_TYPE")) return mockRows({{"NONCLUSTERED"}});
            if (sql.contains("information_schema.referential_constraints")) return {};
            if (sql.contains("FROM information_schema.triggers")) return {};
        }
        if (sql.startsWith("SHOW GLOBAL STATUS")) return mockRows({{"rapid_plugin_bootstrapped",heatWave ? "YES" : "NO"}});
        if (sql == "SELECT DATABASE()") return mockRows({{currentDatabase}});
        if (dolt()) {
            if (sql == "SELECT DATABASE(), ACTIVE_BRANCH()")
                return mockRows({{currentDatabase,branch}});
            if (sql.startsWith("SET SESSION dolt_") || sql == "SET SESSION foreign_key_checks=1" ||
                sql == "SET SESSION autocommit=1")
                return {};
            if (sql == "SHOW FULL TABLES")
                return mockRows({{"items","BASE TABLE"},{"dolt_history_items","BASE TABLE"},
                                 {"a_report","VIEW"},{"z_items","VIEW"}});
            if (sql.startsWith("SELECT TABLE_NAME, VIEW_DEFINITION"))
                return mockRows({{"a_report","SELECT id FROM z_items"},{"z_items","SELECT id FROM items"}});
            if (sql.startsWith("SHOW CREATE VIEW ")) {
                const bool report = sql.endsWith("`a_report`");
                auto definition = mockRows({{report ? "a_report" : "z_items",report ?
                    "CREATE VIEW `a_report` AS SELECT id FROM z_items" :
                    "CREATE VIEW `z_items` AS SELECT id FROM items"}});
                definition.columns = {"View","Create View"};
                return definition;
            }
            if (sql == "SELECT `id` FROM `items` ORDER BY `id` LIMIT 128 OFFSET 0") {
                auto page = mockRows({{7}});
                page.columns = {"id"};
                page.columnTypes = {"INT"};
                return page;
            }
            if (sql.startsWith("SELECT ROUTINE_NAME FROM") || sql.startsWith("SELECT TRIGGER_NAME FROM") ||
                sql.startsWith("SELECT EVENT_NAME FROM"))
                return {};
        }
        if (tdSql() && sql == "/*proxy*/show status") {
            auto result = mockRows({{"cluster","group_1"},{"set","set_a,set_b"}});
            result.columns = {"status_name","value"};
            return result;
        }
        if (sql.startsWith("SHOW CREATE TABLE ")) {
            QString ddl = temporary ? "CREATE TEMPORARY TABLE items (id INT PRIMARY KEY)" :
                "CREATE TABLE items (id INT PRIMARY KEY) ENGINE=InnoDB";
            if (tiDb() && !temporary)
                ddl = "CREATE TABLE `items` (`id` INT NOT NULL, PRIMARY KEY (`id`) "
                      "/*T![clustered_index] NONCLUSTERED */, CONSTRAINT `positive` "
                      "CHECK ((`id` > 0)) /*!80016 NOT ENFORCED */) ENGINE=InnoDB";
            if (oceanBase() && !temporary)
                ddl = "CREATE TABLE `items` (`id` INT NOT NULL, PRIMARY KEY (`id`), "
                      "CONSTRAINT `positive` CHECK ((`id` > 0)) NOT ENFORCED) TABLESPACE `storage`";
            if (tdSql()) ddl += " SHARDKEY=id";
            if (goldenDb()) {
                ddl += " DISTRIBUTED BY HASH(`id`)(g1,g2)";
                if (!distributedTableDdl.isEmpty()) ddl = distributedTableDdl;
            }
            auto result = mockRows({{"items",ddl}});
            result.columns = {"Table","Create Table"};
            return result;
        }
        if (oceanBase() && sql.startsWith("SHOW CREATE DATABASE "))
            return mockRows({{"sample","CREATE DATABASE `default tablespace preview` DEFAULT TABLESPACE `space``name`"}});
        if (sql.startsWith("SELECT column_name,column_type"))
            return mockRows({{"id","int","NO",QVariant{},"PRI","","","",QVariant{}}});
        if (sql.contains("FROM information_schema.views")) return mockRows({{"normal_view"},{"snapshot_view"}});
        if (sql.startsWith("SHOW CREATE VIEW ")) {
            const bool materialized = sql.contains("snapshot_view");
            auto result = mockRows({{materialized ? "snapshot_view" : "normal_view", materialized
                ? "CREATE ALGORITHM=UNDEFINED MATERIALIZED /*(BY ENGINE=RAPID)*/ DEFINER=`name`@`%` SQL SECURITY DEFINER VIEW `snapshot_view` AS SELECT id FROM items"
                : "CREATE ALGORITHM=UNDEFINED DEFINER=`materialized`@`%` VIEW `normal_view` AS SELECT id FROM items"}});
            result.columns = {"View","Create View"};
            return result;
        }
        throw std::runtime_error("Unexpected SQL in offline MySQL catalog fixture");
    }
    QueryResult executeBound(const QString& sql, const QVector<QVariant>& args, QueryLimits,
                             const Cancellation&) override {
        if (dolt() && sql == "SELECT DOLT_HASHOF('HEAD'), DOLT_HASHOF_TABLE(?)" &&
            args == QVector<QVariant>{"items"})
            return mockRows({{head,workingTable}});
        const bool mySqlStorageLookup = sql.contains("CAST(CONCAT(IF(@@lower_case_table_names=0") &&
            (sql.contains("FROM information_schema.INNODB_TABLESPACES") ||
             sql.contains("FROM information_schema.INNODB_SYS_TABLES"));
        const auto expectedScope = mySqlStorageLookup
            ? QVector<QVariant>{"sample","sample","items","items"} : QVector<QVariant>{"sample","items"};
        if (args != expectedScope)
            throw std::runtime_error("MySQL fixture lookup escaped its scope");
        if (goldenDb() && sql.startsWith("SELECT @@server_uuid,o.OBJECT_ID,o.DATA_OBJECT_ID"))
            return canReadIdentity ? mockRows({{"goldendb-catalog",id,tablet}}) : QueryResult{};
        if (goldenDb() && sql.startsWith("SELECT owner,mview_name FROM all_mviews"))
            return showMaterialized ? mockRows({{"sample","items"}}) : QueryResult{};
        if (goldenDb() && sql.startsWith("SELECT owner,trigger_name,status FROM all_triggers"))
            return mockRows({{"sample","items","ENABLED"}});
        if (tdSql() && sql.startsWith("/*sets:set_a*/SELECT @@server_uuid"))
            return mockRows({{"instance_a",id}});
        if (tdSql() && sql.startsWith("/*sets:set_b*/SELECT @@server_uuid"))
            return mockRows({{"instance_b",tablet}});
        if (oceanBase() && sql.contains("DBA_OB_TABLE_LOCATIONS"))
            return canReadIdentity ? mockRows({{1002,tenant,"1733010000.000010",id,tablet},
                                               {1002,tenant,"1733010000.000010",id,tablet+1}})
                                   : QueryResult{};
        if (tiDb() && sql.startsWith("SELECT TIDB_TABLE_ID"))
            return mockRows({{id}});
        const bool maria = version.contains("MariaDB");
        const auto driver = maria ? DatabaseKind::MariaDB : DatabaseKind::MySQL;
        if (sql.startsWith("SELECT " + mySqlServerIdentityExpression(driver) + ", i.TABLE_ID")) {
            if (!canReadIdentity) throw std::runtime_error("PROCESS denied");
            if (sql.contains("INNODB_SYS_TABLES") != (maria || version.startsWith("5.7")))
                throw std::runtime_error("Incorrect dictionary for the server version");
            return mockRows({{"fixture-server",id}});
        }
        if (sql.startsWith("SELECT DISTINCT t.SPACE")) {
            if (maria)
                return mockRows({{17,"sample/items#P#p0","sample/items#P#p0","sample/items"},
                                 {18,"sample/items#P#p1","sample/items#P#p1","sample/items"}});
            return mockRows({{0,"innodb_system","System"},{7,"data","General"}});
        }
        throw std::runtime_error("Unexpected MySQL bound SQL in offline fixture");
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return version; }
};

class CockroachOperationsCatalog final : public Database {
public:
    QStringList statements;
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "CockroachDB CCL v26.2.1"; }
    QueryResult execute(const QString& sql,QueryLimits limits,const Cancellation& cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString& sql,const QVector<QVariant>&,QueryLimits,const Cancellation&) override {
        statements << sql;
        if (sql.startsWith("BEGIN") || sql.startsWith("SET autocommit_before_ddl") ||
            sql=="ROLLBACK" || sql=="COMMIT") return {};
        if (sql=="SELECT current_database()") return mockRows({{"metrics"}});
        if (sql.contains("[SHOW CREATE DATABASE")) return mockRows({{"CREATE DATABASE metrics"}});
        if (sql.contains("crdb_internal.create_schema_statements")) return mockRows({{"CREATE SCHEMA series"}});
        if (sql.contains("crdb_internal.create_type_statements") || sql.contains("create_function_statements") ||
            sql.contains("create_procedure_statements") || sql.contains("pg_catalog.pg_depend")) return {};
        if (sql.contains("SELECT descriptor_id,schema_name,descriptor_name,descriptor_type")) {
            const QVector<QVariant> table{192,"series","samples","table",
                "CREATE TABLE series.samples (id INT PRIMARY KEY, value DECIMAL, parent INT)",
                R"sql(["ALTER TABLE series.samples ADD CONSTRAINT ref FOREIGN KEY (parent) REFERENCES series.samples(id)"])sql",
                R"sql(["ALTER TABLE series.samples VALIDATE CONSTRAINT ref"])sql","[]"};
            if (sql.contains("descriptor_name=$2")) return mockRows({table});
            return mockRows({{191,"series","rollup","view",
                "CREATE MATERIALIZED VIEW series.rollup AS SELECT count(*) FROM series.samples","[]","[]","[]"},table});
        }
        if (sql.contains("backward_dependencies")) return mockRows({{191,192}});
        if (sql.contains("identity_generation='ALWAYS'")) return {};
        if (sql.contains("[SHOW COLUMNS FROM")) return mockRows({{"id"},{"value"},{"parent"}});
        if (sql.contains("[SHOW INDEXES FROM")) return mockRows({{"id","ASC"}});
        if (sql.startsWith("SELECT \"id\", \"value\", \"parent\"")) {
            auto result=mockRows({{1,"10000000000000000001.25",QVariant{}}});
            result.columns={"id","value","parent"};
            result.columnTypes={"BIGINT","NUMERIC","BIGINT"};
            return result;
        }
        if (sql.contains("[SHOW TRIGGERS FROM")) return {};
        if (sql.startsWith("CREATE TABLE \"series\".\"copies\"") || sql.startsWith("ALTER TABLE \"series\".\"copies\""))
            return {};
        if (sql.startsWith("INSERT INTO \"series\".\"copies\"")) {
            QueryResult result;
            result.affectedRows=2;
            return result;
        }
        if (sql.startsWith("SELECT current_database(),c.oid::text")) return mockRows({{"metrics","191","root","rollup"}});
        if (sql=="SELECT create_statement FROM [SHOW CREATE \"series\".\"rollup\"]") {
            return mockRows({{"CREATE MATERIALIZED VIEW series.rollup AS SELECT count(*) FROM series.samples"}});
        }
        if (sql.startsWith("SELECT pg_get_indexdef")) return {};
        if (sql.startsWith("SELECT a.attname,col_description")) return mockRows({{"count",QVariant{}}});
        throw std::runtime_error(("Unexpected offline CockroachDB query: "+sql).toStdString());
    }
};

class TimescaleOperationsCatalog final : public Database {
public:
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "2.20.1"; }
    QueryResult execute(const QString& sql,QueryLimits limits,const Cancellation& cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
        if (sql.startsWith("SELECT hypertable_name,hypertable_schema") && args==QVector<QVariant>{"series","samples"})
            return mockRows({{"samples","series",2,"19","t","metrics"}});
        if (sql.startsWith("SELECT n.nspname FROM pg_catalog.pg_extension"))
            return mockRows({{"ts api"}});
        if (sql.startsWith("SELECT dimension_number,column_name") && args==QVector<QVariant>{"series","samples"})
            return mockRows({{1,"instant","Time","7 days",QVariant{},QVariant{}},
                             {2,"sensor","Space",QVariant{},QVariant{},10}});
        if (sql.startsWith("SELECT d.column_name,d.partitioning_func_schema"))
            return mockRows({{"instant",QVariant{},QVariant{},QVariant{},QVariant{}},
                             {"sensor","series","shard_hash",QVariant{},QVariant{}}});
        if (sql.contains(".show_tablespaces"))
            return mockRows({{"archive"},{"fast"}});
        if (sql.startsWith("SELECT view_owner,view_definition") && args==QVector<QVariant>{"series","hourly"})
            return mockRows({{"owner","SELECT time_bucket('1 hour',instant) FROM series.samples GROUP BY 1;",
                              "t","t","f","series","samples","_timescaledb_internal","_materialized_hypertable_20","metrics","70"}});
        if (sql.startsWith("SELECT chunk_schema, chunk_name, is_compressed"))
            return mockRows({{"_timescaledb_internal","_hyper_20_39_chunk","t","2026-01-01","2026-01-08"}});
        if (sql.startsWith("SELECT a.view_name, CASE WHEN a.materialized_only"))
            return mockRows({{"hourly","已物化","70"}});
        if (sql.startsWith("SELECT hypertable_name, num_chunks"))
            return mockRows({{"samples","19"}});
        throw std::runtime_error(("Unexpected disconnected TimescaleDB query: " + sql).toStdString());
    }
};

class PostgresOperationsCatalog final : public Database {
public:
    QStringList statements;
    QString doltgresBranch="feature/metrics";
    QString doltgresHash=QString(32,'a');
    QueryResult jdbcMetadata(JdbcMetadata operation,const QString&,const QString&,
                             QueryLimits,const Cancellation&) override {
        if (operation!=JdbcMetadata::Schemas) throw std::runtime_error("Unexpected JDBC catalog operation");
        auto result=mockRows({{"public"},{"App"}});
        result.columns={"TABLE_SCHEM"};
        return result;
    }

    QStringList tables() override { return {}; }
    QString serverVersion() override { return "16.4"; }
    QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
        statements << sql;
        if (sql.startsWith("SELECT datname,oid::text FROM pg_catalog.pg_database") ||
            sql.startsWith("SELECT datname,oid::text FROM sys_catalog.sys_database") ||
            sql.startsWith("SELECT datname,oid::text FROM ux_catalog.ux_database"))
            return mockRows({{"sample","42"},{"analytics","73"}});
        if (sql=="SELECT pg_catalog.current_database()" || sql=="SELECT sys_catalog.current_database()" ||
            sql=="SELECT ux_catalog.current_database()")
            return mockRows({{"sample"}});
        if (sql=="BEGIN" || sql=="COMMIT" || sql=="ROLLBACK") return {};
        if (sql=="SELECT pg_catalog.current_database(), active_branch()")
            return mockRows({{"sample/feature/metrics",doltgresBranch}});
        if (sql.startsWith("SELECT c.oid::text,dolt_hashof_db()") && args==QVector<QVariant>{"public","items"})
            return mockRows({{"86",doltgresHash}});
        if (sql.startsWith("SET dolt_")) return {};
        if (sql.startsWith("SELECT n.nspname,p.proname,l.lanname,pg_catalog.pg_get_functiondef(p.oid)") &&
            args==QVector<QVariant>{"67","public","fn","f"})
            return mockRows({{"public","fn","sql","CREATE FUNCTION fn() RETURNS integer LANGUAGE sql AS $$ SELECT 42 $$","f"}});
        if (sql==R"(CREATE OR REPLACE FUNCTION "public"."fn"() RETURNS integer LANGUAGE sql AS $$ SELECT 42 $$)")
            return {};
        if (sql.startsWith("SELECT d.oid::text,n.oid::text,c.oid::text") &&
            args==QVector<QVariant>{"sample","public","items"})
            return mockRows({{"42","2200","86","110","87"}});
        if (sql.startsWith("SELECT pg_catalog.current_database(), n.nspname, c.relname") &&
            (args==QVector<QVariant>{"public.items"} || args==QVector<QVariant>{"86"} ||
             args==QVector<QVariant>{"\"public\".\"items\""}))
            return mockRows({{"sample","public","items"}});
        if (sql.startsWith("SELECT current_setting('ivorysql.compatible_mode'"))
            return mockRows({{"oracle","on","interchange"}});
        if (sql.startsWith("SELECT a.attname,format_type"))
            return mockRows({{"id","bigint","1",QVariant{},1,"",""},
                             {"Amount","numeric(38,3)","0",QVariant{},0,"",""}});
        if (sql.startsWith("SELECT pg_catalog.current_database(),n.nspname,p.proname,p.prokind") &&
            args==QVector<QVariant>{"67"})
            return mockRows({{"sample","public","overloaded","p","plpgsql",1,"f","BEGIN END"}});
        if (sql.startsWith("SELECT p.i,") && sql.contains("pg_catalog.generate_series") &&
            sql.contains("p.proargtypes[p.i-1]") &&
            (sql.contains("p.oid=CAST(? AS oid)") || sql.contains("p.oid=CAST($1 AS oid)")) &&
            args==QVector<QVariant>{"67"})
            return mockRows({{1,"input","i","integer","pg_catalog","int4","f","b",2},
                             {2,"answer","b","text","pg_catalog","text","f","b",2}});
        if (sql.startsWith("SELECT a.ordinality") && args==QVector<QVariant>{"67"})
            return mockRows({{1,"input","i","integer","pg_catalog","int4","f","b",2},
                             {2,"answer","b","text","pg_catalog","text","f","b",2}});
        if (sql.startsWith("SELECT pg_catalog.current_database(),p.oid::text,l.lanname,v.proname"))
            return mockRows({{"sample",args.size()==3?"78":"67","plpgsql","plpgsql_validator","pg_catalog"}});
        if (sql == "SET check_function_bodies = on" ||
            (sql == "SELECT pg_catalog.plpgsql_validator($1::oid)" &&
                (args == QVector<QVariant>{"67"} || args == QVector<QVariant>{"78"}))) return {};
        if (sql.startsWith("SELECT spcname,oid::text,pg_get_userbyid") && args==QVector<QVariant>{"fast"})
            return mockRows({{"fast","981","owner","/pgdata/fast",QVariant{},"space"}});
        if (sql.startsWith("SELECT pg_catalog.pg_tablespace_size") && args==QVector<QVariant>{"981"})
            return mockRows({{"8192","sample","8192"}});
        if (sql.startsWith("SELECT pg_catalog.pg_relation_filepath") && args==QVector<QVariant>{"981"})
            return mockRows({{"pg_tblspc/981/PG_16/42/86","8192","public.items","86"}});
        if (sql.startsWith("SELECT pg_catalog.current_database(),s.nspname,i.relname") &&
            args==QVector<QVariant>{"public","items","by_id"})
            return mockRows({{"sample","public","by_id","55","pg_default","CREATE INDEX by_id ON public.items(id)","86"}});
        if (sql.startsWith("SELECT spcname FROM pg_catalog.pg_tablespace"))
            return mockRows({{"fast"},{"pg_default"}});
        throw std::runtime_error(("Unexpected disconnected PostgreSQL statement: " + sql).toStdString());
    }
};

class PolarPackageCatalog final : public Database {
public:
    QString release="PolarDB 2.0.14.22.48.0";
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "14.17"; }
    QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
        if (sql=="SHOW polardb_version") return mockRows({{release}});
        if (sql.startsWith("SELECT line,text,owner FROM all_source") && sql.contains("PACKAGE BODY"))
            return mockRows({{1,"PACKAGE BODY account_tools AS FUNCTION lookup_id(input_id integer) RETURN integer "
                "IS BEGIN RETURN input_id; END; FUNCTION lookup_id(other_id integer) RETURN integer "
                "IS BEGIN RETURN other_id; END; END account_tools;","owner"}});
        if (sql.startsWith("SELECT line,text,owner FROM all_source"))
            return mockRows({{1,"PACKAGE account_tools AS FUNCTION lookup_id(input_id integer) RETURN integer; "
                "FUNCTION lookup_id(other_id integer) RETURN integer; END account_tools;","owner"}});
        if (sql.contains("FROM pg_catalog.pg_pkg k") && args==QVector<QVariant>{"public","account_tools","lookup_id","f"})
            return mockRows({{"123","package_internal","[\"23\"]","[]","[\"input_id\"]"},
                {"124","package_internal","[\"23\"]","[]","[\"other_id\"]"},
                {"125","package_internal","[\"23\"]","[]","[\"private_argument\"]"}});
        if (sql.startsWith("SELECT pg_catalog.to_regtype") && args==QVector<QVariant>{"integer"}) return mockRows({{"23"}});
        if (sql.startsWith("SELECT pg_catalog.current_database(),n.nspname,p.proname,p.prokind") &&
            args==QVector<QVariant>{"123"})
            return mockRows({{"sample","package_internal","lookup_id","f","plpgsql",0,"t","BEGIN RETURN input_id; END"}});
        if (sql.startsWith("SELECT a.ordinality") && args==QVector<QVariant>{"123"})
            return mockRows({{1,"input_id","i","integer","pg_catalog","int4","f","b",1}});
        throw std::runtime_error(("Unexpected disconnected PolarDB statement: "+sql).toStdString());
    }
};

class SqlServerCatalog final : public Database {
public:
    bool rowPolicy = false, blockedDependency = false, snapshot = false, transferFailed = false;
    int rollbacks = 0;
    QStringList statements;
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "16.00.1000"; }

    QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        return executeBound(sql, {}, limits, cancel);
    }
    QueryResult executeBound(const QString& sql, const QVector<QVariant>& parameters, QueryLimits,
                             const Cancellation&) override {
        statements << sql;
        if (sql.startsWith("SELECT DB_NAME(),CONVERT(int,SERVERPROPERTY"))
            return sql.contains("EngineEdition") ? mockRows({{"sample",16,3,1}}) : mockRows({{"sample",16,1}});
        if (sql.startsWith("SELECT DB_NAME(),HAS_PERMS"))
            return mockRows({{"sample",1}});
        if (sql.contains("snapshot_isolation_state")) return mockRows({{1}});
        if (sql.startsWith("SET ")) return {};
        if (sql == "BEGIN TRANSACTION;") { snapshot = true; return {}; }
        if (sql == "COMMIT TRANSACTION;") { snapshot = false; return {}; }
        if (sql.startsWith("SELECT OBJECT_ID(CAST")) return mockRows({{QVariant{}}});
        if (sql == "SELECT TOP (1) 1 FROM [dbo].[items] WITH (TABLOCK,HOLDLOCK)") return mockRows({{1}});
        if (sql.startsWith("CREATE TABLE [dbo].[clone]")) return {};
        if (sql == "INSERT INTO [dbo].[clone] ([id], [total]) SELECT [id], [total] FROM [dbo].[items]") {
            if (transferFailed) throw std::runtime_error("Simulated write failure");
            QueryResult result;
            result.affectedRows = 2;
            return result;
        }
        if (sql.startsWith("SELECT i.index_id,d.name")) return {};
        if (sql == "ROLLBACK TRANSACTION;" || sql == "IF @@TRANCOUNT > 0 ROLLBACK TRANSACTION;") {
            ++rollbacks;
            snapshot = false;
            return {};
        }
        if (sql.startsWith("SELECT name FROM sys.schemas") && parameters == QVector<QVariant>{"dbo"})
            return mockRows({{"dbo"}});
        if (sql.startsWith("SELECT o.object_id,o.parent_object_id"))
            return mockRows({{40,0,"dbo","items","U","date"},{41,40,"dbo","on_items","TR","date"}});
        if (sql.startsWith("SELECT o.object_id,s.name") &&
            parameters == QVector<QVariant>{"dbo","items","U"})
            return mockRows({{40,"dbo","items","U"}});
        if (sql.startsWith("SELECT DISTINCT CASE WHEN o.type='D'") ||
            sql.startsWith("SELECT name FROM sys.tables WHERE object_id IN")) return {};
        if (sql.startsWith("SELECT f.object_id,s.name,t.name,f.name"))
            return mockRows({{51,"dbo","incoming","fk_items",50}});
        if (sql.startsWith("SELECT d.object_id,s.name,t.name,d.name")) return {};
        if (sql.startsWith("SELECT e.referenced_id,o.object_id")) {
            return blockedDependency ? mockRows({{40,100,0,"dbo","protected_view"}}) : QueryResult{};
        }
        if (sql.startsWith("SELECT temporal_type,is_memory_optimized") && parameters == QVector<QVariant>{40})
            return mockRows({{0,0,0}});
        if (sql.startsWith("SELECT c.name,t.name,c.max_length") && parameters == QVector<QVariant>{40})
            return mockRows({{"id","bigint",8,19,0,0,{},0,{},0,{},{},"1","1",0,0,0,0,0,0,0,0,{},0,0,0,0},
                             {"total","decimal",17,38,4,0,{},0,{},0,{},{},{},{},0,0,0,0,0,0,0,0,{},0,0,0,0}});
        if (sql.startsWith("SELECT c.name,t.name,c.is_identity") && parameters == QVector<QVariant>{40})
            return mockRows({{"id","bigint",1,0,0,0,1},{"total","decimal",0,0,0,0,0}});
        if (sql.contains("FROM sys.security_predicates") && parameters == QVector<QVariant>{40})
            return rowPolicy ? mockRows({{1}}) : QueryResult{};
        if (sql == "SELECT [id], [total] FROM [dbo].[items] ORDER BY [id] OFFSET 0 ROWS FETCH NEXT 128 ROWS ONLY") {
            if (!snapshot) throw std::runtime_error("Data read outside the snapshot");
            auto result = mockRows({{"9223372036854775807","1234567890123456789012345678901234.5678"}});
            result.columns = {"id","total"};
            return result;
        }
        if (sql.startsWith("SELECT m.definition,m.uses_ansi_nulls") && parameters == QVector<QVariant>{41})
            return mockRows({{"CREATE TRIGGER [dbo].[on_items] ON [dbo].[items] AFTER INSERT AS BEGIN SET NOCOUNT ON; END;",1,1,0,"dbo","items"}});
        if (sql.startsWith("SELECT i.index_id,i.name,i.type") ||
            sql.startsWith("SELECT name,definition,is_disabled") ||
            sql.startsWith("SELECT f.object_id,f.name,OBJECT_SCHEMA_NAME") ||
            sql.startsWith("SELECT c.name,CONVERT(nvarchar(4000),ep.value)")) return {};
        if (sql.contains("CROSS JOIN sys.database_recovery_status") && parameters == QVector<QVariant>{"dbo","items"})
            return mockRows({{"sample","dbo","items","8d095a3c-b218-4199-9224-6801fe74669a",40,"2026-11-06T18:00:00.000"}});
        throw std::runtime_error(("Unexpected disconnected SQL Server statement: " + sql).toStdString());
    }
};

class OracleSchemaCatalog : public Database {
public:
    bool failSecondPage = false;
    bool snapshot = false;
    int rollbacks = 0;
    QVector<qlonglong> starts;

    QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        return executeBound(sql, {}, limits, cancel);
    }

    QueryResult executeBound(const QString& sql, const QVector<QVariant>& args, QueryLimits,
                             const Cancellation&) override {
        if (sql.contains("SESSION_USER")) return mockRows({{"Owner", "1"}});
        if (sql.contains("oracle_maintained")) return mockRows({{"Owner", "N"}});
        if (sql.startsWith("BEGIN DBMS_METADATA")) return {};
        if (sql == "SET TRANSACTION READ ONLY") { snapshot = true; return {}; }
        if (sql.contains("FROM all_objects o")) return mockRows({
            {"Table", "TABLE", "10", "date", "VALID", QVariant{}},
            {"Trigger", "TRIGGER", "11", "date", "VALID", QVariant{}}});
        if (sql.contains("FROM all_dependencies")) return mockRows({{"Trigger", "TRIGGER", "Table", "TABLE"}});
        if (sql.contains("FROM all_constraints WHERE") || sql.contains("FROM all_tab_comments") ||
            sql.contains("FROM all_triggers")) return {};
        if (sql.contains("GET_DDL")) return args.front() == "TABLE"
            ? mockRows({{"CREATE TABLE \"Owner\".\"Table\" (\"id\" NUMBER);"}})
            : mockRows({{"CREATE TRIGGER example AFTER INSERT ON \"Owner\".\"Table\" BEGIN NULL; END;\n/"}});
        if (sql.contains("FROM all_tables t")) return mockRows({{"N", "NO", "N", QVariant{}, 0}});
        if (sql.contains("FROM all_tab_cols")) return mockRows({{"id"}});
        if (sql.contains("FROM all_tab_identity_cols")) return mockRows({{"id", "ALWAYS"}});
        if (sql.contains("ROW_NUMBER() OVER")) {
            if (!snapshot) throw std::runtime_error("Export read escaped its snapshot");
            starts << args.value(0).toLongLong();
            QueryResult result;
            result.columns = {"id"};
            result.columnTypes = {"NUMBER"};
            if (starts.size() == 1) {
                for (int i = 1; i <= 128; ++i) result.rows << QVector<QVariant>{i};
            } else {
                result.cellTruncated = failSecondPage;
                result.rows = {{129}};
            }
            return result;
        }
        throw std::runtime_error("Unexpected Oracle SQL in disconnected fixture");
    }
    QueryResult transaction(TransactionAction action, const Cancellation&) override {
        if (action != TransactionAction::Rollback || !snapshot) throw std::runtime_error("Unexpected transaction action");
        snapshot = false;
        ++rollbacks;
        return {};
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "offline fixture"; }
};

class DamengCatalog final : public Database {
public:
    QStringList calls;
    bool failRead = false;
    bool cascade = false;
    int fetched = 0, closed = 0, objectId = 81;

    QStringList tables() override { return {}; }
    QString serverVersion() override { return "DM8 offline fixture"; }
    QueryResult execute(const QString& sql, QueryLimits limits,const Cancellation& cancel) override {
        return executeBound(sql,{},limits,cancel);
    }
    QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
        calls << sql;
        if (sql.startsWith("SET SCHEMA")) return {};
        if (sql.contains("SF_GET_SESSION_PARA_VALUE")) return mockRows({{cascade ? 1 : 0}});
        if (sql.contains("SF_SET_SESSION_PARA_VALUE")) { cascade = true; return mockRows({{1}}); }
        if (sql.startsWith("SELECT t.owner,t.table_name FROM SYS.ALL_TABLES") &&
            args == QVector<QVariant>{"Table","Owner"}) return mockRows({{"Owner","Table"}});
        if (sql.startsWith("SELECT o.object_id FROM SYS.ALL_OBJECTS") &&
            args == QVector<QVariant>{"Owner","Table"}) return mockRows({{objectId}});
        if (sql.contains("SCHEMA_EXPORT")) return mockRows({{42}});
        if (sql.contains("SET_FILTER") && args == QVector<QVariant>{42,"Owner"}) return {};
        if (sql.contains("ADD_TRANSFORM") && args == QVector<QVariant>{42}) return mockRows({{42}});
        if (sql.contains("SET_COUNT") && args == QVector<QVariant>{42}) return {};
        if (sql.contains("FETCH_CLOB") && args == QVector<QVariant>{42}) {
            if (fetched++ == 0) return mockRows({{"CREATE TABLE \"Owner\".\"Table\" (ID INT)"}});
            if (failRead) throw std::runtime_error("dm metadata fetch failed");
            if (fetched == 2) return mockRows({{"CREATE PROCEDURE \"Owner\".\"Run\" AS BEGIN NULL; END;"}});
            return mockRows({{QVariant{}}});
        }
        if (sql.contains("CLOSE") && args == QVector<QVariant>{42}) { ++closed; return {}; }
        throw std::runtime_error("Unexpected SQL in the offline Dameng fixture");
    }
    QueryResult jdbcMetadata(JdbcMetadata kind,const QString& schema,const QString& table,QueryLimits,
                             const Cancellation&) override {
        if (schema != "Owner" || table != "Table") throw std::runtime_error("Unexpected JDBC table");
        QueryResult result;
        if (kind == JdbcMetadata::Columns) {
            result.columns={"COLUMN_NAME","TYPE_NAME","DATA_TYPE","NULLABLE"};
            result.rows={{"ID","INTEGER",4,0},{"LABEL","VARCHAR",12,1}};
        } else if (kind == JdbcMetadata::PrimaryKeys) {
            result.columns={"COLUMN_NAME","KEY_SEQ","PK_NAME"};
            result.rows={{"ID",1,"PK_ID"}};
        } else throw std::runtime_error("Unexpected JDBC catalog operation");
        return result;
    }
};

class OracleQuerySourceCatalog final : public Database {
public:
    int objectId = 19;
    bool hasPrimaryKey = true;
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "offline fixture"; }
    QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
        if (sql.contains("FROM all_tab_cols") && sql.contains("c.owner='Owner'")) {
            return mockRows({{"ID", "NUMBER", "N", {}, {}, {}, {}, {}, hasPrimaryKey ? 1 : 0, "NO"},
                             {"NAME", "VARCHAR2", "Y", {}, {}, {}, 64, "C", 0, "NO"}});
        }
        throw std::runtime_error("Unexpected fixture query");
    }
    QueryResult executeBound(const QString& sql, const QVector<QVariant>& values, QueryLimits,
                             const Cancellation&) override {
        if (sql.startsWith("SELECT o.object_id FROM SYS.ALL_OBJECTS") &&
            sql.count('?') == 2 && values == QVector<QVariant>{"Owner", "Table"})
            return mockRows({{objectId}});
        if (sql.startsWith("SELECT o.owner,o.object_name FROM SYS.ALL_OBJECTS") &&
            sql.count('?') == 2 && values == QVector<QVariant>{"Table", "Owner"})
            return mockRows({{"Owner", "Table"}});
        if (sql.contains("DB_UNIQUE_NAME") && values == QVector<QVariant>{"Owner", "Table"})
            return mockRows({{"INSTANCE", "4", objectId}});
        if (sql.startsWith("SELECT t.owner,t.table_name") &&
            values == QVector<QVariant>{"Table", "Owner", "service"})
            return mockRows({{"Owner", "Table"}});
        throw std::runtime_error("Unexpected fixture lookup");
    }
};
}

class OfflineQuestDb final : public Database {
public:
    bool dedup=false, wal=false, failInsert=false, legacyCatalog=false;
    int inserted=0, rollbacks=0;
    TransactionState state=TransactionState::Idle;
    QVector<QVariant> lastBindings;
    QStringList writes;
    QStringList tables() override { return {"cpu"}; }
    QString serverVersion() override { return "10.2.0"; }
    TransactionState transactionState() const override { return state; }

    QueryResult execute(const QString& sql, QueryLimits limits, const Cancellation& cancel) override {
        return executeBound(sql,{},limits,cancel);
    }

    QueryResult executeBound(const QString& sql,const QVector<QVariant>& parameters,QueryLimits,
                             const Cancellation&) override {
        const auto result=[](QStringList columns,const QVector<QVector<QVariant>>& rows) {
            auto output=mockRows(rows);
            output.columns=std::move(columns);
            return output;
        };
        if (sql=="SELECT * FROM tables() ORDER BY table_name") {
            if (legacyCatalog) return result({"table_name","matView"},{{"cpu",false},{"cpu_hour",true}});
            return result({"table_name","table_type"}, {{"cpu","T"},{"cpu_hour","M"},{"recent","V"},{"live","L"}});
        }
        if (sql.startsWith("SELECT * FROM table_columns("))
            return result({"column","type","indexed","designated","upsertKey","indexType"},{
                {"ts","TIMESTAMP",false,true,dedup,QString{}},{"host","SYMBOL",true,false,dedup,"BITMAP"},
                {"reading","DOUBLE",false,false,false,QString{}}});
        if (sql.startsWith("SELECT * FROM tables() WHERE table_name = "))
            return result({"id","partitionBy","walEnabled","dedup","matView"},{{23,wal?"DAY":"NONE",wal,dedup,false}});
        if (sql.startsWith("SHOW CREATE TABLE"))
            return result({"ddl"},{{QString("CREATE TABLE 'cpu' (ts TIMESTAMP, host SYMBOL, reading DOUBLE) TIMESTAMP(ts)")+
                (wal?" PARTITION BY DAY WAL":"")+(dedup?" DEDUP SKIP KEYS(ts,host)":"")+";"}});
        if (sql.startsWith("SHOW CREATE MATERIALIZED VIEW"))
            return result({"ddl"},{{"CREATE MATERIALIZED VIEW 'cpu_hour' REFRESH EVERY 1m AS (SELECT ts, avg(reading) FROM cpu SAMPLE BY 1h) PARTITION BY DAY;"}});
        if (sql=="BEGIN") { state=TransactionState::Active; writes<<sql; return {}; }
        if (sql=="ROLLBACK") { ++rollbacks; state=TransactionState::Idle; writes<<sql; return {}; }
        if (sql=="COMMIT") { state=TransactionState::Idle; writes<<sql; return {}; }
        if (sql.startsWith("INSERT INTO") || sql.startsWith("UPDATE")) {
            writes<<sql;
            lastBindings=parameters;
            QueryResult out;
            if (sql.startsWith("INSERT INTO") && ++inserted==2 && failInsert) out.error="fixture rejects second row";
            else out.affectedRows=1;
            return out;
        }
        throw std::runtime_error(("Unexpected offline QuestDB statement: "+sql).toStdString());
    }
};

class OfflineTdengine final : public Database {
public:
    bool composite=false, failDelete=false;
    QString release="3.3.6.13";
    QVector<QVector<QVariant>> existing;
    QStringList writes;

    QStringList tables() override { return {"readings"}; }
    QString serverVersion() override { return release; }
    QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
        const auto rows=[](QStringList columns,QVector<QVector<QVariant>> rows) {
            QueryResult result;
            result.columns=std::move(columns);
            result.rows=std::move(rows);
            return result;
        };
        if (sql=="SHOW DATABASES") return rows({"name"},{{"lab"}});
        if (sql.startsWith("SELECT * FROM information_schema.ins_stables"))
            return rows({"stable_name","table_comment","uid","isvirtual"},{{"devices","Sensors",19,false}});
        if (sql.startsWith("SELECT table_name, stable_name, uid, type"))
            return rows({"table_name","stable_name","uid","type","table_comment"},{{"readings",QString{},23,"NORMAL_TABLE","Readings"}});
        if (sql.startsWith("SELECT uid, type, stable_name"))
            return rows({"uid","type","stable_name","table_comment"},{{23,"NORMAL_TABLE",QString{},"Readings"}});
        if (sql.startsWith("SELECT index_name, column_name, index_type"))
            return rows({"index_name","column_name","index_type"},{{"site_index","site","TAG_INDEX"}});
        if (sql.startsWith("DESCRIBE")) {
            QVector<QVector<QVariant>> values{{"ts","TIMESTAMP",8,QString{}},{"reading","BIGINT UNSIGNED",8,QString{}}};
            if (sql.contains("devices")) values<<QVector<QVariant>{"site","NCHAR",16,"TAG"};
            return rows({"Field","Type","Length","Note"},values);
        }
        if (sql.startsWith("SHOW CREATE TABLE")) {
            const auto qualifier=composite?" COMPOSITE KEY":"";
            return rows({"Table","Create Table"},{{"readings",QString("CREATE TABLE `lab`.`readings` (`ts` TIMESTAMP, `reading` BIGINT UNSIGNED")+qualifier+")"}});
        }
        if (sql.startsWith("SHOW CREATE VIEW"))
            return rows({"View","Create View"},{{"recent","CREATE VIEW `lab`.`recent` AS SELECT * FROM `lab`.`readings`"}});
        if (sql.startsWith("SELECT `ts`, `reading` FROM")) {
            QVector<QVector<QVariant>> matching;
            for (const auto& row:existing)
                if (sql.contains(row.value(0).toString())) matching<<row;
            return rows({"ts","reading"}, matching);
        }
        if (sql.startsWith("INSERT INTO") || sql.startsWith("DELETE FROM") || sql.startsWith("UPDATE")) {
            writes<<sql;
            QueryResult result;
            if (failDelete && sql.startsWith("DELETE")) result.error="fixture rejected DELETE";
            else result.affectedRows=1;
            return result;
        }
        throw std::runtime_error(("Unexpected offline TDengine statement: "+sql).toStdString());
    }
};

class OfflineIoTDb final : public Database {
public:
    bool tree=false, rejectDelete=false;
    QVector<QVector<QVariant>> current;
    QStringList operations;
    QStringList tables() override { return {"readings"}; }
    QString serverVersion() override { return "2.0.11"; }
    QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
        const auto make=[](QStringList columns,QVector<QVector<QVariant>> rows) {
            QueryResult result;
            result.columns=std::move(columns);
            result.rows=std::move(rows);
            return result;
        };
        if (sql=="SHOW DATABASES") return make({"Database"},{{tree?"root.lab":"lab"}});
        if (sql.startsWith("SHOW TABLES DETAILS FROM"))
            return make({"TableName","TTL","Status","Comment","TableType"},
                        {{"readings","INF","USING","Telemetry","TABLE"},{"hourly","INF","USING",{},"VIEW"}});
        if (sql.startsWith("DESCRIBE "))
            return make({"ColumnName","DataType","Category","Status","Comment"},
                {{"time","TIMESTAMP","TIME","USING",{}},{"site","STRING","TAG","USING",{}},
                 {"reading","INT64","FIELD","USING","Sensor Reading"}});
        if (sql.startsWith("SHOW CREATE TABLE"))
            return make({"Table","Create Table"},{{"readings","CREATE TABLE \"lab\".\"readings\" (time TIMESTAMP TIME, site STRING TAG, reading INT64 FIELD)"}});
        if (sql.startsWith("SHOW DEVICES "))
            return make({"Device","IsAligned"},{{"root.lab.`site.with.dot`","true"}});
        if (sql.startsWith("SHOW TIMESERIES "))
            return make({"Timeseries","Alias","Database","DataType","Encoding","Compression","Tags","Attributes"},
                {{"root.lab.`site.with.dot`.reading",{},"root.lab","INT64","RLE","LZ4",{},{}}});
        if (sql.startsWith("SHOW VIEW "))
            return make({"Timeseries","Database","DataType","Tags","Attributes","ViewType","Source"},
                {{"root.lab.virtual.reading","root.lab","DOUBLE",{},{},"VIEW","root.lab.`site.with.dot`.reading"}});
        if (sql=="LIST USER") return make({"UserID","User"},{{1,"root"},{2,"reader"}});
        if (sql=="LIST ROLE") return make({"Role"},{{"readers"}});
        if (sql.startsWith("SELECT ")) {
            QVector<QVector<QVariant>> matching;
            for (const auto& row:current)
                if (!sql.contains("WHERE") || sql.contains(row[0].toString())) matching<<row;
            return tree ? make({"Time","root.lab.`site.with.dot`.reading"},matching) :
                make({"time","site","reading"},matching);
        }
        if (sql.startsWith("INSERT INTO") || sql.startsWith("DELETE FROM")) {
            operations<<sql;
            QueryResult result;
            if (rejectDelete && sql.startsWith("DELETE")) result.error="fixture rejected DELETE";
            return result;
        }
        throw std::runtime_error("Unexpected offline IoTDB SQL: "+sql.toStdString());
    }
};

class OfflineCnosDb final : public Database {
public:
    QueryResult samples;
    QStringList operations;
    QStringList tables() override { return {"sensors"}; }
    QString serverVersion() override { return "2.5.0"; }
    QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
        const auto make=[](QStringList names,QVector<QVector<QVariant>> values) {
            QueryResult result;
            result.columns=std::move(names);
            result.rows=std::move(values);
            return result;
        };
        if (sql=="SHOW DATABASES") return make({"database_name"},{{"weather"}});
        if (sql.startsWith("SELECT table_name, table_engine FROM information_schema.tables")) {
            if (!sql.contains("table_tenant = 'sample_tenant'")) throw std::runtime_error("Missing fixture tenant");
            auto result=make({"table_name","table_engine"},{{"sensors","TSKV"}});
            if (!sql.contains("AND table_name")) result.rows<<QVector<QVariant>{"raw_stream","STREAM"};
            return result;
        }
        if (sql.startsWith("SELECT column_name, data_type, column_type"))
            return make({"column_name","data_type","column_type","is_nullable","compression_codec"},
                {{"time","TIMESTAMP(NANOSECOND)","TIME",false,"DEFAULT"},{"region","STRING","TAG",true,"DEFAULT"},
                {"sensor","STRING","TAG",true,"DEFAULT"},{"reading","BIGINT UNSIGNED","FIELD",true,"NULL"}});
        if (sql.startsWith("SELECT \"time\", \"region\"")) return samples;
        if (sql.startsWith("INSERT INTO") || sql.startsWith("UPDATE ") || sql.startsWith("DELETE FROM")) {
            operations<<sql;
            auto result=make({"rows"},{{1}});
            result.affectedRows=1;
            return result;
        }
        throw std::runtime_error("Unexpected offline CnosDB SQL: "+sql.toStdString());
    }
};

class OfflineKwDb final : public Database {
public:
    bool series = false;
    QStringList operations;
    QVector<QVariant> lastValues;
    QStringList tables() override { return {"sensors"}; }
    QString serverVersion() override { return "3.0.0"; }
    QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
        const auto rows=[](QStringList columns,QVector<QVector<QVariant>> data) {
            QueryResult result;
            result.columns=std::move(columns);
            result.rows=std::move(data);
            return result;
        };
        if (sql.startsWith("SHOW DATABASES")) return rows({"database_name","engine_type"},{{"lab",series?"TIME SERIES":"RELATIONAL"}});
        if (sql.startsWith("SHOW SCHEMAS")) return rows({"schema_name"},{{"public"}});
        if (sql.startsWith("SHOW TABLES")) return rows({"table_name","table_type","comment"},{{"sensors",series?"TIME SERIES TABLE":"BASE TABLE","Measurements"}});
        if (sql.startsWith("SHOW COLUMNS")) {
            const QStringList names{"column_name","data_type","is_nullable","column_default","generation_expression","indices","is_hidden","is_tag","comment"};
            if (series) return rows(names,{{"ts","TIMESTAMPTZ",false,{},{},{},false,false,{}},
                {"reading","FLOAT8",true,{},{},{},false,false,{}},{"site","INT4",false,{},{},{},false,true,{}}});
            return rows(names,{{"id","INT4",false,{},{},{},false,false,{}},{"value","STRING",true,{},{},{},false,false,{}}});
        }
        if (sql.startsWith("SELECT descriptor_id, create_statement"))
            return rows({"descriptor_id","create_statement","descriptor_type"},{{77,series?
                "CREATE TABLE sensors (ts TIMESTAMPTZ NOT NULL, reading FLOAT8) TAGS (site INT4 NOT NULL) PRIMARY TAGS (site)":
                "CREATE TABLE sensors (id INT4 NOT NULL PRIMARY KEY, value STRING)","table"}});
        if (sql.startsWith("SHOW CONSTRAINTS"))
            return rows({"table_name","constraint_name","constraint_type","details","validated"},
                {{"sensors","primary","PRIMARY KEY","PRIMARY KEY (id ASC)",true}});
        if (sql.startsWith("SHOW INDEXES"))
            return rows({"table_name","index_name","non_unique","seq_in_index","column_name","direction","storing","implicit"},
                {{"sensors","primary",false,1,"id","ASC",false,false},{"sensors","primary",false,2,"value","N/A",true,false}});
        if (sql.contains("kwdb_internal.kwdb_attributes")) return rows({"tag_name","is_primary"},{{"site",true}});
        if (sql.startsWith("SELECT c.conname") || sql.startsWith("SELECT indexname,indexdef")) return {};
        if (sql=="SELECT current_schema()") return rows({"current_schema"},{{"public"}});
        throw std::runtime_error("Unexpected offline KWDB SQL: "+sql.toStdString());
    }
    QueryResult executeBound(const QString& sql,const QVector<QVariant>& values,QueryLimits,const Cancellation&) override {
        operations << sql;
        lastValues=values;
        QueryResult result;
        result.affectedRows=1;
        return result;
    }
};

class ResultExportTest : public QObject {
    Q_OBJECT
private slots:
    void trinoTypedInsertRetainsEmptyTextAndBinary() {
        QueryResult result;
        result.columns=QStringList{"payload","amount","raw"};
        result.columnTypes=QStringList{"varchar","decimal(20,4)","varbinary"};
        result.rows={{QStringLiteral(""),QString("9999999999999999.1200"),QByteArray::fromHex("00ff")}};
        const auto sql=exportInsertRows(result,DatabaseKind::Trino,"ops","events",cancellation(),false,"data-lake");
        QVERIFY(sql.contains(R"(INSERT INTO "data-lake"."ops"."events")"));
        QVERIFY(sql.contains("CAST('' AS varchar)"));
        QVERIFY(sql.contains("CAST('9999999999999999.1200' AS decimal(20,4))"));
        QVERIFY(sql.contains("X'00ff'"));
        result.columnTypes[1]="array(bigint)";
        QVERIFY_EXCEPTION_THROWN(exportInsertRows(result,DatabaseKind::Trino,"ops","events",cancellation()),std::runtime_error);
    }
    void informixCachedValuesPreserveDatesDecimalsAndEmptyText() {
        QueryResult result;
        result.columns={"amount","when","flag","note"};
        result.columnTypes={"decimal(32,4)","date","boolean","varchar"};
        result.rows={{"1234567890123456789012345678.1250","2025-07-08","t",QString("")}};
        const auto inserts=exportInsertRows(result,DatabaseKind::Informix,"app","events",cancellation());
        QVERIFY(inserts.contains("1234567890123456789012345678.1250, MDY(7,8,2025), 't', ''"));
        QCOMPARE(filterCachedResult(result,DatabaseKind::Informix,"note = ''",cancellation()),QVector<int>{0});
        result.columnTypes[1]="blob";
        QVERIFY_EXCEPTION_THROWN(exportInsertRows(result,DatabaseKind::Informix,"app","events",cancellation()),std::runtime_error);
    }
    void firebirdSqlDumpPlacesRowsBeforeDeferredObjects() {
        const QByteArray ddl =
            "SET SQL DIALECT 3;\nCREATE TABLE ROOT (ID BIGINT);\nCREATE TABLE CHILD (PARENT BIGINT);\n"
            "ALTER TABLE CHILD ADD FOREIGN KEY (PARENT) REFERENCES ROOT (ID);\n"
            "SET TERM ^ ;\nCREATE TRIGGER A FOR CHILD AFTER INSERT AS BEGIN END^\nSET TERM ; ^\n";
        const auto offset=firebirdDataInsertOffset(ddl);
        QVERIFY(offset>0);
        QVERIFY(ddl.left(offset).contains("CREATE TABLE CHILD"));
        QVERIFY(ddl.mid(offset).trimmed().startsWith("ALTER TABLE CHILD"));
        const QByteArray justTrigger="CREATE TABLE A (ID BIGINT);\nSET TERM ^ ;\nCREATE TRIGGER T FOR A BEFORE INSERT AS BEGIN END^\nSET TERM ; ^";
        QVERIFY(justTrigger.mid(firebirdDataInsertOffset(justTrigger)).trimmed().startsWith("SET TERM"));
        QCOMPARE(firebirdDataInsertOffset("SET SQL DIALECT 3;"),qsizetype(-1));
        QVERIFY_EXCEPTION_THROWN(firebirdDataInsertOffset(
            "CREATE TABLE A (ID BIGINT); ALTER TABLE A ADD FOREIGN KEY (ID) REFERENCES B (ID); CREATE TABLE B (ID BIGINT);"),
            std::runtime_error);
    }

    void firebirdCachedInsertAndWherePreserveValues() {
        QueryResult result;
        result.columns={"ID", "LABEL", "FLAG", "PAYLOAD"};
        result.columnTypes={"INT128","VARCHAR(30)","BOOLEAN","BLOB SUB_TYPE 0"};
        result.rows={{QString("12345678901234567890123456789012345678"),QString(""),true,QByteArray::fromHex("ff00")},
                     {QString("0"),QVariant{},false,QVariant{}}};
        const auto inserts=exportInsertRows(result,DatabaseKind::Firebird,{},"TEST",cancellation(),true);
        QVERIFY(inserts.contains("OVERRIDING SYSTEM VALUE"));
        QVERIFY(inserts.contains("12345678901234567890123456789012345678, '', TRUE, X'ff00'"));
        QCOMPARE(filterCachedResult(result,DatabaseKind::Firebird,"LABEL = ''",cancellation()),QVector<int>{0});
        QCOMPARE(filterCachedResult(result,DatabaseKind::KwDb,"\"LABEL\" = ''",cancellation()),QVector<int>{0});
    }

    void kwdbRelationCatalogAndResultIdentity() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::KwDb;
        profile.database="lab";
        OfflineKwDb db;
        const auto cancel=cancellation();
        CatalogNode node;
        node.kind="tables";
        node.database="lab";
        node.schema="public";
        node.tableProperties["kwdbEngine"]="RELATIONAL";
        const auto catalog=loadCatalog(db,profile,node,cancel);
        QVERIFY2(catalog.error.isEmpty(),qPrintable(catalog.error));
        QCOMPARE(catalog.nodes.size(),1);
        const auto table=readKwDbTable(db,profile,catalog.nodes.front(),cancel,true);
        QCOMPARE(table.node.key,QString("77"));
        QCOMPARE(table.columns.front().primaryKey,1);
        QCOMPARE(table.columns.back().primaryKey,0);
        QCOMPARE(table.comment,QString("Measurements"));
        auto destination=table.node;
        destination.object="copy";
        QVERIFY(kwdbCopyTableSql(table,destination).startsWith("CREATE TABLE \"lab\".\"public\".\"copy\""));
        QueryResult snapshot;
        snapshot.columns={"id","value"};
        snapshot.rows={{1,"sample"}};
        const auto source=queryDataSource(db,profile,"SELECT * FROM \"lab\".\"public\".sensors",cancel,&snapshot);
        QVERIFY(source.has_value());
        QVERIFY(source->editableSnapshot);
        QCOMPARE(source->editableSnapshot->table.node.key,QString("77"));
    }

    void kwdbSeriesAppendAndDefinitionGuards() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::KwDb;
        profile.database="lab";
        OfflineKwDb db;
        db.series=true;
        const auto cancel=cancellation();
        CatalogNode node;
        node.kind="table";
        node.name=node.object="sensors";
        node.database="lab";
        node.schema="public";
        const auto table=readKwDbTable(db,profile,node,cancel,true);
        QVERIFY(kwdbTimeSeries(table.node));
        QCOMPARE(table.node.tableProperties.value("kwdbPrimaryTags").toStringList(),QStringList{"site"});
        const auto ddl=kwdbTimeSeriesTableSql({},table);
        QVERIFY(ddl.front().contains("PRIMARY TAGS (\"site\")"));
        DataRowChange row;
        row.state=DataRowState::Inserted;
        row.values={"2026-12-06 10:00:00+00",42.25,1};
        row.touched={0,1};
        QVERIFY(!appendKwDbTimeSeries(db,profile,table,{row},cancel).error.isEmpty());
        QVERIFY(db.operations.isEmpty());
        row.touched.insert(2);
        const auto written=appendKwDbTimeSeries(db,profile,table,{row},cancel);
        QVERIFY2(written.error.isEmpty(),qPrintable(written.error));
        QCOMPARE(written.inserted,1);
        QVERIFY(db.operations.front().contains("VALUES ($1, $2, $3)"));
        QCOMPARE(db.lastValues.at(0),row.values.at(0));
        auto trigger=node;
        trigger.kind="trigger";
        trigger.object="audit";
        trigger.tableProperties["triggerTable"]="sensors";
        const auto rewritten=kwdbRewriteSource(trigger,"CREATE TRIGGER draft AFTER UPDATE ON wrong FOR EACH ROW $$BEGIN SELECT 1; END$$;");
        QVERIFY(rewritten.contains("TRIGGER \"audit\" AFTER UPDATE ON \"lab\".\"public\".\"sensors\""));
        QVERIFY_EXCEPTION_THROWN(kwdbRewriteSource(trigger,rewritten+" DROP TABLE sensors;"),std::runtime_error);
    }
    void influxFluxTransportAndCachedWhere() {
        using namespace quesail::native;
        const QString script = R"(from(bucket: "sensors") |> range(start: -1h))";
        const auto request = influxFluxQuery(script, "Lab & North#1");
        QCOMPARE(request.target, QByteArray("/api/v2/query?org=Lab%20%26%20North%231"));
        QCOMPARE(request.accept, QByteArray("application/csv"));
        const auto payload = QJsonDocument::fromJson(request.body).object();
        QCOMPARE(payload.value("query").toString(), script);
        QCOMPARE(payload.value("dialect").toObject().value("annotations").toArray().size(), 3);
        QCOMPARE(payload.value("dialect").toObject().value("dateTimeFormat").toString(), "RFC3339Nano");
        const auto scoped = influxFluxQuery(R"json({"operation":"query","query":"buckets()","orgID":"123"})json", "Lab");
        QCOMPARE(scoped.target, QByteArray("/api/v2/query?orgID=123"));
        QVERIFY_EXCEPTION_THROWN(influxFluxQuery(script, {}), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(influxFluxQuery(
            R"json({"operation":"query","query":"buckets()","org":"Lab","orgID":"123"})json", {}), std::runtime_error);

        const QByteArray csv =
            "#datatype,string,long,unsignedLong,dateTime:RFC3339Nano,string,boolean\r\n"
            "#group,false,false,false,false,true,false\r\n"
            "#default,series,,,,,\r\n"
            ",result,table,_value,_time,label,enabled\r\n"
            ",,0,18446744073709551615,2026-12-06T12:30:40.123456789Z,\"sensor \"\"B\"\"\r\nNorth\",true\r\n"
            ",,1,18446744073709551614,2026-12-06T12:30:40.123456790Z,\"\",false\r\n"
            ",,1,0,2026-12-06T12:30:40Z,,false\r\n"
            "\r\n#datatype,string,long,string\r\n"
            "#group,false,false,false\r\n"
            "#default,labels,,\r\n"
            ",result,table,label\r\n,,0,west";
        const auto token = cancellation();
        const auto result = decodeInfluxFlux(csv, {}, token);
        QCOMPARE(result.columns, (QStringList{"result", "table", "_value", "_time", "label", "enabled"}));
        QCOMPARE(result.rows.size(), 3);
        QCOMPARE(result.rows[0][0].toString(), "series");
        QCOMPARE(result.rows[0][2].toULongLong(), std::numeric_limits<qulonglong>::max());
        QCOMPARE(result.rows[0][3].toString(), "2026-12-06T12:30:40.123456789Z");
        QCOMPARE(result.rows[0][4].toString(), "sensor \"B\"\r\nNorth");
        QVERIFY(result.rows[1][4].isValid() && !result.rows[1][4].isNull());
        QVERIFY(!result.rows[2][4].isValid());
        QCOMPARE(result.moreResults.size(), 1);
        QCOMPARE(result.moreResults.front().rows.front().back().toString(), "west");
        QCOMPARE(filterCachedResult(result, DatabaseKind::InfluxDb,
            "WHERE _value > 18446744073709551614 AND enabled", token), QVector<int>{0});
        QCOMPARE(filterCachedResult(result, DatabaseKind::InfluxDb, "label = ''", token), QVector<int>{1});
        QCOMPARE(filterCachedResult(result, DatabaseKind::InfluxDb, "label IS NULL", token), QVector<int>{2});
        QVERIFY_EXCEPTION_THROWN(filterCachedResult(result, DatabaseKind::InfluxDb,
            "label IN (SELECT 1)", token), std::runtime_error);

        QueryLimits limits;
        limits.maxRows = 2;
        const auto capped = decodeInfluxFlux(csv, limits, token);
        QCOMPARE(capped.rows.size(), 2);
        QVERIFY(capped.truncated);
        limits.maxRows = 10;
        limits.maxCellBytes = 4;
        QVERIFY(decodeInfluxFlux(csv, limits, token).cellTruncated);
        QVERIFY_EXCEPTION_THROWN(decodeInfluxFlux(
            "#datatype,string,long\n,error,reference\n,execution error,0\n", {}, token), std::runtime_error);
        token->store(true);
        QVERIFY(decodeInfluxFlux(csv, {}, token).cancelled);
    }

    void influxQlV1QueryAndSeries() {
        using namespace quesail::native;
        const auto read = influxQlV1Query("SELECT * FROM cpu WHERE host = 'a&b'", "west & north");
        QCOMPARE(read.method, QByteArray("GET"));
        QVERIFY(read.target.startsWith("/query?q=SELECT%20%2A%20FROM%20cpu"));
        QVERIFY(read.target.endsWith("&db=west%20%26%20north"));
        QCOMPARE(influxQlV1Query(R"({"operation":"query","query":"SHOW DATABASES","db":""})", "other").target,
                 QByteArray("/query?q=SHOW%20DATABASES"));
        const QByteArray json = R"json({"results":[{"statement_id":0,"series":[
            {"name":"cpu","tags":{"host":"a"},"columns":["time","value","label","active"],"values":[
              ["2026-12-06T10:30:40.123456789Z",18446744073709551615,"",true],
              ["2026-12-06T10:30:41Z",18446744073709551614,"10e5",false],
              ["2026-12-06T10:30:42Z",-2.3e-4,null,false]]},
            {"name":"cpu","tags":{"host":"b"},"columns":["time","value"],"values":[["2026-12-06T10:31:42Z",6]]}
        ]}]})json";
        const auto cancel = cancellation();
        const auto result = decodeInfluxQlV1(json, {}, cancel);
        QCOMPARE(result.rows.size(), 3);
        QCOMPARE(result.rows[0][1].toString(), "18446744073709551615");
        QCOMPARE(result.rows[2][1].toString(), "-2.3e-4");
        QCOMPARE(result.rows[0][4].toString(), "cpu");
        QCOMPARE(result.rows[0][5].toString(), R"({"host":"a"})");
        QCOMPARE(result.moreResults.size(), 1);
        QCOMPARE(result.moreResults.front().rows.front().back().toString(), R"({"host":"b"})");
        QCOMPARE(filterCachedResult(result, DatabaseKind::InfluxDb,
            "value > 18446744073709551614 AND active AND label = ''", cancel), QVector<int>{0});
        QCOMPARE(filterCachedResult(result, DatabaseKind::InfluxDb,
            "value < 0 AND label IS NULL", cancel), QVector<int>{2});
        QVERIFY_EXCEPTION_THROWN(decodeInfluxQlV1(R"({"results":[{"error":"malformed query"}]})", {}, cancel),
                                 std::runtime_error);
    }

    void influxV3JsonLinesWorkspace() {
        using namespace quesail::native;
        const auto query = influxV3Query("WITH sample AS (SELECT 1 AS n) SELECT n FROM sample", "metrics", true);
        QCOMPARE(query.method, QByteArray("POST"));
        QCOMPARE(query.target, QByteArray("/api/v3/query_sql"));
        QCOMPARE(query.accept, QByteArray("application/jsonl"));
        QCOMPARE(QJsonDocument::fromJson(query.body).object().value("db").toString(), "metrics");
        const QJsonObject influxQlCommand{{"operation","query"},{"language","InfluxQL"},{"db","iot"},
            {"query","SELECT * FROM cpu WHERE host=$host"},{"params",QJsonObject{{"host","node-a"}}}};
        const auto influxQl = influxV3Query(QString::fromUtf8(QJsonDocument(influxQlCommand).toJson()), "metrics", false);
        QCOMPARE(influxQl.target, QByteArray("/api/v3/query_influxql"));
        const auto payload = QJsonDocument::fromJson(influxQl.body).object();
        QCOMPARE(payload.value("db").toString(), "iot");
        QCOMPARE(payload.value("format").toString(), "jsonl");
        QCOMPARE(payload.value("params").toObject().value("host").toString(), "node-a");
        QVERIFY_EXCEPTION_THROWN(influxV3Query("SELECT 1", {}, false), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(influxV3Query("SELECT 1; DELETE FROM cpu", "metrics", true), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(influxV3Query("EXPLAIN CREATE TABLE metrics (id INT)", "metrics", true),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(influxV3Query("{\"operation\":\"query\",\"query\":\"SELECT 1\",\"params\":[]}",
                                               "metrics", false), std::runtime_error);
        const QByteArray lines =
            "{\"time\":\"2026-12-06T10:30:40.123456789Z\",\"amount\":18446744073709551615,\"tag\":\"\",\"flag\":true}\r\n"
            "{\"time\":\"2026-12-06T10:30:41Z\",\"amount\":18446744073709551614,\"flag\":false,\"later\":{\"n\":2}}\n"
            "{\"time\":null,\"amount\":-2.3e-4,\"tag\":\"abc\\\"def\",\"flag\":true,\"later\":null}";
        const auto cancel = cancellation();
        const auto result = decodeInfluxV3(lines, {}, cancel);
        QCOMPARE(result.columns, (QStringList{"time","amount","tag","flag","later"}));
        QCOMPARE(result.columnTypes, (QStringList{"TEXT","NUMERIC","TEXT","BOOLEAN","TEXT"}));
        QCOMPARE(result.rows.size(), 3);
        QCOMPARE(result.rows[0][1].toString(), "18446744073709551615");
        QCOMPARE(result.rows[1][4].toString(), R"({"n":2})");
        QVERIFY(!result.rows[0][4].isValid());
        QVERIFY(!result.rows[1][2].isValid());
        QVERIFY(!result.rows[2][0].isValid());
        QCOMPARE(filterCachedResult(result, DatabaseKind::InfluxDb3,
            "WHERE amount > 18446744073709551614 AND flag AND tag = ''", cancel), QVector<int>{0});
        QCOMPARE(filterCachedResult(result, DatabaseKind::InfluxDb3,
            "amount < 0 AND time IS NULL", cancel), QVector<int>{2});
        QueryLimits limits;
        limits.maxRows = 2;
        const auto capped = decodeInfluxV3(lines, limits, cancel);
        QCOMPARE(capped.rows.size(), 2);
        QVERIFY(capped.truncated);
        QVERIFY_EXCEPTION_THROWN(decodeInfluxV3("{\"a\":1,\"a\":2}\n", {}, cancel), std::runtime_error);
        cancel->store(true);
        QVERIFY(decodeInfluxV3(lines, {}, cancel).cancelled);
    }

    void victoriaMetricsQueryAndSampleFilters() {
        using namespace quesail::native;
        const auto instant = victoriaMetricsQuery("sum(up{job=\"a&b\"})", {});
        QCOMPARE(instant.target, QByteArray("/prometheus/api/v1/query"));
        QCOMPARE(instant.method, QByteArray("POST"));
        QCOMPARE(instant.contentType, QByteArray("application/x-www-form-urlencoded"));
        QCOMPARE(instant.body, QByteArray("query=sum%28up%7Bjob%3D%22a%26b%22%7D%29"));
        const auto range = victoriaMetricsQuery(
            "{\"operation\":\"queryRange\",\"query\":\"up\",\"start\":\"-1h\",\"step\":30}", "42:7");
        QCOMPARE(range.target, QByteArray("/select/42:7/prometheus/api/v1/query_range"));
        QCOMPARE(range.body, QByteArray("query=up&start=-1h&step=30"));
        QVERIFY_EXCEPTION_THROWN(victoriaMetricsQuery("up", "4294967296"), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(victoriaMetricsQuery("up", "0/../2"), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(victoriaMetricsQuery("{\"operation\":\"queryRange\",\"query\":\"up\"}", {}),
                                 std::runtime_error);
        const QByteArray response =
            "{\"status\":\"success\",\"data\":{\"resultType\":\"matrix\",\"result\":["
            "{\"metric\":{\"__name__\":\"up\",\"job\":\"node-a\"},\"values\":[[1720000000.001,\"2.5\"],[1720000001,\"-Inf\"]]},"
            "{\"metric\":{\"instance\":\"eu\"},\"values\":[[1720000002,\"0\"]],"
            "\"histograms\":[[1720000003,{\"count\":\"12\",\"sum\":\"8\",\"buckets\":[]}]]}]}}";
        const auto cancel = cancellation();
        const auto result = decodeVictoriaMetrics(response, {}, cancel);
        QCOMPARE(result.columns, (QStringList{"timestamp","value","metric","label_job","non_finite",
                                              "label_instance","histogram"}));
        QCOMPARE(result.rows.size(), 4);
        QCOMPARE(result.rows[0][0].toString(), "1720000000.001");
        QCOMPARE(result.rows[0][2].toString(), "up");
        QVERIFY(!result.rows[1][1].isValid());
        QCOMPARE(result.rows[1][4].toString(), "-Inf");
        QVERIFY(!result.rows[2][3].isValid());
        QVERIFY(result.rows[3][6].toString().contains("\"count\":\"12\""));
        QCOMPARE(filterCachedResult(result, DatabaseKind::VictoriaMetrics,
            "WHERE value > 1 AND label_job = 'node-a' AND timestamp > 1720000000", cancel), QVector<int>{0});
        QCOMPARE(filterCachedResult(result, DatabaseKind::VictoriaMetrics,
            "value IS NULL AND non_finite = '-Inf'", cancel), QVector<int>{1});
        const auto vector = decodeVictoriaMetrics(
            "{\"status\":\"success\",\"data\":{\"resultType\":\"vector\",\"result\":[{\"metric\":{},\"value\":[10,\"1\"]}]}}",
            {}, cancel);
        QCOMPARE(vector.rows.front()[1].toString(), "1");
        const auto scalar = decodeVictoriaMetrics(
            "{\"status\":\"success\",\"data\":{\"resultType\":\"scalar\",\"result\":[10,\"NaN\"]}}", {}, cancel);
        QCOMPARE(scalar.rows.front()[2].toString(), "NaN");
        const auto string = decodeVictoriaMetrics(
            "{\"status\":\"success\",\"data\":{\"resultType\":\"string\",\"result\":[10,\"test\"]}}", {}, cancel);
        QCOMPARE(string.rows.front()[1].toString(), "test");
        QVERIFY_EXCEPTION_THROWN(decodeVictoriaMetrics(
            "{\"status\":\"error\",\"error\":\"parse failed\"}", {}, cancel), std::runtime_error);
        QueryLimits limits;
        limits.maxRows = 2;
        const auto capped = decodeVictoriaMetrics(response, limits, cancel);
        QCOMPARE(capped.rows.size(), 2);
        QVERIFY(capped.truncated);
    }

    void cnosDbCatalogAndTableDesignKeepNativeTypes() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::CnosDb;
        profile.cnosTenant="sample_tenant";
        profile.database="weather";
        OfflineCnosDb db;
        const auto cancel=cancellation();
        const auto roots=loadCatalog(db,profile,{},cancel);
        QVERIFY2(roots.error.isEmpty(),qPrintable(roots.error));
        QCOMPARE(roots.nodes.front().kind,"database");
        QCOMPARE(roots.nodes.front().database,"weather");
        const auto folders=loadCatalog(db,profile,roots.nodes.front(),cancel);
        QCOMPARE(folders.nodes.size(),2);
        const auto tables=loadCatalog(db,profile,folders.nodes.front(),cancel);
        QCOMPARE(tables.nodes.size(),1);
        QCOMPARE(tables.nodes.front().detail,"TSKV");
        const auto streams=loadCatalog(db,profile,folders.nodes.back(),cancel);
        QCOMPARE(streams.nodes.front().kind,"cnosStream");
        const auto original=readCnosDbTable(db,profile,tables.nodes.front(),cancel,true);
        QVERIFY(original.rawSql.contains("BIGINT UNSIGNED CODEC(NULL)"));
        QVERIFY(original.rawSql.contains("TAGS (\"region\", \"sensor\")"));
        auto designed=original;
        designed.columns.last().collation="DELTA";
        QCOMPARE(cnosDbTableChanges(original,designed).front(),
            "ALTER TABLE \"weather\".\"sensors\" ALTER \"reading\" SET CODEC(DELTA)");
        designed.columns.removeAt(1);
        QVERIFY_EXCEPTION_THROWN(cnosDbTableChanges(original,designed),std::runtime_error);
        ServerAccountChange role;
        role.principal={"auditor",{},PrincipalKind::Role};
        QCOMPARE(previewServerAccountChange(profile,role),"CREATE ROLE \"auditor\" INHERIT member");
        role.action=AccountAction::Grant;
        role.schema="weather";
        role.scope=AccountScope::Schema;
        role.privilege="READ";
        QCOMPARE(previewServerAccountChange(profile,role),"GRANT READ ON DATABASE \"weather\" TO ROLE \"auditor\"");
    }

    void cnosDbEditsAndDeletesRequireTheFullSeriesKey() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::CnosDb;
        profile.cnosTenant="sample_tenant";
        profile.database="weather";
        OfflineCnosDb db;
        const auto cancel=cancellation();
        CatalogNode node{"table","sensors","weather",{},"sensors"};
        const auto schema=readCnosDbTable(db,profile,node,cancel,false);
        const QString time="2026-12-07T02:01:49.123456789";
        db.samples.columns={"time","region","sensor","reading"};
        db.samples.rows={{time,"south","meter'7","18446744073709551614"}};
        auto typed=db.samples;
        cnosDbTypeRows(typed,schema);
        QCOMPARE(typed.rows.front().back().toULongLong(),18446744073709551614ULL);
        DataRowChange edit;
        edit.state=DataRowState::Modified;
        edit.original=db.samples.rows.front();
        edit.values=edit.original;
        edit.values[3]="18446744073709551615";
        edit.touched={3};
        const auto updated=writeCnosDbRows(db,profile,schema,{edit},cancel);
        QVERIFY2(updated.error.isEmpty(),qPrintable(updated.error));
        QCOMPARE(updated.updated,1);
        QVERIFY(db.operations.front().contains("arrow_cast('18446744073709551615', 'UInt64')"));
        QVERIFY(db.operations.front().contains("AND \"reading\" = arrow_cast('18446744073709551614', 'UInt64')"));
        edit.values[3]={};
        const auto clear=writeCnosDbRows(db,profile,schema,{edit},cancel);
        QVERIFY(clear.error.contains("不能清空单个字段"));
        QCOMPARE(db.operations.size(),1);
        edit.state=DataRowState::Deleted;
        edit.values=edit.original;
        const auto deleted=writeCnosDbRows(db,profile,schema,{edit},cancel);
        QCOMPARE(deleted.deleted,1);
        QCOMPARE(db.operations.back(),"DELETE FROM \"weather\".\"sensors\" WHERE (\"region\" = 'south' AND \"sensor\" = 'meter''7') "
            "AND \"time\" = '2026-12-07T02:01:49.123456789'");
        edit.original[1]={};
        QVERIFY(writeCnosDbRows(db,profile,schema,{edit},cancel).error.contains("空标签"));
        QCOMPARE(db.operations.size(),2);
        const auto snapshot=queryDataSource(db,profile,"SELECT * FROM weather.sensors",cancel,&typed);
        QVERIFY(snapshot && snapshot->editableSnapshot);
        QVERIFY(exportInsertRows(typed,profile.driver,"weather","sensors",cancel)
            .contains("arrow_cast('18446744073709551614', 'UInt64')"));
    }

    void ioTDbTableAndTreeCatalogUseModelSpecificSql() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::IoTDb;
        profile.iotdbTable=true;
        profile.database="lab";
        OfflineIoTDb db;
        const auto cancel=cancellation();
        const auto root=loadCatalog(db,profile,{},cancel);
        QVERIFY2(root.error.isEmpty(),qPrintable(root.error));
        QCOMPARE(root.nodes.front().database,"lab");
        const auto folders=loadCatalog(db,profile,root.nodes.front(),cancel);
        const auto tables=loadCatalog(db,profile,folders.nodes.front(),cancel);
        QVERIFY2(tables.error.isEmpty(),qPrintable(tables.error));
        QCOMPARE(tables.nodes.size(),1);
        const auto views=loadCatalog(db,profile,folders.nodes.value(1),cancel);
        QCOMPARE(views.nodes.size(),1);
        const auto table=readIoTDbTable(db,profile,tables.nodes.front(),cancel,true);
        QCOMPARE(table.columns[1].attributes,"TAG");
        QCOMPARE(table.columns[1].primaryKey,2);
        QVERIFY(table.rawSql.startsWith("CREATE TABLE"));
        QVERIFY(nodeActions(table.node,true,profile.driver).contains(NodeAction::AlterTable));
        auto draft=table;
        draft.node.object="copy";
        QVERIFY(iotdbTableChanges({},draft).front().contains("STRING TAG"));
        NamespaceDraft ns;
        ns.name="site";
        QCOMPARE(namespaceSql(profile,ns),"CREATE DATABASE \"site\";");
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"site",true),"DROP DATABASE \"site\";");
        profile.iotdbTable=false;
        db.tree=true;
        ns.name="root.lab.`tenant.x`";
        QCOMPARE(namespaceSql(profile,ns),"CREATE DATABASE root.lab.`tenant.x`;");
        QVERIFY_EXCEPTION_THROWN(iotdbPath("root.lab.**"),std::runtime_error);
        CatalogNode devices{"iotdbDevices",{},"root.lab"};
        const auto list=loadCatalog(db,profile,devices,cancel);
        QCOMPARE(list.nodes.size(),1);
        const auto device=readIoTDbTable(db,profile,list.nodes.front(),cancel,false);
        QVERIFY(device.node.tableProperties.value("iotdbAligned").toBool());
        QCOMPARE(iotdbSelect(profile,device,"time >= 1",{"time DESC"},12,24),
            "SELECT `reading` FROM root.lab.`site.with.dot` WHERE time >= 1 ORDER BY time DESC LIMIT 12 OFFSET 24");
        CatalogNode view{"view","reading","root.lab",{},"root.lab.`site.with.dot`.reading"};
        QCOMPARE(iotdbPreviewSql(profile,view),"SELECT reading FROM root.lab.`site.with.dot` LIMIT 100");
    }

    void ioTDbSourceAndPermissionsRespectModel() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::IoTDb;
        profile.iotdbTable=true;
        profile.database="lab";
        const auto cancel=cancellation();
        OfflineIoTDb db;
        CatalogNode view{"view","hourly","lab",{},"hourly"};
        QCOMPARE(iotdbSourceStatement(profile,view,"CREATE VIEW hourly (v DOUBLE FIELD) AS root.lab.*",true),
                 "CREATE OR REPLACE VIEW \"lab\".\"hourly\" (v DOUBLE FIELD) AS root.lab.*");
        QVERIFY_EXCEPTION_THROWN(iotdbSourceStatement(profile,view,"CREATE VIEW other.hourly (v DOUBLE) AS root.lab.*",false),std::runtime_error);
        const auto users=readServerAccounts(db,profile,cancel);
        QCOMPARE(users.principals.size(),3);
        QVERIFY(users.principals[0].fixed);
        ServerAccountChange change;
        change.principal.name="reader";
        change.password="sample-password";
        QVERIFY(!previewServerAccountChange(profile,change).contains(change.password));
        change.action=AccountAction::Grant;
        change.scope=AccountScope::Relation;
        change.privilege="READ_DATA";
        change.schema="lab";
        change.object="readings";
        QCOMPARE(previewServerAccountChange(profile,change),"GRANT SELECT ON \"lab\".\"readings\" TO USER \"reader\"");
        profile.iotdbTable=false;
        db.tree=true;
        change.schema="root.lab";
        change.object="root.lab.`site.with.dot`";
        QCOMPARE(previewServerAccountChange(profile,change),"GRANT READ_DATA ON root.lab.`site.with.dot`.** TO USER `reader`");
        CatalogNode trigger{"trigger","watch_reading",{},{},"watch_reading"};
        QCOMPARE(iotdbSourceStatement(profile,trigger,"START TRIGGER watch_reading",true),
            "START TRIGGER `watch_reading`");
        QVERIFY_EXCEPTION_THROWN(iotdbSourceStatement(profile,trigger,"START TRIGGER wrong_name",true),std::runtime_error);
    }

    void ioTDbWritesAndCachePreserveTimeAndDevice() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::IoTDb;
        profile.iotdbTable=true;
        profile.database="lab";
        const auto cancel=cancellation();
        OfflineIoTDb db;
        CatalogNode node{"table","readings","lab",{},"readings"};
        const auto schema=readIoTDbTable(db,profile,node,cancel,false);
        const qlonglong ticks=1700123456789012345LL;
        db.current={{ticks,"lab'west",5}};
        DataRowChange edit;
        edit.state=DataRowState::Modified;
        edit.original=db.current.front();
        edit.values={ticks,"lab'west",9};
        edit.touched={2};
        const auto wrote=writeIoTDbRows(db,profile,schema,{edit},cancel);
        QVERIFY2(wrote.error.isEmpty(),qPrintable(wrote.error));
        QCOMPARE(wrote.updated,1);
        QVERIFY(db.operations.back().contains("1700123456789012345, 'lab''west', 9"));
        edit.values[2]={};
        QVERIFY(!writeIoTDbRows(db,profile,schema,{edit},cancel).error.isEmpty());
        edit.state=DataRowState::Deleted;
        edit.values=edit.original;
        const auto removed=writeIoTDbRows(db,profile,schema,{edit},cancel);
        QCOMPARE(removed.deleted,1);
        QVERIFY(db.operations.back().contains("\"site\" = 'lab''west'"));
        QueryResult snapshot;
        snapshot.columns={"time","site","reading"};
        snapshot.columnTypes={"TIMESTAMP","STRING","INT64"};
        snapshot.rows=db.current;
        QVERIFY(queryDataSource(db,profile,"SELECT * FROM lab.readings",cancel,&snapshot)->editableSnapshot);
        QTemporaryDir folder;
        const auto path=folder.filePath("cached-iotdb.sql");
        const auto output=exportIoTDbCachedSql(path,profile,node,snapshot,&schema,{cancel,{}});
        QVERIFY(output.error.isEmpty());
        QFile saved(path);
        QVERIFY(saved.open(QIODevice::ReadOnly));
        QVERIFY(saved.readAll().contains("1700123456789012345, 'lab''west', 5"));

        profile.iotdbTable=false;
        db.tree=true;
        node.kind="iotdbDevice";
        node.database="root.lab";
        node.object="root.lab.`site.with.dot`";
        const auto device=readIoTDbTable(db,profile,node,cancel,false);
        DataRowChange append;
        append.state=DataRowState::Inserted;
        append.values={ticks+1,12};
        append.touched={0,1};
        db.current.clear();
        const auto added=writeIoTDbRows(db,profile,device,{append},cancel);
        QVERIFY2(added.error.isEmpty(),qPrintable(added.error));
        QVERIFY(db.operations.back().contains("ALIGNED VALUES (1700123456789012346, 12)"));
    }

    void tdengineCatalogDefinitionsAndNamespace() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Tdengine;
        profile.database="lab";
        OfflineTdengine db;
        const auto cancel=cancellation();
        const auto root=loadCatalog(db,profile,{},cancel);
        QVERIFY2(root.error.isEmpty(),qPrintable(root.error));
        QCOMPARE(root.nodes.front().database,"lab");
        const auto folders=loadCatalog(db,profile,root.nodes.front(),cancel);
        const auto ordinary=loadCatalog(db,profile,folders.nodes[2],cancel);
        QCOMPARE(ordinary.nodes.size(),1);
        const auto node=ordinary.nodes.front();
        QCOMPARE(node.key,"23");
        const auto table=readTdengineTable(db,node,cancel,true);
        QCOMPARE(table.columns[0].primaryKey,1);
        QCOMPARE(table.columns[1].type,"BIGINT UNSIGNED");
        QCOMPARE(tdengineLiteral(QString("18446744073709551615"),table.columns[1].type),"18446744073709551615");
        QVERIFY_EXCEPTION_THROWN(tdengineLiteral("1; DROP DATABASE lab","BIGINT"),std::runtime_error);
        auto copied=node;
        copied.object=copied.name="readings_copy";
        QVERIFY(tdengineCopyCreate(table,copied).startsWith("CREATE TABLE `lab`.`readings_copy` ("));
        QVERIFY(nodeActions(node,true,profile.driver).contains(NodeAction::ImportTable));
        auto indexFolder=folders.nodes[0];
        indexFolder.kind="indexes";
        indexFolder.object="devices";
        indexFolder.tableProperties["tdengineTableKind"]="SUPER_TABLE";
        QCOMPARE(loadCatalog(db,profile,indexFolder,cancel).nodes.front().name,"site_index");
        QVERIFY(tdengineNativeClient("/tmp/libtaos.3.4.4.2.dylib"));
        QVERIFY(tdengineNativeClient("/tmp/libtaos.so.3.3.7"));
        QVERIFY(!tdengineNativeClient("/tmp/libtaosws.dylib"));
        NamespaceDraft draft;
        draft.name="telemetry";
        QCOMPARE(namespaceSql(profile,draft),"CREATE DATABASE `telemetry`;");
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"telemetry",true),"DROP DATABASE `telemetry`;");
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"performance_schema",true),std::runtime_error);
    }

    void tdengineSourceAndRolesUseNativeSql() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Tdengine;
        CatalogNode view{"view","recent","lab",{},"recent"};
        OfflineTdengine db;
        const auto definition=readSourceDefinition(db,profile,view,cancellation());
        QCOMPARE(tdengineSourceStatement(view,definition.sql,true),
            "CREATE OR REPLACE VIEW `lab`.`recent` AS SELECT * FROM `lab`.`readings`");
        QVERIFY_EXCEPTION_THROWN(tdengineSourceStatement(view,"CREATE VIEW other AS SELECT 1",true),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(tdengineSourceStatement(view,definition.sql+"; DROP DATABASE lab",true),std::runtime_error);
        auto rsma=view;
        rsma.kind="tdRsma";
        QVERIFY(tdengineSourceTemplate(rsma).startsWith("CREATE RSMA `recent` ON"));
        QCOMPARE(tdengineSourceStatement(rsma,"ALTER RSMA recent FUNCTION(AVG(v))",true),
            "ALTER RSMA `lab`.`recent` FUNCTION(AVG(v))");
        ServerAccountChange change;
        change.principal={"analyst",{},PrincipalKind::User};
        change.password="local'only";
        const auto preview=previewServerAccountChange(profile,change);
        QVERIFY(preview.startsWith("CREATE USER `analyst` PASS "));
        QVERIFY(!preview.contains(change.password));
        change.action=AccountAction::Grant;
        change.scope=AccountScope::Schema;
        change.schema="lab";
        change.privilege="READ";
        QCOMPARE(previewServerAccountChange(profile,change),"GRANT READ ON `lab`.* TO `analyst`");
        change.scope=AccountScope::Membership;
        change.object="readers";
        QCOMPARE(previewServerAccountChange(profile,change),"GRANT ROLE `readers` TO `analyst`");
    }

    void tdengineRowWritesCheckKeysAndServerOutcomes() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Tdengine;
        const CatalogNode node{"table","readings","lab",{},"readings"};
        const auto cancel=cancellation();
        OfflineTdengine db;
        auto table=readTdengineTable(db,node,cancel,false);
        const auto stamp=QString("2026-12-07T02:00:00.123456789Z");
        DataRowChange inserted;
        inserted.state=DataRowState::Inserted;
        inserted.values={stamp,QVariant::fromValue(std::numeric_limits<qulonglong>::max())};
        inserted.touched={0,1};
        const auto saved=writeTdengineRows(db,profile,table,{inserted},cancel);
        QVERIFY2(saved.error.isEmpty(),qPrintable(saved.error));
        QCOMPARE(saved.inserted,1);
        QVERIFY(db.writes.last().contains("18446744073709551615"));
        db.existing={inserted.values};
        const auto duplicate=writeTdengineRows(db,profile,table,{inserted},cancel);
        QVERIFY(!duplicate.error.isEmpty());
        QCOMPARE(db.writes.size(),1);
        DataRowChange changed=inserted;
        changed.state=DataRowState::Modified;
        changed.original=changed.values;
        changed.values[1]=QVariant::fromValue<qulonglong>(7);
        changed.touched={1};
        const auto updated=writeTdengineRows(db,profile,table,{changed},cancel);
        QVERIFY2(updated.error.isEmpty(),qPrintable(updated.error));
        QCOMPARE(updated.updated,1);
        QVERIFY(db.writes.last().contains("SELECT `ts`, 7 FROM `lab`.`readings` WHERE"));
        db.release="3.4.4.2";
        table=readTdengineTable(db,node,cancel,false);
        QCOMPARE(writeTdengineRows(db,profile,table,{changed},cancel).updated,1);
        QVERIFY(db.writes.last().startsWith("UPDATE `lab`.`readings`"));
        auto deleted=changed;
        deleted.state=DataRowState::Deleted;
        QCOMPARE(writeTdengineRows(db,profile,table,{deleted},cancel).deleted,1);
        db.composite=true;
        table=readTdengineTable(db,node,cancel,false);
        QCOMPARE(table.columns[1].primaryKey,2);
        QVERIFY(!tdengineCanDelete(table));
        QVERIFY(!writeTdengineRows(db,profile,table,{deleted},cancel).error.isEmpty());
        db.composite=false;
        db.failDelete=true;
        table=readTdengineTable(db,node,cancel,false);
        auto next=inserted;
        next.values[0]="2026-12-07T02:00:00.123456790Z";
        const auto mixed=writeTdengineRows(db,profile,table,{next,deleted},cancel);
        QCOMPARE(mixed.inserted,1);
        QCOMPARE(mixed.deleted,0);
        QVERIFY(mixed.commitUnknown);
        QVERIFY(mixed.error.contains("按") || mixed.error.contains("逐条"));
        auto exported=mockRows({{stamp,QVariant::fromValue(std::numeric_limits<qulonglong>::max())}});
        exported.columns=QStringList{"ts","reading"};
        exported.columnTypes=QStringList{"TIMESTAMP","BIGINT UNSIGNED"};
        const auto script=exportInsertRows(exported,profile.driver,"lab","readings",cancel);
        QVERIFY(script.contains("18446744073709551615"));
        QVERIFY(script.contains("2026-12-07T02:00:00.123456789Z"));
    }

    void questDbCatalogAndNativeTablePlan() {
        OfflineQuestDb db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::QuestDb;
        profile.database="qdb";
        const auto cancel=cancellation();
        QCOMPARE(questDbRelease("Build Information: QuestDB 9.1.0, JDK 25"), "9.1.0");
        QCOMPARE(questDbRelease("Build Information: QuestDB Enterprise 4.2.1"), "4.2.1");
        QVERIFY(questDbRelease("PostgreSQL 12.3").isEmpty());
        const auto root=loadCatalog(db,profile,{},cancel);
        QCOMPARE(root.nodes.size(),5);
        QCOMPARE(root.nodes.last().kind,"serverAccounts");
        const auto relations=loadCatalog(db,profile,root.nodes.front(),cancel);
        QCOMPARE(relations.nodes.size(),1);
        auto views=loadCatalog(db,profile,root.nodes[2],cancel);
        QCOMPARE(views.nodes.size(),1);
        QCOMPARE(views.nodes.front().object,"cpu_hour");
        db.legacyCatalog=true;
        views=loadCatalog(db,profile,root.nodes[2],cancel);
        QCOMPARE(views.nodes.size(),1);
        QCOMPARE(views.nodes.front().object,"cpu_hour");
        QCOMPARE(loadCatalog(db,profile,root.nodes.front(),cancel).nodes.size(),1);
        const auto relation=relations.nodes.front();
        QCOMPARE(relation.object,"cpu");
        QCOMPARE(previewSql(profile,relation), "SELECT * FROM \"cpu\" LIMIT 100");
        const auto folders=loadCatalog(db,profile,relation,cancel);
        const auto indexes=loadCatalog(db,profile,folders.nodes.last(),cancel);
        QCOMPARE(indexes.nodes.front().name,"host");
        QCOMPARE(indexes.nodes.front().object,"cpu");
        const auto before=readTableDefinition(db,profile,relation,cancel);
        QVERIFY(questDbDesignated(before.columns.first()));
        QCOMPARE(before.node.key,"23");
        auto edited=before;
        edited.columns[1].name="device";
        edited.columns[2].type="FLOAT";
        QCOMPARE(tableChangeSql(profile,before,edited), (QStringList{
            "ALTER TABLE \"cpu\" RENAME COLUMN \"host\" TO \"device\"", "ALTER TABLE \"cpu\" ALTER COLUMN \"reading\" TYPE FLOAT"}));
        edited.columns[0].type="LONG";
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,before,edited),std::runtime_error);
        db.wal=db.dedup=true;
        const auto dedupTable=readTableDefinition(db,profile,relation,cancel);
        auto changed=dedupTable;
        setQuestDbColumnStorage(changed.columns[1],false,false);
        const auto statements=tableChangeSql(profile,dedupTable,changed);
        QCOMPARE(statements,(QStringList{"ALTER TABLE \"cpu\" DEDUP ENABLE SKIP KEYS(\"ts\")"}));
        QCOMPARE(questDbDedupRestoreSql(dedupTable,relation),
            "ALTER TABLE \"cpu\" DEDUP ENABLE SKIP KEYS(\"ts\", \"host\")");

        auto data=mockRows({{"1842"}});
        data.columns=QStringList{"reading"};
        data.columnTypes=QStringList{"LONG"};
        QVERIFY(exportInsertRows(data,profile.driver,{},"cpu",cancel).contains("VALUES (1842)"));
        QCOMPARE(questDbInsertLiteral("9223372036854775806","LONG"),"9223372036854775806");
        QCOMPARE(questDbInsertLiteral("o'reilly","STRING"),"'o''reilly'");
        QVERIFY_EXCEPTION_THROWN(questDbInsertLiteral(QByteArray("blob"),"BINARY"),std::runtime_error);
    }

    void questDbViewSettingsAndEnterpriseAccountPlans() {
        OfflineQuestDb db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::QuestDb;
        profile.user="manager";
        auto view=CatalogNode{};
        view.kind="materializedView";
        view.name=view.object="cpu_hour";
        const auto cancel=cancellation();
        const auto before=readSourceDefinition(db,profile,view,cancel);
        auto edited=before.sql;
        edited.replace("EVERY 1m","EVERY 5m");
        QCOMPARE(questDbViewStatement(view,edited,before),
            "ALTER MATERIALIZED VIEW \"cpu_hour\" SET REFRESH EVERY 5m");
        QVERIFY_EXCEPTION_THROWN(questDbViewStatement(view,QString(edited).replace("avg","max"),before),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(questDbViewStatement(view,edited+"; DROP TABLE cpu;",before),
                                 std::runtime_error);
        QCOMPARE(materializedViewRefreshSql(profile,view),"REFRESH MATERIALIZED VIEW \"cpu_hour\" INCREMENTAL");
        ServerAccountChange change;
        change.principal={"alice",{},PrincipalKind::User};
        change.password="literal'secret";
        const auto hidden=previewServerAccountChange(profile,change);
        QVERIFY(hidden.startsWith("CREATE USER \"alice\" WITH PASSWORD "));
        QVERIFY(!hidden.contains(change.password));
        change.action=AccountAction::Grant;
        change.scope=AccountScope::Membership;
        change.object="observers";
        QCOMPARE(previewServerAccountChange(profile,change),"ADD USER \"alice\" TO \"observers\"");
        change.scope=AccountScope::Relation;
        change.object="cpu";
        change.privilege="SELECT";
        QCOMPARE(previewServerAccountChange(profile,change),"GRANT SELECT ON \"cpu\" TO \"alice\"");
    }

    void questDbAppendRollbackAndGuardedUpdate() {
        OfflineQuestDb db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::QuestDb;
        CatalogNode node;
        node.kind="table";
        node.object=node.name="cpu";
        const auto cancel=cancellation();
        const auto table=readQuestDbTable(db,node,cancel,false);
        DataRowChange insert;
        insert.state=DataRowState::Inserted;
        insert.touched={0,1,2};
        insert.values={"2026-12-07T01:01:01Z","alpha","10"};
        const auto appended=writeQuestDbRows(db,profile,table,{insert},cancel);
        QVERIFY2(appended.error.isEmpty(),qPrintable(appended.error));
        QCOMPARE(appended.inserted,1);
        QCOMPARE(db.writes,(QStringList{"BEGIN","INSERT INTO \"cpu\" (\"ts\", \"host\", \"reading\") VALUES ($1, $2, $3)","COMMIT"}));
        db.inserted=0;
        db.failInsert=true;
        const auto rolled=writeQuestDbRows(db,profile,table,{insert,insert},cancel);
        QVERIFY(rolled.rolledBack);
        QCOMPARE(rolled.inserted,0);
        QCOMPARE(db.rollbacks,1);
        DataRowChange changed;
        changed.state=DataRowState::Modified;
        changed.original=insert.values;
        changed.values=insert.values;
        changed.values[2]="11";
        changed.touched={2};
        const auto updated=writeQuestDbRows(db,profile,table,{changed},cancel);
        QVERIFY2(updated.error.isEmpty(),qPrintable(updated.error));
        QCOMPARE(updated.updated,1);
        QVERIFY(db.writes.last().startsWith("UPDATE \"cpu\" SET \"reading\" = $1"));
        QVERIFY(db.writes.last().contains("(SELECT count() FROM \"cpu\" WHERE"));
        QVERIFY(db.writes.last().endsWith(") = 23"));
        db.wal=db.dedup=true;
        const auto refused=writeQuestDbRows(db,profile,table,{insert},cancel);
        QVERIFY(!refused.error.isEmpty());
    }

    void httpDocumentsUseNativeConditionalWrites() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::CosmosDb;
        QJsonObject command{{"operation","replaceDocument"},{"database","app"},{"container","events"},{"id","a"},
            {"partitionKey",QJsonArray{"eu"}},{"revision","\"etag\""},{"document",QJsonObject{{"region","eu"},{"_etag","old"}}}};
        auto request=httpDocumentRequest(profile,command);
        QCOMPARE(request.method,QByteArray("PUT"));
        QCOMPARE(request.path,QByteArray("/dbs/app/colls/events/docs/a"));
        QCOMPARE(request.body.value("id").toString(),QString("a"));
        QVERIFY(!request.body.contains("_etag"));
        QVERIFY(request.headers.contains(qMakePair(QByteArray("If-Match"),QByteArray("\"etag\""))));
        command.remove("revision");
        QVERIFY_EXCEPTION_THROWN(httpDocumentRequest(profile,command),std::runtime_error);

        profile.driver=DatabaseKind::Firestore;
        profile.database="staging/(default)";
        command={{"operation","replaceDocument"},{"collection","orders"},{"id","a"},{"revision","2026-01-01T00:00:00Z"},
            {"document",QJsonObject{{"quantity",QJsonObject{{"integerValue","9007199254740993"}}}}}};
        request=httpDocumentRequest(profile,command);
        QCOMPARE(request.method,QByteArray("PATCH"));
        QVERIFY(request.path.contains("?currentDocument.updateTime="));
        QCOMPARE(request.body.value("fields").toObject().value("quantity").toObject().value("integerValue").toString(),
                 QString("9007199254740993"));

        profile.driver=DatabaseKind::CouchDb;
        command={{"operation","deleteDocument"},{"database","docs"},{"id","first/second"},{"revision","1-abc"}};
        request=httpDocumentRequest(profile,command);
        QCOMPARE(request.method,QByteArray("DELETE"));
        QCOMPARE(request.path,QByteArray("/docs/first%2Fsecond"));
        QVERIFY(request.headers.contains(qMakePair(QByteArray("If-Match"),QByteArray("\"1-abc\""))));
        profile.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(httpDocumentRequest(profile,command),std::runtime_error);
    }

    void couchbaseAndRavenMutationsStayBoundToDocumentIdentity() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Couchbase;
        QJsonObject command{{"operation","replaceDocument"},{"bucket","app"},{"scope","tenant"},{"collection","docs"},
            {"id","d'--"},{"revision","9007199254740993"},{"original",QJsonObject{{"obsolete",true}}},
            {"document",QJsonObject{{"visible","ok"}}}};
        const auto update=httpDocumentRequest(profile,command).body;
        QCOMPARE(update.value("$id").toString(),QString("d'--"));
        const auto sql=update.value("statement").toString();
        QVERIFY(sql.contains("UNSET d.`obsolete` WHERE TO_STRING(META(d).cas) = $revision"));
        QVERIFY(!sql.contains("d'--"));
        QVERIFY(update.value("preserve_expiry").toBool());
        QVERIFY_EXCEPTION_THROWN(decodeHttpDocumentResult(profile.driver,command,200,R"({"status":"success","results":[]})",{}),
                                 std::runtime_error);
        profile.driver=DatabaseKind::RavenDb;
        profile.database="app";
        command={{"operation","createDocument"},{"collection","Orders"},{"id","orders/12"},{"document",QJsonObject{{"total",12}}}};
        const auto request=httpDocumentRequest(profile,command);
        QCOMPARE(request.path,QByteArray("/databases/app/bulk_docs"));
        const auto put=request.body.value("Commands").toArray().first().toObject();
        QVERIFY(put.value("ChangeVector").isString() && put.value("ChangeVector").toString().isEmpty());
        QCOMPARE(put.value("Document").toObject().value("@metadata").toObject().value("@collection").toString(),QString("Orders"));
    }

    void phoenixUsesHbaseKeysAndNativeIndexSql() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Phoenix;
        TableDefinition after;
        after.node.kind="table";
        after.node.object="LOGS";
        TableColumn key;
        key.name="ID";
        key.type="BIGINT";
        key.primaryKey=1;
        key.nullable=false;
        TableColumn payload;
        payload.name="PAYLOAD";
        payload.type="VARCHAR";
        after.columns={key,payload};
        TableObject index;
        index.name="BY_PAYLOAD";
        index.method="LOCAL";
        index.expression="PAYLOAD";
        after.objects<<index;
        const auto statements=tableChangeSql(profile,{},after);
        QVERIFY(statements.front().contains("CONSTRAINT \"PK\" PRIMARY KEY (\"ID\")"));
        QCOMPARE(statements.back(),QString("CREATE LOCAL INDEX \"BY_PAYLOAD\" ON \"LOGS\" (\"PAYLOAD\")"));
        const auto missingKey=after;
        after.columns.front().primaryKey=0;
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,{},after),std::runtime_error);
        TableTask task;
        task.node=missingKey.node;
        task.action=TableAction::Analyze;
        QCOMPARE(tableTaskSql(profile,task),QString("UPDATE STATISTICS \"LOGS\""));
        QVERIFY(!supportsTableAction(profile.driver,TableAction::Truncate));
        QVERIFY(statementTemplate(profile,missingKey,StatementTemplate::Insert).contains("UPSERT INTO"));
        QueryResult result;
        result.columns=QStringList{"EVENT_ID","LABEL"};
        result.columnTypes=QStringList{"BIGINT","VARCHAR"};
        result.rows={{QString("9007199254740993"),QString("It's ready")}};
        const auto script=exportInsertRows(result,profile.driver,"DATA","LOGS",cancellation());
        QVERIFY(script.contains("UPSERT INTO \"DATA\".\"LOGS\" (\"EVENT_ID\", \"LABEL\") VALUES (9007199254740993, 'It''s ready')"));
        auto before=missingKey;
        before.exists=true;
        for (auto& column:before.columns) column.originalName=column.name;
        before.objects.front().originalName=before.objects.front().name;
        before.objects.front().comment="a";
        auto next=before;
        next.objects.front().enabled=false;
        QCOMPARE(tableChangeSql(profile,before,next),
            QStringList{QString("ALTER INDEX \"BY_PAYLOAD\" ON \"LOGS\" UNUSABLE")});
    }

    void phoenixRowEditingRequiresMutableOmidTablesAndUsesNativeKeys() {
        struct Catalog final : Database {
            int provider=2;
            bool tenant=false;
            QStringList tables() override { return {"LOGS"}; }
            QString serverVersion() override { return "Phoenix fixture"; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql.startsWith("SELECT TABLE_SEQ_NUM,LAST_DDL_TIMESTAMP"))
                    return mockRows({{4,1794102720000LL,provider,false,false,false}});
                if (sql.startsWith("SELECT TABLE_TYPE,TABLE_SEQ_NUM")) return mockRows({{"u",4}});
                if (sql.startsWith("SELECT COLUMN_NAME,COLUMN_FAMILY")) return mockRows({{"PAYLOAD","P"}});
                return {};
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& values,QueryLimits,const Cancellation&) override {
                if (sql.startsWith("SELECT TABLE_SCHEM,TABLE_NAME") && values==QVector<QVariant>{"LOGS","DATA"})
                    return mockRows({{"DATA","LOGS"}});
                return {};
            }
            QueryResult jdbcMetadata(JdbcMetadata request,const QString& schema,const QString& object,
                                     QueryLimits,const Cancellation&) override {
                QueryResult out;
                if (request==JdbcMetadata::CurrentSchema) return mockRows({{"DATA"}});
                if (request==JdbcMetadata::CurrentCatalog)
                    return tenant?mockRows({{"TENANT_A"}}):out;
                if (schema!="DATA" || object!="LOGS") return out;
                if (request==JdbcMetadata::Columns) {
                    out.columns={"TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","TYPE_NAME","DATA_TYPE","COLUMN_SIZE",
                                 "DECIMAL_DIGITS","NULLABLE","COLUMN_DEF"};
                    out.rows={{schema,object,"ID","BIGINT",-5,19,0,0,{}},
                              {schema,object,"PAYLOAD","VARCHAR",12,128,0,1,"'new'"}};
                } else if (request==JdbcMetadata::PrimaryKeys) {
                    out.columns={"TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","KEY_SEQ","PK_NAME"};
                    out.rows={{schema,object,"ID",1,"LOG_PK"}};
                }
                return out;
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Phoenix;
        QueryResult rows;
        rows.columns={"ID","PAYLOAD"};
        rows.rows={{3,"value"}};
        auto source=queryDataSource(db,profile,"SELECT * FROM logs",cancellation(),&rows);
        QVERIFY(source && source->editableSnapshot);
        const auto table=source->editableSnapshot->table;
        QCOMPARE(table.node.key,QString("1794102720000/4"));
        QCOMPARE(phoenixKeyPredicate(table,rows.rows.front()),QString("\"ID\" = 3"));
        QCOMPARE(phoenixColumnName(table.columns.back()),QString("\"P\".\"PAYLOAD\""));
        QVERIFY(supportsTableAction(profile.driver,TableAction::GenerateData));
        db.provider=0;
        source=queryDataSource(db,profile,"SELECT * FROM data.logs",cancellation(),&rows);
        QVERIFY(source && !source->editableSnapshot);
        db.provider=2;
        db.tenant=true;
        source=queryDataSource(db,profile,"SELECT * FROM data.logs",cancellation(),&rows);
        QVERIFY(source && !source->editableSnapshot);

        auto expanded=table;
        TableColumn region;
        region.name="REGION";
        region.type="VARCHAR";
        region.primaryKey=2;
        region.nullable=true;
        expanded.columns<<region;
        QCOMPARE(tableChangeSql(profile,table,expanded),
                 QStringList{"ALTER TABLE \"DATA\".\"LOGS\" ADD \"REGION\" VARCHAR NULL PRIMARY KEY"});
        QCOMPARE(phoenixScalarSql("2026-07-02T01:02:03.000000001","TIMESTAMP"),
                 QString("TIMESTAMP '2026-07-02 01:02:03.000000001'"));
        QCOMPARE(phoenixScalarSql("a\\b's","VARCHAR"),QString("'a\\\\b''s'"));
    }

    void phoenixNativeDefinitionsPreserveIndexAndViewDependencies() {
        struct Catalog final : Database {
            QStringList tables() override { return {"LOGS"}; }
            QString serverVersion() override { return "Phoenix fixture"; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql.startsWith("SELECT TABLE_NAME,TABLE_TYPE")) return mockRows({
                    {"A","v"},{"IDX","i"},{"LOGS","u"},{"Z","v"}});
                if (sql=="SHOW CREATE TABLE \"DATA\".\"LOGS\"")
                    return mockRows({{"CREATE TABLE \"DATA\".\"LOGS\" (\"ID\" BIGINT NOT NULL PRIMARY KEY) SALT_BUCKETS=4"}});
                if (sql=="SHOW CREATE TABLE \"DATA\".\"IDX\"")
                    return mockRows({{"CREATE LOCAL INDEX \"IDX\" ON \"DATA\".\"LOGS\"(\"ID\")"}});
                if (sql=="SHOW CREATE TABLE \"DATA\".\"A\"")
                    return mockRows({{"CREATE VIEW \"DATA\".\"A\" AS SELECT * FROM \"DATA\".\"Z\""}});
                if (sql=="SHOW CREATE TABLE \"DATA\".\"Z\"")
                    return mockRows({{"CREATE VIEW \"DATA\".\"Z\" AS SELECT * FROM \"DATA\".\"LOGS\""}});
                return {};
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& values,QueryLimits,const Cancellation&) override {
                if (sql.startsWith("SELECT TABLE_SCHEM,TABLE_NAME") && values==QVector<QVariant>{"LOGS"})
                    return mockRows({{"DATA","IDX"}});
                return {};
            }
            QueryResult jdbcMetadata(JdbcMetadata,const QString&,const QString&,QueryLimits,const Cancellation&) override {
                return {};
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Phoenix;
        CatalogNode schema;
        schema.kind="schema";
        schema.schema="DATA";
        QBuffer output;
        QVERIFY(output.open(QIODevice::WriteOnly));
        writePhoenixSchema(db,profile,schema,output,{cancellation(),{}});
        const auto sql=QString::fromUtf8(output.data());
        QVERIFY(sql.startsWith("CREATE SCHEMA \"DATA\";"));
        QVERIFY(sql.contains("SALT_BUCKETS=4"));
        QVERIFY(sql.indexOf("CREATE VIEW \"DATA\".\"Z\"")<sql.indexOf("CREATE VIEW \"DATA\".\"A\""));
        QVERIFY(sql.indexOf("CREATE LOCAL INDEX")>sql.indexOf("CREATE VIEW \"DATA\".\"A\""));
        auto table=schema;
        table.kind="table";
        table.object="LOGS";
        auto target=table;
        target.object="LOGS_COPY";
        PhoenixCopySql copy;
        preparePhoenixCopy(db,profile,table,target,{cancellation(),{}},copy);
        QVERIFY(copy.create.startsWith("CREATE TABLE \"DATA\".\"LOGS_COPY\""));
        QCOMPARE(copy.indexes,QStringList{"CREATE LOCAL INDEX \"LOGS_COPY_IDX\" ON \"DATA\".\"LOGS_COPY\"(\"ID\")"});
        TableTask grant;
        grant.node=table;
        grant.action=TableAction::GrantPrivileges;
        grant.grantee="@reporting";
        grant.privileges={"READ","WRITE"};
        QCOMPARE(tableTaskSql(profile,grant),QString("GRANT 'RW' ON TABLE \"DATA\".\"LOGS\" TO GROUP 'reporting'"));
    }

    void gbase8aDesignAndTablespaceUseScopedNativeSql() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::GBase8a;
        profile.database="warehouse";
        TableDefinition table;
        table.node.kind="table";
        table.node.database=profile.database;
        table.node.object="events";
        QCOMPARE(previewSql(profile,table.node),QString("SELECT * FROM `warehouse`.`events` LIMIT 100"));
        QVERIFY(supportsBulkTruncate(profile.driver));
        TableTask analyze;
        analyze.action=TableAction::Analyze;
        analyze.node=table.node;
        QCOMPARE(tableTaskSql(profile,analyze),QString("ANALYZE TABLE `warehouse`.`events`"));
        CatalogNode database;
        database.kind="database";
        database.database=profile.database;
        DatabaseProperties properties;
        properties.charset="utf8mb4";
        properties.collation="utf8mb4_bin";
        QCOMPARE(alterDatabaseSql(profile,database,properties),
                 QString("ALTER DATABASE `warehouse` DEFAULT CHARACTER SET utf8mb4 COLLATE utf8mb4_bin;"));
        table.tablespace="fast";
        TableColumn id;
        id.name="id";
        id.type="BIGINT";
        id.nullable=false;
        table.columns<<id;
        TableObject index;
        index.name="id_lookup";
        index.expression="id";
        index.method="GLOBAL HASH";
        table.objects<<index;
        const auto statements=tableChangeSql(profile,{},table);
        QCOMPARE(statements.size(),2);
        QVERIFY(statements.front().startsWith("CREATE TABLE `warehouse`.`events`"));
        QVERIFY(statements.front().contains("TABLESPACE='fast'"));
        QCOMPARE(statements.back(),QString("CREATE INDEX `id_lookup` ON `warehouse`.`events` (`id`) USING HASH GLOBAL"));
        QVERIFY(supportsSourceDesign(profile.driver,"procedure"));
        QVERIFY(!supportsSourceDesign(profile.driver,"trigger"));
        CatalogNode folder;
        folder.kind="tablespaces";
        folder.database=profile.database;
        TablespaceRequest create;
        create.name="fast";
        create.location="/mnt/gbase data";
        create.maxSize="10G";
        QCOMPARE(tablespaceSql(profile,folder,create),QString("CREATE TABLESPACE `warehouse`.`fast` DATADIR '/mnt/gbase data' MAXSIZE 10G"));
        create.action=TablespaceAction::SetDatabaseDefault;
        create.expectedDefault="sys_tablespace";
        folder.kind="database";
        QCOMPARE(tablespaceSql(profile,folder,create),QString("USE `warehouse`.`fast` AS DEFAULT TABLESPACE"));
    }

    void gbase8aTablespacesStayInTheConnectedDatabase() {
        struct Catalog final : Database {
            QStringList tables() override {return {};}
            QString serverVersion() override {return "9.5.3";}
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql=="SELECT DATABASE()") return mockRows({{"warehouse"}});
                if (sql=="SHOW FULL TABLESPACES") return mockRows({{"sys_tablespace","..","no"},{"fast","/mnt/fast","yes"}});
                QueryResult error;
                error.error="Unexpected fixture SQL";
                return error;
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::GBase8a;
        profile.database="warehouse";
        const auto result=loadTablespaces(db,profile,cancellation());
        QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
        QCOMPARE(result.nodes.size(),2);
        QCOMPARE(result.nodes.back().database,profile.database);
        QVERIFY(!tablespaceActions(profile,result.nodes.back()).contains(TablespaceAction::Drop));
        profile.database="other";
        QVERIFY(!loadTablespaces(db,profile,cancellation()).error.isEmpty());
    }

    void gbaseUsesNativePrimaryKeyAndReportsWritableResults() {
        struct Catalog final : Database {
            bool enforced=true, transactions=true;
            QString vc="vc00001";
            QStringList tables() override { return {"events"}; }
            QString serverVersion() override { return "GBase fixture"; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql=="SELECT DATABASE()") return mockRows({{"warehouse"}});
                if (sql=="SELECT VC()") return mockRows({{vc}});
                if (sql=="SHOW VARIABLES LIKE 'gcluster_transaction_disable'")
                    return mockRows({{"gcluster_transaction_disable",transactions?"OFF":"ON"}});
                auto ddl=QString(R"(CREATE TABLE "events" ("id" bigint NOT NULL, "note" varchar(64), PRIMARY KEY ("id")) ENGINE=EXPRESS)");
                if (sql.startsWith("SHOW FULL CREATE TABLE ")) {
                    if (enforced) ddl.replace(R"(PRIMARY KEY ("id"))",R"(PRIMARY KEY ("id") USING HASH GLOBAL)");
                    return mockRows({{"events",ddl+" DISTRIBUTED BY('id') TID(109) UID(1)"}});
                }
                if (sql.startsWith("SHOW CREATE TABLE ")) return mockRows({{"events",ddl}});
                if (sql.startsWith("SHOW FULL COLUMNS FROM ")) {
                    auto out=mockRows({{"id","bigint","NO",{}, {},{}},{"note","varchar(64)","YES",{},"READY",{}}});
                    out.columns={"Field","Type","Null","Comment","Default","Extra"};
                    return out;
                }
                return {};
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
                if (sql.startsWith("SELECT table_schema,table_name") && args==QVector<QVariant>{"warehouse","events"})
                    return mockRows({{"warehouse","events"}});
                return {};
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::GBase8a;
        profile.database="warehouse";
        CatalogNode node;
        node.kind="table";
        node.database=profile.database;
        node.object="events";
        QVERIFY(supportsDataEditing(profile.driver));
        QCOMPARE(gbaseWritableTableId(db,node,cancellation()),QString("vc00001/1/109"));
        QueryResult rows;
        rows.columns={"id","note"};
        rows.rows={{1,"READY"}};
        const auto source=queryDataSource(db,profile,"SELECT * FROM events",cancellation(),&rows);
        QVERIFY(source && source->editableSnapshot);
        auto before=source->editableSnapshot->table;
        QCOMPARE(before.columns[0].primaryKey,1);
        QCOMPARE(before.columns[1].defaultExpression,QString("'READY'"));
        auto next=before;
        next.columns[0].primaryKey=0;
        QCOMPARE(tableChangeSql(profile,before,next),QStringList{"ALTER TABLE `warehouse`.`events` DROP PRIMARY KEY"});
        next.columns[0].primaryKey=1;
        auto created=next;
        created.exists=false;
        QVERIFY(tableChangeSql(profile,{},created).front().contains("PRIMARY KEY (`id`) USING HASH GLOBAL"));
        db.transactions=false;
        const auto disabled=queryDataSource(db,profile,"SELECT * FROM warehouse.events",cancellation(),&rows);
        QVERIFY(disabled && !disabled->editableSnapshot);
        db.transactions=true;
        db.enforced=false;
        const auto legacy=queryDataSource(db,profile,"SELECT * FROM warehouse.events",cancellation(),&rows);
        QVERIFY(legacy && !legacy->editableSnapshot);
        QCOMPARE(gbaseWritableTableId(db,node,cancellation(),false),QString("vc00001/1/109"));
        db.enforced=true;
        db.vc="vc00002";
        QVERIFY(gbaseWritableTableId(db,node,cancellation())!=before.node.key);
    }

    void gbaseStructureExportsOriginalViewDependencyOrderAndEventPolicy() {
        struct Catalog final : Database {
            QStringList tables() override { return {"events"}; }
            QString serverVersion() override { return "GBase fixture"; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql=="SELECT DATABASE()") return mockRows({{"warehouse"}});
                if (sql=="SELECT VC()") return mockRows({{"vc00001"}});
                if (sql=="SHOW VCS") return mockRows({{"vc00001","primary","Y"}});
                if (sql=="SELECT @@SESSION.sql_mode") return mockRows({{QString("")}});
                if (sql=="SHOW CREATE DATABASE `warehouse`") {
                    auto out=mockRows({{"warehouse","CREATE DATABASE `warehouse`"}});
                    out.columns={"Database","Create Database"};
                    return out;
                }
                if (sql=="SHOW FULL TABLESPACES") return mockRows({{"sys_tablespace",".","yes"}});
                if (sql=="SHOW FULL TABLES FROM `warehouse`") return mockRows({
                    {"a", "VIEW"},{"events","BASE TABLE"},{"z","VIEW"}});
                if (sql.startsWith("SHOW CREATE TABLE ")) {
                    auto out=mockRows({{"events","CREATE TABLE `events` (`id` bigint NOT NULL) ENGINE=EXPRESS"}});
                    out.columns={"Table","Create Table"};
                    return out;
                }
                if (sql.startsWith("SHOW CREATE VIEW ")) {
                    const bool first=sql.endsWith("`a`");
                    auto out=mockRows({{first?"a":"z",
                        first?"CREATE VIEW `a` AS SELECT * FROM `z`":"CREATE VIEW `z` AS SELECT * FROM `events`"}});
                    out.columns={"View","Create View"};
                    return out;
                }
                if (sql.startsWith("SHOW FUNCTION STATUS") || sql.startsWith("SHOW PROCEDURE STATUS")) {
                    QueryResult result;
                    result.columns={"Vc","Db","Name"};
                    return result;
                }
                if (sql=="SHOW EVENTS") {
                    auto out=mockRows({{"warehouse","sweep"}});
                    out.columns={"Db","Name"};
                    return out;
                }
                return {};
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
                if (sql.contains("information_schema.EVENTS") && sql.endsWith("EVENT_VC = ?") &&
                    args==QVector<QVariant>{"warehouse","sweep","primary"})
                    return mockRows({{"sweep","BEGIN SELECT 1; END","Example","RECURRING",{},"1","DAY",{}, {},
                                      "PRESERVE","ENABLED","SYSTEM",QString(""),"ops@%"}});
                return {};
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::GBase8a;
        profile.database="warehouse";
        CatalogNode node;
        node.kind="database";
        node.database=profile.database;
        QBuffer output;
        QVERIFY(output.open(QIODevice::WriteOnly));
        writeGbaseStructure(db,profile,node,output,{cancellation(),{}});
        const auto ddl=QString::fromUtf8(output.data());
        QVERIFY(ddl.contains("CREATE DATABASE `warehouse`"));
        QVERIFY(ddl.indexOf("CREATE VIEW `z`")<ddl.indexOf("CREATE VIEW `a`"));
        QVERIFY(ddl.contains("CREATE DEFINER = `ops`@`%` EVENT `warehouse`.`sweep`"));
        QVERIFY(ddl.contains("DISABLE\nCOMMENT 'Example'\nDO\nBEGIN SELECT 1; END"));
        QVERIFY(ddl.contains("DELIMITER __QUESAIL_GBASE_END__"));
        QVERIFY(supportsDatabaseSqlDump(profile.driver,false,false));
        QVERIFY(!supportsDatabaseSqlDump(profile.driver,false,true));
        QVERIFY(nodeActions("database",true,profile.driver).contains(NodeAction::DumpDatabaseSql));
    }

    void exasolUsesModifyColumnAndNativeSchemaScope() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Exasol;
        TableDefinition before;
        before.node.kind="table";
        before.node.schema="WAREHOUSE";
        before.node.object="EVENTS";
        before.exists=true;
        TableColumn id;
        id.originalName=id.name="ID";
        id.type="DECIMAL(12,0)";
        id.nullable=false;
        before.columns<<id;
        auto after=before;
        after.columns.front().nullable=true;
        QCOMPARE(tableChangeSql(profile,before,after),
            QStringList{"ALTER TABLE \"WAREHOUSE\".\"EVENTS\" MODIFY COLUMN \"ID\" DECIMAL(12,0) NULL"});
        QVERIFY(supportsNamespace(profile.driver,NamespaceKind::Schema));
        auto view=before.node;
        view.kind="view";
        QVERIFY(nodeActions(view,true,profile.driver).contains(NodeAction::RenameObject));
        QCOMPARE(catalogObjectChangeSql(profile,view,CatalogObjectChange::Rename,"RENAMED"),
                 QString("RENAME VIEW \"WAREHOUSE\".\"EVENTS\" TO \"WAREHOUSE\".\"RENAMED\""));
    }

    void exasolEditsOnlyLocalTablesWithAnEnabledPrimaryKey() {
        struct Catalog final : Database {
            bool primaryEnabled=true;
            QStringList tables() override { return {"EVENTS"}; }
            QString serverVersion() override { return "Exasol fixture"; }
            QueryResult execute(const QString&,QueryLimits,const Cancellation&) override { return {}; }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
                if (args!=QVector<QVariant>{"WH","EVENTS"}) return {};
                if (sql.startsWith("SELECT t.table_object_id") && sql.contains("pk.constraint_enabled"))
                    return primaryEnabled?mockRows({{531}}):QueryResult{};
                if (sql.startsWith("SELECT table_schema,table_name")) return mockRows({{"WH","EVENTS"}});
                return {};
            }
            QueryResult jdbcMetadata(JdbcMetadata request,const QString& schema,const QString& object,
                                     QueryLimits,const Cancellation&) override {
                QueryResult result;
                if (schema!="WH" || object!="EVENTS") return result;
                if (request==JdbcMetadata::Columns) {
                    result.columns={"TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","TYPE_NAME","DATA_TYPE","COLUMN_SIZE",
                                    "DECIMAL_DIGITS","NULLABLE","COLUMN_DEF"};
                    result.rows={{schema,object,"ID","DECIMAL",3,18,0,0,{}},
                                 {schema,object,"STATUS","VARCHAR",12,100,0,1,"'NEW'"}};
                } else if (request==JdbcMetadata::PrimaryKeys) {
                    result.columns={"TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","KEY_SEQ","PK_NAME"};
                    result.rows={{schema,object,"ID",1,"EVENTS_PK"}};
                }
                return result;
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Exasol;
        QueryResult rows;
        rows.columns={"ID","STATUS"};
        rows.rows={{1,"READY"}};
        auto source=queryDataSource(db,profile,"SELECT * FROM wh.events WHERE ID=1",cancellation(),&rows);
        QVERIFY(source && source->editableSnapshot);
        const auto node=source->editableSnapshot->table.node;
        QCOMPARE(node.key,QString("531"));
        QVERIFY(node.tableProperties.value("exasolWritable").toBool());
        QVERIFY(supportsTableAction(profile.driver,TableAction::GenerateData));
        QVERIFY(nodeActions("table",true,profile.driver).contains(NodeAction::GenerateTableData));
        TableTask task;
        task.node=node;
        task.action=TableAction::Optimize;
        QCOMPARE(tableTaskSql(profile,task),QString("REORGANIZE TABLE \"WH\".\"EVENTS\""));
        task.action=TableAction::GrantPrivileges;
        task.grantee="APP_USER";
        task.privileges={"SELECT","ALTER"};
        QCOMPARE(tableTaskSql(profile,task),
                 QString("GRANT SELECT, ALTER ON \"WH\".\"EVENTS\" TO \"APP_USER\""));
        db.primaryEnabled=false;
        source=queryDataSource(db,profile,"SELECT * FROM wh.events",cancellation(),&rows);
        QVERIFY(source && !source->editableSnapshot);
    }

    void exasolFunctionsKeepDeclarationBlocksAndQuotedNames() {
        struct Catalog final : Database {
            const QString definition="CREATE OR REPLACE FUNCTION \"WH\".SCORE(raw_value DECIMAL(12, 2)) "
                "RETURN DECIMAL(12, 2) IS res DECIMAL(12, 2);\n"
                "BEGIN\n IF raw_value IS NULL THEN res := 0; ELSE res := raw_value; END IF;\n"
                " RETURN res;\nEND SCORE;\n/";
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "Exasol fixture"; }
            QueryResult execute(const QString&,QueryLimits,const Cancellation&) override { return {}; }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
                if (sql.startsWith("SELECT function_name") && args==QVector<QVariant>{"WH"})
                    return mockRows({{"SCORE",41,"scores"}});
                if (sql.startsWith("SELECT function_object_id") && args==QVector<QVariant>{"WH","SCORE"})
                    return mockRows({{41,definition,"OWNER","scores"}});
                return {};
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Exasol;
        CatalogNode folder;
        folder.kind="functions";
        folder.schema="WH";
        const auto nodes=loadCatalog(db,profile,folder,cancellation());
        QVERIFY2(nodes.error.isEmpty(),qPrintable(nodes.error));
        QCOMPARE(nodes.nodes.size(),1);
        auto node=nodes.nodes.front();
        QVERIFY(nodeActions(node,true,profile.driver).contains(NodeAction::EditSource));
        const auto source=readSourceDefinition(db,profile,node,cancellation());
        QCOMPARE(source.parameters.size(),2);
        QCOMPARE(source.parameters[0].detail,QString("IN DECIMAL(12, 2)"));
        QCOMPARE(sourceCallSql(profile,source),QString("SELECT \"WH\".\"SCORE\"(CAST(NULL AS DECIMAL(12, 2)));"));
        node.key="42";
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,profile,node,cancellation()),std::runtime_error);
        node.object="new score";
        const auto rewritten=rewriteSourceTarget(source.sql,profile,node);
        QVERIFY(rewritten.contains("\"WH\".\"new score\"(") && rewritten.contains("END \"new score\";"));
        const auto script=(rewritten+"\nSELECT 6\n/\n2;").toStdString();
        const auto spans=sql::splitStatements(script,sql::Dialect::Exasol);
        QCOMPARE(spans.size(),std::size_t(2));
        QVERIFY(spans.front().compound && !spans.back().compound);
    }

    void exasolSchemaExportRestoresForeignKeysAfterBaseTables() {
        struct Catalog final : Database {
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "Exasol fixture"; }
            QueryResult execute(const QString&,QueryLimits,const Cancellation&) override { return {}; }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>&,QueryLimits,const Cancellation&) override {
                if (sql.startsWith("SELECT schema_is_virtual")) return mockRows({{false,"Schema note"}});
                if (sql.startsWith("SELECT table_name,table_comment")) return mockRows({{"CHILD",{}},{"PARENT","Parent note"}});
                if (sql.startsWith("SELECT column_table")) return mockRows({
                    {"CHILD","PARENT_ID","DECIMAL(18,0)",{}, {},false,{},true,0},
                    {"PARENT","ID","DECIMAL(18,0)",{},"ID note",false,0,false,0}
                });
                if (sql.startsWith("SELECT c.constraint_table")) return mockRows({
                    {"CHILD","FOREIGN KEY","FK_PARENT","PARENT_ID","WH","PARENT","ID",true},
                    {"PARENT","PRIMARY KEY","PK_PARENT","ID",{},{},{},true}
                });
                if (sql.startsWith("SELECT view_name")) return mockRows({
                    {"A", "CREATE VIEW \"WH\".\"A\" AS SELECT * FROM \"WH\".\"Z\"","WH",{}},
                    {"Z", "CREATE VIEW \"WH\".\"Z\" AS SELECT * FROM \"WH\".\"PARENT\"","WH",{}}
                });
                if (sql.startsWith("SELECT object_type")) return mockRows({{"VIEW","A","VIEW","Z"}});
                return {};
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Exasol;
        CatalogNode node;
        node.kind="schema";
        node.schema="WH";
        QBuffer output;
        QVERIFY(output.open(QIODevice::WriteOnly));
        writeExasolStructure(db,profile,node,output,{cancellation(),{}});
        const auto ddl=QString::fromUtf8(output.data());
        QVERIFY(ddl.startsWith("CREATE SCHEMA \"WH\";\n\nOPEN SCHEMA \"WH\";"));
        QVERIFY(ddl.contains("IDENTITY NOT NULL"));
        QVERIFY(ddl.contains("DISTRIBUTE BY \"PARENT_ID\""));
        QVERIFY(ddl.contains("COMMENT ON COLUMN \"WH\".\"PARENT\".\"ID\" IS 'ID note'"));
        const auto key=ddl.indexOf("ALTER TABLE \"WH\".\"CHILD\" ADD CONSTRAINT \"FK_PARENT\"");
        QVERIFY(key>ddl.indexOf("CREATE TABLE \"WH\".\"PARENT\""));
        QVERIFY(ddl.indexOf("CREATE VIEW \"WH\".\"A\"")>ddl.indexOf("CREATE VIEW \"WH\".\"Z\""));
        QVERIFY(supportsDatabaseSqlDump(profile.driver,true,false));
    }

    void exasolAccountSqlSeparatesSystemAndObjectPrivileges() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Exasol;
        profile.user="SYS";
        QCOMPARE(accountEngine(profile.driver),AccountEngine::Exasol);
        ServerAccountChange change;
        change.principal.name="APP";
        change.password="fixture-value";
        auto preview=previewServerAccountChange(profile,change);
        QVERIFY(preview.startsWith("CREATE USER \"APP\" IDENTIFIED BY "));
        QVERIFY(!preview.contains(change.password));
        change.action=AccountAction::Grant;
        change.scope=AccountScope::Server;
        change.privilege="CREATE SESSION";
        change.option=true;
        QCOMPARE(previewServerAccountChange(profile,change),QString("GRANT CREATE SESSION TO \"APP\" WITH ADMIN OPTION"));
        change.scope=AccountScope::Schema;
        change.privilege="USAGE";
        change.schema="WH";
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(profile,change),std::runtime_error);
        change.option=false;
        QCOMPARE(previewServerAccountChange(profile,change),QString("GRANT USAGE ON \"WH\" TO \"APP\""));
        change.action=AccountAction::Rename;
        change.extra="APP2";
        QCOMPARE(previewServerAccountChange(profile,change),QString("RENAME USER \"APP\" TO \"APP2\""));
    }

    void teradataUsesDatabaseScopeAndNativeStructureCopy() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Teradata;
        TableTask task;
        task.action=TableAction::CopyStructure;
        task.node.kind="table";
        task.node.database="warehouse";
        task.node.object="events";
        task.targetName="copy_events";
        QCOMPARE(tableTaskSql(profile,task),QString("CREATE TABLE \"warehouse\".\"copy_events\" AS \"warehouse\".\"events\" WITH NO DATA"));
        QCOMPARE(previewSql(profile,task.node),QString("SELECT TOP 100 * FROM \"warehouse\".\"events\""));
        QCOMPARE(analyticalJdbcDefinitionSql(profile,task.node),QString("SHOW TABLE \"warehouse\".\"events\""));
    }

    void teradataRoutesDatabaseAndTableActions() {
        using A=NodeAction;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Teradata;
        CatalogNode database;
        database.kind="database";
        database.database="warehouse";
        QVERIFY(supportsDatabaseSqlDump(profile.driver,false));
        QVERIFY(!supportsDatabaseSqlDump(profile.driver,true));
        QVERIFY(nodeActions(database,true,profile.driver).contains(A::DumpDatabaseSql));
        QVERIFY(nodeActions(database,true,profile.driver).contains(A::NewDatabase));
        QVERIFY(nodeActions(database,true,profile.driver).contains(A::DropCascade));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"warehouse",true),
            QString("DELETE DATABASE \"warehouse\" ALL;\nDROP DATABASE \"warehouse\";"));
        database.database="DBC";
        QVERIFY(!nodeActions(database,true,profile.driver).contains(A::DropCascade));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"DBC",true),std::runtime_error);
        QVERIFY(nodeActions("table",true,profile.driver).contains(A::GenerateTableData));
        QVERIFY(nodeActions("table",true,DatabaseKind::Vertica).contains(A::GenerateTableData));
        QVERIFY(nodeActions("indexes",true,profile.driver).contains(A::NewTableChild));
        QVERIFY(nodeActions("trigger",true,profile.driver).contains(A::EditSource));
        QVERIFY(nodeActions("procedure",true,profile.driver).contains(A::CallSource));
        QVERIFY(nodeActions("procedure",true,profile.driver).contains(A::CompileObject));
        QVERIFY(nodeActions("trigger",true,profile.driver).contains(A::DisableTrigger));
        auto procedure=database;
        procedure.kind="procedure";
        procedure.database="warehouse";
        procedure.name=procedure.object="recount";
        QCOMPARE(catalogObjectChangeSql(profile,procedure,CatalogObjectChange::Compile),
                 QString("ALTER PROCEDURE \"warehouse\".\"recount\" LANGUAGE SQL COMPILE WITH SPL, WARNING"));
        procedure.kind="trigger";
        QCOMPARE(catalogObjectChangeSql(profile,procedure,CatalogObjectChange::DisableTrigger),
                 QString("ALTER TRIGGER \"warehouse\".\"recount\" DISABLED"));
    }

    void teradataDesignAndEditableResultsUseNativeCatalog() {
        struct Catalog final : Database {
            bool nativePrimaryKey=true;
            QStringList tables() override { return {"events"}; }
            QString serverVersion() override { return "Teradata fixture"; }
            QueryResult execute(const QString& sql,QueryLimits limits,const Cancellation& cancel) override {
                return executeBound(sql,{},limits,cancel);
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
                const QVector<QVariant> table{"warehouse","events"};
                if (sql.startsWith("SELECT DatabaseName,TableName,CreateTimeStamp") && args==table)
                    return mockRows({{"warehouse","events","2026-01-01 01:01:01","2026-01-01 01:01:02",
                        nativePrimaryKey?QVariant(1):QVariant{}}});
                if (sql.startsWith("SELECT DatabaseName,TableName FROM") && args==table)
                    return mockRows({{"warehouse","events"}});
                if (sql.startsWith("SELECT IndexNumber,IndexType") && args==table)
                    return mockRows({{1,"P","primary_layout","id","Y"},{4,"S","event_score","score","N"}});
                if (sql=="SHOW TABLE \"warehouse\".\"events\"")
                    return mockRows({{"CREATE MULTISET TABLE warehouse.events (id INTEGER NOT NULL, score INTEGER,\n"
                        "CONSTRAINT valid_score CHECK (score >= 0), CONSTRAINT event_parent FOREIGN KEY (id) "
                        "REFERENCES WITH NO CHECK OPTION warehouse.source (id)) UNIQUE PRIMARY INDEX (id);"}});
                return {};
            }
            QueryResult jdbcMetadata(JdbcMetadata request,const QString& schema,const QString& object,
                                     QueryLimits,const Cancellation&) override {
                QueryResult result;
                if (schema!="warehouse" || object!="events") return result;
                if (request==JdbcMetadata::Columns) {
                    result.columns={"TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","TYPE_NAME","DATA_TYPE","COLUMN_SIZE",
                                    "DECIMAL_DIGITS","NULLABLE","COLUMN_DEF"};
                    result.rows={{schema,object,"id","INTEGER",4,10,0,0,{}},
                                 {schema,object,"score","INTEGER",4,10,0,1,"0"}};
                } else if (request==JdbcMetadata::PrimaryKeys) {
                    result.columns={"TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","KEY_SEQ","PK_NAME"};
                    result.rows={{schema,object,"id",1,"events_pk"}};
                }
                return result;
            }
        } fixture;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Teradata;
        CatalogNode node;
        node.kind="table";
        node.database="warehouse";
        node.object="events";
        const auto before=readTableDefinition(fixture,profile,node,cancellation());
        QVERIFY(before.node.tableProperties.value("teradataWritable").toBool());
        QCOMPARE(before.objects.size(),4);
        QCOMPARE(before.objects[0].expression,QString("score >= 0"));
        QCOMPARE(before.objects[1].referenceColumns,QStringList{"id"});
        QVERIFY(!before.objects[1].enabled);
        auto desired=before;
        desired.objects[0].expression="score >= 1";
        desired.objects[3].expression="id, score";
        const auto changes=tableChangeSql(profile,before,desired);
        QVERIFY(changes.contains("ALTER TABLE \"warehouse\".\"events\" MODIFY CONSTRAINT \"valid_score\" CHECK (score >= 1)"));
        QVERIFY(changes.contains("DROP INDEX \"event_score\" ON \"warehouse\".\"events\""));
        QVERIFY(changes.contains("CREATE INDEX \"event_score\" (\"id\", \"score\") ON \"warehouse\".\"events\""));

        QueryResult rows;
        rows.columns={"id","score"};
        rows.rows={{1,7}};
        const auto sql=QString("SELECT * FROM warehouse.events WHERE id=1");
        auto source=queryDataSource(fixture,profile,sql,cancellation(),&rows);
        QVERIFY(source && source->editableSnapshot);
        QCOMPARE(source->editableSnapshot->table.node.key,before.node.key);
        rows.truncated=true;
        source=queryDataSource(fixture,profile,sql,cancellation(),&rows);
        QVERIFY(source && !source->editableSnapshot);
        rows.truncated=false;
        fixture.nativePrimaryKey=false;
        source=queryDataSource(fixture,profile,sql,cancellation(),&rows);
        QVERIFY(source && !source->editableSnapshot);
    }

    void teradataRoutineCatalogAndCompoundScript() {
        struct Catalog final : Database {
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "Teradata fixture"; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql=="SHOW SPECIFIC FUNCTION \"warehouse\".\"net_amount2\"")
                    return mockRows({{"REPLACE FUNCTION \"warehouse\".net_amount(x INTEGER, y DECIMAL(12,2)) "
                        "RETURNS DECIMAL(12,2) SPECIFIC net_amount2 LANGUAGE SQL CONTAINS SQL RETURN x - y;"}});
                if (sql=="SHOW PROCEDURE \"warehouse\".\"summarize\"")
                    return mockRows({{"REPLACE PROCEDURE warehouse.summarize(IN x INTEGER, OUT y INTEGER)\n"
                        "BEGIN\n  IF x > 0 THEN\n    SET y = CASE WHEN x > 1 THEN x ELSE 1 END;\n"
                        "  ELSE\n    SET y = 0;\n  END IF;\nEND;"}});
                if (sql=="SHOW TRIGGER \"warehouse\".\"record_change\"")
                    return mockRows({{"CREATE TRIGGER warehouse.record_change AFTER INSERT ON warehouse.events "
                        "REFERENCING NEW TABLE AS inserted FOR EACH STATEMENT "
                        "BEGIN ATOMIC (INSERT INTO warehouse.audit SELECT * FROM inserted;); END;"}});
                return {};
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
                if (args==QVector<QVariant>{"warehouse"} && sql.contains("FROM DBC.FunctionsVX"))
                    return mockRows({{"net_amount","net_amount2",2,"SQLUDF","F"}});
                return {};
            }
        } fixture;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Teradata;
        CatalogNode scope;
        scope.kind="functions";
        scope.database="warehouse";
        const auto catalog=loadCatalog(fixture,profile,scope,cancellation());
        QVERIFY2(catalog.error.isEmpty(),qPrintable(catalog.error));
        QCOMPARE(catalog.nodes.size(),1);
        const auto function=readSourceDefinition(fixture,profile,catalog.nodes.front(),cancellation());
        QCOMPARE(function.parameters.value(1).detail,QString("IN DECIMAL(12,2)"));
        QCOMPARE(sourceDropSql(profile,function.node),QString("DROP SPECIFIC FUNCTION \"warehouse\".\"net_amount2\""));
        QCOMPARE(sourceCallSql(profile,function),
            QString("SELECT \"warehouse\".\"net_amount\"(CAST(NULL AS INTEGER), CAST(NULL AS DECIMAL(12,2)));"));

        scope.kind="procedure";
        scope.object=scope.name="summarize";
        const auto procedure=readSourceDefinition(fixture,profile,scope,cancellation());
        QCOMPARE(procedure.parameters.value(1).detail,QString("OUT INTEGER"));
        const QHash<int,JdbcRoutineArgument> values{{0,{JdbcRoutineArgumentMode::Value,"9"}}};
        const auto call=jdbcRoutineCall(profile.driver,procedure,values);
        QCOMPARE(call.sql,QString("CALL \"warehouse\".\"summarize\"(?, ?)"));
        QVERIFY(call.parameters.value(0).input && !call.parameters.value(0).output);
        QVERIFY(!call.parameters.value(1).input && call.parameters.value(1).output);

        scope.kind="trigger";
        scope.object=scope.name="record_change";
        const auto trigger=readSourceDefinition(fixture,profile,scope,cancellation());
        QCOMPARE(trigger.node.key,QString("events"));
        const auto script=(function.sql+"\n"+procedure.sql+"\n"+trigger.sql+
            "\nCREATE MACRO warehouse.checks AS (SELECT 1; SELECT 2;);\nSELECT 3;").toStdString();
        const auto spans=sql::splitStatements(script,sql::Dialect::Teradata);
        QCOMPARE(spans.size(),std::size_t(5));
        QVERIFY(spans[0].compound && spans[1].compound && spans[2].compound && spans[3].compound);
        QVERIFY(!spans[4].compound);
    }

    void teradataStructureOrdersTablesAndViews() {
        struct Catalog final : Database {
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "Teradata fixture"; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql.startsWith("SHOW TABLE")) return mockRows({{"CREATE TABLE "+sql.mid(11)+" (id INTEGER);"}});
                const auto base=QString("CREATE VIEW \"warehouse\".\"z_parent\" AS SELECT id FROM \"warehouse\".\"z_source\";");
                const auto child=QString("CREATE VIEW \"warehouse\".\"a_child\" AS SELECT id FROM \"warehouse\".\"z_parent\";");
                if (sql.startsWith("SHOW VIEW")) return mockRows({{sql.endsWith("a_child\"")?child:base}});
                if (sql.startsWith("SHOW QUALIFIED SELECT * FROM ")) {
                    auto result=mockRows({{base}});
                    if (sql.endsWith("a_child\"")) result.moreResults<<mockRows({{child}});
                    return result;
                }
                return {};
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>&,QueryLimits,const Cancellation&) override {
                if (sql.contains("FROM DBC.DatabasesVX")) return mockRows({{"D","owner",1024,2048,0}});
                if (sql.startsWith("SELECT TableName,TableKind")) return mockRows({{"a_ref","T"},{"z_source","T"},{"a_child","V"},{"z_parent","V"}});
                if (sql.contains("FROM DBC.All_RI_ParentsVX")) return mockRows({{"a_ref","z_source"}});
                return {};
            }
        } fixture;
        CatalogNode node;
        node.kind="database";
        node.database="warehouse";
        QBuffer file;
        QVERIFY(file.open(QIODevice::WriteOnly));
        writeTeradataStructure(fixture,node,file,{cancellation(),{}});
        const auto sql=QString::fromUtf8(file.data());
        QVERIFY(sql.startsWith("CREATE DATABASE \"warehouse\" FROM \"owner\" AS PERMANENT = 1024 BYTES"));
        QVERIFY(sql.indexOf("\"warehouse\".\"z_source\"") < sql.indexOf("\"warehouse\".\"a_ref\""));
        QVERIFY(sql.indexOf("\"warehouse\".\"z_parent\"") < sql.indexOf("\"warehouse\".\"a_child\""));
    }

    void teradataAccountsUseCapacityAndSeparateRoleGrants() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Teradata;
        profile.user="admin";
        QCOMPARE(accountEngine(profile.driver),AccountEngine::Teradata);
        ServerAccountChange change;
        change.principal.name="analyst";
        change.password="secret-for-test";
        change.permanentSpaceMiB=64;
        auto preview=previewServerAccountChange(profile,change);
        QVERIFY(preview.startsWith("CREATE USER \"analyst\" AS PERMANENT = 67108864 BYTES, PASSWORD = \""));
        QVERIFY(!preview.contains(change.password));
        change.action=AccountAction::Grant;
        change.scope=AccountScope::Membership;
        change.object="reporting";
        change.option=true;
        QCOMPARE(previewServerAccountChange(profile,change),QString("GRANT \"reporting\" TO \"analyst\" WITH ADMIN OPTION"));
        change.scope=AccountScope::Relation;
        change.schema="warehouse";
        change.object="events";
        change.privilege="SELECT";
        QCOMPARE(previewServerAccountChange(profile,change),
                 QString("GRANT SELECT ON \"warehouse\".\"events\" TO \"analyst\" WITH GRANT OPTION"));
        change.principal.kind=PrincipalKind::Role;
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(profile,change),std::runtime_error);
    }

    void verticaUsesNativeDefinitionAndTableAlter() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Vertica;
        TableDefinition before;
        before.node.kind="table";
        before.node.schema="warehouse";
        before.node.object="event_log";
        QCOMPARE(analyticalJdbcDefinitionSql(profile,before.node),
            QString("SELECT EXPORT_TABLES('', '\"warehouse\".\"event_log\"')"));
        TableColumn id;
        id.name=id.originalName="id";
        id.type="INT";
        before.columns<<id;
        before.exists=true;
        auto after=before;
        after.columns.front().type="BIGINT";
        const auto changes=tableChangeSql(profile,before,after);
        QCOMPARE(changes,QStringList{"ALTER TABLE \"warehouse\".\"event_log\" ALTER COLUMN \"id\" SET DATA TYPE BIGINT"});
        QVERIFY(supportsDataBrowsing(profile.driver));
    }

    void verticaQueryEditingRequiresAnEnabledPrimaryKeyAndCompleteResult() {
        struct Catalog final : Database {
            bool writable=true;
            QStringList tables() override { return {"event_log"}; }
            QString serverVersion() override { return "fixture Vertica 25"; }
            QueryResult execute(const QString& sql,QueryLimits limits,const Cancellation& cancel) override {
                return executeBound(sql,{},limits,cancel);
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
                if (sql=="SELECT CURRENT_DATABASE()") return mockRows({{"analytics"}});
                if (sql.startsWith("SELECT table_schema,table_name") &&
                    args==QVector<QVariant>{"Warehouse","EVENT_LOG"})
                    return mockRows({{"Warehouse","event_log"}});
                if (sql.startsWith("SELECT t.table_id") && sql.contains("pk.is_enabled") &&
                    args==QVector<QVariant>{"Warehouse","event_log"})
                    return writable ? mockRows({{705}}) : QueryResult{};
                return {};
            }
            QueryResult jdbcMetadata(JdbcMetadata request,const QString& schema,const QString& object,
                                     QueryLimits,const Cancellation&) override {
                QueryResult result;
                if (schema!="Warehouse" || object!="event_log") return result;
                if (request==JdbcMetadata::Columns) {
                    result.columns={"TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","TYPE_NAME","DATA_TYPE","COLUMN_SIZE",
                                    "DECIMAL_DIGITS","NULLABLE","COLUMN_DEF"};
                    result.rows={{schema,object,"id","INT",4,19,0,0,{}},
                                 {schema,object,"message","VARCHAR",12,100,0,1,"'new'"}};
                } else if (request==JdbcMetadata::PrimaryKeys) {
                    result.columns={"TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","KEY_SEQ","PK_NAME"};
                    result.rows={{schema,object,"id",1,"events_pk"}};
                }
                return result;
            }
        } database;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Vertica;
        profile.database="analytics";
        QueryResult rows;
        rows.columns={"id","message"};
        rows.rows={{5,"ready"}};
        const auto sql=QString("SELECT * FROM \"Warehouse\".EVENT_LOG WHERE id=5");
        auto match=queryDataSource(database,profile,sql,cancellation(),&rows);
        QVERIFY(match && match->editableSnapshot);
        QCOMPARE(match->editableSnapshot->table.node.key,QString("analytics/705"));
        QVERIFY(supportsDataEditing(profile.driver));
        QVERIFY(supportsTableAction(profile.driver,TableAction::GenerateData));
        rows.truncated=true;
        match=queryDataSource(database,profile,sql,cancellation(),&rows);
        QVERIFY(match && !match->editableSnapshot);
        rows.truncated=false;
        database.writable=false;
        match=queryDataSource(database,profile,sql,cancellation(),&rows);
        QVERIFY(match && !match->editableSnapshot);
    }

    void verticaNativeRoutinesKeepTheirOverloadAndBody() {
        struct Catalog final : Database {
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "fixture Vertica 25"; }
            QueryResult execute(const QString& sql,QueryLimits limits,const Cancellation& cancel) override {
                return executeBound(sql,{},limits,cancel);
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,const Cancellation&) override {
                if (sql.startsWith("SELECT procedure_name,procedure_arguments") &&
                    args==QVector<QVariant>{"analytics"})
                    return mockRows({{"normalize","INOUT amount int","owner","PL/vSQL","INVOKER"},
                                     {"normalize","text_value varchar","owner","PL/vSQL","INVOKER"}});
                if (sql.startsWith("SELECT owner,language,security") &&
                    args==QVector<QVariant>{"analytics","normalize","INOUT amount int"})
                    return mockRows({{"owner","PL/vSQL","INVOKER"}});
                if (sql=="SELECT EXPORT_OBJECTS('', ?)" && args==QVector<QVariant>{"\"analytics\".\"normalize\"(int)"})
                    return mockRows({{"CREATE PROCEDURE analytics.normalize(amount int) LANGUAGE 'PL/vSQL' "
                                     "SECURITY INVOKER AS 'BEGIN RAISE NOTICE ''x = %'', amount; END;'; "
                                     "SELECT MARK_DESIGN_KSAFE(0);"}});
                if (sql.startsWith("SELECT function_return_type,function_definition") &&
                    args==QVector<QVariant>{"analytics","multiply","x Integer, factor Numeric(10, 2)"})
                    return mockRows({{"Numeric(10,2)","RETURN x * factor"}});
                QueryResult error;
                error.error="Unexpected Vertica fixture SQL.";
                return error;
            }
        } database;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Vertica;
        CatalogNode folder;
        folder.kind="procedures";
        folder.schema="analytics";
        const auto entries=loadCatalog(database,profile,folder,cancellation());
        QVERIFY2(entries.error.isEmpty(),qPrintable(entries.error));
        QCOMPARE(entries.nodes.size(),2);
        QVERIFY(entries.nodes[0].key!=entries.nodes[1].key);
        const auto routine=readSourceDefinition(database,profile,entries.nodes.front(),cancellation());
        QCOMPARE(routine.parameters.front().detail,QString("INOUT int"));
        QVERIFY(routine.sql.contains("INOUT \"amount\" int"));
        QVERIFY(!routine.sql.contains("MARK_DESIGN_KSAFE"));
        QCOMPARE(sourceDropSql(profile,routine.node),QString("DROP PROCEDURE \"analytics\".\"normalize\"(int)"));
        QCOMPARE(sourceCallSql(profile,routine),QString("CALL \"analytics\".\"normalize\"(CAST(NULL AS int));"));
        auto function=folder;
        function.kind="function";
        function.object=function.name="multiply";
        function.key="(x Integer, factor Numeric(10, 2))";
        const auto macro=readSourceDefinition(database,profile,function,cancellation());
        QVERIFY(macro.sql.contains("RETURN x * factor;"));
        const auto script=macro.sql.toStdString()+"\n"+sourceTemplate(profile,routine.node).toStdString()+"\nSELECT 1;";
        const auto spans=sql::splitStatements(script,sql::Dialect::Vertica);
        QCOMPARE(spans.size(),std::size_t(3));
        QVERIFY(spans[0].compound && spans[1].compound && !spans[2].compound);
    }

    void verticaAccountsUseNativeStatementsAndHidePasswords() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Vertica;
        profile.user="admin";
        QCOMPARE(accountEngine(profile.driver),AccountEngine::Vertica);
        ServerAccountChange change;
        change.principal.name="analyst";
        change.password="fixture-secret";
        const auto preview=previewServerAccountChange(profile,change);
        QVERIFY(preview.startsWith("CREATE USER \"analyst\" IDENTIFIED BY "));
        QVERIFY(!preview.contains(change.password));
        change.action=AccountAction::Grant;
        change.scope=AccountScope::Schema;
        change.schema="analytics";
        change.privilege="USAGE";
        change.option=true;
        QCOMPARE(previewServerAccountChange(profile,change),
                 QString("GRANT USAGE ON SCHEMA \"analytics\" TO \"analyst\" WITH GRANT OPTION"));
        change.action=AccountAction::Disable;
        QCOMPARE(previewServerAccountChange(profile,change),QString("ALTER USER \"analyst\" ACCOUNT LOCK"));
        change.principal.name="dbadmin";
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(profile,change),std::runtime_error);
    }

    void selectDbUsesOlapSqlAndNativeVault() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::SelectDb;
        TableDefinition table;
        table.node.kind="table";
        table.node.database="warehouse";
        table.node.object="events";
        table.tablespace="lake";
        TableColumn field;
        field.name="id";
        field.type="BIGINT";
        field.primaryKey=1;
        field.nullable=false;
        table.columns<<field;
        const auto sql=tableChangeSql(profile,{},table);
        QCOMPARE(sql.size(),1);
        QVERIFY(sql.front().startsWith("CREATE TABLE `warehouse`.`events`"));
        QVERIFY(sql.front().endsWith("PROPERTIES (\"storage_vault_name\" = 'lake')"));
        QVERIFY(nodeActions("table",true,profile.driver).contains(NodeAction::AlterTable));
        QVERIFY(nodeActions("database",true,profile.driver).contains(NodeAction::DumpDatabaseSql));
    }

    void starRocksPhysicalKeyAndForeignKeyProperty() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::StarRocks;
        TableDefinition table;
        table.node.kind="table";
        table.node.database="warehouse";
        table.node.object="events";
        TableColumn id;
        id.name="id";
        id.type="BIGINT";
        id.primaryKey=1;
        id.nullable=false;
        table.columns<<id;
        TableObject key;
        key.kind=TableObjectKind::ForeignKey;
        key.name="fk_parent";
        key.columns={"id"};
        key.referenceTable="parent";
        key.referenceColumns={"id"};
        table.objects<<key;
        const auto statements=tableChangeSql(profile,{},table);
        QCOMPARE(statements.size(),1);
        QVERIFY(statements.front().contains("PRIMARY KEY (`id`)"));
        QVERIFY(statements.front().contains("'(id) REFERENCES default_catalog.warehouse.parent(id)'"));
        table.node.kind="materializedView";
        QCOMPARE(materializedViewRefreshSql(profile,table.node),QString("REFRESH MATERIALIZED VIEW `warehouse`.`events`"));
    }

    void dorisNativeTableAndDeclaredForeignKey() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Doris;
        TableDefinition table;
        table.node.kind="table";
        table.node.database="reporting";
        table.node.object="events";
        TableColumn id;
        id.name="id";
        id.type="BIGINT";
        id.primaryKey=1;
        id.nullable=false;
        table.columns<<id;
        TableObject key;
        key.kind=TableObjectKind::ForeignKey;
        key.name="fk_parent";
        key.columns={"id"};
        key.referenceTable="parent";
        key.referenceColumns={"id"};
        table.objects<<key;
        const auto statements=tableChangeSql(profile,{},table);
        QCOMPARE(statements.size(),2);
        QVERIFY(statements.front().contains("UNIQUE KEY (`id`)"));
        QCOMPARE(statements.back(),QString("ALTER TABLE `reporting`.`events` ADD CONSTRAINT `fk_parent` "
            "FOREIGN KEY (`id`) REFERENCES `reporting`.`parent` (`id`)"));
        table.objects.front().onDelete="CASCADE";
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,{},table),std::exception);
    }

    void databendTableDesignerUsesFuseAndInvertedIndex() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Databend;
        profile.database="warehouse";
        TableDefinition table;
        table.node.kind="table";
        table.node.database="books";
        table.node.object="titles";
        TableColumn column;
        column.name="body";
        column.type="STRING";
        column.nullable=false;
        table.columns<<column;
        TableObject index;
        index.name="body_idx";
        index.expression="body";
        table.objects<<index;
        const auto sql=tableChangeSql(profile,{},table);
        QCOMPARE(sql.size(),2);
        QVERIFY(sql.front().startsWith("CREATE TABLE `books`.`titles`"));
        QVERIFY(sql.front().contains("`body` STRING NOT NULL"));
        QVERIFY(sql.front().endsWith("ENGINE=FUSE"));
        QCOMPARE(sql.back(),QString("CREATE INVERTED INDEX `body_idx` ON `books`.`titles`(`body`)"));
        QVERIFY(nodeActions("table",false,profile.driver).contains(NodeAction::AlterTable));
        QVERIFY(statementTemplate(profile,table,StatementTemplate::Delete).contains("WHERE FALSE;"));
        table.node.kind="materializedView";
        QCOMPARE(materializedViewRefreshSql(profile,table.node),QString("REFRESH MATERIALIZED VIEW `books`.`titles`"));
    }

    void databendUsesTypedInsertAndHidesAccountPassword() {
        QueryResult data;
        data.columns={"id","payload","title"};
        data.columnTypes={"UInt64","Binary","String"};
        data.rows={{"18446744073709551615","04ff","The Author's Book"}};
        const auto sql=exportInsertRows(data,DatabaseKind::Databend,"books","titles",cancellation());
        QCOMPARE(sql,QByteArray("INSERT INTO `books`.`titles` (`id`, `payload`, `title`) VALUES "
            "(CAST('18446744073709551615' AS BIGINT UNSIGNED), UNHEX('04ff'), 'The Author''s Book');\n"));
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Databend;
        ServerAccountChange user;
        user.principal.name="reader";
        user.password="fixture-secret";
        const auto preview=previewServerAccountChange(profile,user);
        QVERIFY(preview.startsWith("CREATE USER 'reader'@'%' IDENTIFIED BY"));
        QVERIFY(!preview.contains(user.password));
        user.action=AccountAction::Grant;
        user.scope=AccountScope::Membership;
        user.object="reporting";
        QCOMPARE(previewServerAccountChange(profile,user),QString("GRANT ROLE 'reporting' TO 'reader'@'%'"));
    }

    void duckDbCachedQueryUsesExactCatalogIdentity() {
        DuckDbQueryCatalog database;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::DuckDb;
        const auto cancel=cancellation();
        QueryResult result;
        result.columns={"id","payload"};
        result.columnTypes={"HUGEINT","BLOB"};
        result.rows={{"170141183460469231731687303715884105727",QByteArray::fromHex("00ff")}};
        const auto mapped=queryDataSource(database,profile,"SELECT * FROM audit.main.items",cancel,&result);
        QVERIFY(mapped && mapped->editableSnapshot);
        QCOMPARE(mapped->database,QString("audit"));
        QCOMPARE(mapped->schema,QString("main"));
        QCOMPARE(mapped->editableSnapshot->table.columns[0].primaryKey,1);
        QVERIFY(!mapped->editableSnapshot->table.node.tableProperties.value("queryEditIdentity").toString().isEmpty());
        result.columnTypes[1].clear();
        const auto custom=queryDataSource(database,profile,"SELECT * FROM audit.main.items",cancel,&result);
        QVERIFY(custom && !custom->editableSnapshot);
        result.columnTypes[1]="BLOB";
        database.changedIdentity=true;
        const auto changed=queryDataSource(database,profile,"SELECT * FROM audit.main.items",cancel,&result);
        QVERIFY(changed && !changed->editableSnapshot);
        database.shadowed=true;
        QVERIFY(!queryDataSource(database,profile,"SELECT * FROM items",cancel,&result));
        QVERIFY(!queryDataSource(database,profile,"SELECT * FROM another.main.items",cancel,&result));
    }

    void duckDbCachedInsertPreservesWideIntegerBlobAndText() {
        QueryResult result;
        result.columns={"id","payload","note"};
        result.columnTypes={"HUGEINT","BLOB","VARCHAR"};
        result.rows={{"170141183460469231731687303715884105727",QByteArray::fromHex("00ff"),QString::fromUtf8("a\0b",3)}};
        QCOMPARE(exportInsertRows(result,DatabaseKind::DuckDb,"main","items",cancellation()),
            QByteArray("INSERT INTO \"main\".\"items\" (\"id\", \"payload\", \"note\") VALUES "
                "(CAST('170141183460469231731687303715884105727' AS HUGEINT), from_hex('00ff'), decode(from_hex('610062')));\n"));
        result.columnTypes[0].clear();
        QVERIFY_EXCEPTION_THROWN(exportInsertRows(result,DatabaseKind::DuckDb,"main","items",cancellation()),std::runtime_error);
    }

    void clickHouseTableDesignProtectsKeysAndGeneratesNativeDdl() {
        const auto kind=DatabaseKind::ClickHouse;
        ConnectionProfile profile;
        profile.driver=kind;
        TableDefinition draft;
        draft.node.kind="table";
        draft.node.database="sales";
        draft.node.object="events";
        TableColumn key;
        key.name="id";
        key.type="UInt64";
        key.primaryKey=1;
        key.nullable=false;
        TableColumn item;
        item.name="label";
        item.type="String";
        TableObject index;
        index.name="label_idx";
        index.expression="`label`";
        index.method="set(100)";
        index.predicate="4";
        TableObject check;
        check.kind=TableObjectKind::Check;
        check.name="id_positive";
        check.expression="`id` > 0";
        draft.columns={key,item};
        draft.objects={index,check};
        const auto create=tableChangeSql(profile,{},draft).front();
        QVERIFY(create.contains("CREATE TABLE `sales`.`events`"));
        QVERIFY(create.contains("INDEX `label_idx` (`label`) TYPE set(100) GRANULARITY 4"));
        QVERIFY(create.contains("CONSTRAINT `id_positive` CHECK (`id` > 0)"));
        QVERIFY(create.endsWith("ENGINE = MergeTree ORDER BY (`id`)"));
        auto live=draft;
        live.exists=true;
        live.engine="MergeTree";
        live.columns[0].protectedReason="storage key";
        for (auto& field:live.columns) field.originalName=field.name;
        for (auto& object:live.objects) object.originalName=object.name;
        auto updated=live;
        updated.objects[0].predicate="16";
        updated.columns[1].defaultExpression="'new'";
        const auto alter=tableChangeSql(profile,live,updated).front();
        QVERIFY(alter.startsWith("ALTER TABLE `sales`.`events` DROP INDEX `label_idx`"));
        QVERIFY(alter.contains("MODIFY COLUMN `label` Nullable(String) DEFAULT ('new')"));
        QVERIFY(alter.contains("ADD INDEX `label_idx` (`label`) TYPE set(100) GRANULARITY 16"));
        updated.columns[0].type="Int64";
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,live,updated),std::runtime_error);
        QVERIFY(statementTemplate(profile,live,StatementTemplate::Update).contains(" UPDATE `label` = `label` WHERE 0"));
        QVERIFY(statementTemplate(profile,live,StatementTemplate::Delete).contains(" DELETE WHERE 0"));
        QVERIFY(nodeActions("table",false,kind).contains(NodeAction::AlterTable));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"sales",true),QString("DROP DATABASE `sales` SYNC;"));
    }

    void clickHouseCachedInsertPreservesNativeScalarValues() {
        QueryResult data;
        data.columns={"id","label","empty"};
        data.columnTypes={"UInt64","String","Nullable(String)"};
        data.rows={{QVariant::fromValue(std::numeric_limits<qulonglong>::max()),QByteArray::fromHex("00ff"),QVariant{}}};
        const auto sql=exportInsertRows(data,DatabaseKind::ClickHouse,"sales","events",cancellation());
        QCOMPARE(sql,QByteArray("INSERT INTO `sales`.`events` (`id`, `label`, `empty`) SELECT "
            "CAST('18446744073709551615' AS UInt64), CAST(unhex('00ff') AS String), CAST(NULL AS Nullable(String));\n"));
        data.columnTypes[1]="AggregateFunction(sum, UInt64)";
        QVERIFY_EXCEPTION_THROWN(exportInsertRows(data,DatabaseKind::ClickHouse,"sales","events",cancellation()),std::runtime_error);
    }

    void dynamoTableAndQueryPreserveNativeValuesAndCursors() {
        const auto metadata=QJsonDocument::fromJson(R"json({"TableName":"Orders","TableId":"id-orders","TableArn":"arn:aws:dynamodb:eu-west-1:123456789012:table/Orders","KeySchema":[{"AttributeName":"customer","KeyType":"HASH"},{"AttributeName":"order","KeyType":"RANGE"}],"AttributeDefinitions":[{"AttributeName":"customer","AttributeType":"S"},{"AttributeName":"order","AttributeType":"N"}]})json").object();
        const auto table=dynamoTable("Orders",metadata);
        QCOMPARE(table.identity,QString("id-orders"));
        const auto item=QJsonDocument::fromJson(R"json({"customer":{"S":"Acme"},"order":{"N":"12345678901234567890123456789012345678"},"paid":{"BOOL":true},"notes":{"M":{"missing":{"NULL":true}}}})json").object();
        const auto key=dynamoKey(table,item,false);
        QCOMPARE(key.size(),2);
        QCOMPARE(dynamoDocument(item).value("order").toString(),QString("12345678901234567890123456789012345678"));
        QCOMPARE(dynamoDocument(item).value("paid"),QJsonValue(true));
        const auto scan=dynamoRequest({{"operation","scan"},{"table","Orders"},{"cursor",key}},20,true,table);
        QCOMPARE(scan.action,QByteArray("Scan"));
        QCOMPARE(scan.body.value("Limit").toInt(),20);
        QCOMPARE(scan.body.value("ExclusiveStartKey").toObject(),key);
        const auto query=dynamoRequest({{"operation","query"},{"table","Orders"},{"condition","#p = :pk"},
            {"names",QJsonObject{{"#p","customer"}}},{"values",QJsonObject{{":pk",key.value("customer")}}},
            {"ascending",false}},100,true,table);
        QCOMPARE(query.action,QByteArray("Query"));
        QCOMPARE(query.body.value("KeyConditionExpression").toString(),QString("#p = :pk"));
        QCOMPARE(query.body.value("ScanIndexForward"),QJsonValue(false));
        const auto partiql=dynamoRequest({{"operation","partiql"},{"statement","SELECT * FROM \"Orders\" WHERE customer = ?"},
            {"parameters",QJsonArray{key.value("customer")}},{"next","token"}},100,true);
        QCOMPARE(partiql.action,QByteArray("ExecuteStatement"));
        QCOMPARE(partiql.body.value("NextToken").toString(),QString("token"));
        QVERIFY_EXCEPTION_THROWN(dynamoRequest({{"operation","partiql"},{"statement","SELECT * FROM Orders; DELETE FROM Orders"}},100,true),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(dynamoRequest({{"operation","getItem"},{"table","Orders"},{"key",QJsonObject{{"customer",key.value("customer")}}}},10,true,table),std::runtime_error);
    }

    void dynamoWritesRequireExactTableAndPatchOnlyChangedAttributes() {
        DynamoTable table;
        table.name="Orders";
        table.identity="id-orders";
        table.arn="arn:aws:dynamodb:eu-west-1:123456789012:table/Orders";
        table.keys={{"order","S"}};
        const auto key=QJsonObject{{"order",QJsonObject{{"S","1"}}}};
        QJsonObject before=key;
        before["amount"]=QJsonObject{{"N","1.25"}};
        before["note"]=QJsonObject{{"S","old"}};
        auto after=before;
        after["amount"]=QJsonObject{{"N","1.50"}};
        after.remove("note");
        QJsonObject command{{"operation","updateItem"},{"table","Orders"},{"tableId","id-orders"},
                            {"key",key},{"item",after},{"original",before}};
        const auto update=dynamoRequest(command,10,false,table);
        QCOMPARE(update.action,QByteArray("UpdateItem"));
        QVERIFY(update.body.value("ConditionExpression").toString().contains("attribute_exists(#key)"));
        QVERIFY(update.body.value("UpdateExpression").toString().contains("SET "));
        QVERIFY(update.body.value("UpdateExpression").toString().contains("REMOVE "));
        QVERIFY(!update.body.contains("Item"));
        QCOMPARE(update.body.value("ExpressionAttributeValues").toObject().size(),3);
        QVERIFY_EXCEPTION_THROWN(dynamoRequest(command,10,true,table),std::runtime_error);
        command["tableId"]="replaced";
        QVERIFY_EXCEPTION_THROWN(dynamoRequest(command,10,false,table),std::runtime_error);
        command["tableId"]=table.identity;
        command["operation"]="deleteItem";
        QVERIFY_EXCEPTION_THROWN(dynamoRequest(command,10,false,table),std::runtime_error);
        command["confirm"]=table.name;
        QCOMPARE(dynamoRequest(command,10,false,table).action,QByteArray("DeleteItem"));
        command["operation"]="insertItem";
        QCOMPARE(dynamoRequest(command,10,false,table).body.value("ConditionExpression").toString(),
            QString("attribute_not_exists(#key)"));
        command["operation"]="deleteTable";
        const auto drop=dynamoRequest(command,10,false,table);
        QCOMPARE(drop.body.value("TableName").toString(),table.arn);
        const auto create=dynamoRequest({{"operation","createTable"},{"table","NewOrders"},
            {"partition",QJsonObject{{"name","customer"},{"type","S"}}}},100,false);
        QCOMPARE(create.action,QByteArray("CreateTable"));
        QCOMPARE(create.body.value("BillingMode").toString(),QString("PAY_PER_REQUEST"));
        QVERIFY(nodeActions(QString("dynamoTable"),true,DatabaseKind::DynamoDb).contains(NodeAction::DynamoManageTable));
    }

    void accessFileCatalogAndDialectStayInTheCurrentFile() {
        AccessFileCatalog database;
        const auto cancel=cancellation();
        CatalogNode root;
        root.kind="connection";
        QCOMPARE(loadAccessCatalog(database,root,cancel).nodes.size(),2);
        root.kind="tables";
        const auto tables=loadAccessCatalog(database,root,cancel);
        QCOMPARE(tables.nodes.size(),1);
        const auto node=tables.nodes.front();
        QVERIFY(accessLocalTable(node));
        const auto original=readAccessTable(database,node,cancel,true);
        QCOMPARE(original.primaryKeyName,QString("PrimaryKey"));
        QCOMPARE(original.columns[1].defaultExpression,QString("'draft'"));
        QCOMPARE(original.objects.size(),2);
        QVERIFY(original.rawSql.contains("CREATE TABLE [Order Items]"));
        QVERIFY(original.rawSql.contains("[Display Name] TEXT(80) DEFAULT 'draft'"));
        QVERIFY(original.rawSql.contains("CREATE INDEX [by_amount] ON [Order Items] ([Amount] DESC)"));
        auto draft=original;
        TableColumn column;
        column.name="Project Name";
        column.type="TEXT(40)";
        draft.columns<<column;
        QCOMPARE(accessTableChanges(original,draft),
            QStringList({"ALTER TABLE [Order Items] ADD COLUMN [Project Name] TEXT(40)"}));
        draft.columns.removeFirst();
        QVERIFY_EXCEPTION_THROWN(accessTableChanges(original,draft),std::runtime_error);
        root.kind="views";
        const auto saved=loadAccessCatalog(database,root,cancel);
        QCOMPARE(saved.nodes.size(),1);
        QCOMPARE(accessSavedQuery(database,saved.nodes.front(),cancel),
            QString("SELECT * FROM [Order Items] WHERE [Amount] > 0;"));
        auto stale=saved.nodes.front();
        stale.key="703";
        QVERIFY_EXCEPTION_THROWN(accessSavedQuery(database,stale,cancel),std::runtime_error);
        QVERIFY(accessReadOnlyStatement("TRANSFORM COUNT(*) SELECT [Name] FROM [Items] GROUP BY [Name] PIVOT [Area];"));
        QVERIFY(!accessReadOnlyStatement("SELECT * INTO [To] FROM [From]"));
        QVERIFY(!accessReadOnlyStatement("SELECT 1; DELETE FROM [From]"));
        QVERIFY_EXCEPTION_THROWN(accessIdentifier("invalid]name"),std::runtime_error);
        QCOMPARE(accessValueSql(QString("2026-12-06 16:15:25"),"TIMESTAMP"),
            QString("#12/06/2026 16:15:25#"));
        QCOMPARE(accessValueSql(QString("999999999.9900"),"DECIMAL(19,4)"),QString("999999999.9900"));
        QueryResult exportRows;
        exportRows.columns={"Display Name","Amount","Captured At"};
        exportRows.columnTypes={"VARCHAR(80)","DECIMAL(19,4)","TIMESTAMP"};
        exportRows.rows={{"O'Reilly","123.4500","2026-12-06 16:15:25"}};
        const auto script=exportInsertRows(exportRows,DatabaseKind::Access,{},"Order Items",cancel);
        QVERIFY(script.contains("VALUES ('O''Reilly', 123.4500, #12/06/2026 16:15:25#)"));
    }

    void accessDataPageAndWriteRejectStaleSnapshots() {
        AccessFileCatalog database;
        const auto cancel=cancellation();
        CatalogNode node;
        node.kind="table";
        node.name=node.object="Order Items";
        const auto table=readAccessTable(database,node,cancel,false);
        DataPageRequest request;
        request.node=node;
        request.offset=31;
        request.pageSize=50;
        request.filters={{"Display Name",DataFilter::Contains,"100%"}};
        request.order={{"Amount",true}};
        QVector<QVariant> parameters;
        const auto sql=accessDataPageSql(table,request,parameters);
        QVERIFY(sql.contains("InStr(1, CStr([Display Name]), ?, 1) > 0"));
        QVERIFY(sql.contains("ORDER BY [Amount] DESC, [ID] ASC"));
        QVERIFY(sql.endsWith("OFFSET 31 ROWS FETCH NEXT 51 ROWS ONLY"));
        QCOMPARE(parameters,QVector<QVariant>({"100%"}));
        DataRowChange change;
        change.state=DataRowState::Modified;
        change.original={7,"Original","12.3400"};
        change.values={7,"Updated","12.3400"};
        change.touched={1};
        auto success=writeAccessRows(database,table,{change},cancel);
        QVERIFY2(success.error.isEmpty(),qPrintable(success.error));
        QCOMPARE(success.updated,1);
        QCOMPARE(database.calls.last(),QString("COMMIT"));
        database.rejectUpdate=true;
        const auto rollback=writeAccessRows(database,table,{change},cancel);
        QVERIFY(rollback.rolledBack);
        QCOMPARE(rollback.updated,0);
        QCOMPARE(database.calls.last(),QString("ROLLBACK"));
        database.calls.clear();
        database.title="Newly edited";
        QVERIFY(!writeAccessRows(database,table,{change},cancel).error.isEmpty());
        QCOMPARE(database.calls.size(),3);
        QCOMPARE(database.calls.last(),QString("ROLLBACK"));
        database.calls.clear();
        database.fileIdentity="different-file-key";
        QVERIFY(!writeAccessRows(database,table,{change},cancel).error.isEmpty());
        QCOMPARE(database.calls,QStringList({"BEGIN","ROLLBACK"}));
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Access;
        QueryResult cache;
        cache.columns={"ID","Display Name","Amount"};
        cache.rows={{7,"Original","12.3400"}};
        const auto mapped=queryDataSource(database,profile,"SELECT * FROM [Order Items]",cancel,&cache);
        QVERIFY(mapped && mapped->editableSnapshot);
        database.linked=true;
        const auto linked=queryDataSource(database,profile,"SELECT * FROM [Order Items]",cancel,&cache);
        QVERIFY(linked && !linked->editableSnapshot);
    }

    void hanaTableChangesUseNativeAlterAndPreserveValues() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::SapHana;
        TableDefinition table;
        table.node.kind="table";
        table.node.schema="Inventory";
        table.node.object="Orders";
        table.engine="ROW";
        table.columns={TableColumn{.name="ID",.type="INTEGER",.nullable=false,.primaryKey=1}};
        const auto create=tableChangeSql(profile,{},table);
        QVERIFY(create.front().startsWith("CREATE ROW TABLE \"Inventory\".\"Orders\""));
        table.exists=true;
        table.columns[0].originalName="ID";
        auto edited=table;
        edited.columns<<TableColumn{.name="Amount",.type="DECIMAL(15,2)",.defaultExpression="1.25"};
        QCOMPARE(tableChangeSql(profile,table,edited),
            QStringList{"ALTER TABLE \"Inventory\".\"Orders\" ADD (\"Amount\" DECIMAL(15,2) DEFAULT 1.25 NULL)"});
        QCOMPARE(hanaValueSql(QString("9007199254740993.01"),"DECIMAL"),QString("9007199254740993.01"));
        QCOMPARE(hanaValueSql(QByteArray::fromHex("00ff"),"VARBINARY"),QString("HEXTOBIN('00ff')"));
        QVERIFY(supportsDataEditing(profile.driver));
        QVERIFY(supportsSourceDesign(profile.driver,"view"));
    }

    void nebulaGraphDesignUsesNativeStatements() {
        QCOMPARE(nebulaSpaceDdl(NebulaSpaceAction::Create,"warehouse",{},15,3,32),
                 QString("CREATE SPACE `warehouse` (partition_num=15, replica_factor=3, vid_type=FIXED_STRING(32))"));
        QCOMPARE(nebulaSpaceDdl(NebulaSpaceAction::CloneSchema,"warehouse_copy","warehouse",0,0,0),
                 QString("CREATE SPACE `warehouse_copy` AS `warehouse`"));
        QCOMPARE(nebulaSchemaDdl(NebulaSchemaAction::AddProperty,true,"ships","quantity","int64",false),
                 QString("ALTER EDGE `ships` ADD (`quantity` INT64 NOT NULL)"));
        QCOMPARE(nebulaSchemaDdl(NebulaSchemaAction::DropProperty,false,"order","price",{},true),
                 QString("ALTER TAG `order` DROP (`price`)"));
        QVERIFY_EXCEPTION_THROWN(nebulaSchemaDdl(NebulaSchemaAction::Create,false,"order","price","INT64); DROP SPACE warehouse",true),std::runtime_error);
    }

    void neo4jDatabaseAndSchemaCommandsKeepScope() {
        using Action=Neo4jSchemaAction;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Neo4j;
        NamespaceDraft draft;
        draft.name="orders-test";
        QCOMPARE(namespaceSql(profile,draft),QString("CREATE DATABASE `orders-test` WAIT 30 SECONDS"));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,draft.name,true),
                 QString("DROP DATABASE `orders-test` CASCADE ALIASES DESTROY DATA WAIT 30 SECONDS"));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"system",false),std::runtime_error);
        QCOMPARE(neo4jSchemaDdl(Action::Unique,true,"PAID","order_total",{"order","total"}),
                 QString("CREATE CONSTRAINT `order_total` FOR ()-[item:`PAID`]-() REQUIRE (item.`order`, item.`total`) IS UNIQUE"));
        QVERIFY_EXCEPTION_THROWN(neo4jSchemaDdl(Action::RangeIndex,false,"Order","name",{"a","a"}),std::runtime_error);
        QueryResult cache;
        cache.columns={"amount","label"};
        cache.columnTypes={"INTEGER","STRING"};
        cache.rows={{10,""},{20,"filled"},{30,QVariant{}}};
        QCOMPARE(filterCachedResult(cache,profile.driver,"amount > 5 AND label = ''",cancellation()),QVector<int>{0});
    }

    void spannerNativeDdlScopeAndBoundTypes() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Spanner;
        profile.database="projects/example/instances/instance/databases/database";
        TableDefinition table;
        table.node.kind="table";
        table.node.database=profile.database;
        table.node.schema="inventory";
        table.node.object="orders";
        TableColumn id;
        id.name="id";
        id.type="INT64";
        id.primaryKey=1;
        id.nullable=false;
        TableColumn amount;
        amount.name="amount";
        amount.type="NUMERIC";
        amount.defaultExpression="1";
        table.columns={id,amount};
        TableObject check;
        check.kind=TableObjectKind::Check;
        check.name="positive_amount";
        check.expression="amount > 0";
        table.objects<<check;
        const auto create=spannerTableChanges(profile,{},table);
        QCOMPARE(create.size(),1);
        QCOMPARE(create.front(),QString("CREATE TABLE `inventory`.`orders` (\n    `id` INT64 NOT NULL,\n    "
                                         "`amount` NUMERIC DEFAULT (1),\n    CONSTRAINT `positive_amount` CHECK (amount > 0)\n)"
                                         " PRIMARY KEY (`id`)"));
        table.exists=true;
        table.columns[0].originalName=id.name;
        table.columns[1].originalName=amount.name;
        auto edited=table;
        edited.columns[1].defaultExpression="2";
        QCOMPARE(spannerTableChanges(profile,table,edited),
                 QStringList{"ALTER TABLE `inventory`.`orders` ALTER COLUMN `amount` SET DEFAULT (2)"});
        edited.columns[0].primaryKey=0;
        QVERIFY_EXCEPTION_THROWN(spannerTableChanges(profile,table,edited),std::runtime_error);
        NamespaceDraft draft;
        draft.kind=NamespaceKind::Schema;
        draft.name="inventory";
        QCOMPARE(namespaceSql(profile,draft),QString("CREATE SCHEMA `inventory`;"));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Schema,"inventory",true),std::runtime_error);
        QVector<QVariant> values;
        QCOMPARE(bindDataColumn(values,"123456789012345.123",profile.driver,table.columns.back()),QString("CAST(? AS NUMERIC)"));
        QCOMPARE(values.front().toString(),QString("123456789012345.123"));
        QVERIFY(supportsDataEditing(profile.driver));
        auto view=table.node;
        view.kind="view";
        QCOMPARE(sourceTemplate(profile,view),QString("CREATE VIEW `inventory`.`orders` SQL SECURITY INVOKER AS\nSELECT 1 AS value;"));
        auto actions=nodeActions("table",true,profile.driver);
        QVERIFY(actions.contains(NodeAction::AlterTable));
        QVERIFY(actions.contains(NodeAction::TablePermissions));
    }

    void customJdbcCachedSqlUsesReportedProduct() {
        QueryResult result;
        result.columns={"identifier","enabled","amount","payload","label"};
        result.columnTypes={"int8","bool","numeric","bytea","text"};
        result.rows={{"9007199254740995","t","12345678901234567890.000000123",QByteArray::fromHex("0001ff"),"O'Reilly\\a"}};
        result.jdbcProduct="PostgreSQL";
        for (const auto driver:{DatabaseKind::CustomJdbc,DatabaseKind::JdbcX}) {
            QCOMPARE(cachedSqlDialect(driver,result),DatabaseKind::PostgreSQL);
            QCOMPARE(exportResult(result,ResultExportFormat::Sql,driver,"a\"b"),
                QByteArray("-- Quesail: cached result only; binary values preserved.\n"
                    "INSERT INTO \"a\"\"b\" (\"identifier\", \"enabled\", \"amount\", \"payload\", \"label\") "
                    "VALUES (9007199254740995, TRUE, 12345678901234567890.000000123, decode('0001ff','hex'), E'O''Reilly\\\\a');\n"));
        }
        result.jdbcProduct="H2";
        result.columnTypes={"BIGINT","BOOLEAN","DECIMAL","VARBINARY","VARCHAR"};
        result.rows[0][1]="TRUE";
        QVERIFY(exportResult(result,ResultExportFormat::Sql,DatabaseKind::CustomJdbc,"T").contains(
            "VALUES (9007199254740995, TRUE, 12345678901234567890.000000123, X'0001ff', 'O''Reilly\\a')"));
        result.jdbcProduct="Microsoft SQL Server";
        result.columnTypes[1]="BIT";
        QVERIFY(exportResult(result,ResultExportFormat::Sql,DatabaseKind::JdbcX,"T").contains(
            "VALUES (9007199254740995, 1, 12345678901234567890.000000123, 0x0001ff, N'O''Reilly\\a')"));
        result.cellTruncated=true;
        QVERIFY_EXCEPTION_THROWN(exportResult(result,ResultExportFormat::Sql,DatabaseKind::JdbcX,"T"),std::runtime_error);
        result.cellTruncated=false;
        result.jdbcProduct="Unidentified Gateway";
        QCOMPARE(cachedSqlDialect(DatabaseKind::JdbcX,result),DatabaseKind::Unknown);
        QVERIFY_EXCEPTION_THROWN(exportResult(result,ResultExportFormat::Sql,DatabaseKind::JdbcX,"T"),std::runtime_error);
        QVERIFY(exportResult(result,ResultExportFormat::Json,DatabaseKind::JdbcX).contains("base64"));
    }

    void interSystemsRelationIdentityAndScopedSql() {
        class InterSystemsCatalog final : public Database {
        public:
            bool sharded=false;
            bool view=false;
            QString version="5";
            bool userPrimary=false;
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "IRIS 2026.1"; }
            QueryResult execute(const QString&,QueryLimits,const Cancellation&) override {
                throw std::runtime_error("Expected bound catalog SQL");
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits limits,
                                     const Cancellation&) override {
                if (sql.contains("FROM INFORMATION_SCHEMA.TABLES") &&
                    args==QVector<QVariant>{"Inventory","Part"} && sql.contains("IS_SHARDED"))
                    return mockRows({{"Inventory","Part",view?"VIEW":"BASE TABLE","Inventory.Part",
                                      view?"NO":"YES","Stock","owner",sharded?"YES":"NO"}});
                if (sql.contains("FROM %Dictionary.CompiledClass") && args==QVector<QVariant>{"Inventory.Part"})
                    return mockRows({{"Inventory.Part","1",version,true,false,view?"view":"persistent","Stock"}});
                if (sql.contains("FROM INFORMATION_SCHEMA.KEY_COLUMN_USAGE")) {
                    if (userPrimary) return mockRows({{"pk_part","Amount",1}});
                    return mockRows({{"RowID","ID",1}});
                }
                if (sql.contains("FROM %Dictionary.CompiledProperty"))
                    return mockRows({{"Amount","Amount",false,false,false,false,"",QVariant{},false,false}});
                if (sql.contains("FROM INFORMATION_SCHEMA.VIEWS") && limits.maxCellBytes==1048576)
                    return mockRows({{"(vAmount) SELECT Amount FROM Inventory.Source WHERE Amount>0","LOCAL","YES"}});
                throw std::runtime_error("Unexpected InterSystems catalog SQL");
            }
            QueryResult jdbcMetadata(JdbcMetadata kind,const QString& schema,const QString& object,QueryLimits,
                                     const Cancellation&) override {
                if (schema!="Inventory" || object!="Part")
                    throw std::runtime_error("Unexpected JDBC catalog scope");
                if (kind==JdbcMetadata::PrimaryKeys) {
                    auto out=mockRows({{"Inventory","Part","ID",1,"RowID"}});
                    out.columns={"TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","KEY_SEQ","PK_NAME"};
                    return out;
                }
                if (kind!=JdbcMetadata::Columns) throw std::runtime_error("Unexpected JDBC catalog request");
                auto out=mockRows({
                    {"Inventory","Unrelated","other","INTEGER",4,0,1},
                    {"Inventory","Part","ID","INTEGER",4,0,0},
                    {"Inventory","Part","Amount","INTEGER",4,0,1}});
                out.columns={"TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","TYPE_NAME","DATA_TYPE","COLUMN_SIZE","NULLABLE"};
                return out;
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Iris;
        profile.database="Stock";
        CatalogNode node;
        node.kind="table";
        node.schema="Inventory";
        node.object="Part";
        const auto cancel=cancellation();
        auto table=readInterSystemsTable(db,profile,node,cancel,false);
        QCOMPARE(table.node.key,QString("Inventory.Part|1|5"));
        QVERIFY(table.node.tableProperties.value("interSystemsWritable").toBool());
        QCOMPARE(table.columns.size(),1);
        QVERIFY(table.primaryKeyName.isEmpty());
        QVERIFY(primaryKeyColumns(table).isEmpty());
        db.userPrimary=true;
        const auto withPrimary=readInterSystemsTable(db,profile,node,cancel,false);
        QCOMPARE(withPrimary.primaryKeyName,QString("pk_part"));
        QCOMPARE(withPrimary.columns.front().primaryKey,1);
        db.userPrimary=false;
        QCOMPARE(statementTemplate(profile,table,StatementTemplate::Select),
                 QString("SELECT TOP 100 * FROM \"Inventory\".\"Part\";\n"));
        QCOMPARE(interSystemsPageSql({"\"Amount\"" }," FROM \"Inventory\".\"Part\"",{"%ID ASC"},20,11,"ndg_row"),
                 QString("SELECT \"Amount\", \"ndg_row\" FROM (SELECT TOP 31 \"Amount\", %ID AS \"ndg_row\""
                         " FROM \"Inventory\".\"Part\" ORDER BY %ID ASC) ndg_page WHERE %VID > 20 ORDER BY %VID"));
        QVERIFY_EXCEPTION_THROWN(interSystemsPageSql({"a"}," FROM T",{"a"},std::numeric_limits<qint64>::max(),1),
                                 std::runtime_error);
        db.sharded=true;
        QVERIFY(!readInterSystemsTable(db,profile,node,cancel,false).node.tableProperties.value("interSystemsWritable").toBool());
        db.version="6";
        QVERIFY_EXCEPTION_THROWN(readInterSystemsTable(db,profile,table.node,cancel,false),std::runtime_error);
        auto draft=table;
        draft.columns[0].name="Count";
        draft.columns[0].defaultExpression="2";
        QCOMPARE(interSystemsTableChanges(profile,table,draft),
                 (QStringList{"ALTER TABLE \"Inventory\".\"Part\" ALTER COLUMN \"Amount\" SET DEFAULT (2)",
                              "ALTER TABLE \"Inventory\".\"Part\" ALTER COLUMN \"Amount\" RENAME \"Count\""}));
        draft.columns[0].originalName="Count";
        auto foreign=TableObject{};
        foreign.kind=TableObjectKind::ForeignKey;
        foreign.name="part_stock";
        foreign.columns={"Count"};
        foreign.referenceSchema="Inventory";
        foreign.referenceTable="Stock";
        foreign.referenceColumns={"Amount"};
        draft.objects << foreign;
        QVERIFY(interSystemsTableChanges(profile,{},draft).value(0).contains(
            "FOREIGN KEY (\"Count\") REFERENCES \"Inventory\".\"Stock\" (\"Amount\")"));
        draft.objects[0].referenceDatabase="Other";
        QVERIFY_EXCEPTION_THROWN(interSystemsTableChanges(profile,{},draft),std::runtime_error);
        QCOMPARE(interSystemsNamespaceSql(profile.driver,NamespaceKind::Database,"Stock",false),
                 QString("CREATE DATABASE \"Stock\";"));
        QVERIFY_EXCEPTION_THROWN(interSystemsNamespaceSql(profile.driver,NamespaceKind::Database,"USER",true),
                                 std::runtime_error);
        QVERIFY(interSystemsSupportsSchemaDdl("IRIS 2026.1"));
        QVERIFY(!interSystemsSupportsSchemaDdl("IRIS 2022.2.0"));
        auto cache=profile;
        cache.driver=DatabaseKind::Cache;
        TableTask maintenance;
        maintenance.node=node;
        maintenance.action=TableAction::Check;
        QVERIFY(supportsTableAction(cache.driver,maintenance.action));
        QCOMPARE(tableTaskSql(cache,maintenance),QString("-- 通过 InterSystems 原生索引校验接口检查 \"Inventory\".\"Part\""));
        maintenance.action=TableAction::Analyze;
        QVERIFY(supportsTableAction(cache.driver,maintenance.action));
        QVERIFY(tableTaskSql(cache,maintenance).contains("Caché TuneTable"));
        QCOMPARE(tableTaskSql(profile,maintenance),QString("TUNE TABLE \"Inventory\".\"Part\""));
        cache.readOnly=true;
        QVERIFY_EXCEPTION_THROWN(tableTaskSql(cache,maintenance),std::runtime_error);
        maintenance.action=TableAction::Check;
        QVERIFY(!tableTaskSql(cache,maintenance).isEmpty());
        maintenance.node.object="*";
        QVERIFY_EXCEPTION_THROWN(tableTaskSql(cache,maintenance),std::runtime_error);
        db.view=true;
        node.kind="view";
        const auto view=readInterSystemsView(db,profile,node,cancel);
        QCOMPARE(view.sql,QString("CREATE VIEW \"Inventory\".\"Part\" (vAmount) AS\n"
                                 "SELECT Amount FROM Inventory.Source WHERE Amount>0 WITH LOCAL CHECK OPTION;"));
        QVERIFY(supportsObjectCascade(profile.driver,"view"));
    }

    void materializeWritesOnlyUniqueOriginalRowsAndSkipsSourceBackedTables() {
        class MaterializeCatalog final : public Database {
        public:
            bool synchronized=false;
            int affectedRows=1;
            QString statement;
            QVector<QVariant> arguments;
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "v26.0.0"; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql.startsWith("SELECT o.id,o.create_sql") && sql.contains("d.name='dev'"))
                    return mockRows({{"u14",synchronized ?
                        "CREATE TABLE \"dev\".\"sales\".\"orders\" FROM SOURCE sales.source_orders" :
                        "CREATE TABLE \"dev\".\"sales\".\"orders\" (id bigint NOT NULL, note text)"}});
                if (sql.startsWith("SELECT c.name,c.type,c.nullable"))
                    return mockRows({{"id","bigint",false,QVariant{},1,QVariant{}},
                                     {"note","text",true,QVariant{},2,"note comment"}});
                if (sql.startsWith("SELECT comment FROM mz_internal.mz_comments")) return {};
                throw std::runtime_error("Unexpected Materialize catalog SQL");
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& values,QueryLimits,const Cancellation&) override {
                statement=sql;
                arguments=values;
                QueryResult result;
                result.affectedRows=affectedRows;
                return result;
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Materialize;
        profile.database="dev";
        CatalogNode node;
        node.kind="table";
        node.schema="sales";
        node.object=node.name="orders";
        const auto cancel=cancellation();
        const auto table=readMaterializeTable(db,profile,node,cancel,false);
        QCOMPARE(table.node.key,QString("u14"));
        QCOMPARE(table.columns.at(1).comment,QString("note comment"));
        QVERIFY(canEditMaterializeRows(profile,table));
        DataRowChange change;
        change.original={1,"old"};
        change.values={1,"new"};
        change.touched={1};
        change.state=DataRowState::Modified;
        const auto committed=writeMaterializeRows(db,profile,table,{change},cancel);
        QVERIFY2(committed.error.isEmpty(),qPrintable(committed.error));
        QCOMPARE(committed.updated,1);
        QVERIFY(db.statement.startsWith(R"(UPDATE "dev"."sales"."orders" SET "note"=$1)"));
        QVERIFY(db.statement.contains(R"((SELECT count(*) FROM "dev"."sales"."orders" WHERE "id" IS NOT DISTINCT FROM $2 AND "note" IS NOT DISTINCT FROM $3)=1)"));
        QCOMPARE(db.arguments,(QVector<QVariant>{"new",1,"old"}));
        db.affectedRows=0;
        QVERIFY(!writeMaterializeRows(db,profile,table,{change},cancel).error.isEmpty());
        db.synchronized=true;
        const auto synced=readMaterializeTable(db,profile,node,cancel,false);
        QVERIFY(!canWriteMaterializeTable(profile,synced));
        QVERIFY_EXCEPTION_THROWN(materializeCopyTableSql(synced.node,synced.rawSql,synced.node),std::runtime_error);
        QVERIFY(nodeActions("schema",true,profile.driver).contains(NodeAction::SearchDatabase));
        QVERIFY(nodeActions("materializedView",true,profile.driver).contains(NodeAction::EditSource));
        auto view=table.node;
        view.key.clear();
        view.kind="materializedView";
        QCOMPARE(materializeReplacementSql(view,
            "CREATE MATERIALIZED VIEW dev.sales.orders IN CLUSTER prod AS SELECT 1 AS id","staging"),
            QString(R"(CREATE REPLACEMENT MATERIALIZED VIEW "dev"."sales"."staging" FOR "dev"."sales"."orders" IN CLUSTER prod AS SELECT 1 AS id)"));
        QVERIFY_EXCEPTION_THROWN(materializeReplacementSql(view,
            "CREATE MATERIALIZED VIEW other.sales.orders AS SELECT 1","staging"),std::runtime_error);
        QCOMPARE( dropNamespaceSql(profile,NamespaceKind::Database,"dev"),QString(R"(DROP DATABASE "dev" RESTRICT;)"));
    }

    void risingWaveUsesCatalogIdentityAndSingleStatementWrites() {
        class RisingCatalog final : public Database {
        public:
            QString statement;
            QVector<QVariant> parameters;
            bool appendOnly=false;
            bool implicitFlush=false;
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "RisingWave 3.0.0"; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql=="SET RW_IMPLICIT_FLUSH = true") {
                    implicitFlush=true;
                    return {};
                }
                if (sql.startsWith("SELECT r.id::text,r.definition,"))
                    return mockRows({{"37","CREATE TABLE orders (id bigint PRIMARY KEY, note varchar)",appendOnly}});
                if (sql.startsWith("SELECT c.name,c.data_type"))
                    return mockRows({{"id","bigint",false,1,QVariant{},QVariant{},QVariant{}},
                                     {"note","character varying",true,2,QVariant{},QVariant{},"order comment"}});
                if (sql.startsWith("SELECT conname,conkey")) return mockRows({{"orders_pkey","{1}"}});
                if (sql.startsWith("SELECT f.name,f.id::text"))
                    return mockRows({{"convert","42","{23,1009}"},{"convert","43","{}"}});
                if (sql.startsWith("SELECT oid::text,typname"))
                    return mockRows({{"23","int4"},{"1009","_text"}});
                if (sql.startsWith("SELECT f.id::text,f.language") && sql.contains("f.id::text='42'"))
                    return mockRows({{"42","javascript","https://user:secret@udf.example:443/path?token=private",
                                      "{23,1009}","23"}});
                throw std::runtime_error("Unexpected RisingWave catalog SQL");
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& bindings,QueryLimits,const Cancellation&) override {
                if (!implicitFlush) throw std::runtime_error("Expected persistence setting before write");
                statement=sql;
                parameters=bindings;
                return mockRows({{1}});
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::RisingWave;
        profile.database="dev";
        CatalogNode relation;
        relation.kind="table";
        relation.schema="sales";
        relation.object=relation.name="orders";
        const auto token=cancellation();
        const auto table=readRisingWaveTable(db,profile,relation,token,false);
        QCOMPARE(table.node.key,QString("37"));
        QCOMPARE(table.columns.size(),2);
        QCOMPARE(table.columns[1].comment,QString("order comment"));
        const auto create=risingWaveQualifiedDefinition(table.node,table.rawSql,"orders_copy");
        QVERIFY(create.startsWith("CREATE TABLE \"sales\".\"orders_copy\""));
        QVERIFY(canChangeRisingWaveRows(profile,table));
        DataRowChange row;
        row.original={1,"old"};
        row.values={1,"new"};
        row.touched={1};
        row.state=DataRowState::Modified;
        const auto committed=writeRisingWaveRows(db,profile,table,{row},token);
        QVERIFY2(committed.error.isEmpty(),qPrintable(committed.error));
        QCOMPARE(committed.updated,1);
        QCOMPARE(db.statement,QString("UPDATE \"sales\".\"orders\" SET \"note\"=$1 WHERE ((\"id\"=$2) AND \"note\" IS NOT DISTINCT FROM $3) RETURNING \"id\""));
        QCOMPARE(db.parameters,(QVector<QVariant>{"new",1,"old"}));
        QVERIFY(!writeRisingWaveRows(db,profile,table,{row,row},token).error.isEmpty());
        db.appendOnly=true;
        const auto append=readRisingWaveTable(db,profile,relation,token,false);
        QVERIFY(canInsertRisingWaveRows(profile,append));
        QVERIFY(!canChangeRisingWaveRows(profile,append));
        auto definition=table;
        definition.exists=false;
        QCOMPARE(risingWaveTableChanges(profile,{},definition).size(),2);
        auto view=relation;
        view.kind="materializedView";
        QVERIFY(sourceTemplate(profile,view).startsWith("CREATE MATERIALIZED VIEW \"sales\".\"orders\""));
        QVERIFY(nodeActions("schema",true,profile.driver).contains(NodeAction::SearchDatabase));
        QVERIFY(nodeActions("table",true,profile.driver).contains(NodeAction::AlterTable));
        auto functions=relation;
        functions.kind="functions";
        functions.object.clear();
        const auto overloads=loadRisingWaveCatalog(db,profile,functions,token);
        QCOMPARE(overloads.nodes.size(),2);
        QCOMPARE(risingWaveSourceDrop(overloads.nodes[0]),QString(R"(DROP FUNCTION "sales"."convert"(INT4, TEXT[]))"));
        QCOMPARE(risingWaveSourceDrop(overloads.nodes[1]),QString(R"(DROP FUNCTION "sales"."convert"())"));
        auto searchHit=overloads.nodes[0];
        searchHit.tableProperties.clear();
        QVERIFY_EXCEPTION_THROWN(risingWaveSourceDrop(searchHit),std::runtime_error);
        QVERIFY(catalogObjectChangeSql(profile,searchHit,CatalogObjectChange::Drop).startsWith("-- "));
        const auto resolved=readRisingWaveSource(db,searchHit,token);
        QCOMPARE(resolved.parameters.size(),2);
        QCOMPARE(risingWaveSourceDrop(resolved.node),risingWaveSourceDrop(overloads.nodes[0]));
        QVERIFY(resolved.sql.contains("https://udf.example:443"));
        QVERIFY(!resolved.sql.contains("secret") && !resolved.sql.contains("private"));
        const QString deployment="CREATE FUNCTION sales.convert(value INTEGER, items VARCHAR[]) RETURNS INTEGER "
            "LANGUAGE javascript AS $$ return value; $$;";
        QCOMPARE(risingWaveDeploymentDefinition(resolved,deployment),deployment);
        QString different=deployment;
        different.replace("value INTEGER","value BIGINT");
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,risingWaveDeploymentDefinition(resolved,different));
        different=deployment;
        different.replace("sales.convert","other.convert");
        QVERIFY_THROWS_EXCEPTION(std::runtime_error,risingWaveDeploymentDefinition(resolved,different));
    }

    void spannerPostgresUsesNativeObjectAndEditableDataSyntax() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::SpannerPostgres;
        profile.database="projects/test/instances/test/databases/test";
        TableDefinition table;
        table.node.kind="table";
        table.node.database=profile.database;
        table.node.schema="inventory";
        table.node.name=table.node.object="orders";
        TableColumn id;
        id.name="id";
        id.type="bigint";
        id.primaryKey=1;
        id.nullable=false;
        TableColumn amount;
        amount.name="amount";
        amount.type="varchar(12)";
        amount.nullable=false;
        table.columns={id,amount};
        const auto create=tableChangeSql(profile,{},table);
        QCOMPARE(create.size(),1);
        QVERIFY(create.front().startsWith("CREATE TABLE \"inventory\".\"orders\""));
        QVERIFY(create.front().contains("PRIMARY KEY (\"id\")\n)"));
        table.exists=true;
        table.columns[0].originalName=id.name;
        table.columns[1].originalName=amount.name;
        auto changed=table;
        changed.columns[1].nullable=true;
        changed.columns[1].type="varchar(32)";
        QCOMPARE(spannerTableChanges(profile,table,changed),
                 QStringList{"ALTER TABLE \"inventory\".\"orders\" ALTER COLUMN \"amount\" TYPE varchar(32), ALTER COLUMN \"amount\" DROP NOT NULL"});
        NamespaceDraft draft;
        draft.kind=NamespaceKind::Schema;
        draft.name="inventory";
        QCOMPARE(namespaceSql(profile,draft),QString("CREATE SCHEMA \"inventory\";"));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Schema,"public",false),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Schema,"inventory",true),std::runtime_error);
        QVERIFY(supportsDataEditing(profile.driver));
        QVector<QVariant> bindings;
        TableColumn numeric;
        numeric.type="numeric";
        QCOMPARE(bindDataColumn(bindings,"123456789.01",profile.driver,numeric),QString("CAST(? AS numeric)"));
        QCOMPARE(bindings.first().toString(),"123456789.01");
        QueryResult cached;
        cached.columns={"id","ready"};
        cached.columnTypes={"int8","bool"};
        cached.rows={{8,true},{12,true},{19,false}};
        QCOMPARE(filterCachedResult(cached,profile.driver,"id > 9 AND ready = TRUE",cancellation()),QVector<int>{1});
        QueryResult binary;
        binary.columns={"payload"};
        binary.columnTypes={"bytea"};
        binary.rows={{QByteArray::fromHex("00ff")}};
        QVERIFY(exportInsertRows(binary,profile.driver,"inventory","orders",cancellation())
                    .contains("'\\x00ff'::bytea"));
        auto view=table.node;
        view.kind="view";
        QCOMPARE(sourceTemplate(profile,view),QString("CREATE VIEW \"inventory\".\"orders\" SQL SECURITY INVOKER AS\nSELECT 1 AS value;"));
        QVERIFY(nodeActions("table",true,profile.driver).contains(NodeAction::AlterTable));
        QVERIFY(nodeActions("schema",true,profile.driver).contains(NodeAction::DumpDatabaseSql));
        auto destination=table.node;
        destination.object="orders_copy";
        const auto copy=spannerTableCopySql(profile,table.node,destination,
            {"CREATE TABLE inventory.orders (id bigint PRIMARY KEY)",
             "CREATE INDEX index_owned ON inventory.orders (id)"});
        QVERIFY(copy.first().contains("\"inventory\".\"orders_copy\""));
        QVERIFY(copy.last().startsWith("CREATE INDEX \"orders_copy_index_"));
        QVERIFY(copy.last().contains(" ON \"inventory\".\"orders_copy\" (id)"));
    }

    void spannerCatalogPreservesManagedAndSpecialIndexes() {
        class SpannerCatalog final : public Database {
        public:
            QStringList tables() override { return {}; }
            QString serverVersion() override { return "offline fixture"; }
            QueryResult execute(const QString&,QueryLimits,const Cancellation&) override {
                throw std::runtime_error("Spanner catalog should bind the selected scope");
            }
            QueryResult executeBound(const QString& sql,const QVector<QVariant>& args,QueryLimits,
                                     const Cancellation&) override {
                if (args!=QVector<QVariant>{"inventory","orders"})
                    throw std::runtime_error("Spanner catalog used the wrong schema or table");
                if (sql.contains("SELECT TABLE_TYPE,SPANNER_STATE")) return mockRows({{"BASE TABLE","COMMITTED"}});
                if (sql.contains("INDEX_NAME='PRIMARY_KEY'")) return mockRows({{"id",1}});
                if (sql.contains("SELECT COLUMN_NAME,SPANNER_TYPE")) return mockRows({
                    {"id","INT64","NO",QVariant{},QVariant{},QVariant{},"NO","FALSE",QVariant{},"COMMITTED"},
                    {"modified","TIMESTAMP","YES",QVariant{},QVariant{},QVariant{},"NO","TRUE",QVariant{},"COMMITTED"}});
                if (sql.contains("SELECT i.INDEX_NAME")) return mockRows({
                    {"fk_managed","INDEX",false,false,true,"id",1,"ASC",QString{}},
                    {"recent","INDEX",false,false,false,"modified",1,"DESC",QString{}}});
                if (sql.contains("INFORMATION_SCHEMA.CHECK_CONSTRAINTS") ||
                    sql.contains("INFORMATION_SCHEMA.REFERENTIAL_CONSTRAINTS")) return {};
                throw std::runtime_error("Unexpected Spanner catalog SQL");
            }
            QueryResult jdbcMetadata(JdbcMetadata kind,const QString&,const QString&,QueryLimits,
                                     const Cancellation&) override {
                if (kind!=JdbcMetadata::SpannerDatabaseDdl)
                    throw std::runtime_error("Unexpected Spanner metadata request");
                return mockRows({
                    {"CREATE TABLE warehouse.orders (id INT64) PRIMARY KEY (id)"},
                    {"CREATE TABLE inventory.orders (id INT64) PRIMARY KEY (id)"},
                    {"CREATE INDEX inventory.recent ON inventory.orders (modified DESC)"}});
            }
        } database;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Spanner;
        profile.database="projects/example/instances/instance/databases/database";
        CatalogNode node;
        node.kind="table";
        node.schema="inventory";
        node.object="orders";
        const auto cancel=cancellation();
        const auto table=readSpannerTable(database,profile,node,cancel,true);
        QCOMPARE(table.columns.size(),2);
        QVERIFY(table.columns[0].protectedReason.isEmpty());
        QVERIFY(!table.columns[1].protectedReason.isEmpty());
        QVERIFY(table.objects[0].constraint);
        QVERIFY(!table.objects[1].constraint);
        QVERIFY(!table.objects[1].protectedReason.isEmpty());
        const QStringList expected{
            "CREATE TABLE inventory.orders (id INT64) PRIMARY KEY (id)",
            "CREATE INDEX inventory.recent ON inventory.orders (modified DESC)"};
        QCOMPARE(spannerTableDdl(database,profile,node,cancel),expected);
        auto destination=node;
        destination.object="copied_orders";
        const auto copy=spannerTableCopySql(profile,node,destination,expected);
        QCOMPARE(copy.size(),2);
        QVERIFY(copy[0].startsWith("CREATE TABLE `inventory`.`copied_orders`"));
        QVERIFY(copy[1].contains(" ON `inventory`.`copied_orders` (modified DESC)"));
        QVERIFY(!copy[1].startsWith("CREATE INDEX inventory.recent"));
        QVERIFY_EXCEPTION_THROWN(spannerTableCopySql(profile,node,destination,
            QStringList{"CREATE TABLE IF NOT EXISTS inventory.orders (id INT64) PRIMARY KEY(id)"}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(spannerTableCopySql(profile,node,node,expected),std::runtime_error);

    }

    void bigQueryNativeDefinitionsAndActions() {
        BigQueryObjectMock database;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::BigQuery;
        profile.database="sample-project.default_ds";
        CatalogNode node;
        node.kind="table";
        node.schema="ds";
        node.object=node.name="entries";
        const auto cancel=cancellation();
        const auto table=readBigQueryTable(database,profile,node,cancel,true);
        QCOMPARE(database.selected,QString("ds"));
        QCOMPARE(table.node.key,database.identity);
        QCOMPARE(table.columns[0].type,QString("INT64"));
        QCOMPARE(primaryKeyColumns(table),QVector<int>{0});
        auto changed=table;
        TableObject index;
        index.kind=TableObjectKind::Index;
        index.name="entry_search";
        index.method="SEARCH";
        index.expression="value";
        changed.objects<<index;
        changed.columns[1].comment="Owner's description";
        QCOMPARE(bigQueryTableChanges(profile,table,changed),QStringList({
            "ALTER TABLE `sample-project.ds.entries` ALTER COLUMN `value` SET OPTIONS(description='Owner\\'s description')",
            "CREATE SEARCH INDEX `entry_search` ON `sample-project.ds.entries` (`value`)"
        }));
        auto view=node;
        view.kind="view";
        const auto definition=rewriteSourceTarget("CREATE VIEW `sample-project.ds.entries` AS SELECT 1 AS id",profile,view);
        QCOMPARE(definition,QString("CREATE VIEW `sample-project.ds.entries` AS SELECT 1 AS id"));
        NamespaceDraft dataset;
        dataset.kind=NamespaceKind::Schema;
        dataset.name="analytics";
        profile.bigQueryLocation="EU";
        QCOMPARE(namespaceSql(profile,dataset),QString("CREATE SCHEMA `sample-project.analytics` OPTIONS(location='EU');"));
        QVERIFY(nodeActions("schema",true,profile.driver).contains(NodeAction::NewSchema));
        QVERIFY(nodeActions("materializedView",true,profile.driver).contains(NodeAction::EditSource));
        QVERIFY(nodeActions("function",true,profile.driver).contains(NodeAction::CallSource));
        QVERIFY(!supportsNamespace(profile.driver,NamespaceKind::Database));
    }

    void bigQueryNativeDataEditingChecksBoundSnapshot() {
        BigQueryObjectMock database;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::BigQuery;
        profile.database="sample-project.ds";
        CatalogNode node;
        node.kind="table";
        node.schema="ds";
        node.object="entries";
        const auto cancel=cancellation();
        const auto schema=readBigQueryTable(database,profile,node,cancel,false);
        DataPageRequest page;
        page.node=node;
        page.pageSize=20;
        page.offset=40;
        page.filters={{"value",DataFilter::Contains,"a%b"}};
        page.order={{"value",true}};
        QVector<QVariant> bindings;
        const auto select=bigQueryDataPageSql(profile,schema,page,bindings);
        QVERIFY(select.contains("STRPOS(CAST(`value` AS STRING), ?) > 0"));
        QVERIFY(select.endsWith("ORDER BY `value` DESC, `id` ASC LIMIT 21 OFFSET 40"));
        QCOMPARE(bindings,QVector<QVariant>{"a%b"});

        DataRowChange change;
        change.state=DataRowState::Modified;
        change.original={"9007199254740993","original"};
        change.values={change.original[0],"replacement"};
        change.touched={1};
        const auto applied=writeBigQueryRows(database,profile,schema,{change},cancel);
        QCOMPARE(applied.updated,1);
        QVERIFY2(bigQueryTransactionScript(database.lastStatement),qPrintable(database.lastStatement));
        QVERIFY(database.lastStatement.contains("COUNT(*) FROM `sample-project.ds.entries` WHERE `id` = CAST(? AS INT64)"));
        QVERIFY(database.lastStatement.contains("`value` IS NOT DISTINCT FROM CAST(? AS STRING)"));
        QCOMPARE(database.lastBindings,QVector<QVariant>({change.original[0],"replacement",change.original[0],"original"}));

        database.response.error="Lost job status";
        database.response.executionUnknown=true;
        const auto unknown=writeBigQueryRows(database,profile,schema,{change},cancel);
        QVERIFY(unknown.commitUnknown);
        QVERIFY(!unknown.rolledBack);
        database.response.executionUnknown=false;
        const auto rejected=writeBigQueryRows(database,profile,schema,{change},cancel);
        QVERIFY(rejected.rolledBack);
        database.identity="replacement-table";
        QVERIFY(!writeBigQueryRows(database,profile,schema,{change},cancel).error.isEmpty());

        QueryResult cached;
        cached.columns={"id","value"};
        cached.columnTypes={"INT64","STRING"};
        cached.rows={{"9007199254740993",""}};
        const auto source=queryDataSource(database,profile,"SELECT * FROM `sample-project.ds.entries`",cancel,&cached);
        QVERIFY(source && source->editableSnapshot);
        QCOMPARE(filterCachedResult(cached,profile.driver,"`value` = '' AND id > 9007199254740992",cancel),QVector<int>{0});
        const auto sql=exportInsertRows(cached,profile.driver,"ds","entries",cancel,false,"sample-project");
        QVERIFY(sql.contains("INSERT INTO `sample-project.ds.entries`"));
        QVERIFY(sql.contains("CAST('9007199254740993' AS INT64)"));
    }

    void manticoreNativeCatalogAndStatements() {
        auto cancel=cancellation();
        ManticoreCatalog database;
        CatalogNode folder;
        folder.kind="connection";
        QCOMPARE(loadManticoreCatalog(database,folder,cancel).nodes.size(),5);
        QVERIFY(database.calls.isEmpty());
        folder.kind="tables";
        const auto relations=loadManticoreCatalog(database,folder,cancel);
        QCOMPARE(relations.nodes.size(),1);
        const auto table=relations.nodes.front();
        QVERIFY(manticoreLocalRt(table));
        const auto design=readManticoreTable(database,table,cancel,true);
        QCOMPARE(design.columns.size(),3);
        QCOMPARE(design.columns.front().primaryKey,1);
        QVERIFY(manticoreStoredColumn(design.columns[1]));
        QCOMPARE(design.objects.front().name,QString("score"));
        auto updated=design;
        updated.columns.last().type="BIGINT";
        QCOMPARE(manticoreTableChanges(design,updated),
            QStringList({"ALTER TABLE `articles` MODIFY COLUMN `score` BIGINT"}));
        updated.columns.removeFirst();
        QVERIFY_EXCEPTION_THROWN(manticoreTableChanges(design,updated),std::runtime_error);
        CatalogNode view;
        view.kind="materializedView";
        view.object="ingest";
        QCOMPARE(manticoreMaterializedTarget(database,view,cancel),QString("articles"));
        folder.kind="functions";
        const auto plugins=loadManticoreCatalog(database,folder,cancel);
        QCOMPARE(plugins.nodes.size(),1);
        ConnectionProfile profile;
        profile.driver=DatabaseKind::ManticoreSearch;
        QCOMPARE(readCatalogObjectDetails(database,profile,plugins.nodes.front(),cancel).sql,
            QString("CREATE FUNCTION `points` RETURNS INT SONAME 'score.so';"));
        QCOMPARE(readCatalogObjectDetails(database,profile,view,cancel).sql,
            QString("CREATE MATERIALIZED VIEW ingest TO articles AS SELECT id FROM feed"));
        DataPageRequest page;
        page.node=table;
        page.offset=30;
        page.pageSize=25;
        page.filters={{"score",DataFilter::AtLeast,3}};
        page.order={{"score",true}};
        const auto query=manticoreDataPageSql(design,page);
        QVERIFY(query.contains("WHERE (`score` >= 3)"));
        QVERIFY(query.contains("ORDER BY `score` DESC, `id` ASC"));
        QVERIFY(query.endsWith("LIMIT 30,26 OPTION max_matches=1000"));
        QVERIFY(manticoreReadOnlySql("SELECT ';' AS value; SHOW TABLES"));
        QVERIFY(manticoreReadOnlySql("SELECT 1;"));
        QVERIFY(!manticoreReadOnlySql("SELECT 1; DELETE FROM articles WHERE id=1"));
        QVERIFY(!manticoreReadOnlySql("SELECT 1 INTO OUTFILE '/tmp/example'"));
        QVERIFY(!manticoreReadOnlySql("/*! SELECT 1 */"));
        QVERIFY(supportsBulkTables(profile.driver,"tables"));
        auto verified=table;
        verified.tableProperties["manticoreDefinition"]=design.rawSql;
        BulkTableInventory inventory;
        inventory.tables={verified};
        const auto bulk=planBulkTables(profile,inventory,BulkTableAction::DeleteRows);
        QVERIFY(bulk.blockers.isEmpty());
        QCOMPARE(bulk.statements,QStringList({"TRUNCATE TABLE `articles`"}));
        QCOMPARE(bulk.dependencyProof.size(),1);
    }

    void manticoreDocumentCommitVerifiesOriginalsAndRollsBack() {
        ManticoreCatalog database;
        CatalogNode node;
        node.kind="table";
        node.name=node.object="articles";
        const auto cancel=cancellation();
        const auto table=readManticoreTable(database,node,cancel,false);
        DataRowChange change;
        change.state=DataRowState::Modified;
        change.original={7,"Original",10};
        change.values={7,"O'Reilly",11};
        change.touched={1,2};
        auto committed=writeManticoreRows(database,table,{change},cancel);
        QVERIFY2(committed.error.isEmpty(),qPrintable(committed.error));
        QCOMPARE(committed.updated,1);
        QCOMPARE(database.calls.last(),QString("COMMIT"));
        QVERIFY(database.calls[database.calls.size()-2].startsWith("REPLACE INTO `articles` (`id`, `title`, `score`)"));
        database.rejectReplacement=true;
        auto rejected=writeManticoreRows(database,table,{change},cancel);
        QCOMPARE(rejected.error,QString("simulated replacement rejection"));
        QVERIFY(rejected.rolledBack);
        QCOMPARE(rejected.updated,0);
        QCOMPARE(database.calls.last(),QString("ROLLBACK"));
        database.calls.clear();
        database.title="Concurrent change";
        const auto stale=writeManticoreRows(database,table,{change},cancel);
        QVERIFY(!stale.error.isEmpty());
        QVERIFY(!database.calls.contains("BEGIN"));
        database.calls.clear();
        database.changedDefinition=true;
        QVERIFY(!writeManticoreRows(database,table,{change},cancel).error.isEmpty());
        QVERIFY(!database.calls.contains("BEGIN"));

        ConnectionProfile profile;
        profile.driver=DatabaseKind::ManticoreSearch;
        QueryResult snapshot;
        snapshot.columns={"id","title","score"};
        snapshot.rows={{7,"Original",10}};
        const auto resultSource=queryDataSource(database,profile,"SELECT * FROM articles",cancel,&snapshot);
        QVERIFY(resultSource && resultSource->editableSnapshot);
        snapshot.cellTruncated=true;
        const auto readOnly=queryDataSource(database,profile,"SELECT * FROM articles",cancel,&snapshot);
        QVERIFY(readOnly && !readOnly->editableSnapshot);
    }

    void meilisearchChangesTargetExactIndexAndTrackTasks() {
        const auto metadata=QJsonDocument::fromJson(R"({"uid":"movies","createdAt":"2019-11-20T09:40:33.711324Z","primaryKey":"movie_id"})").object();
        const auto identity=meiliIndexIdentity("movies",metadata);
        QCOMPARE(identity.size(),64);
        QVERIFY(meiliIndexIdentity("another",metadata).isEmpty());
        QJsonObject command{{"operation","createIndex"},{"index","movies"},{"body",QJsonObject{{"primaryKey","movie_id"}}}};
        auto change=meiliIndexChange(false,command);
        QCOMPARE(change.method,QByteArray("POST"));
        QCOMPARE(change.path,QByteArray("/indexes"));
        QCOMPARE(change.body->value("uid").toString(),QString("movies"));
        command["operation"]="updateIndexSettings";
        command["uuid"]=identity;
        command["body"]=QJsonObject{{"filterableAttributes",QJsonArray{"year"}}};
        change=meiliIndexChange(false,command);
        QCOMPARE(change.method,QByteArray("PATCH"));
        QCOMPARE(change.path,QByteArray("/indexes/movies/settings"));
        command["operation"]="updateIndexMapping";
        command["body"]=QJsonObject{{"uid","new-movies"}};
        QCOMPARE(meiliIndexChange(false,command).path,QByteArray("/indexes/movies"));
        command["operation"]="deleteIndex";
        QVERIFY_EXCEPTION_THROWN(meiliIndexChange(false,command),std::runtime_error);
        command["confirm"]="movies";
        QCOMPARE(meiliIndexChange(false,command).method,QByteArray("DELETE"));
        QVERIFY_EXCEPTION_THROWN(meiliIndexChange(true,command),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(meiliIndexPath("other/movies"),std::runtime_error);
        const auto accepted=meiliTask(QJsonDocument::fromJson(R"({"taskUid":0,"status":"enqueued","indexUid":"movies","type":"settingsUpdate"})").object(),true);
        QCOMPARE(accepted.uid,0u);
        QVERIFY(accepted.pending());
        const auto failed=meiliTask(QJsonDocument::fromJson(R"({"uid":0,"status":"failed","indexUid":"movies","type":"settingsUpdate","error":{"message":"Rejected change"}})").object(),false);
        QVERIFY(!failed.pending());
        QCOMPARE(failed.reason,QString("Rejected change"));
        QVERIFY(failed.changesIndex());
        QVERIFY_EXCEPTION_THROWN(meiliTaskUid(QJsonValue(1.5)),std::runtime_error);
    }

    void meilisearchUsesBoundedSearchAndNativePrimaryKey() {
        const auto command=QJsonDocument::fromJson(R"({"body":{"q":"ninjas","limit":80,"offset":40,"filter":"year >= 2020","facets":["year"],"attributesToHighlight":["title"]}})").object();
        int visible=0;
        const auto body=meiliSearchBody(command,20,visible);
        QCOMPARE(visible,20);
        QCOMPARE(body.value("limit").toInt(),21);
        QCOMPARE(body.value("offset").toInt(),40);
        QVERIFY(body.value("facets").isArray());
        QVERIFY(body.value("attributesToHighlight").isArray());
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Meilisearch;
        CatalogNode node;
        node.kind="searchIndex";
        node.object="movies";
        node.tableProperties["primaryKey"]="movie_id";
        QCOMPARE(QJsonDocument::fromJson(previewSql(profile,node).toUtf8()).object().value("idField").toString(),QString("movie_id"));
        QVERIFY(nodeActions(node,true,profile.driver).contains(NodeAction::ManageSearchIndex));
        QueryResult cached;
        cached.columns=QStringList{"文档 ID","结果"};
        cached.rows={{"1",R"({"movie_id":1,"year":1990})"},{"2",R"({"movie_id":2,"year":2020})"}};
        QCOMPARE(filterCachedDocuments(cached,R"({"year":{"$gte":2020}})",cancellation(),1),QVector<int>{1});
    }

    void solrUsesDeploymentSpecificCatalogAndMutations() {
        const auto cloud=solrMode(QJsonObject{{"mode","solrcloud"}});
        const auto core=solrMode(QJsonObject{{"mode","std"}});
        QCOMPARE(cloud,SolrMode::Cloud);
        QCOMPARE(core,SolrMode::Standalone);
        QCOMPARE(solrIndexCatalogPath(cloud,"articles"),QByteArray("/solr/admin/collections?action=CLUSTERSTATUS&collection=articles&wt=json"));
        QCOMPARE(solrIndexCatalogPath(core,"articles"),QByteArray("/solr/admin/cores?action=STATUS&indexInfo=false&core=articles&wt=json"));
        const auto cloudState=QJsonDocument::fromJson(R"({"responseHeader":{"status":0},"cluster":{"collections":{"articles":{"creationTimeMillis":1706228861003}}}})").object();
        const auto coreState=QJsonDocument::fromJson(R"({"responseHeader":{"status":0},"status":{"articles":{"name":"articles","startTime":"2026-01-02T03:04:05Z","instanceDir":"/solr/articles"}}})").object();
        const auto cloudId=solrIndexIdentity(cloud,"articles",solrIndexCatalog(cloud,cloudState).value("articles").toObject());
        const auto coreId=solrIndexIdentity(core,"articles",solrIndexCatalog(core,coreState).value("articles").toObject());
        QCOMPARE(cloudId.size(),64);
        QCOMPARE(coreId.size(),64);
        QVERIFY(cloudId!=coreId);
        QJsonObject draft{{"operation","createIndex"},{"index","articles"},{"body",QJsonObject{{"configSet","_default"}}}};
        QCOMPARE(solrIndexChange(cloud,false,draft).path,QByteArray("/solr/admin/collections?action=CREATE&name=articles&collection.configName=_default&numShards=1&replicationFactor=1&waitForFinalState=true&wt=json"));
        QCOMPARE(solrIndexChange(core,false,draft).vacantCore,QString("articles"));
        draft["operation"]="updateIndexSettings";
        draft["uuid"]=cloudId;
        draft["body"]=QJsonObject{{"readOnly",true}};
        QVERIFY(solrIndexChange(cloud,false,draft).path.contains("action=MODIFYCOLLECTION&collection=articles&readOnly=true"));
        draft["uuid"]=coreId;
        draft["body"]=QJsonObject{{"name","articles2"}};
        QCOMPARE(solrIndexChange(core,false,draft).vacantCore,QString("articles2"));
        draft["operation"]="deleteIndex";
        QVERIFY_EXCEPTION_THROWN(solrIndexChange(core,false,draft),std::runtime_error);
        draft["confirm"]="articles";
        QVERIFY(solrIndexChange(core,false,draft).path.contains("action=UNLOAD&core=articles&deleteIndex=true"));
        QVERIFY(solrIndexChange(cloud,false,draft).path.contains("action=DELETE&name=articles&followAliases=false"));
        QVERIFY_EXCEPTION_THROWN(solrIndexChange(cloud,true,draft),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(solrResourcePath("first,second"),std::runtime_error);
    }

    void solrUsesBoundedJsonQueriesAndCatalogNavigation() {
        const auto command=QJsonDocument::fromJson(R"({"body":{"query":"type:article","filter":"active:true","limit":200,"offset":20,"facet":{"countByTag":{"type":"terms","field":"tag"}}}})").object();
        int visible=0;
        const auto body=solrSearchBody(command,40,visible);
        QCOMPARE(visible,40);
        QCOMPARE(body.value("limit").toInt(),41);
        QCOMPARE(body.value("offset").toInt(),20);
        QVERIFY(body.value("facet").isObject());
        QVERIFY_EXCEPTION_THROWN(verifySolrResponse(QJsonObject{{"responseHeader",QJsonObject{{"status",3}}}}),std::runtime_error);
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Solr;
        CatalogNode node;
        node.kind="searchIndex";
        node.object="articles";
        QCOMPARE(QJsonDocument::fromJson(previewSql(profile,node).toUtf8()).object().value("operation").toString(),QString("search"));
        QVERIFY(nodeActions(node,true,profile.driver).contains(NodeAction::ManageSearchIndex));
        QueryResult cached;
        cached.columns=QStringList{"文档 ID","结果"};
        cached.rows={{"1", R"({"tag":"tech","price":10})"},{"2", R"({"tag":"science","price":40})"}};
        QCOMPARE(filterCachedDocuments(cached,R"({"price":{"$gte":20}})",cancellation(),1),QVector<int>{1});
    }

    void easysearchIndexDraftsUseNativeEndpoints() {
        constexpr auto driver=DatabaseKind::Easysearch;
        QJsonObject draft{{"operation","createIndex"},{"index","article-index"},
                          {"body",QJsonObject{{"settings",QJsonObject{{"number_of_shards",3}}}}}};
        auto request=searchIndexChange(driver,false,draft);
        QCOMPARE(request.method,QByteArray("PUT"));
        QCOMPARE(request.path,QByteArray("/article-index"));
        QCOMPARE(QJsonDocument::fromJson(request.body).object(),draft.value("body").toObject());
        draft["operation"]="updateIndexSettings";
        draft["uuid"]="article9z7C";
        draft["body"]=QJsonObject{{"index.refresh_interval","30s"}};
        request=searchIndexChange(driver,false,draft);
        QCOMPARE(request.path,QByteArray("/article-index/_settings"));
        const auto identity=QJsonDocument::fromJson(R"({"article-index":{"settings":{"index.uuid":"article9z7C"}}})").object();
        QCOMPARE(searchIndexUuid("article-index",identity),request.expectedUuid);
        QVERIFY(searchIndexUuid("articles-alias",identity).isEmpty());
        CatalogNode folder;
        folder.kind="searchIndexes";
        QVERIFY(nodeActions(folder,true,driver).contains(NodeAction::ManageSearchIndex));
    }

    void openSearchSupportsBasicApiKeyAndIndexSettings() {
        QCOMPARE(httpServiceInfo(DatabaseKind::OpenSearch)->auth,HttpServiceAuth::BasicOrApiKey);
        QCOMPARE(httpServiceInfo(DatabaseKind::Elasticsearch)->auth,HttpServiceAuth::BasicOrApiKey);
        QCOMPARE(searchServiceAuthorization("reader","sample"),QByteArray("Basic cmVhZGVyOnNhbXBsZQ=="));
        QCOMPARE(searchServiceAuthorization({},"os_sample"),QByteArray("ApiKey os_sample"));
        QVERIFY(searchServiceAuthorization({},{}).isEmpty());
        QVERIFY_EXCEPTION_THROWN(searchServiceAuthorization("broken:name","sample"),std::runtime_error);
        QJsonObject draft{{"operation","updateIndexMapping"},{"index","reports"},{"uuid","uuid_4Uk82js"},
            {"body",QJsonObject{{"properties",QJsonObject{{"sequence",QJsonObject{{"type","long"}}}}}}}};
        const auto request=searchIndexChange(DatabaseKind::OpenSearch,false,draft);
        QCOMPARE(request.path,QByteArray("/reports/_mapping"));
        QCOMPARE(request.method,QByteArray("PUT"));
        const auto settings=QJsonDocument::fromJson(R"({"reports":{"settings":{"index":{"uuid":"uuid_4Uk82js"}}}})").object();
        QCOMPARE(searchIndexUuid("reports",settings),request.expectedUuid);
        QVERIFY_EXCEPTION_THROWN(searchIndexChange(DatabaseKind::OpenSearch,true,draft),std::runtime_error);
        CatalogNode folder;
        folder.kind="searchIndexes";
        QVERIFY(nodeActions(folder,true,DatabaseKind::OpenSearch).contains(NodeAction::ManageSearchIndex));
    }

    void elasticsearchIndexOperationsUseExactTargets() {
        constexpr auto driver = DatabaseKind::Elasticsearch;
        QJsonObject command{{"operation","createIndex"},{"index","orders-2026"},
                            {"body",QJsonObject{{"mappings",QJsonObject{}}}}};
        const auto create = searchIndexChange(driver,false,command);
        QCOMPARE(create.method,QByteArray("PUT"));
        QCOMPARE(create.path,QByteArray("/orders-2026"));
        command["operation"]="updateIndexSettings";
        command["uuid"]="9d0tBlRqRSx4b";
        command["body"]=QJsonObject{{"index.number_of_replicas",1}};
        const auto settings = searchIndexChange(driver,false,command);
        QCOMPARE(settings.path,QByteArray("/orders-2026/_settings"));
        QCOMPARE(settings.expectedUuid,QString("9d0tBlRqRSx4b"));
        const auto exact = QJsonDocument::fromJson(R"({"orders-2026":{"settings":{"index.uuid":"9d0tBlRqRSx4b"}}})").object();
        QCOMPARE(searchIndexUuid("orders-2026",exact),settings.expectedUuid);
        QVERIFY(searchIndexUuid("different",exact).isEmpty());
        command["operation"]="deleteIndex";
        QVERIFY_EXCEPTION_THROWN(searchIndexChange(driver,false,command),std::runtime_error);
        command["confirm"]="orders-2026";
        QCOMPARE(searchIndexChange(driver,false,command).method,QByteArray("DELETE"));
        QVERIFY_EXCEPTION_THROWN(searchIndexChange(driver,true,command),std::runtime_error);
        command["index"]="orders-*";
        QVERIFY_EXCEPTION_THROWN(searchIndexChange(driver,false,command),std::runtime_error);
        command["index"]=".kibana";
        QVERIFY_EXCEPTION_THROWN(searchIndexChange(driver,false,command),std::runtime_error);
        CatalogNode folder;
        folder.kind="searchIndexes";
        QVERIFY(nodeActions(folder,true,driver).contains(NodeAction::ManageSearchIndex));
    }

    void elasticsearchFiltersCachedSearchHits() {
        QueryResult result;
        result.columns={"文档 ID","结果"};
        result.rows={{"1", R"({"_id":"1","_source":{"status":"ok","items":4}})"},
                     {"2", R"({"_id":"2","_source":{"status":"failed","items":9}})"}};
        QCOMPARE(filterCachedDocuments(result,R"({"_source.items":{"$gte":5}})",cancellation(),1),QVector<int>{1});
        QCOMPARE(filterCachedDocuments(result,R"({"_id":"1","_source.status":"ok"})",cancellation(),1),QVector<int>{0});
        result.cellTruncated=true;
        QVERIFY_EXCEPTION_THROWN(filterCachedDocuments(result,R"({"_id":"1"})",cancellation(),1),std::runtime_error);
    }

    void cloudflareD1BindsDocumentedRestParameters() {
        const QString target = "aabbccddeeff00112233445566778899/3c2e49f0-a385-4c5a-a6a1-fad08527b2a0";
        const auto request = cloudflareD1SqlRequest(target, "SELECT '?1', ?2, ?1, ?3, ?4, ?5 -- ?9",
            {QVariant::fromValue<qint64>(9223372036854775807LL),QString("a'b"),QByteArray::fromHex("00ff"),
             QVariant{},1.5}, true);
        QVERIFY(request.path.startsWith("/client/v4/accounts/aabbccddeeff00112233445566778899/d1/database/"));
        QVERIFY(request.path.endsWith("/raw"));
        const auto body = QJsonDocument::fromJson(request.body).object();
        QCOMPARE(body.value("params").toArray(),QJsonArray({"a'b","9223372036854775807","1.5"}));
        QCOMPARE(body.value("sql").toString(),QString("SELECT '?1', ?, CAST(? AS INTEGER), X'00ff', NULL, CAST(? AS REAL) -- ?9"));
        QVERIFY_EXCEPTION_THROWN(cloudflareD1SqlRequest(target,"SELECT ?2",{1},true),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(cloudflareD1SqlRequest(target,"DELETE FROM t",{},true),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(cloudflareD1SqlRequest(target,"SELECT :name",{"item"},true),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(cloudflareD1DatabasePath(target+"/other"),std::runtime_error);
    }

    void cloudflareD1RetainsColumnOrderAndReportsApiErrors() {
        const auto result = decodeCloudflareD1Result(R"({"success":true,"result":[{"success":true,"meta":{"changes":1},"results":{"columns":["same","same","raw","empty"],"rows":[[42,null,[0,255],[]]]}}]})",
                                                   {}, cancellation());
        QCOMPARE(result.columns,QStringList({"same","same","raw","empty"}));
        QCOMPARE(result.rows.front().value(0).toLongLong(),42);
        QVERIFY(!result.rows.front().value(1).isValid());
        QCOMPARE(result.rows.front().value(2).toByteArray(),QByteArray::fromHex("00ff"));
        QVERIFY(result.rows.front().value(3).isValid());
        QCOMPARE(result.affectedRows,1);
        const auto warning = decodeCloudflareD1Result(R"({"success":true,"result":[{"success":true,"results":{"columns":["large"],"rows":[[9007199254740992]]}}]})",
                                                    {}, cancellation());
        QVERIFY(warning.cellTruncated);
        QVERIFY_EXCEPTION_THROWN(exportInsertRows(warning,DatabaseKind::CloudflareD1,"main","items",cancellation()),std::runtime_error);
        const auto error = decodeCloudflareD1Result(R"({"success":false,"errors":[{"code":7500,"message":"no such table"}]})",
                                                  {}, cancellation());
        QCOMPARE(error.error,QString("7500: no such table"));
    }

    void tursoPipelineKeepsProtocolTypes() {
        const auto request = tursoSqlRequest("SELECT ?, ?, ?, ?", {QVariant::fromValue<qint64>(9007199254740993LL),
            QByteArray::fromHex("00ff"), QVariant{}, 3.25}, true);
        QCOMPARE(request.path, QByteArray("/v2/pipeline"));
        const auto operations = QJsonDocument::fromJson(request.body).object().value("requests").toArray();
        QCOMPARE(operations.size(), 2);
        QCOMPARE(operations.last().toObject().value("type").toString(), QString("close"));
        const auto args = operations.first().toObject().value("stmt").toObject().value("args").toArray();
        QCOMPARE(args[0].toObject().value("type").toString(), QString("integer"));
        QCOMPARE(args[0].toObject().value("value").toString(), QString("9007199254740993"));
        QCOMPARE(args[1].toObject().value("base64").toString(), QString("AP8="));
        QCOMPARE(args[2].toObject().value("type").toString(), QString("null"));
        QCOMPARE(args[3].toObject().value("value").toDouble(), 3.25);
        QVERIFY_EXCEPTION_THROWN(tursoSqlRequest("WITH a AS (SELECT 1) DELETE FROM t", {}, true), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(tursoSqlRequest("BEGIN", {}, false), std::runtime_error);
        QVERIFY(supportsCachedSqlWhere(DatabaseKind::Turso));
    }

    void tursoPipelineDecodesRowsAndReportsErrors() {
        const auto payload = R"({"baton":null,"results":[{"type":"ok","response":{"type":"execute","result":{"cols":[{"name":"id","decltype":"INTEGER"},{"name":"payload","decltype":"BLOB"}],"rows":[[{"type":"integer","value":"9223372036854775807"},{"type":"blob","base64":"AP8"}],[{"type":"null"},{"type":"blob","base64":""}]],"affected_row_count":0}}},{"type":"ok","response":{"type":"close"}}]})";
        const auto rows = decodeTursoResult(payload, {}, cancellation());
        QCOMPARE(rows.columns, QStringList({"id","payload"}));
        QCOMPARE(rows.rows.front().front().toLongLong(), std::numeric_limits<qint64>::max());
        QCOMPARE(rows.rows.front().at(1).toByteArray(), QByteArray::fromHex("00ff"));
        QVERIFY(!rows.rows.last().front().isValid());
        QVERIFY(rows.rows.last().at(1).isValid());
        QVERIFY(rows.rows.last().at(1).toByteArray().isEmpty());
        const auto limited = decodeTursoResult(payload, {1,65536,256}, cancellation());
        QVERIFY(limited.truncated);
        const auto failure = decodeTursoResult(R"({"results":[{"type":"error","error":{"message":"SQL error"}},{"type":"ok","response":{"type":"close"}}]})",
                                               {}, cancellation());
        QCOMPARE(failure.error, QString("SQL error"));
        auto request = exportInsertRows(rows, DatabaseKind::Turso, "main", "items", cancellation());
        QVERIFY(request.contains("9223372036854775807"));
        QVERIFY(request.contains("X'00ff'"));
    }

    void rqliteSqlEncodesBinaryAndInt64() {
        constexpr auto driver = DatabaseKind::Rqlite;
        QVERIFY(!isCommandDatabase(driver));
        QVERIFY(isSqliteHttpInfoCommand(R"({"operation":"info"})"));
        QVERIFY(supportsCachedSqlWhere(driver));
        const auto read = rqliteSqlRequest("WITH sample(x) AS (SELECT ?) SELECT x FROM sample",
            {QVariant::fromValue<qint64>(9007199254740993LL)}, true, 15);
        QVERIFY(read.path.startsWith("/db/query?level=strong"));
        QVERIFY(read.path.endsWith("15s"));
        QVERIFY(read.body.contains("9007199254740993"));
        const auto write = rqliteSqlRequest("INSERT INTO example(id,b) VALUES(?,?)",
            {3, QByteArray::fromHex("00ff")}, false, 15);
        QVERIFY(write.path.startsWith("/db/request?blob_array"));
        QCOMPARE(QJsonDocument::fromJson(write.body).array().size(), 1);
        QCOMPARE(QJsonDocument::fromJson(write.body).array().first().toArray().at(2).toArray(), QJsonArray({0,255}));
        QVERIFY_EXCEPTION_THROWN(rqliteSqlRequest("DELETE FROM example", {}, true, 5), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(rqliteSqlRequest("ATTACH ':memory:' AS x", {}, false, 5), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(rqliteSqlRequest("BEGIN IMMEDIATE", {}, false, 5), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(rqliteSqlRequest("PRAGMA query_only=OFF", {}, true, 5), std::runtime_error);
        QVERIFY(rqliteSqlRequest("PRAGMA main.table_info('items')",{},true,5).path.startsWith("/db/query"));
    }

    void rqliteSqlDecodesRowsAndDedicatedErrors() {
        const auto body = R"({"results":[{"columns":["id","data","text"],"types":["integer","blob","text"],"values":[[9007199254740993,[0,255],"x"],[null,[],"y"]]}]})";
        const auto rows = decodeRqliteResult(body, {}, cancellation());
        QCOMPARE(rows.rows.size(), 2);
        QCOMPARE(rows.rows[0][0].toLongLong(), 9007199254740993LL);
        QCOMPARE(rows.rows[0][1].toByteArray(), QByteArray::fromHex("00ff"));
        QVERIFY(rows.rows[1][1].isValid());
        QVERIFY(rows.rows[1][1].toByteArray().isEmpty());
        QVERIFY(!rows.rows[1][0].isValid());
        const auto script = exportInsertRows(rows, DatabaseKind::Rqlite, "main", "items", cancellation());
        QVERIFY(script.contains("9007199254740993"));
        QVERIFY(script.contains("X'00ff'"));
        const auto sqlError = decodeRqliteResult(R"({"results":[{"error_v2":{"message":"no such table"}}]})", {}, cancellation());
        QCOMPARE(sqlError.error, QString("no such table"));
        const auto limited = decodeRqliteResult(body, {1,65536,256}, cancellation());
        QVERIFY(limited.truncated);
        QVERIFY_EXCEPTION_THROWN(decodeRqliteResult(R"({"results":[{"columns":["a"],"values":[[]]}]})",{},cancellation()),
                                 std::runtime_error);
        CatalogNode table;
        table.kind = "table";
        table.schema = "main";
        table.object = "items";
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Rqlite;
        QVERIFY(previewSql(profile, table).contains("SELECT * FROM main."));
        QVERIFY(nodeActions(table,true,profile.driver).contains(NodeAction::Definition));
        QVERIFY(!supportsTableAction(profile.driver,TableAction::ImportCsv));
    }

    void sqliteCacheGuardsAndExactInsert() {
        constexpr auto kind = DatabaseKind::SQLite;
        QVERIFY(supportsCachedSqlWhere(kind));
        QueryResult result;
        result.columns = {"id", "value", "raw"};
        result.columnTypes = {"INTEGER", "TEXT", "BLOB"};
        const QString text = QString("a") + QChar(0) + "b";
        result.rows = {{1.0, text, QByteArray("")}, {2, QStringLiteral(""), QVariant{}}};
        const auto sql = exportInsertRows(result, kind, "main", "items", cancellation());
        QVERIFY(sql.contains("VALUES (1.0, CAST(X'610062' AS TEXT), X'');"));
        QVERIFY(sql.contains("VALUES (2, '', NULL);"));
        result.cellTruncated = true;
        QVERIFY_EXCEPTION_THROWN(exportInsertRows(result, kind, "main", "items", cancellation()), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(filterCachedResult(result, kind, "id = 2", cancellation()), std::runtime_error);
        result.cellTruncated = false;
        result.columns[1] = "ID";
        QVERIFY_EXCEPTION_THROWN(exportInsertRows(result, kind, "main", "items", cancellation()), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(filterCachedResult(result, kind, "id = 2", cancellation()), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(filterCachedResult(result, kind, "id in (SELECT 1)", cancellation()), std::runtime_error);
    }

    void sqliteCachedEditRequiresStableMainTable() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        SqliteResultCatalog fixture;
        QueryResult snapshot;
        snapshot.columns = {"id", "note"};
        snapshot.rows = {{21, "cached"}};
        const auto cancel = cancellation();
        auto result = queryDataSource(fixture, profile, "SELECT * FROM items", cancel, &snapshot);
        QVERIFY(result && result->editableSnapshot);
        QCOMPARE(result->editableSnapshot->table.node.schema, QString("main"));
        QVERIFY(!result->editableSnapshot->table.node.tableProperties.value("queryEditIdentity").toString().isEmpty());
        fixture.versionChanges = true;
        result = queryDataSource(fixture, profile, "SELECT * FROM items", cancel, &snapshot);
        QVERIFY(result && !result->editableSnapshot);
        fixture.shadowed = true;
        QVERIFY(!queryDataSource(fixture, profile, "SELECT * FROM items", cancel, &snapshot));
    }

    void sqliteViewRenameUsesExactSavedDefinition() {
        CatalogNode node;
        node.kind = "view";
        node.schema = "main";
        node.name = node.object = "item totals";
        node.key = "18";
        node.tableProperties = {{"sqliteViewSchemaVersion", 41},
                                {"sqliteViewDefinition", "CREATE VIEW [item totals] (quantity) AS SELECT 1"}};
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLite;
        QVERIFY(nodeActions(node, true, profile.driver).contains(NodeAction::RenameObject));
        const auto sql = catalogObjectChangeSql(profile, node, CatalogObjectChange::Rename, "archive total");
        QVERIFY(sql.contains("CREATE VIEW main.\"archive total\" (quantity) AS SELECT 1"));
        QVERIFY(sql.endsWith("DROP VIEW main.\"item totals\";"));
        node.tableProperties["sqliteViewDefinition"] = "CREATE VIEW other AS SELECT 1";
        QVERIFY_EXCEPTION_THROWN(sqliteViewRenamePreview(node, "archive total"), std::runtime_error);
    }

    void cqlDialectExportAndDdl() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Cassandra;
        CatalogNode node;
        node.schema = "app";
        node.object = "orders";
        node.kind = "table";
        QCOMPARE(cqlCopyDefinition(profile, node, "CREATE TABLE IF NOT EXISTS app.orders (id int PRIMARY KEY);", "copies"),
                 QString("CREATE TABLE \"app\".\"copies\" (id int PRIMARY KEY);"));
        QVERIFY_EXCEPTION_THROWN(cqlCopyDefinition(profile, node, "CREATE TABLE other.orders (id int PRIMARY KEY);", "copies"),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(cqlCopyDefinition(profile, node, "CREATE TABLE app.orders (id int PRIMARY KEY); USE app;", "copies"),
                                 std::runtime_error);
        CqlIndexRequest index{"orders_note", "note"};
        QVERIFY(cqlIndexSql(profile, node, index).endsWith("(\"note\");"));
        index.kind = CqlIndexKind::StorageAttached;
        QVERIFY(cqlIndexSql(profile, node, index).endsWith("USING 'sai';"));
        profile.driver = DatabaseKind::ScyllaDb;
        QVERIFY_EXCEPTION_THROWN(cqlIndexSql(profile, node, index), std::runtime_error);
        index.kind = CqlIndexKind::LocalSecondary;
        index.partitionFields = {"tenant", "day"};
        QVERIFY(cqlIndexSql(profile, node, index).endsWith("((\"tenant\", \"day\"), \"note\");"));
        index.partitionFields << "note";
        QVERIFY_EXCEPTION_THROWN(cqlIndexSql(profile, node, index), std::runtime_error);
        QCOMPARE(cqlValueSql(QString("O'Neil"), "text"), QString("'O''Neil'"));
        QCOMPARE(cqlValueSql(QString("10000000000000000001.123"), "decimal"), QString("10000000000000000001.123"));
        QCOMPARE(cqlValueSql(QString("{'safe': [1, 2]}"), "frozen<map<text,list<int>>>"), QString("{'safe': [1, 2]}"));
        QVERIFY_EXCEPTION_THROWN(cqlValueSql(QString("['a']; USE app"), "list<text>"), std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(cqlValueSql(1, "counter"), std::runtime_error);
        QueryResult result;
        result.columns = {"id", "ID", "name"};
        result.columnTypes = {"int", "decimal", "text"};
        result.rows = {{2, "10000000000000000001.123", QStringLiteral("")}};
        const auto script = exportInsertRows(result, profile.driver, "app", "orders", cancellation());
        QVERIFY(script.contains("\"id\", \"ID\", \"name\""));
        QVERIFY(script.contains("10000000000000000001.123"));
        QCOMPARE(filterCachedResult(result, profile.driver, "WHERE id=2", cancellation()), QVector<int>{0});
    }

    void scyllaDistinguishesGeneratedCdcTables() {
        CatalogNode stream;
        stream.name = "cdc$stream_id";
        stream.tableProperties = {{"cqlColumnKind", "partition_key"}, {"cqlColumnType", "blob"}};
        CatalogNode time;
        time.name = "cdc$time";
        time.tableProperties = {{"cqlColumnKind", "clustering"}, {"cqlColumnType", "timeuuid"}};
        QVERIFY(isScyllaCdcLog(DatabaseKind::ScyllaDb, "orders_scylla_cdc_log", {stream, time}));
        QVERIFY(!isScyllaCdcLog(DatabaseKind::ScyllaDb, "orders_scylla_cdc_log", {stream}));
        QVERIFY(!isScyllaCdcLog(DatabaseKind::ScyllaDb, "orders", {stream, time}));
        QVERIFY(!isScyllaCdcLog(DatabaseKind::Cassandra, "orders_scylla_cdc_log", {stream, time}));
        CatalogNode table;
        table.kind = "table";
        table.name = table.object = "orders_scylla_cdc_log";
        table.schema = "shop";
        table.key = "bcf11754-ed86-4dce-a7c9-c85e1eb60ca8";
        table.tableProperties["scyllaCdcLog"] = true;
        const auto actions = nodeActions(table, true, DatabaseKind::ScyllaDb);
        QVERIFY(actions.contains(NodeAction::Preview));
        QVERIFY(actions.contains(NodeAction::ExportTable));
        QVERIFY(!actions.contains(NodeAction::TruncateTable));
        QVERIFY(!actions.contains(NodeAction::DropSource));
        ConnectionProfile profile;
        profile.driver = DatabaseKind::ScyllaDb;
        TableTask check;
        check.node = table;
        check.action = TableAction::Check;
        QVERIFY(tableTaskSql(profile, check).startsWith("DESCRIBE TABLE "));
        check.action = TableAction::CountRows;
        QVERIFY(tableTaskSql(profile, check).endsWith(" BYPASS CACHE"));
        check.action = TableAction::Truncate;
        QVERIFY_EXCEPTION_THROWN(tableTaskSql(profile, check), std::runtime_error);
    }

    void cqlConditionalBatchImport() {
        CqlImportCatalog fixture;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Cassandra;
        CatalogNode table;
        table.kind = "table";
        table.schema = "app";
        table.object = "sample";
        table.key = fixture.identity;
        const auto cancel = cancellation();
        const auto schema = readCqlDataSchema(fixture, profile, table, cancel);
        const auto row = [](const QString& tenant, int id) {
            DataRowChange result;
            result.state = DataRowState::Inserted;
            result.values = {tenant, id, QString("O'Neil")};
            result.touched = {0, 1, 2};
            return result;
        };
        const auto reports = appendCqlRows(fixture, profile, schema, {row("a", 1), row("a", 2), row("b", 3)}, cancel);
        QCOMPARE(reports.inserted, 2);
        QVERIFY(reports.error.contains("已有相同主键"));
        QVERIFY(!reports.commitUnknown);
        QCOMPARE(fixture.mutations.size(), 2);
        QVERIFY(fixture.mutations.front().startsWith("BEGIN BATCH"));
        QCOMPARE(fixture.mutations.front().count("IF NOT EXISTS"), 2);
        QVERIFY(fixture.mutations.front().contains("'O''Neil'"));
        fixture.mutations.clear();
        const auto duplicate = appendCqlRows(fixture, profile, schema, {row("a", 1), row("a", 1)}, cancel);
        QVERIFY(duplicate.error.contains("重复主键"));
        QVERIFY(fixture.mutations.isEmpty());
        fixture.uncertain = true;
        const auto uncertain = appendCqlRows(fixture, profile, schema, {row("a", 1), row("b", 2)}, cancel);
        QCOMPARE(uncertain.inserted, 1);
        QVERIFY(uncertain.commitUnknown);
    }

    void cockroachLogicalDumpOrdersDataAndDependencies() {
        CockroachOperationsCatalog fixture;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::CockroachDb;
        profile.database="metrics";
        CatalogNode scope;
        scope.kind="database";
        scope.name=scope.database=profile.database;
        QBuffer output;
        QVERIFY(output.open(QIODevice::WriteOnly));
        const TaskContext task{cancellation(),{}};
        writeCockroachSchemaSql(fixture,profile,scope,output,task,true);
        const auto script=output.data();
        QVERIFY(script.indexOf("CREATE TABLE series.samples")>=0);
        QVERIFY(script.indexOf("INSERT INTO")>script.indexOf("CREATE TABLE series.samples"));
        QVERIFY(script.indexOf("CREATE MATERIALIZED VIEW")>script.indexOf("INSERT INTO"));
        QVERIFY(script.indexOf("VALIDATE CONSTRAINT")>script.indexOf("ADD CONSTRAINT"));
        QVERIFY(script.contains("10000000000000000001.25"));
        QVERIFY(!script.contains("OVERRIDING SYSTEM VALUE"));
        QCOMPARE(fixture.statements.last(),QString("ROLLBACK"));
        QVERIFY(baseNodeActions("database",true,profile.driver).contains(NodeAction::DropCascade));
        QVERIFY(baseNodeActions("schema",true,profile.driver).contains(NodeAction::DatabaseConsole));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"metrics",true),QString("DROP DATABASE \"metrics\" CASCADE;"));
    }
    void cockroachCopyRetargetsSelfReferencesAndPreservesKey() {
        CockroachOperationsCatalog fixture;
        CatalogNode source;
        source.kind="table";
        source.database="metrics";
        source.schema="series";
        source.object=source.name="samples";
        QCOMPARE(copyCockroachTable(fixture,source,"copies",{cancellation(),{}},true),2);
        QVERIFY(fixture.statements.join('\n').contains(
            R"sql(ALTER TABLE "series"."copies" ADD CONSTRAINT ref FOREIGN KEY (parent) REFERENCES "series"."copies"(id))sql"));
        QCOMPARE(fixture.statements.last(),QString("COMMIT"));
        ConnectionProfile profile;
        profile.driver=DatabaseKind::CockroachDb;
        profile.database=source.database;
        auto before=TableDefinition{};
        before.node=source;
        before.exists=true;
        before.primaryKeyName="main_key";
        before.columns={{.originalName="id",.name="id",.type="BIGINT",.nullable=false,.primaryKey=1}};
        auto after=before;
        after.columns.front().primaryKey=0;
        const auto ddl=tableChangeSql(profile,before,after);
        QCOMPARE(ddl.size(),1);
        QVERIFY(ddl.front().contains("NOT VISIBLE NOT NULL DEFAULT unique_rowid()"));
        QVERIFY(ddl.front().contains(R"sql(DROP CONSTRAINT "main_key", ADD CONSTRAINT "main_key" PRIMARY KEY)sql"));
    }
    void cockroachMaterializedViewAndTriggerActionsAreNative() {
        CockroachOperationsCatalog fixture;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::CockroachDb;
        profile.database="metrics";
        CatalogNode node;
        node.kind="materializedView";
        node.database="metrics";
        node.schema="series";
        node.name=node.object="rollup";
        node.key="191";
        const auto definition=readSourceDefinition(fixture,profile,node,cancellation());
        QVERIFY(definition.sql.startsWith("CREATE MATERIALIZED VIEW"));
        QVERIFY(nodeActions(node,true,profile.driver).contains(NodeAction::EditSource));
        QCOMPARE(materializedViewRefreshSql(profile,node),QString("REFRESH MATERIALIZED VIEW \"series\".\"rollup\""));
        QVERIFY(sourceDropSql(profile,node).startsWith("DROP MATERIALIZED VIEW"));
        node.kind="trigger";
        node.name=node.object="on_write";
        node.key="samples";
        const auto sql=catalogObjectChangeSql(profile,node,CatalogObjectChange::DisableTrigger);
        QCOMPARE(sql,QString("ALTER TABLE \"series\".\"samples\" DISABLE TRIGGER \"on_write\""));
    }

    void polarPublicPackageCallsSelectCatalogSignature() {
        PolarPackageCatalog fixture;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::PolarDbPostgres;
        profile.database="sample";
        CatalogNode package;
        package.database=profile.database;
        package.schema="public";
        package.kind="package";
        package.object=package.name="account_tools";
        const auto cancel=cancellation();
        const auto members=loadPackageMembers(fixture,profile,package,cancel);
        QVERIFY2(members.error.isEmpty(),qPrintable(members.error));
        QCOMPARE(members.nodes.size(),2);
        QVERIFY(members.nodes.front().key!=members.nodes.back().key);
        const auto definition=readPackageMember(fixture,profile,members.nodes.front(),cancel);
        QCOMPARE(definition.creationContext.value("polarMemberOid").toString(),QString("123"));
        QVERIFY(definition.creationContext.value("polarMemberNamedCall").toBool());
        const auto call=postgresRoutineCallSql(definition,{{0,{JdbcRoutineArgumentMode::Value,"101"}}});
        QCOMPARE(call,QString("SELECT * FROM \"public\".\"account_tools\".\"lookup_id\"(\"input_id\" => E'101'::\"pg_catalog\".\"int4\");"));
        QCOMPARE(packageCompileSql(profile,package),QString("ALTER PACKAGE \"public\".\"account_tools\" COMPILE"));
        package.kind="packageSpec";
        QCOMPARE(packageCompileSql(profile,package),QString("ALTER PACKAGE \"public\".\"account_tools\" COMPILE SPECIFICATION"));
        package.kind="packageBody";
        QCOMPARE(packageCompileSql(profile,package),QString("ALTER PACKAGE \"public\".\"account_tools\" COMPILE BODY"));
        QCOMPARE(packageDropSql(profile,package),QString("DROP PACKAGE BODY \"public\".\"account_tools\""));
        requirePolarPackageVersion(fixture,cancel,"2.0.14.22.48.0","编译");
        fixture.release="2.0.14.20.47.0";
        QVERIFY_EXCEPTION_THROWN(requirePolarPackageVersion(fixture,cancel,"2.0.14.22.48.0","编译"),std::runtime_error);
    }

    void db2ObjectMenusAndMaintenanceUseNativeSql() {
        ConnectionProfile profile;
        const auto driver=profile.driver=DatabaseKind::Db2;
        profile.database="SAMPLE";
        QVERIFY(supportsCachedQueryEditing(driver));
        CatalogNode schema;
        schema.kind="schema";
        schema.schema="App";
        schema.database=profile.database;
        const auto schemaActions=nodeActions(schema,true,driver);
        QVERIFY(schemaActions.contains(NodeAction::DatabaseConsole));
        QVERIFY(schemaActions.contains(NodeAction::DropCascade));
        QVERIFY(schemaActions.contains(NodeAction::DumpDatabaseSql));
        auto table=schema;
        table.kind="table";
        table.object=table.name="sales";
        const auto actions=nodeActions(table,true,driver);
        for (const auto action : {NodeAction::ImportTable,NodeAction::ExportTable,NodeAction::DumpTable,
                NodeAction::CopyTable,NodeAction::TablePermissions,NodeAction::MaintainTable,NodeAction::TableModel})
            QVERIFY(actions.contains(action));
        TableTask command;
        command.node=table;
        command.action=TableAction::Truncate;
        QCOMPARE(tableTaskSql(profile,command),QString(R"(TRUNCATE TABLE "App"."sales" RESTRICT WHEN DELETE TRIGGERS IMMEDIATE)"));
        command.action=TableAction::Analyze;
        QCOMPARE(tableTaskSql(profile,command),QString(R"(CALL SYSPROC.ADMIN_CMD('RUNSTATS ON TABLE "App"."sales" AND INDEXES ALL'))"));
        command.action=TableAction::TablePrivileges;
        QVERIFY(tableTaskSql(profile,command).contains("SYSCAT.TABAUTH"));
        auto sequence=table;
        sequence.kind="sequence";
        QCOMPARE(sequenceDropSql(profile,sequence,false),QString(R"(DROP SEQUENCE "App"."sales" RESTRICT)"));
    }

    void db2TablespaceActionsRequireConfirmedStorageAndSafeSettings() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Db2;
        CatalogNode space;
        space.kind="tablespace";
        space.name=space.object="UserData";
        space.detail="大型";
        space.key="7/original";
        space.tableProperties["db2Prefetch"]=256;
        const auto resize=TablespaceAction::ConfigureDb2Growth;
        QVERIFY(!tablespaceActions(profile,space).contains(resize));
        const QVariantList member{0,"DMS",1,1,5242880,0,-1};
        space.tableProperties["db2Growth"]=QVariantList{QVariant(member)};
        QVERIFY(tablespaceActions(profile,space).contains(resize));
        TablespaceRequest change;
        change.action=resize;
        change.autoExtend=true;
        change.db2IncreaseSize="20%";
        change.maxSize="10GB";
        QCOMPARE(tablespaceSql(profile,space,change),QString(R"(ALTER TABLESPACE "UserData" AUTORESIZE YES INCREASESIZE 20 PERCENT MAXSIZE 10 G)"));
        change.db2IncreaseSize="101%";
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile,space,change),std::runtime_error);
        change.action=TablespaceAction::SetDb2Prefetch;
        change.plannerValue="AUTOMATIC";
        QCOMPARE(tablespaceSql(profile,space,change),QString(R"(ALTER TABLESPACE "UserData" PREFETCHSIZE AUTOMATIC)"));
        change.plannerValue="32768";
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile,space,change),std::runtime_error);
    }

    void db2CachedResultsFilterLocallyAndPreserveNativeInsertValues() {
        const auto driver=DatabaseKind::Db2;
        QueryResult result;
        result.columns={"AMOUNT","ENABLED","DATA","DOCUMENT"};
        result.columnTypes={"DECFLOAT","BOOLEAN","VARBINARY","XML"};
        result.rows={{"2.0031E+23",true,QByteArray::fromHex("00f4"),"<doc/>"},
                     {"8",false,QByteArray::fromHex("ffaa"),"<doc/>"}};
        QCOMPARE(filterCachedResult(result,driver,"WHERE enabled = TRUE AND amount > 8",cancellation()),QVector<int>{0});
        const auto sql=exportInsertRows(result,driver,"App","sales",cancellation());
        QVERIFY(sql.contains(R"(INSERT INTO "App"."sales")"));
        QVERIFY(sql.contains("DECFLOAT('2.0031E+23', 34), TRUE, BX'00f4', XMLPARSE(DOCUMENT '<doc/>' PRESERVE WHITESPACE)"));
        result.cellTruncated=true;
        QVERIFY_EXCEPTION_THROWN(exportInsertRows(result,driver,"App","sales",cancellation()),std::runtime_error);
    }

    void openGaussObjectActionsUseNativeSyntaxWithoutChangingJdbcBindings() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::OpenGauss;
        profile.database="sample";
        CatalogNode schema;
        schema.kind="schema";
        schema.schema="App";
        schema.database="sample";
        QVERIFY(supportsCachedSqlWhere(profile.driver));
        QVERIFY(supportsCachedQueryEditing(profile.driver));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Schema,"App",true),QString("DROP SCHEMA \"App\" CASCADE;"));
        QCOMPARE(pgwireDumpArguments(profile.driver,schema,false),
                 QStringList({"--schema","\"App\"","--schema-only"}));
        auto database=schema;
        database.kind="database";
        TablespaceRequest change;
        change.action=TablespaceAction::SetDatabaseDefault;
        change.name="fast";
        change.expectedDefault="pg_default";
        change.expectedDatabase="101";
        QCOMPARE(tablespaceSql(profile,database,change),QString("ALTER DATABASE \"sample\" SET TABLESPACE \"fast\""));
        auto sequence=schema;
        sequence.kind="sequence";
        sequence.name=sequence.object="serial";
        QCOMPARE(sequenceRenameSql(profile,sequence,"next_serial"),QString("ALTER SEQUENCE \"App\".\"serial\" RENAME TO \"next_serial\""));
        PostgresOperationsCatalog fixture;
        SourceDefinition routine;
        routine.exists=true;
        routine.node.kind="procedure";
        routine.node.schema="public";
        routine.node.object="overloaded";
        routine.node.key="67";
        routine.node.tableProperties["packageName"]="operations";
        readPostgresRoutineCall(fixture,profile,routine,cancellation());
        QCOMPARE(routine.parameters.size(),2);
        QVERIFY(fixture.statements.front().contains("p.propackageid<>0 AND NOT p.proisprivate"));
        QVERIFY(fixture.statements.front().contains("CAST(? AS oid)"));
        using Mode=JdbcRoutineArgumentMode;
        const auto call=postgresRoutineCallSql(routine,{{0,{Mode::Value,"2"}},{1,{Mode::Value,"text"}}});
        QCOMPARE(call,QString(R"sql(CALL "public"."operations"."overloaded"(E'2'::"pg_catalog"."int4", E'text'::"pg_catalog"."text");)sql"));

    }

    void mogDbUsesJdbcBindingsAndExactTableIdentity() {
        const auto driver=DatabaseKind::MogDb;
        QVERIFY(supportsDataBrowsing(driver));
        QVERIFY(supportsDataEditing(driver));
        QVERIFY(supportsCachedSqlWhere(driver));
        QVERIFY(supportsCachedQueryEditing(driver));

        CatalogNode table;
        table.kind="table";
        table.database="sample";
        table.schema="public";
        table.object=table.name="items";
        PostgresOperationsCatalog catalog;
        QCOMPARE(queryEditTableIdentity(catalog,table,cancellation(),driver),QString("42/2200/86/110/87"));
        const auto sql=catalog.statements.constLast();
        QVERIFY(sql.contains("d.datname=? AND n.nspname=? AND c.relname=?"));
        QVERIFY(sql.contains("c.parttype='n' AND NOT c.relisshared"));

        QVector<QVariant> bindings;
        TableColumn column;
        column.name="id";
        column.type="integer";
        QCOMPARE(bindDataColumn(bindings,7,driver,column),QString("?"));
        QCOMPARE(bindings,QVector<QVariant>{7});

        ConnectionProfile profile;
        profile.driver=driver;
        profile.jdbcConnectionUrl="jdbc:opengauss://mog.example:5433/sample?sslmode=verify-full";
        const auto url=mogDbJdbcAddress(profile);
        QCOMPARE(url.port(),5433);
        QCOMPARE(url.path(),QString("/sample"));

        const auto root=loadCatalog(catalog,profile,CatalogNode{},cancellation());
        QCOMPARE(root.nodes.front().kind,QString("database"));
        QCOMPARE(root.nodes.front().database,QString("sample"));
        const auto schemas=loadCatalog(catalog,profile,root.nodes.front(),cancellation());
        QCOMPARE(schemas.nodes.size(),2);
        QCOMPARE(schemas.nodes.back().database,QString("sample"));
        QVERIFY(nodeActions(schemas.nodes.back(),true,driver).contains(NodeAction::DatabaseConsole));
        QVERIFY(nodeActions(root.nodes.front(),true,driver).contains(NodeAction::SetDatabaseTablespace));
        QVERIFY_EXCEPTION_THROWN(requirePostgresJdbcDatabase(catalog,"wrong_database",cancellation()),std::runtime_error);

        QVERIFY(supportsSourceDesign(driver,"materializedView"));
        QVERIFY(supportsObjectCompile(driver,"function"));
        QVERIFY(supportsObjectCompile(driver,"trigger"));
        QVERIFY(supportsPackageMembers(driver));
        QVERIFY(!supportsPackageCompile(driver));
        QCOMPARE(debugCapabilities(driver).backend,DebugBackend::OpenGauss);
        const auto dump=pgwireDumpArguments(driver,table,true);
        QCOMPARE(dump,QStringList({"--table","\"public\".\"items\""}));
        gaussTransaction(catalog,TransactionAction::Begin,cancellation());
        gaussTransaction(catalog,TransactionAction::Rollback,cancellation());
        QCOMPARE(catalog.statements.mid(catalog.statements.size()-2),QStringList({"BEGIN","ROLLBACK"}));

        CatalogNode tablespace;
        tablespace.kind = "tablespace";
        tablespace.name = tablespace.object = "data";
        TablespaceRequest quota;
        quota.action = TablespaceAction::ResizeMaxSize;
        quota.maxSize = "9 gb";
        QCOMPARE(tablespaceSql(profile,tablespace,quota),
            QString("ALTER TABLESPACE \"data\" RESIZE MAXSIZE E'9GB'"));
        quota.maxSize.clear();
        QCOMPARE(tablespaceSql(profile,tablespace,quota),
            QString("ALTER TABLESPACE \"data\" RESIZE MAXSIZE UNLIMITED"));
        quota.maxSize = "8192PB";
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile,tablespace,quota),std::runtime_error);

        ServerAccountChange role;
        role.principal.name="reader";
        role.principal.kind=PrincipalKind::User;
        role.password="unpublished-password";
        role.defaultTablespace="data";
        role.temporaryTablespace="work";
        role.tablespaceQuotaMiB=64;
        const auto account=previewServerAccountChange(profile,role);
        QVERIFY(account.contains(" PERM SPACE '64M'"));
        QVERIFY(account.contains("SET default_tablespace"));
        QVERIFY(account.contains("SET temp_tablespaces"));
        QVERIFY(!account.contains(role.password));
    }

    void gaussDbUsesNativeObjectOperations() {
        const auto driver=DatabaseKind::GaussDb;
        ConnectionProfile profile;
        profile.driver=driver;
        profile.database="sample";
        QVERIFY(usesJdbcDriver(driver));
        QVERIFY(!usesNativePostgres(driver));
        QVERIFY(!usesSchemaAtConnection(driver));
        QVERIFY(supportsDataBrowsing(driver));
        QVERIFY(supportsCachedQueryEditing(driver));
        QVERIFY(supportsDatabaseSqlDump(driver,false));

        PostgresOperationsCatalog catalog;
        const auto databases=loadCatalog(catalog,profile,CatalogNode{},cancellation());
        QCOMPARE(std::count_if(databases.nodes.cbegin(),databases.nodes.cend(),
                              [](const auto& node){return node.kind=="database" || node.kind=="tablespaces";}),3);
        QVERIFY(std::any_of(databases.nodes.cbegin(),databases.nodes.cend(),
                            [](const auto& node){return node.kind=="serverAccounts";}));
        const auto database=databases.nodes.front();
        QCOMPARE(database.database,QString("sample"));
        QCOMPARE(database.key,QString("42"));
        const auto databaseActions=nodeActions(database,true,driver);
        QVERIFY(databaseActions.contains(NodeAction::DropNamespace));
        QVERIFY(databaseActions.contains(NodeAction::SetDatabaseTablespace));
        QVERIFY(databaseActions.contains(NodeAction::DatabaseConsole));
        QCOMPARE(pgwireDumpArguments(driver,database,false),QStringList{"--schema-only"});
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"sample"),QString(R"(DROP DATABASE "sample";)"));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"postgres"),std::runtime_error);
        const auto schemas=loadCatalog(catalog,profile,database,cancellation());
        QCOMPARE(schemas.nodes.front().database,database.database);
        QVERIFY_EXCEPTION_THROWN(loadCatalog(catalog,profile,databases.nodes.at(1),cancellation()),std::runtime_error);

        auto materialized=schemas.nodes.front();
        materialized.kind="materializedView";
        materialized.object=materialized.name="daily_usage";
        materialized.tableProperties["incremental"]=true;
        QVERIFY(nodeActions(materialized,true,driver).contains(NodeAction::EditSource));
        QVERIFY(nodeActions(materialized,true,driver).contains(NodeAction::RefreshMaterializedView));
        QCOMPARE(materializedViewRefreshSql(profile,materialized),
            QString(R"(REFRESH INCREMENTAL MATERIALIZED VIEW "public"."daily_usage")"));
        auto view=materialized;
        view.kind="view";
        QVERIFY(nodeActions(view,true,driver).contains(NodeAction::DropCascade));
        QVERIFY(supportsObjectCompile(driver,"trigger"));
        QVERIFY(!supportsSequenceRename(driver));

        auto package=view;
        package.kind="packageBody";
        package.object=package.name="account_tools";
        QVERIFY(supportsPackageCompile(driver));
        QVERIFY(supportsPackageMembers(driver));
        QCOMPARE(packageCompileSql(profile,package),QString(R"(ALTER PACKAGE "public"."account_tools" COMPILE BODY)"));

        CatalogNode tablespace;
        tablespace.kind="tablespace";
        tablespace.name=tablespace.object="archive";
        TablespaceRequest quota;
        quota.action=TablespaceAction::ResizeMaxSize;
        quota.maxSize="2 TiB";
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile,tablespace,quota),std::runtime_error);
        quota.maxSize="2TB";
        QCOMPARE(tablespaceSql(profile,tablespace,quota),QString(R"(ALTER TABLESPACE "archive" RESIZE MAXSIZE E'2TB')"));
        QVERIFY(!tablespacePlannerOptions(driver).contains("effective_io_concurrency"));
    }

    void kingbaseUsesNativeJDBCObjectsAndSpaceQuota() {
        ConnectionProfile profile;
        const auto driver=profile.driver=DatabaseKind::Kingbase;
        profile.database="sample";
        QVERIFY(supportsCachedQueryEditing(driver));
        QVERIFY(supportsDataBrowsing(driver));
        QVERIFY(supportsDatabaseSqlDump(driver,false));
        QVERIFY(supportsDatabaseSqlDump(driver,true));
        QCOMPARE(debugCapabilities(driver).backend,DebugBackend::Postgres);

        PostgresOperationsCatalog catalog;
        const auto databases=loadCatalog(catalog,profile,CatalogNode{},cancellation());
        QCOMPARE(std::count_if(databases.nodes.cbegin(),databases.nodes.cend(),
                              [](const auto& node){return node.kind=="database" || node.kind=="tablespaces";}),3);
        QVERIFY(std::any_of(databases.nodes.cbegin(),databases.nodes.cend(),
                            [](const auto& node){return node.kind=="serverAccounts";}));
        const auto database=databases.nodes.front();
        QCOMPARE(database.key,QString("42"));
        QVERIFY(nodeActions(database,true,driver).contains(NodeAction::DropNamespace));
        QVERIFY(definitionSql(profile,database).contains("sys_catalog.sys_database"));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"sample"),QString(R"(DROP DATABASE "sample";)"));
        const auto schemas=loadCatalog(catalog,profile,database,cancellation());
        QCOMPARE(schemas.nodes.front().database,database.database);
        QVERIFY_EXCEPTION_THROWN(loadCatalog(catalog,profile,databases.nodes.at(1),cancellation()),std::runtime_error);
        auto schema=schemas.nodes.front();
        QVERIFY(definitionSql(profile,schema).contains("sys_catalog.sys_namespace"));
        const auto dump=pgwireDumpArguments(driver,schema,false);
        QVERIFY(dump.contains("--strict-names"));
        QVERIFY(dump.contains("--schema-only"));

        CatalogNode space;
        space.kind="tablespace";
        space.name=space.object="archive";
        space.key="18771";
        space.tableProperties["status"]="ONLINE";
        TablespaceRequest change;
        change.action=TablespaceAction::Offline;
        QCOMPARE(tablespaceSql(profile,space,change),QString(R"(ALTER TABLESPACE "archive" OFFLINE)"));
        change.action=TablespaceAction::ResizeMaxSize;
        change.maxSize="2MB";
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile,space,change),std::runtime_error);
        space.tableProperties["quotaSchema"]="admin tools";
        QCOMPARE(tablespaceSql(profile,space,change),
            QString(R"(SELECT "admin tools".set_space_quota(18771::oid,2097152))"));
        change.maxSize.clear();
        QCOMPARE(tablespaceSql(profile,space,change),QString(R"(CALL "admin tools".remove_space_quota(18771::oid))"));
        QVERIFY(tablespacePlannerOptions(driver).contains("effective_io_concurrency"));

        auto trigger=schema;
        trigger.kind="trigger";
        trigger.name=trigger.object="check_amount";
        trigger.key="payments";
        QVERIFY(triggerDefinitionSql(profile,trigger).contains("sys_catalog.sys_trigger"));
        QVERIFY(supportsObjectCompile(driver,"trigger"));
        auto view=schema;
        view.kind="materializedView";
        view.name=view.object="daily_total";
        QVERIFY(nodeActions(view,true,driver).contains(NodeAction::RefreshMaterializedView));
        QCOMPARE(materializedViewRefreshSql(profile,view),QString(R"(REFRESH MATERIALIZED VIEW "public"."daily_total")"));
    }

    void uxdbUsesNativeCatalogAndCapacitySyntax() {
        ConnectionProfile profile;
        const auto driver=profile.driver=DatabaseKind::UxDb;
        profile.database="sample";
        QVERIFY(supportsDataBrowsing(driver));
        QVERIFY(supportsCachedQueryEditing(driver));
        QVERIFY(supportsDatabaseSqlDump(driver,false));
        QVERIFY(supportsPackageCompile(driver));
        QCOMPARE(debugCapabilities(driver).backend,DebugBackend::Postgres);
        PostgresOperationsCatalog catalog;
        const auto databases=loadCatalog(catalog,profile,CatalogNode{},cancellation());
        QCOMPARE(std::count_if(databases.nodes.cbegin(),databases.nodes.cend(),
                              [](const auto& node){return node.kind=="database" || node.kind=="tablespaces";}),3);
        QVERIFY(std::any_of(databases.nodes.cbegin(),databases.nodes.cend(),
                            [](const auto& node){return node.kind=="serverAccounts";}));
        const auto database=databases.nodes.front();
        QVERIFY(definitionSql(profile,database).contains("ux_catalog.ux_database"));
        QVERIFY(nodeActions(database,true,driver).contains(NodeAction::DatabaseConsole));
        QVERIFY(nodeActions(database,true,driver).contains(NodeAction::SetDatabaseTablespace));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"UXDB"),std::runtime_error);
        const auto schemas=loadCatalog(catalog,profile,database,cancellation());
        QCOMPARE(schemas.nodes.front().database,QString("sample"));
        auto view=schemas.nodes.front();
        view.kind="view";
        view.object=view.name="usage";
        QVERIFY(definitionSql(profile,view).contains("ux_catalog.ux_get_viewdef"));
        QVERIFY(nodeActions(view,true,driver).contains(NodeAction::DropCascade));
        view.kind="materializedView";
        QVERIFY(nodeActions(view,true,driver).contains(NodeAction::RefreshMaterializedView));
        CatalogNode space;
        space.kind="tablespace";
        space.object=space.name="archive";
        TablespaceRequest request;
        request.action=TablespaceAction::ResizeMaxSize;
        request.maxSize="20 GB";
        QCOMPARE(tablespaceSql(profile,space,request),
            QString(R"(ALTER TABLESPACE "archive" SET (max_space_size = E'20G'))"));
        request.maxSize.clear();
        QCOMPARE(tablespaceSql(profile,space,request),
            QString(R"(ALTER TABLESPACE "archive" RESET (max_space_size))"));
        request.maxSize="20PB";
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile,space,request),std::runtime_error);
        QVERIFY(!tablespaceActions(profile,space).contains(TablespaceAction::Offline));
    }

    void highgoObjectsShareTheNativePostgresWorkflows() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::HighGo;
        profile.database="sample";
        const auto kind=profile.driver;
        QVERIFY(usesNativePostgres(kind));
        QVERIFY(supportsDataBrowsing(kind));
        QVERIFY(supportsCachedQueryEditing(kind));
        QVERIFY(supportsBulkTables(kind,"schema"));
        QVERIFY(supportsDatabaseSqlDump(kind,false));
        QCOMPARE(accountEngine(kind),AccountEngine::Postgres);
        QCOMPARE(debugCapabilities(kind).backend,DebugBackend::Postgres);
        CatalogNode root;
        root.kind="database";
        root.database=root.name="sample";
        const auto menu=nodeActions(root,true,kind);
        QVERIFY(menu.contains(NodeAction::DropNamespace));
        QVERIFY(!menu.contains(NodeAction::DropCascade));
        QVERIFY(menu.contains(NodeAction::DumpDatabaseSql));
        QVERIFY(menu.contains(NodeAction::SetDatabaseTablespace));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"sample"),QString(R"(DROP DATABASE U&"sample";)"));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"highgo"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"sample",true),std::runtime_error);
        CatalogNode space;
        space.kind="tablespace";
        space.object=space.name="archive";
        TablespaceRequest request;
        request.action=TablespaceAction::SetPlannerCost;
        request.plannerOption="effective_io_concurrency";
        request.plannerValue="64";
        QCOMPARE(tablespaceSql(profile,space,request),
            QString(R"(ALTER TABLESPACE U&"archive" SET (effective_io_concurrency = 64))"));
        QVERIFY(!tablespaceActions(profile,space).contains(TablespaceAction::Offline));
        CatalogNode pkg;
        pkg.kind="packageBody";
        pkg.schema="OracleCompat";
        pkg.name=pkg.object="ledger";
        QCOMPARE(packageCompileSql(profile,pkg),QString(R"(ALTER PACKAGE U&"OracleCompat".U&"ledger" COMPILE BODY REUSE SETTINGS)"));
        QVERIFY(supportsPackageMembers(kind));
    }

    void nativeGaussWireBindingsAndObjectSyntax_data() {
        QTest::addColumn<int>("databaseKind");
        QTest::newRow("Vastbase") << int(DatabaseKind::Vastbase);
        QTest::newRow("GBase 8c") << int(DatabaseKind::GBase8c);
    }

    void nativeGaussWireBindingsAndObjectSyntax() {
        QFETCH(int,databaseKind);
        ConnectionProfile profile;
        profile.driver=DatabaseKind(databaseKind);
        profile.database="sample";
        const auto driver=profile.driver;
        QVERIFY(usesGaussCatalog(driver));
        QVERIFY(!usesPostgresJdbcBindings(driver));
        QVERIFY(supportsCachedQueryEditing(driver));
        QVERIFY(supportsBulkTables(driver,"tables"));
        QCOMPARE(accountEngine(driver),AccountEngine::Postgres);
        QCOMPARE(debugCapabilities(driver).backend,DebugBackend::OpenGauss);
        CatalogNode root;
        root.kind="database";
        root.name=root.database="sample";
        QVERIFY(nodeActions(root,true,driver).contains(NodeAction::DropNamespace));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"postgres"),std::runtime_error);
        QCOMPARE(pgwireDumpArguments(driver,root,false),QStringList({"--create","--schema-only"}));
        auto view=root;
        view.kind="materializedView";
        view.schema="public";
        view.object=view.name="usage";
        view.tableProperties["incremental"]=true;
        QCOMPARE(materializedViewRefreshSql(profile,view),QString(R"(REFRESH INCREMENTAL MATERIALIZED VIEW "public"."usage")"));
        const auto dump=pgwireDumpArguments(driver,root,false);
        QVERIFY(!dump.contains("--strict-names"));
        CatalogNode space;
        space.kind="tablespace";
        space.name=space.object="archive";
        TablespaceRequest quota;
        quota.action=TablespaceAction::ResizeMaxSize;
        quota.maxSize="8GB";
        QCOMPARE(tablespaceSql(profile,space,quota),
                 driver==DatabaseKind::GBase8c ? QString(R"(ALTER TABLESPACE "archive" RESIZE MAXSIZE E'8GB')")
                                              : QString(R"(ALTER TABLESPACE "archive" RESIZE MAXSIZE E'8G')"));
        if (driver==DatabaseKind::GBase8c) {
            NamespaceDraft draft;
            draft.name="oracle_app";
            draft.sqlCompatibility="A";
            QCOMPARE(namespaceSql(profile,draft),QString(R"(CREATE DATABASE "oracle_app" DBCOMPATIBILITY 'A';)"));
            draft.sqlCompatibility="invalid";
            QVERIFY_EXCEPTION_THROWN(namespaceSql(profile,draft),std::runtime_error);
            CatalogNode folder;
            folder.kind="tablespaces";
            TablespaceRequest create;
            create.action=TablespaceAction::Create;
            create.name=space.name;
            create.relative=true;
            create.location="archive/logs";
            QCOMPARE(tablespaceSql(profile,folder,create),
                     QString(R"(CREATE TABLESPACE "archive" RELATIVE LOCATION E'archive/logs')"));
            QVERIFY(supportsPackageCompile(driver));
            QVERIFY(!supportsPackageBodyDrop(driver));
        }
        ServerAccountChange user;
        user.principal.name="reader";
        user.principal.kind=PrincipalKind::User;
        user.password="unpublished-password";
        user.tablespaceQuotaMiB=64;
        user.defaultTablespace="archive";
        auto preview=previewServerAccountChange(profile,user);
        QVERIFY(preview.contains(" PERM SPACE '64M'"));
        QVERIFY(preview.contains("SET default_tablespace TO E'archive'"));
        QVERIFY(!preview.contains(user.password));

        PostgresOperationsCatalog catalog;
        SourceDefinition routine;
        routine.node=root;
        routine.node.kind="procedure";
        routine.node.name=routine.node.object="overloaded";
        routine.node.schema="public";
        routine.node.key="67";
        routine.exists=true;
        readPostgresRoutineCall(catalog,profile,routine,cancellation());
        QCOMPARE(routine.parameters.size(),2);
        QVERIFY(catalog.statements.join('\n').contains("p.oid=CAST($1 AS oid)"));
        QVERIFY(catalog.statements.join('\n').contains("p.propackageid=0"));
    }

    void mongoDocumentsSupportOfflineFieldConditions() {
        QueryResult result;
        result.columns={"文档"};
        result.rows={{R"({"status":"active","detail":{"total":125},"_id":{"$oid":"507f1f77bcf86cd799439011"}})"},
                     {R"({"status":"active","detail":{"total":12}})"},
                     {R"({"status":"archived","detail":{"total":500}})"}};
        auto cancel=cancellation();
        QCOMPARE(filterCachedDocuments(result,R"({"status":"active","detail.total":{"$gte":100}})",cancel),QVector<int>{0});
        QCOMPARE(filterCachedDocuments(result,R"({"_id":{"$oid":"507f1f77bcf86cd799439011"}})",cancel),QVector<int>{0});
        QCOMPARE(filterCachedDocuments(result,R"({"_id":{"$exists":false}})",cancel),QVector<int>({1,2}));
        QVERIFY_EXCEPTION_THROWN(filterCachedDocuments(result,R"({"status":{"$regex":".*"}})",cancel),std::runtime_error);
    }

    void impalaFunctionReadsExactNativeOverloadAndDropsBySignature() {
        struct ImpalaCatalog final : Database {
            QString serverVersion() override { return "4.5.0"; }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql=="SHOW DATABASES") return mockRows({{"sales","business data"}});
                if (sql=="SHOW FUNCTIONS IN `sales`")
                    return mockRows({{"BIGINT","amount(BIGINT)","NATIVE",true},
                                     {"INT","amount(INT)","NATIVE",true}});
                if (sql=="SHOW CREATE FUNCTION `sales`.`amount`")
                    return mockRows({{"CREATE FUNCTION sales.amount(INT) RETURNS INT LOCATION '/a.so' SYMBOL='intImpl'"},
                        {"CREATE FUNCTION sales.amount(BIGINT) RETURNS BIGINT LOCATION '/b.so' SYMBOL='longImpl'"}});
                return {};
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Impala;
        profile.database="sales";
        const auto cancel=cancellation();
        QCOMPARE(loadCatalog(db,profile,{},cancel).nodes.first().database,QString("sales"));
        CatalogNode folder;
        folder.kind="functions";
        folder.database="sales";
        const auto directory=loadCatalog(db,profile,folder,cancel);
        QCOMPARE(directory.nodes.size(),2);
        const auto source=readImpalaSource(db,profile,directory.nodes.first(),cancel);
        QVERIFY(source.sql.contains("longImpl"));
        QVERIFY(!source.sql.contains("intImpl"));
        QCOMPARE(sourceDropSql(profile,source.node),QString("DROP FUNCTION `sales`.`amount`(BIGINT)"));
        auto staged=source.node;
        staged.object="stage_amount";
        staged=impalaFunctionIdentity(staged,rewriteSourceTarget(source.sql,profile,staged));
        QCOMPARE(sourceDropSql(profile,staged),QString("DROP FUNCTION `sales`.`stage_amount`(BIGINT)"));
    }

    void impalaIcebergEditsVerifyAllVersionsInOneMerge() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Impala;
        TableDefinition table;
        table.node.kind="table";
        table.node.database="warehouse";
        table.node.object="amounts";
        table.node.key="table-identity";
        table.node.tableProperties["impalaIcebergV2"]=true;
        table.engine="ICEBERG";
        TableColumn field;
        field.name="amount";
        field.type="DECIMAL(16,2)";
        table.columns={field};
        QVERIFY(impalaWritableTable(table));
        DataRowChange original;
        original.state=DataRowState::Modified;
        original.original={QString("100.15")};
        original.values={QString("100.20")};
        original.version="686466733A2F2F61/45";
        original.touched={0};
        auto deleted=original;
        deleted.state=DataRowState::Deleted;
        deleted.version="686466733A2F2F61/46";
        const auto sql=impalaMergeEditsSql(profile,table,{original,deleted});
        QVERIFY(sql.startsWith("MERGE INTO `warehouse`.`amounts`"));
        QVERIFY(sql.contains("INPUT__FILE__NAME"));
        QVERIFY(sql.contains("FILE__POSITION"));
        QVERIFY(sql.contains("CASE WHEN v.matched = 2"));
        QVERIFY(sql.contains("DECIMAL(38,0)"));
        QVERIFY(sql.contains("WHEN NOT MATCHED AND s.op = 'I' THEN INSERT VALUES"));
        QVERIFY_EXCEPTION_THROWN(impalaMergeEditsSql(profile,table,{original,original}),std::runtime_error);
        table.node.tableProperties["write.merge.isolation-level"]="snapshot";
        QVERIFY(!impalaWritableTable(table));
    }

    void impalaKuduAndRangerUseNativeGrammar() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Impala;
        TableDefinition draft;
        draft.node.kind="table";
        draft.node.database="analytics";
        draft.node.object="orders";
        draft.engine="KUDU";
        TableColumn field;
        field.name="id";
        field.type="BIGINT";
        field.primaryKey=1;
        field.nullable=false;
        draft.columns={field};
        const auto statements=tableChangeSql(profile,{},draft);
        QCOMPARE(statements.size(),1);
        QVERIFY(statements.front().contains("PRIMARY KEY (`id`)"));
        QVERIFY(statements.front().contains("PARTITION BY HASH (`id`) PARTITIONS 8"));
        QVERIFY(statements.front().endsWith("STORED AS KUDU"));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"analytics",true),
            QString("DROP DATABASE `analytics` CASCADE;"));
        ServerAccountChange change;
        change.action=AccountAction::Grant;
        change.scope=AccountScope::Membership;
        change.principal.name="analyst";
        change.principal.kind=PrincipalKind::Role;
        change.object="data-team";
        QCOMPARE(previewServerAccountChange(profile,change),
            QString("GRANT ROLE `analyst` TO GROUP `data-team`"));
    }

    void kylinProjectScopePreservesDriverOptionsAndBuildsNativeRequests() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Kylin;
        profile.jdbcConnectionUrl="jdbc:kylin:ssl=true;//kylin.example.invalid:7443/sales?timeout=3000";
        const auto endpoint=kylinEndpoint(profile);
        QCOMPARE(endpoint.host,QString("kylin.example.invalid"));
        QCOMPARE(endpoint.project,QString("sales"));
        QCOMPARE(endpoint.port,7443);
        QVERIFY(endpoint.tls);
        const auto finance=scopeKylinProject(profile,"finance");
        QCOMPARE(finance.jdbcConnectionUrl,QString("jdbc:kylin:ssl=true;//kylin.example.invalid:7443/finance?timeout=3000"));
        QCOMPARE(finance.database,QString("finance"));
        QVERIFY_EXCEPTION_THROWN(scopeKylinProject(profile,"../sales"),std::runtime_error);
        CatalogNode table;
        table.kind="table";
        table.database="finance";
        table.schema="SSB";
        table.object="LINE_ORDER";
        KylinTask task{KylinAction::SampleSource,table};
        task.rows=12000;
        const auto sample=kylinActionRequest(finance,task);
        QCOMPARE(sample.method,QByteArray("POST"));
        QCOMPARE(sample.target,QByteArray("/kylin/api/tables/sampling_jobs"));
        QCOMPARE(sample.body.toObject().value("qualified_table_name").toString(),QString("SSB.LINE_ORDER"));
        QCOMPARE(sample.body.toObject().value("rows").toInt(),12000);
        task.action=KylinAction::SetTableAccess;
        task.name="BI & analytics";
        task.group=true;
        task.enabled=false;
        const auto revoke=kylinActionRequest(finance,task);
        QCOMPARE(revoke.target,QByteArray("/kylin/api/acl/sid/Group/BI%20%26%20analytics?project=finance"));
        const auto tables=revoke.body.toArray().at(0).toObject().value("tables").toArray();
        QCOMPARE(tables.size(),1);
        QVERIFY(!tables.at(0).toObject().value("authorized").toBool());
        QCOMPARE(tables.at(0).toObject().value("table_name").toString(),QString("LINE_ORDER"));
        KylinTask view{KylinAction::CreateView,{}};
        view.name="weekly";
        view.sql="SELECT * FROM \"SSB\".\"LINE_ORDER\"";
        const auto create=kylinActionRequest(finance,view);
        QVERIFY(create.body.toObject().value("sql").toString().startsWith("CREATE LOGICAL VIEW `weekly` AS SELECT"));
        view.sql="SELECT 1; DROP TABLE T";
        QVERIFY_EXCEPTION_THROWN(kylinActionRequest(finance,view),std::runtime_error);
        QCOMPARE(parseKylinEnvelope(200,R"({"code":"000","data":[1]})").toArray().size(),1);
        QVERIFY_EXCEPTION_THROWN(parseKylinEnvelope(200,R"({"code":"403","msg":"Denied"})"),std::runtime_error);
    }

    void inceptorRequiresVerifiedStorageForTransactionalWrites() {
        struct Catalog final : Database {
            QString storage="ORC_TRANSACTION";
            QString tableType="MANAGED_TABLE";
            QString serverVersion() override { return "Inceptor 9.5"; }
            QStringList tables() override { return {"events"}; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql.startsWith("DESCRIBE FORMATTED ")) return mockRows({
                    {"id","BIGINT",""}, {"message","STRING",""},
                    {"# Detailed Table Information","",""},
                    {"Table Type:",tableType,""}, {"CreateTime:","2026-01-02 03:04:05",""}
                });
                if (sql.startsWith("SHOW TBLPROPERTIES ")) return {};
                if (sql.startsWith("SHOW CREATE TABLE "))
                    return mockRows({{"CREATE TABLE events (id BIGINT, message STRING) STORED AS "+storage}});
                QTest::qFail("Unexpected catalog query",__FILE__,__LINE__);
                return {};
            }
            QueryResult jdbcMetadata(JdbcMetadata kind,const QString&,const QString&,QueryLimits,
                                     const Cancellation&) override {
                if (kind!=JdbcMetadata::PrimaryKeys)
                    QTest::qFail("Unexpected JDBC metadata query",__FILE__,__LINE__);
                return {};
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Inceptor;
        profile.database="analytics";
        CatalogNode node;
        node.kind="table";
        node.object=node.name="events";
        auto table=readTranswarpTable(db,profile,node,cancellation(),false);
        QCOMPARE(table.engine,QString("TORC"));
        QCOMPARE(table.node.key,QString("2026-01-02 03:04:05"));
        QCOMPARE(transwarpQualifiedName(profile,node),QString("`analytics`.`events`"));
        QCOMPARE(transwarpTransactionType(profile.driver,table),QString("inceptor"));
        table.columns[0].primaryKey=1;
        table.node.tableProperties["inceptorBuckets"]=12;
        QVERIFY(createTableSql(profile,table).contains("CLUSTERED BY (`id`) INTO 12 BUCKETS STORED AS ORC_TRANSACTION"));
        db.tableType="EXTERNAL_TABLE";
        QVERIFY(transwarpTransactionType(profile.driver,readTranswarpTable(db,profile,node,cancellation(),false)).isEmpty());
        db.tableType="MANAGED_TABLE";
        db.storage="ORC";
        QVERIFY(transwarpTransactionType(profile.driver,readTranswarpTable(db,profile,node,cancellation(),false)).isEmpty());
        BulkTableInventory inventory;
        inventory.tables<<table.node;
        inventory.tables[0].tableProperties["transwarpTransactionType"]="inceptor";
        const auto plan=planBulkTables(profile,inventory,BulkTableAction::DeleteRows);
        QVERIFY2(plan.blockers.isEmpty(),qPrintable(plan.blockers.join('\n')));
        QCOMPARE(plan.transaction,QString("BEGIN TRANSACTION"));
        QCOMPARE(plan.statements,QStringList{"DELETE FROM `analytics`.`events`"});
        QCOMPARE(plan.dependencyProof[0][1],table.node.key);
        inventory.tables[0].tableProperties["transwarpTransactionType"]=QString{};
        QVERIFY(!planBulkTables(profile,inventory,BulkTableAction::DeleteRows).blockers.isEmpty());
    }

    void inceptorGlobalIndexReplacementKeepsExistingIndexUntilCreateSucceeds() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Inceptor;
        profile.database="analytics";
        TableDefinition table;
        table.exists=true;
        table.engine="HYPERBASE";
        table.node.kind="table";
        table.node.object="records";
        table.columns<<TableColumn{"id","id","STRING"}<<TableColumn{"label","label","STRING"};
        TableObject oldIndex;
        oldIndex.name=oldIndex.originalName="label_old";
        oldIndex.expression="label(16)";
        oldIndex.method="GLOBAL";
        table.objects<<oldIndex;
        auto edited=table;
        edited.objects[0].name="label_new";
        edited.objects[0].expression="label(24)";
        QVERIFY(tableObjectDrops(profile,table,edited).isEmpty());
        const QStringList replacements{
            "CREATE GLOBAL INDEX `label_new` ON `analytics`.`records` (`label`(24))",
            "DROP INDEX `label_old` ON `analytics`.`records`"
        };
        QCOMPARE(tableObjectCreates(profile,table,edited),replacements);
        edited.objects[0].name=oldIndex.name;
        QVERIFY_EXCEPTION_THROWN(tableObjectCreates(profile,table,edited),std::runtime_error);
        edited.objects[0].name="label_new";
        edited.objects[0].expression="id(24)";
        QVERIFY_EXCEPTION_THROWN(tableObjectCreates(profile,table,edited),std::runtime_error);
        table.engine="HYPERDRIVE";
        table.objects.clear();
        edited=table;
        edited.columns.removeLast();
        QCOMPARE(tableChangeSql(profile,table,edited),
                 QStringList{"ALTER TABLE `analytics`.`records` DELETE COLUMNS (`label`)"});
    }

    void argodbHolodeskUsesRowkeyAndDoesNotMixTransactionManagers() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::ArgoDb;
        profile.database="analytics";
        TableDefinition table;
        table.node.kind="table";
        table.node.schema="analytics";
        table.node.object="events";
        table.node.detail="MANAGED_TABLE";
        table.node.key="stable-table";
        table.engine="HOLODESK";
        table.columns<<TableColumn{"id","id","BIGINT"}<<TableColumn{"payload","payload","STRING"};
        table.columns[0].primaryKey=1;
        const auto ddl=createTableSql(profile,table);
        QVERIFY(ddl.contains("CLUSTERED BY (`id`) STORED AS HOLODESK"));
        QVERIFY(ddl.contains("'holodesk.rowkey'='id'"));
        QVERIFY(ddl.contains("'holodesk.rowkey.strategy'='conflict'"));
        QVERIFY(!ddl.contains("PRIMARY KEY"));
        QCOMPARE(transwarpTransactionType(profile.driver,table),QString("holodesk"));
        table.node.tableProperties["holodesk.rowkey"]="ID";
        QCOMPARE(argoRowKey(table),QStringList{"id"});
        QVERIFY(!argoInsertRejectsDuplicates(table));
        table.node.tableProperties["holodesk.rowkey.strategy"]="conflict";
        QVERIFY(argoInsertRejectsDuplicates(table));
        BulkTableInventory inventory;
        table.node.tableProperties["transwarpTransactionType"]="holodesk";
        inventory.tables<<table.node;
        const auto plan=planBulkTables(profile,inventory,BulkTableAction::DeleteRows);
        QCOMPARE(plan.beforeTransaction,QStringList{"SET transaction.type=holodesk"});
        QCOMPARE(plan.statements,QStringList{"DELETE FROM TABLE `analytics`.`events`"});
        auto torc=table.node;
        torc.object="torc_events";
        torc.tableProperties["transwarpTransactionType"]="inceptor";
        inventory.tables<<torc;
        QVERIFY(!planBulkTables(profile,inventory,BulkTableAction::DeleteRows).blockers.isEmpty());
    }

    void argodbMaterializedViewV2UsesTheNativeViewCommands() {
        struct Catalog final : Database {
            QString serverVersion() override { return "ArgoDB 6.1"; }
            QStringList tables() override { return {"reports"}; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql.contains("system.table_parameters_v"))
                    return mockRows({{"reports","mv_store"}});
                if (sql.contains("system.materialized_views_v"))
                    return mockRows({{"legacy_report"}});
                if (sql.startsWith("SHOW CREATE TABLE "))
                    return mockRows({{"CREATE VIEW `analytics`.`reports` WITH MATERIALIZED AS SELECT 1"}});
                QTest::qFail("Unexpected ArgoDB view query",__FILE__,__LINE__);
                return {};
            }
            QueryResult jdbcMetadata(JdbcMetadata kind,const QString&,const QString&,QueryLimits,
                                     const Cancellation&) override {
                if (kind!=JdbcMetadata::Tables) {
                    QTest::qFail("Unexpected catalog operation",__FILE__,__LINE__);
                    return {};
                }
                auto result=mockRows({{"analytics","reports","VIEW",""},{"analytics","plain","VIEW",""}});
                result.columns={"TABLE_SCHEM","TABLE_NAME","TABLE_TYPE","REMARKS"};
                return result;
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::ArgoDb;
        profile.database="analytics";
        CatalogNode folder;
        folder.kind="materializedViews";
        folder.schema="analytics";
        const auto cancel=cancellation();
        const auto materialized=loadTranswarpCatalog(db,profile,folder,cancel);
        QVERIFY2(materialized.error.isEmpty(),qPrintable(materialized.error));
        QCOMPARE(materialized.nodes.size(),2);
        const auto node=materialized.nodes.front();
        QCOMPARE(node.object,QString("reports"));
        QVERIFY(node.tableProperties.value("argoMaterializedV2").toBool());
        QCOMPARE(materializedViewRefreshSql(profile,node),QString("ALTER VIEW `analytics`.`reports` REBUILD"));
        QCOMPARE(sourceDropSql(profile,node),QString("DROP VIEW `analytics`.`reports`"));
        QCOMPARE(catalogObjectChangeSql(profile,node,CatalogObjectChange::SetMaterializedViewRefreshMode,"DEFERRED"),
                 QString("ALTER VIEW `analytics`.`reports` REFRESH DEFERRED"));
        const auto definition=readSourceDefinition(db,profile,node,cancel);
        QVERIFY(definition.sql.contains("WITH MATERIALIZED"));
        QVERIFY(sourceTemplate(profile,node).startsWith("CREATE VIEW"));
        folder.kind="views";
        const auto plain=loadTranswarpCatalog(db,profile,folder,cancel);
        QVERIFY2(plain.error.isEmpty(),qPrintable(plain.error));
        QCOMPARE(plain.nodes.size(),1);
        QCOMPARE(plain.nodes.front().object,QString("plain"));
    }

    void argodbFineGrainedIndexIsAddressedByColumn() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::ArgoDb;
        profile.database="analytics";
        TableDefinition before;
        before.exists=true;
        before.node.kind="table";
        before.node.object="events";
        before.engine="HOLODESK";
        before.columns<<TableColumn{"country","country","STRING"}<<TableColumn{"city","city","STRING"};
        TableObject index;
        index.name=index.originalName="country";
        index.expression="`country`";
        index.columns={"country"};
        index.method="FINE-GRAINED";
        before.objects<<index;
        auto after=before;
        after.objects[0].name="city";
        after.objects[0].expression="`city`";
        const QStringList changes{
            "ALTER TABLE `analytics`.`events` ADD FINE-GRAINED INDEX (`city`)",
            "ALTER TABLE `analytics`.`events` DROP FINE-GRAINED INDEX (`country`)"
        };
        QVERIFY(tableObjectDrops(profile,before,after).isEmpty());
        QCOMPARE(tableObjectCreates(profile,before,after),changes);
        after.columns[0].primaryKey=1;
        QVERIFY_EXCEPTION_THROWN(tableObjectCreates(profile,before,after),std::runtime_error);
    }

    void redisConsoleReplayPolicyKeepsWritesOutOfReadCommands() {
        const auto read=[](const QString& command) {
            const auto parsed=parseRedisCommand(command);
            return parsed.error.isEmpty() && isRedisReadCommand(parsed.arguments);
        };
        QVERIFY(read("GET \"binary\\x00key\""));
        QVERIFY(read("xinfo stream feed"));
        QVERIFY(read("CLIENT INFO"));
        QVERIFY(!read("CLIENT KILL ID 5"));
        QVERIFY(!read("ACL SETUSER demo on"));
        QVERIFY(!read("FLUSHDB"));
        QVERIFY(!read("SLOWLOG RESET"));
        QVERIFY(!read("# comment"));
        for (const auto engine:{DatabaseKind::Redis,DatabaseKind::Valkey}) {
            const auto actions=nodeActions("redisDatabase",true,engine);
            QVERIFY(actions.contains(NodeAction::SearchDatabase));
            QVERIFY(actions.contains(NodeAction::NamespaceProperties));
            QVERIFY(actions.contains(NodeAction::DumpDatabaseSql));
            QVERIFY(!actions.contains(NodeAction::DropNamespace));
        }
    }

    void valkeyClusterSupportsNumberedDatabasesOnlyOnSupportedVersions() {
        QVERIFY(supportsClusterLogicalDatabases(DatabaseKind::Valkey,"9.0.0"));
        QVERIFY(supportsClusterLogicalDatabases(DatabaseKind::Valkey,"9.2.1"));
        QVERIFY(!supportsClusterLogicalDatabases(DatabaseKind::Valkey,"8.1.5"));
        QVERIFY(!supportsClusterLogicalDatabases(DatabaseKind::Valkey,{}));
        QVERIFY(!supportsClusterLogicalDatabases(DatabaseKind::Redis,"9.0.0"));
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Valkey;
        profile.host="cluster.example.invalid";
        profile.port=6379;
        profile.database="4";
        profile.redis.mode=RedisMode::Cluster;
        validateConnectionOptions(profile);
        profile.driver=DatabaseKind::Redis;
        QVERIFY_EXCEPTION_THROWN(validateConnectionOptions(profile),std::runtime_error);
        profile.driver=DatabaseKind::Valkey;
        profile.redis.mode=RedisMode::Sentinel;
        profile.redis.sentinelMaster="primary";
        validateConnectionOptions(profile);
        profile.redis.sentinelMaster.clear();
        QVERIFY_EXCEPTION_THROWN(validateConnectionOptions(profile),std::runtime_error);
    }

    void kylinCatalogReadsOnlySupportedJdbcMetadata() {
        struct Catalog final : Database {
            QVector<JdbcMetadata> requests;
            QString serverVersion() override { return "5.0.4"; }
            QStringList tables() override { return {"ORDERS"}; }
            QueryResult execute(const QString&,QueryLimits,const Cancellation&) override {
                QTest::qFail("Kylin structure reads depend on JDBC metadata",__FILE__,__LINE__);
                return {};
            }
            QueryResult jdbcMetadata(JdbcMetadata kind,const QString&,const QString&,
                                     QueryLimits,const Cancellation&) override {
                requests<<kind;
                switch (kind) {
                case JdbcMetadata::Schemas: {
                    auto result=mockRows({{"SALES"}});
                    result.columns={"TABLE_SCHEM"};
                    return result;
                }
                case JdbcMetadata::Tables: {
                    auto result=mockRows({{"SALES","ORDERS","TABLE","Order source"}});
                    result.columns={"TABLE_SCHEM","TABLE_NAME","TABLE_TYPE","REMARKS"};
                    return result;
                }
                case JdbcMetadata::Columns: {
                    auto result=mockRows({{"SALES","ORDERS","ORDER_NO","VARCHAR",1,1,"Source order number"}});
                    result.columns={"TABLE_SCHEM","TABLE_NAME","COLUMN_NAME","TYPE_NAME","NULLABLE","ORDINAL_POSITION","REMARKS"};
                    return result;
                }
                default:
                    QTest::qFail("Kylin must avoid optional JDBC metadata methods",__FILE__,__LINE__);
                    return {};
                }
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Kylin;
        profile.jdbcConnectionUrl="jdbc:kylin://kylin.example.invalid:7070/sales";
        profile=scopeKylinProject(profile,{});
        const auto cancel=cancellation();
        CatalogNode project;
        project.kind="database";
        project.name=project.database="sales";
        const auto structure=loadKylinCatalog(db,profile,project,cancel);
        QVERIFY2(structure.error.isEmpty(),qPrintable(structure.error));
        QCOMPARE(structure.nodes.front().schema,QString("SALES"));
        auto tables=structure.nodes.front();
        tables.kind="tables";
        const auto list=loadKylinCatalog(db,profile,tables,cancel);
        QVERIFY2(list.error.isEmpty(),qPrintable(list.error));
        QCOMPARE(list.nodes.size(),1);
        const auto table=readKylinTable(db,profile,list.nodes.front(),cancel);
        QCOMPARE(table.columns.front().name,QString("ORDER_NO"));
        QCOMPARE(kylinQualifiedName(table.node),QString("\"SALES\".\"ORDERS\""));
        QVERIFY(supportsDataBrowsing(profile.driver));
        QVERIFY(!supportsDataEditing(profile.driver));
        auto snapshot=collectKylinMetadata(db,profile,"SALES",cancel);
        QCOMPARE(snapshot.database,QString("sales"));
        QCOMPARE(snapshot.objects.front().comments,QString("Order source"));
        QCOMPARE(snapshot.objects.front().columns.front().comments,QString("Source order number"));
        QVERIFY(!db.requests.contains(JdbcMetadata::PrimaryKeys));
    }

    void kyuubiObjectToolsRequireTheSparkBackend() {
        struct Gateway final : Database {
            bool spark=false;
            QStringList commands;
            QString serverVersion() override { return "Apache Kyuubi"; }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                commands<<sql;
                if (sql=="SHOW CURRENT NAMESPACE") {
                    if (!spark) {
                        QueryResult result;
                        result.error="Unsupported statement";
                        return result;
                    }
                    auto result=mockRows({{"spark_catalog","sales"}});
                    result.columns={"catalog","namespace"};
                    return result;
                }
                if (sql=="SHOW CATALOGS") return mockRows({{"spark_catalog"}});
                if (sql=="SHOW NAMESPACES IN `spark_catalog`") return mockRows({{"sales"}});
                return {};
            }
        } gateway;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Kyuubi;
        profile.database="default";
        const auto cancel=cancellation();
        profile.jdbcConnectionUrl="jdbc:hive2://example.invalid:10009/default#kyuubi.engine.type=TRINO";
        QCOMPARE(configuredKyuubiEngine(profile),QString("TRINO"));
        QVERIFY(!kyuubiSparkSession(gateway,profile,cancel));
        QVERIFY(gateway.commands.isEmpty());
        profile.jdbcConnectionUrl+=";kyuubi.engine.type=SPARK_SQL";
        QCOMPARE(configuredKyuubiEngine(profile),QString("UNKNOWN"));
        profile.jdbcConnectionUrl="jdbc:hive2://example.invalid:10009/default";
        QVERIFY(!kyuubiSparkSession(gateway,profile,cancel));
        QCOMPARE(gateway.commands,QStringList{"SHOW CURRENT NAMESPACE"});
        gateway.spark=true;
        const auto catalogs=loadCatalog(gateway,profile,{},cancel);
        QCOMPARE(catalogs.nodes.size(),1);
        const auto catalog=catalogs.nodes.front();
        const auto schemas=loadCatalog(gateway,profile,catalog,cancel);
        QCOMPARE(schemas.nodes.size(),1);
        auto schema=schemas.nodes.front();
        QVERIFY(nodeActions(schema,false,profile.driver).contains(NodeAction::NewTable));
        schema.tableProperties.clear();
        QVERIFY(!nodeActions(schema,false,profile.driver).contains(NodeAction::NewTable));
        const auto scoped=scopeDatabase(profile,catalog);
        QCOMPARE(scoped.database,QString("spark_catalog"));
        QCOMPARE(scoped.sparkJdbcSchema,QString("default"));
        QCOMPARE(scoped.jdbcConnectionUrl,profile.jdbcConnectionUrl);
        auto table=schemas.nodes.front();
        table.kind="table";
        table.object="orders";
        QCOMPARE(previewSql(profile,table),QString("SELECT * FROM `spark_catalog`.`sales`.`orders` LIMIT 100;"));
        gateway.spark=false;
        QVERIFY(!loadCatalog(gateway,profile,catalog,cancel).error.isEmpty());
        QCOMPARE(metadataDatabase(profile,{}),QString());
        auto nonSpark=profile;
        nonSpark.jdbcConnectionUrl+="#kyuubi.engine.type=TRINO";
        QVERIFY(metadataIdentity(profile)!=metadataIdentity(nonSpark));
        QCOMPARE(dropNamespaceSql(scoped,NamespaceKind::Schema,"sales",true),
            QString("DROP NAMESPACE `spark_catalog`.`sales` CASCADE;"));
    }

    void sparkCatalogPreservesScopeAndFiltersTemporaryViews() {
        struct SparkCatalog final : Database {
            QString serverVersion() override { return "Spark SQL 3.5.8"; }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql=="SHOW CATALOGS") return mockRows({{"spark_catalog"},{"iceberg"}});
                if (sql=="SHOW NAMESPACES IN `spark_catalog`") return mockRows({{"sales.with.dot"}});
                if (sql=="SHOW VIEWS IN `spark_catalog`.`sales.with.dot`") {
                    auto result=mockRows({{"sales.with.dot","sales_view",false},{"","temp_view",true}});
                    result.columns={"namespace","viewName","isTemporary"};
                    return result;
                }
                if (sql=="SHOW TABLES IN `spark_catalog`.`sales.with.dot`") {
                    auto result=mockRows({{"sales.with.dot","orders",false},{"sales.with.dot","sales_view",false},
                        {"","temp_view",true}});
                    result.columns={"namespace","tableName","isTemporary"};
                    return result;
                }
                return {};
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::SparkSql;
        profile.database="default";
        const auto cancel=cancellation();
        const auto catalogs=loadCatalog(db,profile,{},cancel);
        QCOMPARE(catalogs.nodes.size(),2);
        const auto schemas=loadCatalog(db,profile,catalogs.nodes.front(),cancel);
        QCOMPARE(schemas.nodes.size(),1);
        auto tables=schemas.nodes.front();
        tables.kind="tables";
        const auto visible=loadCatalog(db,profile,tables,cancel);
        QCOMPARE(visible.nodes.size(),1);
        QCOMPARE(visible.nodes.front().object,QString("orders"));
        QCOMPARE(sparkQualifiedName(profile,visible.nodes.front()),QString("`spark_catalog`.`sales.with.dot`.`orders`"));
        CatalogNode view;
        view.kind="view";
        view.database="spark_catalog";
        view.schema="sales.with.dot";
        view.object="summary";
        QCOMPARE(rewriteSourceTarget("CREATE VIEW `spark_catalog`.`sales.with.dot`.`old_view` AS SELECT 1",profile,view),
            QString("CREATE VIEW `spark_catalog`.`sales.with.dot`.`summary` AS SELECT 1"));
        const auto scoped=scopeSparkCatalog(profile,"iceberg");
        QCOMPARE(scoped.database,QString("iceberg"));
        QCOMPARE(scoped.sparkJdbcSchema,QString("default"));
        QCOMPARE(dropNamespaceSql(scoped,NamespaceKind::Schema,"sales.with.dot",true),
            QString("DROP NAMESPACE `iceberg`.`sales.with.dot` CASCADE;"));
    }

    void sparkDeltaWritesGuardRowVersionAndOriginalValue() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::SparkSql;
        TableDefinition table;
        table.node.kind="table";
        table.node.database="spark_catalog";
        table.node.schema="sales";
        table.node.object="inventory";
        table.node.key="table-uuid";
        table.node.tableProperties["sparkDeltaRowTracking"]=true;
        table.engine="DELTA";
        TableColumn field;
        field.name="amount";
        field.type="DECIMAL(16,2)";
        table.columns={field};
        QVERIFY(sparkWritableTable(table));
        DataRowChange row;
        row.state=DataRowState::Modified;
        row.original={QString("1000000000000.25")};
        row.values={QString("1000000000000.75")};
        row.version="14/23";
        row.touched={0};
        const auto sql=sparkMergeEditsSql(profile,table,{row});
        QVERIFY(sql.startsWith("MERGE INTO `spark_catalog`.`sales`.`inventory`"));
        QVERIFY(sql.contains("t._metadata.row_commit_version"));
        QVERIFY(sql.contains("t.`amount` <=> s.before_0"));
        QVERIFY(sql.contains("raise_error("));
        QVERIFY(!sql.contains("ROW__ID"));
        row.version="14/23/45";
        QVERIFY_EXCEPTION_THROWN(sparkMergeEditsSql(profile,table,{row}),std::runtime_error);
        table.node.tableProperties["sparkDeltaRowTracking"]=false;
        QVERIFY(!sparkWritableTable(table));
    }

    void sparkCreatesDeltaWithCheckAndUsesNativeChangeSyntax() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::SparkSql;
        TableDefinition draft;
        draft.node.kind="table";
        draft.node.database="spark_catalog";
        draft.node.schema="sales";
        draft.node.object="orders";
        draft.engine="DELTA";
        draft.node.tableProperties["sparkDeltaRowTracking"]=true;
        TableColumn field;
        field.name="quantity";
        field.type="BIGINT";
        draft.columns={field};
        TableObject check;
        check.kind=TableObjectKind::Check;
        check.name="valid_quantity";
        check.expression="quantity >= 0";
        draft.objects={check};
        const auto statements=tableChangeSql(profile,{},draft);
        QCOMPARE(statements.size(),2);
        QVERIFY(statements[0].contains("USING DELTA TBLPROPERTIES ('delta.enableRowTracking'='true')"));
        QVERIFY(statements[1].contains("ADD CONSTRAINT `valid_quantity` CHECK (quantity >= 0)"));
        draft.exists=true;
        draft.columns[0].originalName="quantity";
        draft.objects[0].originalName=check.name;
        auto changed=draft;
        changed.columns[0].comment="Order quantity";
        const auto diff=tableChangeSql(profile,draft,changed);
        QCOMPARE(diff,QStringList{"ALTER TABLE `spark_catalog`.`sales`.`orders` ALTER COLUMN `quantity` COMMENT 'Order quantity'"});
    }

    void hiveNativeCatalogUsesSchemaAndParsesAcidAttributes() {
        struct HiveCatalog final : Database {
            QString serverVersion() override { return "4.0.1"; }
            QStringList tables() override { return {}; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                if (sql=="SHOW DATABASES") return mockRows({{"default"},{"sales"}});
                if (sql=="DESCRIBE FORMATTED `sales`.`orders`")
                    return mockRows({{"# col_name","data_type","comment"},{"id","bigint","identifier"},
                        {"amount","decimal(18,2)","total"},{"# Detailed Table Information"},
                        {"CreateTime:","2026-12-06 12:00:01"},{"Table Type:","MANAGED_TABLE"},
                        {"InputFormat:","org.apache.hadoop.hive.ql.io.orc.OrcInputFormat"},{"Bucket Columns:","[id]"},
                        {"# Primary Key"},{"Constraint Name:","orders_pk"},{"Column Name:","id"},
                        {"# Foreign Keys"},{"Constraint Name:","orders_ref"},
                        {"Parent Column Name:sales.products.id","Column Name:id","Key Sequence:1"},
                        {"# Unique Constraints"},{"Constraint Name:","orders_amount_key"},
                        {"Column Name:amount","Key Sequence:1"},
                        {"# Not Null Constraints"},{"Constraint Name:","orders_nn"},{"Column Name:","id"},
                        {"# Default Constraints"},{"Constraint Name:","orders_amount_def"},
                        {"Column Name:amount","Default Value:0"}});
                if (sql=="SHOW TBLPROPERTIES `sales`.`orders`") return mockRows({{"transactional","true"}});
                if (sql=="SHOW CREATE TABLE `sales`.`orders`")
                    return mockRows({{"CREATE TABLE `orders` ("},{"`id` BIGINT, `amount` DECIMAL(18,2))"},{"STORED AS ORC"}});
                return {};
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Hive;
        profile.database="default";
        const auto token=cancellation();
        const auto root=loadCatalog(db,profile,{},token);
        QVERIFY(std::any_of(root.nodes.cbegin(),root.nodes.cend(),
                            [](const auto& node){return node.kind=="schema" && node.schema=="sales";}));
        QVERIFY(std::any_of(root.nodes.cbegin(),root.nodes.cend(),
                            [](const auto& node){return node.kind=="serverAccounts";}));
        CatalogNode node;
        node.kind="table";
        node.object=node.name="orders";
        node.schema="sales";
        const auto table=readHiveTable(db,profile,node,token,true);
        QCOMPARE(table.columns.size(),2);
        QCOMPARE(table.columns[0].primaryKey,1);
        QVERIFY(!table.columns[0].nullable);
        QCOMPARE(table.columns[1].defaultExpression,QString("0"));
        QCOMPARE(table.objects.size(),2);
        QCOMPARE(table.node.tableProperties.value("hiveBucketColumns").toStringList(),QStringList{"id"});
        QVERIFY(hiveWritableTable(table));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Schema,"sales",true),
            QString("DROP DATABASE `sales` CASCADE;"));
        QVERIFY(supportsBulkTables(profile.driver,"schema"));
    }

    void hiveMergeGuardsOriginalRowsAndUsesOneNativeStatement() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Hive;
        TableDefinition table;
        table.node.kind="table";
        table.node.schema="sales";
        table.node.object="orders";
        table.node.detail="MANAGED_TABLE";
        table.node.key="2026-12-06 12:00:01";
        table.node.tableProperties={{"transactional","true"},{"hiveBucketColumns",QStringList{"id"}}};
        table.engine="ORC";
        TableColumn id,amount;
        id.name="id";
        id.type="BIGINT";
        amount.name="amount";
        amount.type="DECIMAL(18,2)";
        amount.defaultExpression="0";
        table.columns={id,amount};
        DataRowChange row;
        row.state=DataRowState::Modified;
        row.original={qint64(4294967296),QString("1234567890123.45")};
        row.values={row.original[0],QVariant{}};
        row.touched={1};
        row.defaulted={1};
        row.version="123/456/7";
        const auto sql=hiveMergeEditsSql(profile,table,{row});
        QVERIFY(sql.startsWith("MERGE INTO `sales`.`orders`"));
        QVERIFY(sql.contains("t.ROW__ID.writeid"));
        QVERIFY(sql.contains("t.`amount` <=> s.before_1"));
        QVERIFY(sql.contains("0 AS after_1"));
        QVERIFY(sql.contains("THEN UPDATE SET `amount`"));
        QVERIFY(sql.contains("assert_true(s.op = 'I')"));
        QVERIFY(!sql.contains("UPDATE SET `id`"));
        QVERIFY_EXCEPTION_THROWN(hiveMergeEditsSql(profile,table,{row,row}),std::runtime_error);
        row.touched.insert(0);
        QVERIFY_EXCEPTION_THROWN(hiveMergeEditsSql(profile,table,{row}),std::runtime_error);
    }

    void hiveExportsAndGrantsUseNativeGrammar() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Hive;
        profile.database="sales";
        QueryResult rows;
        rows.columns={"id","payload"};
        rows.columnTypes={"BIGINT","BINARY"};
        rows.rows={{qint64(12345678901234567LL),QByteArray::fromHex("0080ff")}};
        const auto sql=exportResult(rows,ResultExportFormat::Sql,profile.driver,"orders");
        QVERIFY(sql.contains("INSERT INTO `orders` (`id`, `payload`) SELECT"));
        QVERIFY(sql.contains("12345678901234567"));
        QVERIFY(sql.contains("UNHEX('0080ff')"));
        ServerAccountChange change;
        change.action=AccountAction::Grant;
        change.scope=AccountScope::Relation;
        change.principal.name="reader";
        change.principal.kind=PrincipalKind::Role;
        change.schema="sales";
        change.object="orders";
        change.privilege="SELECT";
        change.option=true;
        QCOMPARE(previewServerAccountChange(profile,change),
            QString("GRANT SELECT ON TABLE `sales`.`orders` TO ROLE `reader` WITH GRANT OPTION"));
        change.privilege="REFERENCES";
        QVERIFY_EXCEPTION_THROWN(previewServerAccountChange(profile,change),std::runtime_error);
    }

    void databricksUnityCatalogSeparatesTablesViewsAndNativeScopes() {
        struct Catalog final : Database {
            QStringList seen;
            QString serverVersion() override { return "Databricks SQL"; }
            QStringList tables() override { return {"order_detail"}; }
            QueryResult execute(const QString& sql,QueryLimits,const Cancellation&) override {
                seen<<sql;
                if (sql=="SHOW CATALOGS") return mockRows({{"main"},{"hive_metastore"}});
                if (sql.startsWith("SELECT table_schema,table_name,table_type"))
                    return mockRows({{"sales","order_detail","MANAGED","orders","admin","2026-12-06","DELTA"},
                        {"sales","rollup","MATERIALIZED_VIEW","daily summary","admin","2026-12-06","DELTA"}});
                if (sql.startsWith("SELECT routine_schema"))
                    return mockRows({{"sales","amount","FUNCTION","summary","amount-id","CREATE FUNCTION amount() RETURNS INT RETURN 1"}});
                if (sql.startsWith("SELECT schema_name")) return mockRows({{"sales","customer data"}});
                if (sql.startsWith("SELECT table_schema,table_name,column_name"))
                    return mockRows({{"sales","order_detail","id","BIGINT",1,"unique id"}});
                return {};
            }
        } db;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::DatabricksSql;
        profile.database="main";
        CatalogNode node;
        const auto token=cancellation();
        const auto root=loadCatalog(db,profile,node,token);
        QCOMPARE(std::count_if(root.nodes.cbegin(),root.nodes.cend(),
                              [](const auto& item){return item.kind=="database";}),2);
        QVERIFY(std::any_of(root.nodes.cbegin(),root.nodes.cend(),
                            [](const auto& item){return item.kind=="serverAccounts";}));
        node.kind="tables";
        node.database="main";
        node.schema="Sales";
        const auto tables=loadCatalog(db,profile,node,token);
        QCOMPARE(tables.nodes.size(),1);
        QVERIFY(databricksManagedTable(tables.nodes.front()));
        QVERIFY(db.seen.last().contains("table_schema='sales'"));
        auto view=loadCatalog(db,profile,CatalogNode{"materializedViews",{},node.database,node.schema},token);
        QCOMPARE(view.nodes.size(),1);
        QCOMPARE(view.nodes.front().object,QString("rollup"));
        const auto metadata=collectDatabricksMetadata(db,profile,node.schema,token,true);
        QVERIFY(metadata.definitionsComplete);
        QCOMPARE(metadata.key,metadataKey(profile,profile.database,node.schema));
        QVERIFY(metadata.refreshedMs>0);
        QCOMPARE(metadata.objects.size(),5);
        QCOMPARE(metadata.objects[2].columns.front().name,QString("id"));

        auto table=tables.nodes.front();
        table.object="size.with.dot";
        QCOMPARE(tableQualifiedName(profile,table),QString("`main`.`sales`.`size.with.dot`"));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"main",true),QString("DROP CATALOG `main` CASCADE;"));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Schema,"sales"),QString("DROP SCHEMA `main`.`sales` RESTRICT;"));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"hive_metastore"),std::runtime_error);
        QVERIFY(nodeActions("schema",true,profile.driver).contains(NodeAction::DumpDatabaseSql));
        QVERIFY(nodeActions("schema",true,profile.driver).contains(NodeAction::EditDatabase));
        QVERIFY(supportsTableAction(profile.driver,TableAction::CopyData));

        auto grant=ServerAccountChange{};
        grant.action=AccountAction::Grant;
        grant.principal.name="analyst@example.org";
        grant.scope=AccountScope::Relation;
        grant.privilege="MODIFY";
        grant.schema="sales";
        grant.object="order_detail";
        QCOMPARE(previewServerAccountChange(profile,grant),
            QString("GRANT MODIFY ON TABLE `main`.`sales`.`order_detail` TO `analyst@example.org`"));
    }

    void databricksProceduresAndAtomicBlocksKeepInternalSemicolons() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::DatabricksSql;
        profile.database="main";
        const CatalogNode procedure{"procedure","run","main","sales","run"};
        const auto dialect=scriptDialect(profile.driver);
        const auto procedureSql=sourceTemplate(profile,procedure).toStdString();
        const auto mixed=procedureSql+"\nSELECT 1;";
        QCOMPARE(sql::splitStatements(mixed,dialect).size(),2u);
        std::string error;
        QVERIFY(sql::isSingleStatement(procedureSql,dialect,error));
        QVERIFY(!sql::isSingleStatement(mixed,dialect,error));
        const std::string script="BEGIN ATOMIC IF 1=1 THEN SELECT CASE WHEN true THEN 1 END; END IF; END; SELECT 1;";
        QCOMPARE(sql::splitStatements(script,dialect).size(),2u);
        QVERIFY_EXCEPTION_THROWN(sql::splitStatements("BEGIN ATOMIC SELECT 1;",dialect),std::runtime_error);
        QCOMPARE(sql::splitStatements("BEGIN TRANSACTION; SELECT 1; COMMIT;",dialect).size(),3u);
        const auto sql=sourceDropSql(profile,procedure);
        QCOMPARE(sql,QString("DROP PROCEDURE `main`.`sales`.`run`"));
        QVERIFY(nodeActions("procedure",true,profile.driver).contains(NodeAction::CallSource));
        QVERIFY(!nodeActions("procedure",true,profile.driver).contains(NodeAction::DebugSource));
    }

    void databricksTypedExportsAndCachedFilterPreserveValues() {
        QueryResult rows;
        rows.columns={"id","active","payload","binary_data"};
        rows.columnTypes={"BIGINT","BOOLEAN","VARIANT","BINARY"};
        rows.rows={{"9007199254740995",true,QString(R"({"path":"C:\\tmp"})"),QByteArray::fromHex("00ff")}};
        const auto kind=DatabaseKind::DatabricksSql;
        const auto token=cancellation();
        const auto sql=exportInsertRows(rows,kind,"sales","order_detail",token,false,"main");
        QVERIFY(sql.startsWith("INSERT INTO `main`.`sales`.`order_detail`"));
        QVERIFY(sql.contains("9007199254740995, TRUE, PARSE_JSON("));
        QVERIFY(sql.contains("UNHEX('00ff')"));
        QueryResult cache;
        cache.columns={"id","label"};
        cache.columnTypes={"BIGINT","STRING"};
        cache.rows={{9,"ok"},{3,"new"}};
        QCOMPARE(filterCachedResult(cache,kind,"`id` > 5",token),QVector<int>{0});
    }

    void snowflakeSqlPreservesScopeAndNativeValueKinds() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Snowflake;
        profile.database="Account.Data";
        CatalogNode table;
        table.kind="table";
        table.database=profile.database;
        table.schema="Sales";
        table.name=table.object="Daily.Results";
        QCOMPARE(tableQualifiedName(profile,table),QString(R"("Account.Data"."Sales"."Daily.Results")"));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Schema,table.schema),
                 QString(R"(DROP SCHEMA "Account.Data"."Sales" RESTRICT;)"));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Schema,table.schema,true),
                 QString(R"(DROP SCHEMA "Account.Data"."Sales" CASCADE;)"));
        QVERIFY(nodeActions("schema",true,profile.driver).contains(NodeAction::DumpDatabaseSql));
        QVERIFY(nodeActions("schema",true,profile.driver).contains(NodeAction::DatabaseConsole));
        QVERIFY(snowflakeDefinitionSql(profile,table).startsWith("SELECT GET_DDL('TABLE',"));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"SNOWFLAKE"),std::runtime_error);
        QueryResult rows;
        rows.columns={"ID","META","BINARY_PAYLOAD"};
        rows.columnTypes={"NUMBER(38,0)","VARIANT","BINARY"};
        rows.rows={{"9007199254740995",R"({"path":"C:\\work"})",QByteArray::fromHex("00ff")}};
        const auto sql=exportInsertRows(rows,profile.driver,table.schema,table.object,cancellation(),false,table.database);
        QVERIFY(sql.startsWith(R"(INSERT INTO "Account.Data"."Sales"."Daily.Results" ("ID", "META", "BINARY_PAYLOAD") SELECT 9007199254740995,)"));
        QVERIFY(sql.contains("PARSE_JSON("));
        QVERIFY(sql.contains("TO_BINARY('00ff','HEX')"));
        QVERIFY(!sql.contains(" VALUES "));
    }

    void snowflakeHybridIndexReplacementDoesNotDropTheOriginalFirst() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Snowflake;
        TableDefinition before;
        before.exists=before.detailsLoaded=true;
        before.node.kind="table";
        before.node.database="DB";
        before.node.schema="S";
        before.node.object="T";
        before.node.tableProperties["snowflakeHybrid"]=true;
        TableColumn first;
        first.name=first.originalName="A";
        first.type="NUMBER";
        first.primaryKey=1;
        first.nullable=false;
        auto second=first;
        second.name=second.originalName="B";
        second.primaryKey=0;
        before.columns={first,second};
        TableObject index;
        index.name=index.originalName="IDX";
        index.expression=QString(R"("A")");
        before.objects={index};
        auto after=before;
        after.objects.front().referenceColumns={"B"};
        QCOMPARE(tableChangeSql(profile,before,after),
                 QStringList{R"(CREATE OR REPLACE INDEX "IDX" ON "DB"."S"."T" ("A") INCLUDE ("B"))"});
        after.columns.front().primaryKey=0;
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,before,after),std::runtime_error);
        TableDefinition standard;
        standard.node=before.node;
        standard.node.tableProperties.clear();
        standard.columns={first,second};
        TableObject foreign;
        foreign.kind=TableObjectKind::ForeignKey;
        foreign.name="FK";
        foreign.columns={"A"};
        foreign.referenceDatabase="Another.DB";
        foreign.referenceSchema="Schema.S";
        foreign.referenceTable="P";
        foreign.referenceColumns={"X"};
        standard.objects={foreign};
        QVERIFY(createTableSql(profile,standard).contains(R"(REFERENCES "Another.DB"."Schema.S"."P" ("X"))"));
        const auto restored=tableDefinitionFromJson(tableDefinitionJson(standard));
        QCOMPARE(restored.objects.front().referenceDatabase,foreign.referenceDatabase);
    }

    void documentDbUsesSupportedCatalogAndAdminCommands() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::DocumentDb;
        profile.database="sample";
        const auto kind=profile.driver;
        CatalogNode root;
        root.kind="database";
        root.name=root.database=profile.database;
        const auto actions=nodeActions(root,true,kind);
        QVERIFY(actions.contains(NodeAction::MongoCreateCollection));
        QVERIFY(actions.contains(NodeAction::DumpDatabaseSql));
        QVERIFY(actions.contains(NodeAction::DropNamespace));
        QVERIFY(actions.contains(NodeAction::NamespaceProperties));

        NamespaceDraft draft;
        draft.name="new_db";
        draft.firstCollection="items";
        QCOMPARE(parseDocumentCommand(namespaceSql(profile,draft)).options.value("create").toString(),draft.firstCollection);
        QCOMPARE(parseDocumentCommand(dropNamespaceSql(profile,NamespaceKind::Database,profile.database)).name,QString("dropDatabase"));
        QCOMPARE(accountEngine(kind),AccountEngine::Mongo);
        ServerAccountChange change;
        change.action=AccountAction::Grant;
        change.principal.name="reader";
        change.object="read";
        const auto command=parseDocumentCommand(previewServerAccountChange(profile,change));
        QCOMPARE(command.name,QString("grantRolesToUser"));
        const auto roles=command.options.value("roles").toArray();
        QCOMPARE(roles.size(),1);
        QCOMPARE(roles.at(0).toObject().value("db").toString(),profile.database);
        QVERIFY(isMongoAccountCommand(command.name));
        QVERIFY(supportsDocumentDbCommand(command.name));
        QVERIFY(supportsDocumentDbCommand("collMod"));
        QVERIFY(!supportsDocumentDbCommand("copydb"));
    }

    void mongoIndexCommandsProtectPrimaryKeys() {
        const auto kind=DatabaseKind::MongoDb;
        CatalogNode collection;
        collection.kind="mongoCollection";
        collection.database="sample";
        collection.name=collection.object="a.b";
        const auto clustered=mongoIndexNode(collection,{{"name","clustered_pk"},{"key",QJsonObject{{"_id",1}}},{"clustered",true}});
        QCOMPARE(clustered.object,collection.object);
        QVERIFY(clustered.tableProperties.value("mongoPrimaryIndex").toBool());
        QVERIFY(!clustered.expandable);
        QVERIFY(!nodeActions(clustered,true,kind).contains(NodeAction::MongoEditIndex));
        QVERIFY(!nodeActions(clustered,true,kind).contains(NodeAction::MongoDropIndex));
        const auto secondary=mongoIndexNode(collection,{{"name","hash_id"},{"key",QJsonObject{{"_id","hashed"}}}});
        QVERIFY(nodeActions(secondary,true,kind).contains(NodeAction::MongoDropIndex));
        const auto index=mongoIndexNode(collection,{{"name","by_customer"},{"key",QJsonObject{{"customer",1}}}});
        QVERIFY(nodeActions(index,true,kind).contains(NodeAction::MongoEditIndex));
        QVERIFY(nodeActions(index,true,kind).contains(NodeAction::MongoDropIndex));
        const auto draft=parseDocumentCommand(mongoCommandDraft("collMod",index.object,index.name,{{"hidden",true}}));
        QVERIFY(draft.error.isEmpty());
        QCOMPARE(draft.name,QString("collMod"));
        QCOMPARE(draft.options.value("collMod").toString(),collection.object);
        QCOMPARE(draft.options.value("index").toObject().value("name").toString(),index.name);
        QVERIFY(draft.options.value("index").toObject().value("hidden").toBool());
        QVERIFY(supportsDatabaseSqlDump(kind,false,true));
        QVERIFY(!supportsDatabaseSqlDump(kind,false,false));
    }

    void customPostgresUsesStandardCatalogOperations() {
        const auto driver=DatabaseKind::CustomPostgres;
        ConnectionProfile profile;
        profile.driver=driver;
        profile.database="sample";
        QVERIFY(usesPostgresCatalogDdl(driver));
        QVERIFY(supportsCachedQueryEditing(driver));
        QVERIFY(supportsMaterializedViewRefresh(driver));
        QVERIFY(supportsSequenceAlter(driver));
        QVERIFY(supportsIndexTablespace(driver));
        QVERIFY(supportsDatabaseTablespaceMove(driver));
        QVERIFY(supportsTriggerState(driver));
        QCOMPARE(accountEngine(driver),AccountEngine::Postgres);
        QCOMPARE(debugCapabilities(driver).backend,DebugBackend::Postgres);

        CatalogNode root;
        root.kind="database";
        root.name=root.database="sample";
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,root.database,true),
                 QString(R"(DROP DATABASE "sample" WITH (FORCE);)"));
        QVERIFY(nodeActions(root,true,driver).contains(NodeAction::DropNamespace));
        QVERIFY(nodeActions(root,true,driver).contains(NodeAction::DumpDatabaseSql));

        CatalogNode table;
        table.kind="table";
        table.database=profile.database;
        table.schema="public";
        table.name=table.object="items";
        PostgresOperationsCatalog catalog;
        QCOMPARE(queryEditTableIdentity(catalog,table,cancellation(),driver),QString("42/2200/86/110/87"));
        QVERIFY(catalog.statements.last().contains("WHERE d.datname=$1"));
        ServerAccountChange user;
        user.principal.name="reader";
        user.principal.kind=PrincipalKind::User;
        user.password="unpublished-password";
        user.defaultTablespace="archive";
        user.temporaryTablespace="scratch";
        const auto preview=previewServerAccountChange(profile,user);
        QVERIFY(preview.contains("SET default_tablespace TO E'archive'"));
        QVERIFY(preview.contains("SET temp_tablespaces TO \"scratch\""));
        QVERIFY(!preview.contains(user.password));
    }

    void doltgresUsesRevisionGuardsAndNativeCapabilities() {
        const auto driver=DatabaseKind::Doltgres;
        ConnectionProfile profile;
        profile.driver=driver;
        profile.database="sample/feature/metrics";
        QVERIFY(usesTypedPgwireValues(driver));
        QVERIFY(supportsCachedQueryEditing(driver));
        QCOMPARE(accountEngine(driver),AccountEngine::Postgres);
        QVERIFY(!supportsMaterializedViewRefresh(driver));
        QVERIFY(!supportsSourceDesign(driver,"materializedView"));
        QVERIFY(!supportsObjectCascade(driver,"table"));
        QVERIFY(!supportsTriggerState(driver));
        QCOMPARE(tablespaceFamily(driver),TablespaceFamily::Unsupported);
        QVERIFY(!supportsTableTablespace(driver,false));
        QVERIFY(!supportsTableTablespace(driver,true));
        CatalogNode root;
        root.kind="database";
        root.database="sample";
        QCOMPARE(scopeDatabase(profile,root).database,profile.database);
        QCOMPARE(pgwireDumpArguments(driver,root,false),QStringList({"--schema-only"}));
        CatalogNode node;
        node.kind="table";
        node.database=profile.database;
        node.schema="public";
        node.name=node.object="items";
        TableTask task;
        task.action=TableAction::Truncate;
        task.node=node;
        QCOMPARE(tableTaskSql(profile,task),QString(R"(TRUNCATE TABLE "public"."items")"));

        PostgresOperationsCatalog catalog;
        const auto cancel=cancellation();
        const auto identity=queryEditTableIdentity(catalog,node,cancel,driver);
        QVERIFY(identity.endsWith("/86/"+QString(32,'a')));
        catalog.doltgresHash=QString(32,'b');
        QVERIFY(queryEditTableIdentity(catalog,node,cancel,driver)!=identity);
        catalog.doltgresBranch.clear();
        QVERIFY(queryEditTableIdentity(catalog,node,cancel,driver).isEmpty());
        catalog.doltgresBranch="feature/metrics";
        node.kind="function";
        node.object=node.name="fn";
        node.key="67";
        QVERIFY(supportsObjectCompile(driver,node.kind));
        validatePostgresRoutine(catalog,profile,node,cancel);
        QCOMPARE(catalog.statements.last(),QString("ROLLBACK"));
        QCOMPARE(catalog.statements.count("COMMIT"),0);
        QVERIFY(catalog.statements.join('\n').contains(R"(CREATE OR REPLACE FUNCTION "public"."fn")"));
    }

    void openTenBaseEnablesCatalogWorkflowsOnLibpq() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::OpenTenBase;
        profile.database="sample";
        QVERIFY(!usesPostgresJdbcBindings(profile.driver));
        QVERIFY(supportsCachedQueryEditing(profile.driver));
        QVERIFY(supportsBulkTables(profile.driver,"tables"));
        QCOMPARE(accountEngine(profile.driver),AccountEngine::Postgres);
        QCOMPARE(debugCapabilities(profile.driver).backend,DebugBackend::Postgres);
        NamespaceDraft draft;
        draft.name="ora_app";
        draft.sqlCompatibility="opentenbase_ora";
        QCOMPARE(namespaceSql(profile,draft),QString(R"(CREATE DATABASE "ora_app" SQL MODE opentenbase_ora;)"));
        draft.sqlCompatibility="invalid";
        QVERIFY_EXCEPTION_THROWN(namespaceSql(profile,draft),std::runtime_error);
        CatalogNode node;
        node.kind="database";
        node.name=node.database="sample";
        QVERIFY(nodeActions(node,true,profile.driver).contains(NodeAction::DropNamespace));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"postgres"),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"sample",true),std::runtime_error);
        QVERIFY(definitionSql(profile,node).contains("datsqlmode"));
        node.schema="public";
        node.object=node.name="ledger";
        node.kind="table";
        QVERIFY(definitionSql(profile,node).contains("pg_catalog.pg_get_tabledef"));
        QCOMPARE(pgwireDumpArguments(profile.driver,node,false),
                 QStringList({"--strict-names","--table",R"("public"."ledger")","--schema-only"}));
        node.kind="materializedView";
        QVERIFY(supportsMaterializedViewRefresh(profile.driver));
        QCOMPARE(materializedViewRefreshSql(profile,node),QString(R"(REFRESH MATERIALIZED VIEW "public"."ledger")"));
    }

    void cloudberryPreservesNativeDistributionAndSegmentDirectories() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Cloudberry;
        profile.database="sample";
        QVERIFY(usesPostgresCoordinator(profile.driver));
        QVERIFY(!usesPostgresJdbcBindings(profile.driver));
        QVERIFY(supportsCachedQueryEditing(profile.driver));
        QCOMPARE(accountEngine(profile.driver),AccountEngine::Postgres);
        CatalogNode root;
        root.kind="database";
        root.name=root.database="sample";
        QVERIFY(nodeActions(root,true,profile.driver).contains(NodeAction::DropNamespace));
        QCOMPARE(pgwireDumpArguments(profile.driver,root,false),
                 QStringList({"--gp-syntax","--create","--schema-only"}));
        CatalogNode space;
        space.kind="tablespaces";
        TablespaceRequest create;
        create.name="fast";
        create.location="/data/shared";
        create.segmentLocations="0=/data/fast0\n2=/data/fast2";
        QCOMPARE(tablespaceSql(profile,space,create),
                 QString(R"(CREATE TABLESPACE "fast" LOCATION E'/data/shared' WITH (content0=E'/data/fast0', content2=E'/data/fast2'))"));
        create.segmentLocations="0=/data/fast0\n0=/data/fast1";
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile,space,create),std::runtime_error);
        QCOMPARE(tablespacePlannerOptions(profile.driver),QStringList({"seq_page_cost","random_page_cost"}));
        TableDefinition table;
        table.node=root;
        table.node.kind="table";
        table.node.schema="public";
        table.node.object=table.node.name="ledger";
        TableColumn id;
        id.name="id";
        id.type="BIGINT";
        id.primaryKey=1;
        id.nullable=false;
        table.columns << id;
        QVERIFY(createTableSql(profile,table).endsWith(R"(DISTRIBUTED BY ("id"))"));
        table.exists=true;
        table.engine="heap";
        table.cloudberryDistribution="DISTRIBUTED REPLICATED";
        QVERIFY(createTableSql(profile,table).endsWith(R"(USING "heap" DISTRIBUTED REPLICATED)"));
        QCOMPARE(tableDefinitionFromJson(tableDefinitionJson(table)).cloudberryDistribution,table.cloudberryDistribution);
        auto trigger=table.node;
        trigger.kind="trigger";
        trigger.name=trigger.object="audit";
        trigger.key=table.node.object;
        QVERIFY(triggerTemplate(profile,trigger).contains("LANGUAGE plpgsql IMMUTABLE"));
    }

    void polarPostgresUsesNativeStorageAndResults() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::PolarDbPostgres;
        profile.database="sample";
        CatalogNode space;
        space.kind="tablespace";
        space.name=space.object="fast";
        space.key="981";
        QVERIFY(baseNodeActions("database",true,profile.driver).contains(NodeAction::DumpDatabaseSql));
        QVERIFY(baseNodeActions("materializedView",true,profile.driver).contains(NodeAction::EditSource));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"sample",true),QString("DROP DATABASE \"sample\";"));
        QVERIFY(supportsCachedQueryEditing(profile.driver));
        TablespaceRequest change;
        change.action=TablespaceAction::SetPlannerCost;
        change.plannerOption="random_page_cost";
        change.plannerValue="1.25";
        QCOMPARE(tablespaceSql(profile,space,change),QString("ALTER TABLESPACE \"fast\" SET (random_page_cost = 1.25)"));
        change.plannerValue.clear();
        QCOMPARE(tablespaceSql(profile,space,change),QString("ALTER TABLESPACE \"fast\" RESET (random_page_cost)"));
        change.plannerValue="0); DROP TABLESPACE fast";
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile,space,change),std::runtime_error);
        PostgresOperationsCatalog fixture;
        const auto properties=readTablespaceDetails(fixture,profile,space,cancellation());
        QVERIFY2(properties.error.isEmpty(),qPrintable(properties.error));
        QVERIFY(fixture.statements.join('\n').contains("pg_relation_filepath"));
        ServerAccountChange account;
        account.principal.name="reporter";
        account.principal.kind=PrincipalKind::User;
        account.password="unpublished-password";
        account.defaultTablespace="hot workspace";
        account.temporaryTablespace="hot workspace";
        const auto preview=previewServerAccountChange(profile,account);
        QCOMPARE(preview.count("GRANT CREATE ON TABLESPACE"),1);
        QVERIFY(preview.contains("SET default_tablespace TO E'hot workspace'"));
        QVERIFY(preview.contains("SET temp_tablespaces TO \"hot workspace\""));
        QVERIFY(!preview.contains(account.password));
        QVERIFY(preview.endsWith("COMMIT"));
    }

    void yugabyteDumpFiltersAndMaterializedActions() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::YugabyteDb;
        CatalogNode node;
        node.kind="table";
        node.database="metrics";
        node.schema="series_*";
        node.object="values\"2026";
        QCOMPARE(pgwireDumpArguments(profile.driver,node,false), (QStringList{"--strict-names","--table",
            "\"series_*\".\"values\"\"2026\"","--schema-only"}));
        TableTask truncate;
        truncate.action=TableAction::Truncate;
        truncate.node=node;
        QCOMPARE(tableTaskSql(profile,truncate),QString("TRUNCATE TABLE \"series_*\".\"values\"\"2026\" RESTRICT"));
        node.kind="database";
        QCOMPARE(pgwireDumpArguments(profile.driver,node,true), QStringList{"--create"});
        node.kind="materializedView";
        node.schema="series";
        node.object=node.name="rollup";
        QVERIFY(nodeActions(node,true,profile.driver).contains(NodeAction::EditSource));
        QCOMPARE(materializedViewRefreshSql(profile,node),QString("REFRESH MATERIALIZED VIEW \"series\".\"rollup\""));
        QVERIFY(sourceDropSql(profile,node).startsWith("DROP MATERIALIZED VIEW"));
        QVERIFY(definitionSql(profile,node).contains("c.relkind='m'"));
    }

    void yugabyteTablespaceUsesReplicaPlacementAndScopedDefault() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::YugabyteDb;
        CatalogNode node;
        node.kind="tablespaces";
        TablespaceRequest request;
        request.action=TablespaceAction::Create;
        request.name="west zones";
        request.replicaPlacement=R"({"num_replicas":3,"placement_blocks":[{"cloud":"us","region":"west","zone":"a","min_num_replicas":1}]})";
        QVERIFY(tablespaceSql(profile,node,request).startsWith("CREATE TABLESPACE \"west zones\" WITH (replica_placement = E'"));
        const auto live=request.replicaPlacement;
        request.replicaPlacement.replace("3","0");
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile,node,request),std::runtime_error);
        node.kind="tablespace";
        node.name=node.object=request.name;
        node.tableProperties["replicaPlacement"]=live;
        request.action=TablespaceAction::SetReplicaPlacement;
        request.replicaPlacement.clear();
        QCOMPARE(tablespaceSql(profile,node,request),QString("ALTER TABLESPACE \"west zones\" RESET (replica_placement)"));
        QVERIFY(!tablespaceActions(profile,node).contains(TablespaceAction::ReadOnly));
        node.kind="database";
        node.name=node.database="metrics";
        request.action=TablespaceAction::SetDatabaseDefault;
        request.expectedDefault="pg_default";
        request.expectedDatabase="127";
        QCOMPARE(tablespaceSql(profile,node,request),QString("ALTER DATABASE \"metrics\" SET default_tablespace TO E'west zones'"));
    }

    void yugabytePrimaryKeyNativeRewritePlans() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::YugabyteDb;
        TableDefinition before;
        before.exists=true;
        before.node.kind="table";
        before.node.schema="series";
        before.node.name=before.node.object="samples";
        before.columns={TableColumn{.originalName="old",.name="old",.type="INTEGER",.nullable=false,.primaryKey=1},
            TableColumn{.originalName="new",.name="new",.type="INTEGER"}};
        before.primaryKeyName="samples_pkey";
        auto after=before;
        after.columns[0].primaryKey=0;
        QCOMPARE(tableChangeSql(profile,before,after),
            QStringList{"ALTER TABLE \"series\".\"samples\" DROP CONSTRAINT \"samples_pkey\" RESTRICT"});
        after.columns[1].primaryKey=1;
        after.columns[1].nullable=false;
        QCOMPARE(tableChangeSql(profile,before,after),
            QStringList{"ALTER TABLE \"series\".\"samples\" DROP CONSTRAINT \"samples_pkey\" RESTRICT, ADD CONSTRAINT \"samples_pkey\" PRIMARY KEY (\"new\")"});
        after.comment="unrelated";
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,before,after),std::runtime_error);
    }

    void timescaleHypertableDesignAndCopyRetainNativeDimensions() {
        TimescaleOperationsCatalog fixture;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::TimescaleDb;
        profile.database="metrics";
        TableDefinition table;
        table.node.kind="table";
        table.node.database=profile.database;
        table.node.schema="series";
        table.node.name=table.node.object="samples";
        table.node.tableProperties["timescaleHypertableDraft"]=true;
        table.columns={TableColumn{.name="instant",.type="TIMESTAMPTZ",.nullable=false,.primaryKey=1},
                       TableColumn{.name="sensor",.type="integer",.nullable=false}};
        table.timescaleTimeColumn="instant";
        table.timescaleChunkInterval="7 days";
        auto sql=tableChangeSql(profile,{},table);
        QCOMPARE(sql.size(),2);
        QVERIFY(sql.front().startsWith("CREATE TABLE"));
        QVERIFY(sql.back().contains("chunk_time_interval => E'7 days'::interval"));
        QCOMPARE(tableDefinitionFromJson(tableDefinitionJson(table)).timescaleTimeColumn,QString("instant"));
        const auto loaded=readTimescaleHypertable(fixture,table.node,cancellation());
        QVERIFY(loaded.exists);
        QCOMPARE(loaded.chunks,19);
        QCOMPARE(loaded.tablespaces,(QStringList{"archive","fast"}));
        const auto copy=timescalePartitionSql(table.node,loaded.dimensions,loaded.extensionSchema);
        QVERIFY(copy.front().contains(R"sql("ts api".create_hypertable)sql"));
        QVERIFY(copy.back().contains("number_partitions => 10"));
        QVERIFY(copy.back().contains(R"sql("series"."shard_hash")sql"));
        table.timescaleChunkInterval="7 days; SELECT 1";
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, timescaleNewHypertableSql(table));
        QVERIFY(supportsDatabaseSqlDump(profile.driver,true,true));
        QVERIFY(supportsDatabaseSqlDump(profile.driver,false,false));
    }
    void timescaleCatalogAndContinuousAggregateUseSpecializedActions() {
        TimescaleOperationsCatalog fixture;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::TimescaleDb;
        profile.database="metrics";
        CatalogNode node;
        node.kind="timescaleAggregates";
        node.database=profile.database;
        node.schema="series";
        const auto cancel=cancellation();
        const auto catalog=loadCatalog(fixture,profile,node,cancel);
        QCOMPARE(catalog.nodes.size(),1);
        const auto continuous=catalog.nodes.front();
        QVERIFY(continuous.tableProperties.value("timescaleContinuous").toBool());
        QCOMPARE(continuous.kind,QString("materializedView"));
        QVERIFY(nodeActions(continuous,true,profile.driver).contains(NodeAction::EditMaterializedViewSettings));
        const auto definition=readSourceDefinition(fixture,profile,continuous,cancel);
        QVERIFY(definition.creationContext.value("readOnlyDefinition").toBool());
        QVERIFY(definition.sql.contains("timescaledb.materialized_only = true"));
        QVERIFY(definition.sql.endsWith("WITH NO DATA;"));
        const auto refreshed=catalogObjectChangeSql(profile,continuous,CatalogObjectChange::RefreshMaterializedView);
        QVERIFY(refreshed.startsWith("CALL refresh_continuous_aggregate("));
        const auto mode=catalogObjectChangeSql(profile,continuous,CatalogObjectChange::SetContinuousAggregateMode,"false");
        QVERIFY(mode.endsWith("SET (timescaledb.materialized_only = false)"));
        node.kind="timescaleChunks";
        node.object="samples";
        const auto chunks=loadCatalog(fixture,profile,node,cancel);
        QCOMPARE(chunks.nodes.size(),1);
        QCOMPARE(chunks.nodes.front().kind,QString("timescaleChunk"));
        QCOMPARE(chunks.nodes.front().schema,QString("_timescaledb_internal"));
        QVERIFY(isSystemCatalogNode(profile.driver,chunks.nodes.front()));
        QVERIFY(previewSql(profile,chunks.nodes.front()).endsWith("LIMIT 100"));
    }
    void ivorySqlEditableResultsResolveNamesAndDatabaseFromWireProvenance() {
        PostgresOperationsCatalog fixture;
        ConnectionProfile profile;
        profile.driver=DatabaseKind::IvorySql;
        profile.database="sample";
        QueryResult result;
        result.columns={"id","Amount"};
        result.columnTypes={"bigint","numeric(38,3)"};
        result.columnTableOids={86,86};
        result.rows={{"9223372036854775807","2.500"}};
        const auto source=queryDataSource(fixture,profile,"SELECT * FROM U&\"public\".U&\"items\"",cancellation(),&result);
        QVERIFY(source);
        QVERIFY(source->editableSnapshot);
        QVERIFY(fixture.statements.front().endsWith("c.oid=$1::oid"));
        QCOMPARE(source->schema,QString("public"));
        const auto fallback=queryDataSource(fixture,profile,"SELECT * FROM \"PUBLIC\".\"ITEMS\"",cancellation());
        QVERIFY(fallback);
        QCOMPARE(fallback->object,QString("items"));
    }
    void postgresResultCacheUsesServerProvenanceAndRetainsNativeTypes() {
        PostgresOperationsCatalog fixture;
        ConnectionProfile p;
        p.driver=DatabaseKind::PostgreSQL;
        p.database="sample";
        QueryResult r;
        r.columns={"id","Amount"};
        r.columnTypes={"bigint","numeric(38,3)"};
        r.columnTableOids={86,86};
        r.rows={{"9223372036854775807","123456789123456789123456789.321"}};
        auto source=queryDataSource(fixture,p,"SELECT * FROM public.items",cancellation(),&r);
        QVERIFY(source);
        QVERIFY(source->editableSnapshot);
        QCOMPARE(source->editableSnapshot->table.node.tableProperties.value("queryEditIdentity").toString(),
            QString("42/2200/86/110/87"));
        r.columnTableOids[1]=87;
        source=queryDataSource(fixture,p,"SELECT * FROM public.items",cancellation(),&r);
        QVERIFY(source);
        QVERIFY(!source->editableSnapshot);
        r.columns << "active" << "label" << "bytes";
        r.columnTypes << "boolean" << "text" << "bytea";
        r.rows[0] << "t" << QStringLiteral("") << QByteArray::fromHex("00ffff");
        r.postgresOutputSettings={{"DateStyle","ISO, MDY"},{"IntervalStyle","iso_8601"},{"TimeZone","UTC"}};
        QCOMPARE(filterCachedResult(r,p.driver,R"sql("Amount" > 123456789123456789123456789.320 AND active AND label = '')sql",
            cancellation()),(QVector<int>{0}));
        const auto sql=exportResult(r,ResultExportFormat::Sql,p.driver,"target");
        QVERIFY(sql.contains("SET LOCAL DateStyle TO E'ISO, MDY';"));
        QVERIFY(sql.contains("VALUES (9223372036854775807, 123456789123456789123456789.321, TRUE, E'', decode('00ffff','hex'));"));
        QVERIFY(sql.endsWith("COMMIT;\n"));
        r.cellTruncated=true;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, exportResult(r,ResultExportFormat::Sql,p.driver,"target"));
    }
    void postgresStorageAndCascadeUseNativeCommands() {
        PostgresOperationsCatalog fixture;
        ConnectionProfile p;
        p.driver=DatabaseKind::PostgreSQL;
        p.database="sample";
        CatalogNode tablespace;
        tablespace.kind="tablespace";
        tablespace.object=tablespace.name="fast";
        tablespace.key="981";
        const auto cancel=cancellation();
        const auto details=readTablespaceDetails(fixture,p,tablespace,cancel);
        QVERIFY2(details.error.isEmpty(),qPrintable(details.error));
        QVERIFY(details.properties.contains(qMakePair(QString("占用空间（字节）"),QString("8192"))));
        QVERIFY(details.properties.contains(qMakePair(QString("主文件起始路径 1"),QString("pg_tblspc/981/PG_16/42/86"))));
        CatalogNode index;
        index.kind="index";
        index.schema="public";
        index.name="by_id";
        index.object="items";
        QVERIFY(nodeActions(index,true,p.driver).contains(NodeAction::ManageTablespace));
        const auto placement=readIndexTablespaceSettings(fixture,p,index,cancel);
        QVERIFY2(placement.error.isEmpty(),qPrintable(placement.error));
        const auto segment=placement.settings.value("indexSegments").toList().value(0).toMap();
        TablespaceRequest request;
        request.action=TablespaceAction::MoveIndex;
        request.name="fast";
        request.indexOwner="public";
        request.indexIdentity=segment.value("identity").toString();
        request.expectedIndexTablespace=segment.value("space").toString();
        QCOMPARE(tablespaceSql(p,index,request),QString(R"sql(ALTER INDEX "public"."by_id" SET TABLESPACE "fast")sql"));
        QCOMPARE(dropNamespaceSql(p,NamespaceKind::Database,"sample",true),QString(R"sql(DROP DATABASE "sample";)sql"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, dropNamespaceSql(p,NamespaceKind::Database,"template1",true));
    }
    void postgresRoutineUsesQualifiedTypesForCallAndDebug() {
        PostgresOperationsCatalog fixture;
        ConnectionProfile p;
        p.driver=DatabaseKind::PostgreSQL;
        p.database="sample";
        SourceDefinition procedure;
        procedure.exists=true;
        procedure.node.kind="procedure";
        procedure.node.schema="public";
        procedure.node.object="overloaded";
        procedure.node.key="67";
        const auto cancel=cancellation();
        readPostgresRoutineCall(fixture,p,procedure,cancel);
        QCOMPARE(procedure.parameters.size(),2);
        QVERIFY(!procedure.creationContext.value("pgCallOverloaded").toBool());
        QCOMPARE(procedure.parameters.at(1).detail,QString("INOUT text"));
        using Mode=JdbcRoutineArgumentMode;
        const auto statement=postgresRoutineCallSql(procedure,{{0,{Mode::Value,"2"}},{1,{Mode::Value,"O'Brien"}}});
        QCOMPARE(statement,QString(R"sql(CALL "public"."overloaded"(E'2'::"pg_catalog"."int4", E'O''Brien'::"pg_catalog"."text");)sql"));
        QCOMPARE(sourceCallSql(p,procedure),postgresRoutineCallSql(procedure));
        validatePostgresRoutine(fixture,p,procedure.node,cancel);
        auto trigger=procedure.node;
        trigger.kind="trigger";
        trigger.object="on_change";
        trigger.key="items";
        validatePostgresRoutine(fixture,p,trigger,cancel);
        QCOMPARE(fixture.statements.count("SELECT pg_catalog.plpgsql_validator($1::oid)"),2);
    }
    void sqlServerCachedResultPreservesValuesAndRecognizesNativeQuotedColumns() {
        QueryResult r;
        r.columns = {"Amount","Note] Text","When","Bytes","flag"};
        r.columnTypes = {"money","nvarchar","datetimeoffset","varbinary","bit"};
        r.rows = {{"922337203685477.5807","", "2026-01-01 10:22:12.1234567 +08:30",QByteArray::fromHex("ff01"),"1"},
                  {"0",QVariant{},"2026-01-01 10:22:12 +00:00",QVariant{},"0"},
                  {"3", "first\nGO\nlast", "2026-01-01 10:22:12 +00:00",QVariant{},"0"}};
        const auto driver = DatabaseKind::SQLServer;
        QCOMPARE(filterCachedResult(r,driver,"WHERE amount > 922337203685477.5800 AND [Note]] Text] = N''",cancellation()),
            (QVector<int>{0}));
        QCOMPARE(filterCachedResult(r,driver,"[Note]] Text] IS NULL",cancellation()), (QVector<int>{1}));
        const auto output = exportResult(r,ResultExportFormat::Sql,driver,"target");
        QVERIFY(output.contains("[Note]] Text]"));
        QVERIFY(output.contains("922337203685477.5807, N''"));
        QVERIFY(output.contains("CONVERT(DATETIMEOFFSET(7), N'2026-01-01T10:22:12.1234567+08:30', 126), 0xff01, 1"));
        QVERIFY(output.contains("CONVERT(nvarchar(max), 0x660069007200730074000a0047004f000a006c00610073007400)"));
        QVERIFY(!output.contains("\nGO\n"));
        TableDefinition table;
        table.columns = {TableColumn{.name="Amount", .type="money", .autoIncrement=true},
                         TableColumn{.name="Note] Text",.type="nvarchar"},
                         TableColumn{.name="When",.type="datetimeoffset"},
                         TableColumn{.name="Bytes",.type="timestamp",.protectedReason="rowversion"},
                         TableColumn{.name="flag",.type="bit"}};
        const auto projected = projectTableInsert(r,table,driver);
        QVERIFY(projected.identityInsert);
        QVERIFY(!projected.result.columns.contains("Bytes"));
        QVERIFY(!exportResult(projected.result,ResultExportFormat::Sql,driver,"target").contains("0xff01"));
        r.cellTruncated = true;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, exportResult(r,ResultExportFormat::Sql,driver,"target"));
    }
    void sqlServerSchemaDataSnapshotWritesExactValuesBeforeTriggers() {
        SqlServerCatalog fixture;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLServer;
        profile.database = "sample";
        CatalogNode node;
        node.kind = "schema";
        node.database = "sample";
        node.schema = "dbo";
        QByteArray bytes;
        QBuffer output(&bytes);
        QVERIFY(output.open(QIODevice::WriteOnly));
        QVERIFY(supportsDatabaseSqlDump(profile.driver, false, true));
        QVERIFY(supportsDatabaseSqlDump(profile.driver, true, true));
        writeSqlServerSchemaSql(fixture, profile, node, output, {cancellation(),{}}, true);
        const auto ddl = bytes.indexOf("CREATE TABLE [dbo].[items]");
        const auto on = bytes.indexOf("SET IDENTITY_INSERT [dbo].[items] ON");
        const auto insert = bytes.indexOf("VALUES (9223372036854775807, 1234567890123456789012345678901234.5678)");
        const auto off = bytes.indexOf("SET IDENTITY_INSERT [dbo].[items] OFF");
        const auto trigger = bytes.indexOf("CREATE TRIGGER [dbo].[on_items]");
        QVERIFY(ddl >= 0 && on > ddl && insert > on && off > insert && trigger > off);
        QCOMPARE(fixture.rollbacks,1);
        QVERIFY(!fixture.snapshot);
        fixture.rowPolicy = true;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, writeSqlServerSchemaSql(fixture,profile,node,output,{cancellation(),{}},true));
        QCOMPARE(fixture.rollbacks,2);
        QVERIFY(!fixture.snapshot);
    }
    void sqlServerTableTasksExposeCopyAndStandaloneScripts() {
        SqlServerCatalog fixture;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLServer;
        profile.database = "sample";
        CatalogNode node;
        node.kind = "table";
        node.database = "sample";
        node.schema = "dbo";
        node.object = "items";
        node.key = "40";
        const TaskContext context{cancellation(),{}};
        QVERIFY(supportsTableAction(profile.driver,TableAction::CopyData));
        QVERIFY(supportsTableAction(profile.driver,TableAction::CopyStructure));
        QVERIFY(supportsTableAction(profile.driver,TableAction::ExportSql));
        QCOMPARE(copySqlServerTable(fixture,profile,node,"clone",context,true),2);
        QVERIFY(fixture.statements.contains("SET IDENTITY_INSERT [dbo].[clone] ON;"));
        QVERIFY(fixture.statements.contains("SET IDENTITY_INSERT [dbo].[clone] OFF;"));
        QVERIFY(!fixture.snapshot);
        fixture.transferFailed = true;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, copySqlServerTable(fixture,profile,node,"clone",context,true));
        QCOMPARE(fixture.rollbacks,1);
        QByteArray bytes;
        QBuffer output(&bytes);
        QVERIFY(output.open(QIODevice::WriteOnly));
        writeSqlServerSchemaSql(fixture,profile,node,output,context,false);
        QVERIFY(bytes.contains("CREATE TABLE [dbo].[items]"));
        QVERIFY(bytes.contains("CREATE TRIGGER [dbo].[on_items]"));
        QVERIFY(!bytes.contains("INSERT INTO [dbo].[items]"));
    }
    void sqlServerCascadeAndRoutineRespectNativeObjectIdentity() {
        SqlServerCatalog fixture;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::SQLServer;
        profile.database = "sample";
        CatalogNode table;
        table.kind = "table";
        table.database = "sample";
        table.schema = "dbo";
        table.name = table.object = "items";
        table.key = "40";
        const auto cancel = cancellation();
        QCOMPARE(sqlServerCascadeStatements(fixture, profile, table, cancel),
            (QStringList{"ALTER TABLE [dbo].[incoming] DROP CONSTRAINT [fk_items]", "DROP TABLE [dbo].[items]"}));
        QVERIFY(queryEditTableIdentity(fixture,table,cancel,profile.driver).contains("/40/"));
        fixture.blockedDependency = true;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, sqlServerCascadeStatements(fixture,profile,table,cancel));

        SourceDefinition proc;
        proc.exists = true;
        proc.node.kind = "procedure";
        proc.node.schema = "dbo";
        proc.node.object = "a]b";
        proc.creationContext["sqlServerModuleType"] = "P";
        CatalogNode input, output;
        input.name = "@amount";
        input.tableProperties["sqlServerType"] = "decimal(38,4)";
        output.name = "@total";
        output.tableProperties = {{"sqlServerType","bigint"},{"sqlServerOutput",true}};
        proc.parameters = {input,output};
        using Mode = JdbcRoutineArgumentMode;
        const auto call = sqlServerRoutineCallSql(proc,{{0,{Mode::Default,{}}},{1,{Mode::Null,{}}}});
        QVERIFY(call.contains("[dbo].[a]]b] @amount = DEFAULT, @total = @nd_output_2 OUTPUT"));
        QVERIFY(call.contains("@nd_return_code AS [RETURN_CODE]"));
        QVERIFY(supportsObjectCompile(profile.driver,"procedure"));
        QVERIFY(supportsObjectCompile(profile.driver,"trigger"));
        QVERIFY(!supportsObjectCompile(profile.driver,"view"));
    }
    void mysqlCachedRowsRetainNativeValuesAndUseOfflineWhere() {
        QueryResult result;
        result.columns = {"Amount","Note Text","raw","flags","coordinate"};
        result.columnTypes = {"BIGINT UNSIGNED","VARCHAR","LONGBLOB","BIT(8)","GEOMETRY"};
        result.rows = {
            {QString("18446744073709551614"),QString(""),QByteArray::fromHex("ff00"),QByteArray(1,'\0'),QVariant{}},
            {QString("18446744073709551615"),QString("second"),QVariant{},QByteArray(1,'\x80'),
             QByteArray::fromHex("000000000101000000000000000000f03f0000000000000040")},
            {QString("1"),QVariant{},QVariant{},QVariant{},QVariant{}}
        };
        const auto cancel = cancellation();
        QCOMPARE(filterCachedResult(result,DatabaseKind::MySQL,
            "WHERE amount = 18446744073709551615 OR `note text` = ''",cancel),(QVector<int>{0,1}));
        QCOMPARE(filterCachedResult(result,DatabaseKind::MySQL,
            "`Note Text` IS NULL",cancel),(QVector<int>{2}));
        const auto sql = exportResult(result, ResultExportFormat::Sql, DatabaseKind::MySQL, "snapshot");
        QVERIFY(sql.contains("18446744073709551614, CONVERT(X'' USING utf8mb4), X'ff00', 0x00"));
        QVERIFY(sql.contains("18446744073709551615, CONVERT(X'7365636f6e64' USING utf8mb4), NULL, 0x80"));
        QVERIFY(sql.contains("ST_GeomFromWKB(X'0101000000000000000000f03f0000000000000040', 0)"));
        result.cellTruncated = true;
        QVERIFY_EXCEPTION_THROWN(exportResult(result, ResultExportFormat::Sql,
            DatabaseKind::MySQL, "snapshot"), std::runtime_error);
    }
    void mysqlEditableResultChecksTheOriginalSourceAndDictionary() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        profile.database = "sample";
        MySqlCatalog db;
        QueryResult snapshot;
        snapshot.columns = {"id"};
        snapshot.rows = {{1}};
        const auto cancel = cancellation();
        const auto source = queryDataSource(db,profile,"SELECT * FROM `items` WHERE id=1",cancel,&snapshot);
        QVERIFY(source && source->editableSnapshot);
        const auto node = source->editableSnapshot->table.node;
        QCOMPARE(node.tableProperties.value("queryEditIdentity").toString(), QString("fixture-server/42"));
        db.version = "5.7.44";
        db.id = 45;
        QCOMPARE(queryEditTableIdentity(db,node,cancel,profile.driver), QString("fixture-server/45"));
        QCOMPARE(readMySqlTableTablespace(db,node,cancel), QString("innodb_system（系统表空间），data"));
        db.canReadIdentity = false;
        const auto fallback = queryDataSource(db,profile,"SELECT * FROM `items`",cancel,&snapshot);
        QVERIFY(fallback && !fallback->editableSnapshot);
        db.temporary = true;
        QVERIFY(!queryDataSource(db,profile,"SELECT * FROM `items`",cancel,&snapshot));
    }
    void mariaDbEditableResultReadsServerIdentityAndPartitionPlacement() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MariaDB;
        profile.database = "sample";
        MySqlCatalog db;
        db.version = "5.5.5-11.4.9-MariaDB";
        QueryResult snapshot;
        snapshot.columns = {"id"};
        snapshot.rows = {{1}};
        const auto cancel = cancellation();
        const auto source = queryDataSource(db, profile, "SELECT * FROM items", cancel, &snapshot);
        QVERIFY(source && source->editableSnapshot);
        const auto node = source->editableSnapshot->table.node;
        QCOMPARE(node.tableProperties.value("queryEditIdentity").toString(), QString("fixture-server/42"));
        QCOMPARE(readMariaDbTableTablespace(db, node, cancel),
                 QString("sample/items#P#p0，sample/items#P#p1"));
        db.canReadIdentity = false;
        const auto fallback = queryDataSource(db, profile, "SELECT * FROM items", cancel, &snapshot);
        QVERIFY(fallback && !fallback->editableSnapshot);
    }
    void oceanBaseMySqlCachedEditingPinsTenantAndTablets() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OceanBase;
        profile.database = "sample";
        MySqlCatalog db;
        db.version = "5.7.25-OceanBase_CE-v4.3.5.5";
        QueryResult snapshot;
        snapshot.columns = {"id"};
        snapshot.rows = {{1}};
        const auto cancel = cancellation();
        const auto source = queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(source && source->editableSnapshot);
        const auto node = source->editableSnapshot->table.node;
        const auto identity = node.tableProperties.value("queryEditIdentity").toString();
        QVERIFY(!identity.isEmpty());
        QCOMPARE(queryEditTableIdentity(db,node,cancel,profile.driver),identity);
        ++db.tablet;
        QVERIFY(queryEditTableIdentity(db,node,cancel,profile.driver) != identity);
        --db.tablet;
        db.tenant = "other";
        QVERIFY(queryEditTableIdentity(db,node,cancel,profile.driver) != identity);
        db.canReadIdentity = false;
        const auto fallback = queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(fallback && !fallback->editableSnapshot);
        const auto table = readTableDefinition(db,profile,node,cancel);
        QCOMPARE(table.tablespace,QString("storage"));
        QVERIFY(std::any_of(table.objects.cbegin(),table.objects.cend(),[](const auto& o) {
            return o.kind == TableObjectKind::Check && o.name == "positive" && !o.enabled;
        }));
    }
    void oceanBaseMySqlStorageStatementsFollowServerCapabilities() {
        using Action = TablespaceAction;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OceanBase;
        profile.serverVersion = "5.7.25-OceanBase-v5.0.1.0";
        QVERIFY(supportsOceanBaseMySqlDefaultTablespace(profile.serverVersion));
        QVERIFY(!supportsOceanBaseMySqlDefaultTablespace("5.7.25-OceanBase_CE-v4.3.5.5"));
        CatalogNode database;
        database.kind = "database";
        database.database = "sample";
        MySqlCatalog db;
        db.version = profile.serverVersion;
        const auto settings = readDatabaseTablespaceSettings(db,profile,database,cancellation());
        QVERIFY2(settings.error.isEmpty(),qPrintable(settings.error));
        QCOMPARE(settings.settings.value("databaseDefault").toString(),QString("space`name"));
        TablespaceRequest request;
        request.action = Action::SetDatabaseDefault;
        request.expectedDatabase = settings.settings.value("databaseIdentity").toString();
        request.expectedDefault = settings.settings.value("databaseDefault").toString();
        QCOMPARE(tablespaceSql(profile,database,request),QString("ALTER DATABASE `sample` DEFAULT TABLESPACE NULL"));
        CatalogNode folder;
        folder.kind = "tablespaces";
        request.action = Action::Create;
        request.name = "new space";
        QCOMPARE(tablespaceSql(profile,folder,request),QString("CREATE TABLESPACE `new space`"));
        request.action = Action::Encrypt;
        request.encryption = "SM4-GCM";
        QCOMPARE(tablespaceSql(profile,folder,request),QString("ALTER TABLESPACE `new space` ENCRYPTION='SM4-GCM'"));
        request.action = Action::Drop;
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile,folder,request),std::runtime_error);
        request.confirmation = request.name;
        QCOMPARE(tablespaceSql(profile,folder,request),QString("DROP TABLESPACE `new space`"));
        MySqlAccountChange account;
        account.key = {"test","localhost"};
        account.password = "fixture-secret";
        account.defaultTablespace = "space`name";
        const auto preview = previewMySqlAccountChange(profile.driver,account,false);
        QVERIFY(preview.endsWith("DEFAULT TABLESPACE `space``name`"));
        QVERIFY(!preview.contains(account.password));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"sample",true),QString("DROP DATABASE `sample`;"));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"oceanbase",true),std::runtime_error);
    }
    void polarDbMySqlCachesUseInnodbIdentityAndNativeCalls() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::PolarDbMySql;
        profile.database = "sample";
        MySqlCatalog db;
        db.version = "8.0.18";
        QueryResult snapshot;
        snapshot.columns = {"id"};
        snapshot.rows = {{1}};
        const auto cancel = cancellation();
        const auto cached = queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(cached && cached->editableSnapshot);
        const auto node = cached->editableSnapshot->table.node;
        QCOMPARE(queryEditTableIdentity(db,node,cancel,profile.driver),QString("fixture-server/42"));
        ++db.id;
        QVERIFY(queryEditTableIdentity(db,node,cancel,profile.driver) != "fixture-server/42");
        db.canReadIdentity = false;
        const auto fallback = queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(fallback && !fallback->editableSnapshot);
        QVERIFY(supportsInnoDbTablespaceTransport(profile.driver,node));
        QCOMPARE(tablespaceFamily(profile.driver),TablespaceFamily::MySql);
        QVERIFY(supportsTableTablespace(profile.driver,true));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"sample",true),QString("DROP DATABASE `sample`;"));
        SourceDefinition procedure;
        procedure.exists = true;
        procedure.node.kind = "procedure";
        procedure.node.database = "sample";
        procedure.node.object = "record_count";
        QCOMPARE(mysqlRoutineCallSql(profile.driver,procedure,{}),QString("CALL `sample`.`record_count`();"));
    }
    void polarDbXCachedEditingAndAccountPlansUseLogicalDatabaseScope() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::PolarDbX;
        profile.database = "sample";
        QVERIFY(nodeActions("connection",true,profile.driver).contains(NodeAction::ServerAccounts));
        MySqlCatalog db;
        db.version = "5.7.25-PolarDB-X-5.4.20";
        const auto cancel = cancellation();
        QueryResult snapshot;
        snapshot.columns = {"id"};
        snapshot.rows = {{1}};
        const auto source = queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(source && source->editableSnapshot);
        const auto node = source->editableSnapshot->table.node;
        const auto original = node.tableProperties.value("queryEditIdentity").toString();
        QVERIFY(!original.isEmpty());
        QCOMPARE(queryEditTableIdentity(db,node,cancel,profile.driver),original);
        db.physicalSuffix = "n2";
        QVERIFY(queryEditTableIdentity(db,node,cancel,profile.driver)!=original);
        db.distributedTableDdl = "CREATE TABLE `items` (`id` INT PRIMARY KEY, "
            "GLOBAL INDEX `idx_global` (`id`) COVERING (`status`) PARTITION BY KEY (`id`), "
            "CLUSTERED COLUMNAR INDEX `idx_columns` (`id`) PARTITION BY KEY (`id`)) ENGINE=InnoDB";
        const auto definition = readTableDefinition(db,profile,node,cancel);
        QCOMPARE(definition.objects.size(),2);
        QCOMPARE(definition.objects.at(0).method,QString("GLOBAL"));
        QCOMPARE(definition.objects.at(1).method,QString("CLUSTERED COLUMNAR"));
        QVERIFY(!definition.objects.at(1).protectedReason.isEmpty());
        auto edited = definition;
        edited.objects.removeLast();
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,definition,edited),std::runtime_error);
        db.showMaterialized = true;
        QVERIFY(queryEditTableIdentity(db,node,cancel,profile.driver).isEmpty());
        MySqlAccountChange account;
        account.key = {"sample","localhost"};
        account.password = "fixture-secret";
        account.action = MySqlAccountAction::SetPassword;
        const auto password = previewMySqlAccountChange(profile.driver,account,false);
        QVERIFY(password.contains("PASSWORD('[密码已隐藏]')"));
        QVERIFY(!password.contains(account.password));
        account.action = MySqlAccountAction::Grant;
        account.privilegesOn = {MySqlPrivilegeScope::Database,"sample_dev",{}};
        account.privileges = {"SELECT","INDEX"};
        QCOMPARE(previewMySqlAccountChange(profile.driver,account,false),
                 QString("GRANT SELECT, INDEX ON `sample_dev`.* TO `sample`@`localhost`"));
        account.privilegesOn.scope = MySqlPrivilegeScope::Global;
        QVERIFY_EXCEPTION_THROWN(previewMySqlAccountChange(profile.driver,account,false),std::runtime_error);
    }
    void customMySqlUsesNativeFeaturesAndDetectsHeatWave() {
        const auto kind=DatabaseKind::CustomMySql;
        ConnectionProfile profile;
        profile.driver=kind;
        profile.database="sample";
        QueryResult snapshot;
        snapshot.columns={"id"};
        snapshot.rows={{1}};
        MySqlCatalog db;
        const auto cancel=cancellation();
        const auto editable=queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(editable && editable->editableSnapshot);
        const auto& source=editable->editableSnapshot->table;
        QVERIFY(supportsInnoDbTablespaceTransport(kind,source.node));
        QCOMPARE(innoDbTransportSql(profile,source.node,InnoDbTransportAction::Import),
                 QString("ALTER TABLE `sample`.`items` IMPORT TABLESPACE"));
        QVERIFY(supportsNamespace(kind,NamespaceKind::Database));
        QVERIFY(supportsMysqlEvents(kind));
        QVERIFY(supportsMySqlAccountWorkbench(kind));
        QVERIFY(supportsMySqlTestCopy(kind));
        QCOMPARE(tablespaceFamily(kind),TablespaceFamily::MySql);
        const auto version=compilerMySqlVersion(kind,DatabaseVersion::Auto,DatabaseVersion::Unknown,"8.4.6");
        QVERIFY(version && version->major==8 && version->minor==4);
        CatalogNode views;
        views.kind="materializedViews";
        views.database="sample";
        const auto catalog=loadCatalog(db,profile,views,cancel);
        QVERIFY2(catalog.error.isEmpty(),qPrintable(catalog.error));
        QCOMPARE(catalog.nodes.size(),1);
        const auto view=catalog.nodes.front();
        QCOMPARE(view.object,QString("snapshot_view"));
        QVERIFY(!sourceTemplate(profile,view).contains("REFRESH COMPLETE"));
        QCOMPARE(materializedViewRefreshSql(profile,view),QString("SELECT COUNT(*) FROM `sample`.`snapshot_view`"));
        QCOMPARE(catalogObjectChangeSql(profile,view,CatalogObjectChange::Drop),
                 QString("DROP VIEW `sample`.`snapshot_view`"));
        db.heatWave=false;
        QVERIFY(loadCatalog(db,profile,views,cancel).nodes.isEmpty());
    }
    void goldenDbRetainsShardPlacementAndCatalogIdentity() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::GoldenDb;
        profile.database="sample";
        MySqlCatalog db;
        db.version="8.0.30-GoldenDB";
        const auto cancel=cancellation();
        QueryResult snapshot;
        snapshot.columns={"id"};
        snapshot.rows={{1}};
        const auto found=queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(found && found->editableSnapshot);
        const auto& source=found->editableSnapshot->table;
        QCOMPARE(source.goldenDbShardKeys,QStringList{"id"});
        QCOMPARE(source.goldenDbGroups,(QStringList{"g1","g2"}));
        QCOMPARE(source.goldenDbPlacement,QString("DISTRIBUTED BY HASH(`id`)(g1,g2)"));
        const auto identity=source.node.tableProperties.value("queryEditIdentity").toString();
        QVERIFY(!identity.isEmpty());
        ++db.tablet;
        QVERIFY(goldenDbTableIdentity(db,source.node,cancel)!=identity);
        db.canReadIdentity=false;
        const auto fallback=queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(fallback && !fallback->editableSnapshot);
        db.distributedTableDdl="CREATE TABLE items (id INT PRIMARY KEY) DISTRIBUTED BY DUPLICATE(g1,g2)";
        const auto advanced=readTableDefinition(db,profile,source.node,cancel,false);
        QVERIFY(!advanced.goldenDbPlacement.isEmpty());
        QVERIFY(advanced.goldenDbShardKeys.isEmpty());
    }
    void goldenDbValidatesShardDesignAndNativeIndexSql() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::GoldenDb;
        TableDefinition draft;
        draft.node.kind="table";
        draft.node.database="sample";
        draft.node.object="inventory";
        TableColumn id;
        id.name="item_id";
        id.type="INTEGER";
        id.primaryKey=1;
        id.nullable=false;
        draft.columns << id;
        draft.goldenDbShardKeys={"item_id"};
        draft.goldenDbGroups={"g1","g2"};
        TableObject index;
        index.name="global_id";
        index.method="GLOBAL";
        index.expression="`item_id`";
        draft.objects << index;
        const auto statements=tableChangeSql(profile,{},draft);
        QVERIFY(statements.front().endsWith("DISTRIBUTED BY HASH(`item_id`)(g1, g2)"));
        QCOMPARE(statements.value(1),QString("CREATE GLOBAL INDEX `global_id` ON `sample`.`inventory` (`item_id`)"));
        const auto restored=tableDefinitionFromJson(tableDefinitionJson(draft));
        QCOMPARE(restored.goldenDbGroups,draft.goldenDbGroups);
        QCOMPARE(restored.goldenDbShardKeys,draft.goldenDbShardKeys);
        draft.goldenDbGroups={"g1","G1"};
        QVERIFY_EXCEPTION_THROWN(createTableSql(profile,draft),std::runtime_error);
        draft.goldenDbGroups={"g1","g2; SELECT 1"};
        QVERIFY_EXCEPTION_THROWN(createTableSql(profile,draft),std::runtime_error);
        draft.goldenDbGroups={"g1","g2"};
        draft.columns.front().nullable=true;
        QVERIFY_EXCEPTION_THROWN(createTableSql(profile,draft),std::runtime_error);
    }
    void goldenDbObjectOperationsRequireTheExactNamespace() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::GoldenDb;
        profile.database="sample";
        CatalogNode node;
        node.database="sample";
        node.name=node.object="items";
        node.kind="materializedView";
        MySqlCatalog db;
        db.version="8.0.30-GoldenDB";
        const auto cancel=cancellation();
        QVERIFY_EXCEPTION_THROWN(verifyGoldenDbMaterializedView(db,node,cancel),std::runtime_error);
        db.showMaterialized=true;
        verifyGoldenDbMaterializedView(db,node,cancel);
        QCOMPARE(materializedViewRefreshSql(profile,node),QString("CALL SYS.DBMS_MVIEW.REFRESH('sample.items')"));
        node.kind="trigger";
        QVERIFY(goldenDbTriggerState(db,node,cancel).value_or(false));
        QCOMPARE(catalogObjectChangeSql(profile,node,CatalogObjectChange::DisableTrigger),
                 QString(R"(ALTER TRIGGER "sample"."items" DISABLE)"));
        node.kind="procedure";
        QCOMPARE(catalogObjectChangeSql(profile,node,CatalogObjectChange::Compile),
                 QString(R"(ALTER PROCEDURE "sample"."items" COMPILE)"));
        node.kind="packageBody";
        QCOMPARE(packageCompileSql(profile,node),QString(R"(ALTER PACKAGE "sample"."items" COMPILE BODY)"));
    }
    void tdSqlCacheRequiresAllShardedPhysicalTables() {
        using K = DatabaseKind;
        ConnectionProfile profile;
        profile.driver = K::TdSql;
        profile.database = "sample";
        MySqlCatalog db;
        db.version = "8.0.30-TDSQL";
        QueryResult snapshot;
        snapshot.columns = {"id"};
        snapshot.rows = {{1}};
        const auto cancel = cancellation();
        const auto cached = queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(cached && cached->editableSnapshot);
        const auto& definition = cached->editableSnapshot->table;
        QCOMPARE(definition.tdSqlShardKey,QString("id"));
        const auto hash = definition.node.tableProperties.value("queryEditIdentity").toString();
        QCOMPARE(tdSqlTableIdentity(db,definition.node,cancel),hash);
        ++db.tablet;
        QVERIFY(tdSqlTableIdentity(db,definition.node,cancel) != hash);
        db.id = 0;
        QVERIFY(tdSqlTableIdentity(db,definition.node,cancel).isEmpty());
    }
    void tdSqlDesignUsesShardKeysAndExplicitWhereClauses() {
        using K = DatabaseKind;
        ConnectionProfile profile;
        profile.driver = K::TdSql;
        profile.database = "sample";
        const auto routing = tdSqlTableRouting(
            "CREATE TABLE `items` (`ID` INT PRIMARY KEY, `text` TEXT COMMENT 'SHARDKEY=noshardkey') SHARDKEY=`ID`");
        QCOMPARE(routing.layout,QString("hash"));
        QCOMPARE(routing.key,QString("ID"));
        QCOMPARE(tdSqlTableRouting("CREATE TABLE t (id INT) SHARDKEY=noshardkey_allset").layout,QString("broadcast"));
        QCOMPARE(tdSqlTableRouting("CREATE TABLE t (id INT) TDSQL_DISTRIBUTED BY RANGE(id) "
                                   "(s1 VALUES LESS THAN (10))").key,QString("id"));
        TableDefinition definition;
        definition.node.kind = "table";
        definition.node.database = profile.database;
        definition.node.object = "items";
        definition.tdSqlLayout = routing.layout;
        definition.tdSqlShardKey = routing.key;
        TableColumn column;
        column.name = "ID";
        column.type = "INT";
        column.nullable = false;
        column.primaryKey = 1;
        definition.columns << column;
        QVERIFY(createTableSql(profile,definition).endsWith(" SHARDKEY=`ID`"));
        const auto reloaded = tableDefinitionFromJson(tableDefinitionJson(definition));
        QCOMPARE(reloaded.tdSqlLayout,definition.tdSqlLayout);
        QCOMPARE(reloaded.tdSqlShardKey,definition.tdSqlShardKey);
        auto invalid = definition;
        invalid.columns.front().primaryKey = 0;
        QVERIFY_EXCEPTION_THROWN(createTableSql(profile,invalid),std::runtime_error);
        TableTask task;
        task.action = TableAction::DeleteRows;
        task.node = definition.node;
        QCOMPARE(tableTaskSql(profile,task),QString("DELETE FROM `sample`.`items` WHERE 1=1"));
        BulkTableInventory inventory;
        inventory.tables << definition.node;
        const auto plan = planBulkTables(profile,inventory,BulkTableAction::DeleteRows);
        QVERIFY(plan.blockers.isEmpty());
        QCOMPARE(plan.transaction,QString("BEGIN"));
        QCOMPARE(plan.statements,QStringList{tableTaskSql(profile,task)});
        QVERIFY(!supportsSourceDesign(profile.driver,"trigger"));
        QVERIFY(!supportsSourceDesign(profile.driver,"procedure"));
        QVERIFY(!supportsNativeMySqlRoutineCall(profile.driver));
        QCOMPARE(tablespaceFamily(profile.driver),TablespaceFamily::Unsupported);
    }
    void tdSqlSequenceCanAdvanceWithoutRecreating() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::TdSql;
        profile.database = "sample";
        SourceDefinition sequence;
        sequence.exists = true;
        sequence.node.kind = "sequence";
        sequence.node.database = profile.database;
        sequence.node.object = "numbers";
        sequence.creationContext["parameters"] = QJsonObject{{"min","1"},{"max","5000"}};
        const auto sql = sequenceParameterSql(profile,sequence,sequence.node,{{"nextValue","100"}});
        QCOMPARE(sql,QString("SELECT TDSQL_SETVAL(`sample`.`numbers`, 100, 0);"));
        QVERIFY_EXCEPTION_THROWN(sequenceParameterSql(profile,sequence,sequence.node,{{"nextValue","0"}}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(sequenceParameterSql(profile,sequence,sequence.node,{{"nextValue","6000"}}),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(sequenceChangeSql(profile,sequence,sequence.node,sql+" SELECT 1;",false),std::runtime_error);
    }
    void doltCachedEditingPinsTheWritableRevision() {
        using K = DatabaseKind;
        ConnectionProfile profile;
        profile.driver = K::Dolt;
        profile.database = "sample/feature/settings";
        MySqlCatalog db;
        db.version = "8.0.11-Dolt";
        db.currentDatabase = profile.database;
        db.branch = "feature/settings";
        const auto cancel = cancellation();
        QueryResult snapshot;
        snapshot.columns = {"id"};
        snapshot.rows = {{1}};
        const auto cached = queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(cached && cached->editableSnapshot);
        const auto node = cached->editableSnapshot->table.node;
        QCOMPARE(node.tableProperties.value("doltWorkingBranch").toString(),profile.database);
        const auto fingerprint = node.tableProperties.value("queryEditIdentity").toString();
        QVERIFY(!fingerprint.isEmpty());
        QCOMPARE(queryEditTableIdentity(db,node,cancel,profile.driver),fingerprint);
        prepareDoltWrite(db,profile.database,cancel);
        db.workingTable = "changed_table";
        QVERIFY(queryEditTableIdentity(db,node,cancel,profile.driver) != fingerprint);
        db.workingTable = "table";
        db.head = "changed_commit";
        QVERIFY(queryEditTableIdentity(db,node,cancel,profile.driver) != fingerprint);
        db.branch = "main";
        QVERIFY(queryEditTableIdentity(db,node,cancel,profile.driver).isEmpty());
        QVERIFY_EXCEPTION_THROWN(prepareDoltWrite(db,profile.database,cancel),std::runtime_error);
        db.branch.clear();
        const auto detached = queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(detached && !detached->editableSnapshot);
        QVERIFY(!queryDataSource(db,profile,"SELECT * FROM items AS OF 'old_commit'",cancel,&snapshot));
    }
    void doltDatabaseDumpOrdersViewsAndSkipsSystemTables() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Dolt;
        profile.database = "sample";
        CatalogNode node;
        node.kind = "database";
        node.database = profile.database;
        MySqlCatalog db;
        db.version = "8.0.11-Dolt";
        QBuffer output;
        QVERIFY(output.open(QIODevice::WriteOnly));
        writeDoltDatabaseContents(db,profile,node,output,true,{cancellation(),{}});
        const auto sql = output.data();
        const auto table = sql.indexOf("CREATE TABLE");
        const auto insert = sql.indexOf("INSERT INTO `items`");
        const auto firstView = sql.indexOf("CREATE VIEW `z_items`");
        const auto secondView = sql.indexOf("CREATE VIEW `a_report`");
        QVERIFY(table >= 0 && insert > table && firstView > insert && secondView > firstView);
        QVERIFY(!sql.contains("dolt_history_items"));
        QVERIFY(sql.contains("SET SESSION foreign_key_checks = @quesail_dump_fk"));
    }
    void doltMenusAndStatementsMatchNativeCapabilities() {
        using K = DatabaseKind;
        ConnectionProfile profile;
        profile.driver = K::Dolt;
        profile.database = "sample";
        QVERIFY(supportsDataEditing(profile.driver));
        QVERIFY(supportsDatabaseSqlDump(profile.driver,false,true));
        QVERIFY(!supportsDatabaseEdit(profile.driver));
        QVERIFY(supportsSourceDesign(profile.driver,"trigger"));
        QVERIFY(supportsSourceDesign(profile.driver,"procedure"));
        QVERIFY(!supportsSourceDesign(profile.driver,"function"));
        QVERIFY(!supportsSourceDesign(profile.driver,"materializedView"));
        QVERIFY(supportsAssistedRoutineDebug(profile.driver));
        QCOMPARE(tablespaceFamily(profile.driver),TablespaceFamily::Unsupported);
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"sample",false),QString("DROP DATABASE `sample`;"));
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"sample/main",false),std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(dropNamespaceSql(profile,NamespaceKind::Database,"dolt_cluster",false),std::runtime_error);
        auto view = CatalogNode{};
        view.kind = "view";
        view.database = profile.database;
        view.object = "source_view";
        QCOMPARE(catalogObjectChangeSql(profile,view,CatalogObjectChange::Rename,"renamed_view"),
            QString("RENAME TABLE `sample`.`source_view` TO `sample`.`renamed_view`"));
        QVERIFY(supportsTableAction(profile.driver,TableAction::Analyze));
        QVERIFY(!supportsTableAction(profile.driver,TableAction::Repair));
        QVERIFY(supportsMysqlEvents(profile.driver));
        MysqlEventDefinition event;
        event.database = profile.database;
        event.draft.name = "daily_report";
        event.draft.body = "INSERT INTO reports VALUES (1)";
        auto changed = event.draft;
        changed.name = "new_schedule";
        changed.status = MysqlEventStatus::Enabled;
        QCOMPARE(mysqlEventSql(profile.driver,event,changed),
            QString("ALTER EVENT `daily_report`\nRENAME TO `new_schedule`\nENABLE;"));
        const auto engine = accountEngine(profile.driver);
        QCOMPARE(engine,AccountEngine::MySql);
        ServerPrincipal account{"reader","%",PrincipalKind::User,{},false};
        QVERIFY(accountActionAvailable(engine,AccountAction::Grant,account,profile.driver));
        QVERIFY(!accountActionAvailable(engine,AccountAction::Rename,account,profile.driver));
    }
    void polarDbXStandardUsesInnodbIdentityAndManagedCapabilities() {
        using K = DatabaseKind;
        ConnectionProfile profile;
        profile.driver = K::PolarDbXStandard;
        profile.database = "sample";
        MySqlCatalog db;
        db.version = "8.0.42-X-Cluster-8.4.21";
        const auto cancel = cancellation();
        QueryResult snapshot;
        snapshot.columns = {"id"};
        snapshot.rows = {{1}};
        const auto data = queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(data && data->editableSnapshot);
        const auto table = data->editableSnapshot->table;
        QCOMPARE(queryEditTableIdentity(db,table.node,cancel,profile.driver),QString("fixture-server/42"));
        QVERIFY(supportsDataEditing(profile.driver));
        QVERIFY(supportsSourceDesign(profile.driver,"trigger"));
        QVERIFY(supportsSourceDesign(K::PolarDbX,"procedure"));
        QVERIFY(!supportsSourceDesign(K::PolarDbX,"trigger"));
        QVERIFY(supportsNativeMySqlRoutineCall(profile.driver));
        QVERIFY(!supportsSourceDesign(profile.driver,"materializedView"));
        QCOMPARE(accountEngine(profile.driver),AccountEngine::MySql);
        ServerAccountChange role;
        role.principal = {"report_reader","%",PrincipalKind::Role,{},false};
        QCOMPARE(previewServerAccountChange(profile,role),QString("CREATE ROLE `report_reader`@`%`"));
        QVERIFY(supportsDatabaseSqlDump(profile.driver,false));
        QCOMPARE(dropNamespaceSql(profile,NamespaceKind::Database,"sample",true), QString("DROP DATABASE `sample`;"));
        CatalogNode folder;
        folder.kind = "tablespaces";
        QCOMPARE(tablespaceFamily(profile.driver),TablespaceFamily::MySql);
        QVERIFY(tablespaceActions(profile,folder).isEmpty());
        QVERIFY(!supportsInnoDbTablespaceTransport(profile.driver,table.node));
        QVERIFY(supportsTableTablespace(profile.driver,true));
        auto placement = table;
        placement.engine = "InnoDB";
        placement.tablespace = "orders space";
        QVERIFY(createTableSql(profile,placement).contains("TABLESPACE=\x60orders space\x60"));
        MysqlEventDefinition event;
        event.database = profile.database;
        MysqlEventDraft edits;
        edits.name = "rollup";
        edits.body = "SELECT 1";
        QVERIFY(mysqlEventSql(profile.driver,event,edits).startsWith("CREATE EVENT `sample`.`rollup`"));
        event.draft = edits;
        edits.comment = "updated";
        QVERIFY_EXCEPTION_THROWN(mysqlEventSql(profile.driver,event,edits),std::runtime_error);
    }
    void tidbResultEditingPinsTheClusterAndTableIdentity() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::TiDB;
        profile.database = "sample";
        MySqlCatalog db;
        db.version = "5.7.25-TiDB-v8.5.7";
        QueryResult snapshot;
        snapshot.columns = {"id"};
        snapshot.rows = {{1}};
        const auto cancel = cancellation();
        const auto source = queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(source && source->editableSnapshot);
        const auto node = source->editableSnapshot->table.node;
        const auto original = node.tableProperties.value("queryEditIdentity").toString();
        QVERIFY(original.endsWith("/42"));
        QCOMPARE(queryEditTableIdentity(db,node,cancel,profile.driver), original);
        db.pdAddress = "another-pd:2379";
        QVERIFY(queryEditTableIdentity(db,node,cancel,profile.driver) != original);
        db.canReadIdentity = false;
        const auto fallback = queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot);
        QVERIFY(fallback && !fallback->editableSnapshot);
        db.temporary = true;
        QVERIFY(!queryDataSource(db,profile,"SELECT * FROM items",cancel,&snapshot));
    }
    void tidbDdlAndMenusFollowNativeCapabilities() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::TiDB;
        profile.database = "sample";
        profile.serverVersion = "5.7.25-TiDB-v8.5.7";
        MySqlCatalog db;
        db.version = profile.serverVersion;
        CatalogNode table;
        table.database = "sample";
        table.object = "items";
        table.kind = "table";
        const auto cancel = cancellation();
        const auto before = readTableDefinition(db,profile,table,cancel);
        QCOMPARE(before.node.tableProperties.value("tiDbPrimaryKeyType").toString(), QString("NONCLUSTERED"));
        QCOMPARE(before.objects.size(),1);
        QVERIFY(!before.objects.front().enabled);
        auto after = before;
        after.objects.front().enabled = true;
        QCOMPARE(tableChangeSql(profile,before,after),
                 QStringList{"ALTER TABLE `sample`.`items` ALTER CONSTRAINT `positive` ENFORCED"});
        after.objects.clear();
        QCOMPARE(tableChangeSql(profile,before,after),
                 QStringList{"ALTER TABLE `sample`.`items` DROP CONSTRAINT `positive`"});

        auto foreign = before;
        TableObject fk;
        fk.kind = TableObjectKind::ForeignKey;
        fk.name = fk.originalName = "fk_item";
        fk.columns = {"id"};
        fk.referenceTable = "source";
        fk.referenceSchema = "sample";
        fk.referenceColumns = {"id"};
        foreign.objects << fk;
        after = foreign;
        after.objects.last().referenceTable = "new_source";
        const auto replacement = tableChangeSql(profile,foreign,after);
        QCOMPARE(replacement.size(),2);
        QVERIFY(replacement[0].contains("DROP FOREIGN KEY `fk_item`, ADD CONSTRAINT `quesail_constraint_"));
        QVERIFY(replacement[1].contains("ADD CONSTRAINT `fk_item` FOREIGN KEY"));

        after = before;
        after.columns.front().primaryKey = 0;
        QCOMPARE(tableChangeSql(profile,before,after),
                 QStringList{"ALTER TABLE `sample`.`items` DROP PRIMARY KEY"});
        auto clustered = before;
        clustered.node.tableProperties["tiDbPrimaryKeyType"] = "CLUSTERED";
        QVERIFY_EXCEPTION_THROWN(tableChangeSql(profile,clustered,after),std::runtime_error);
        auto withoutKey = after;
        after.columns.front().primaryKey = 1;
        QCOMPARE(tableChangeSql(profile,withoutKey,after),
                 QStringList{"ALTER TABLE `sample`.`items` ADD PRIMARY KEY (`id`) NONCLUSTERED"});

        auto compositeBase = before;
        TableColumn newKey;
        newKey.name = newKey.originalName = "number";
        newKey.type = "INT";
        newKey.nullable = false;
        compositeBase.columns << newKey;
        after = compositeBase;
        after.columns[0].primaryKey = 0;
        after.columns[1].primaryKey = 1;
        const auto keyPlan = tableChangeSql(profile,compositeBase,after);
        QCOMPARE(keyPlan.size(),6);
        QVERIFY(keyPlan[0].startsWith("CREATE UNIQUE INDEX `quesail_primary_"));
        QVERIFY(keyPlan[1].startsWith("CREATE UNIQUE INDEX `quesail_primary_"));
        QCOMPARE(keyPlan[2],QString("ALTER TABLE `sample`.`items` DROP PRIMARY KEY"));
        QCOMPARE(keyPlan[3],QString("ALTER TABLE `sample`.`items` ADD PRIMARY KEY (`number`) NONCLUSTERED"));
        QVERIFY(keyPlan[4].startsWith("DROP INDEX `quesail_primary_"));
        QVERIFY(keyPlan[5].startsWith("DROP INDEX `quesail_primary_"));

        TableTask task;
        task.node = table;
        task.action = TableAction::Check;
        QCOMPARE(tableTaskSql(profile,task), QString("ADMIN CHECK TABLE `sample`.`items`"));
        QVERIFY(!supportsTableAction(profile.driver,TableAction::Repair));
        QVERIFY(!supportsTableAction(profile.driver,TableAction::Optimize));
        QVERIFY(!supportsSourceDesign(profile.driver,"trigger"));
        QVERIFY(!supportsSourceDesign(profile.driver,"function"));
        QVERIFY(!supportsSourceDesign(profile.driver,"procedure"));
        auto view = table;
        view.kind = "view";
        QCOMPARE(catalogObjectChangeSql(profile,view,CatalogObjectChange::Rename,"active"),
                 QString("RENAME TABLE `sample`.`items` TO `sample`.`active`"));
    }
    void mysqlHeatWaveMaterializedViewsKeepTheirOwnCatalogAndNativeSyntax() {
        MySqlCatalog db;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        profile.database = "sample";
        const auto cancel = cancellation();
        CatalogNode scope;
        scope.database = "sample";
        scope.kind = "materializedViews";
        const auto catalog = loadCatalog(db,profile,scope,cancel);
        QCOMPARE(catalog.nodes.size(),1);
        const auto materialized = catalog.nodes.front();
        QCOMPARE(materialized.object,QString("snapshot_view"));
        QCOMPARE(materialized.kind,QString("materializedView"));
        QVERIFY(readSourceDefinition(db,profile,materialized,cancel).exists);
        QCOMPARE(sourceDropSql(profile,materialized),QString("DROP VIEW `sample`.`snapshot_view`"));
        QCOMPARE(materializedViewRefreshSql(profile,materialized),
                 QString("SELECT COUNT(*) FROM `sample`.`snapshot_view`"));
        scope.kind = "views";
        QCOMPARE(loadCatalog(db,profile,scope,cancel).nodes.front().object,QString("normal_view"));
        db.heatWave = false;
        QVERIFY(!mysqlHeatWaveAvailable(db,cancel));
    }
    void mysqlTablespaceGrowthAndRoutineCallPlans() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::MySQL;
        CatalogNode space;
        space.kind = "tablespace";
        space.object = "tenant storage";
        space.tableProperties["maxAutoExtendMiB"] = 64;
        TablespaceRequest request;
        request.action = TablespaceAction::SetAutoExtendSize;
        request.sizeMiB = 12;
        QCOMPARE(tablespaceSql(profile,space,request),
                 QString("ALTER TABLESPACE `tenant storage` AUTOEXTEND_SIZE = 12M"));
        request.sizeMiB = 0;
        QVERIFY(tablespaceSql(profile,space,request).endsWith("= 0"));
        request.sizeMiB = 68;
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile,space,request),std::runtime_error);
        SourceDefinition definition;
        definition.exists = true;
        definition.node.kind = "procedure";
        definition.node.database = "sample";
        definition.node.object = "monthly";
        for (const auto& [name, detail] : QList<QPair<QString,QString>>{
                {"period","IN VARCHAR(20)"}, {"amount","INOUT DECIMAL(38,2)"}, {"code","OUT BIGINT"}}) {
            CatalogNode param;
            param.name = name;
            param.detail = detail;
            definition.parameters << param;
        }
        using Mode = JdbcRoutineArgumentMode;
        const auto sql = mysqlRoutineCallSql(DatabaseKind::MySQL,definition,
            {{0,{Mode::Value,"example 'text'"}},{1,{Mode::Value,"9007199254740993.01"}}});
        QVERIFY(sql.contains("CALL `sample`.`monthly`(@quesail_arg_1, @quesail_arg_2, @quesail_arg_3)"));
        QVERIFY(sql.contains("SELECT @quesail_arg_2 AS `amount`, @quesail_arg_3 AS `code`"));
        QVERIFY(!sql.contains("9007199254740993.01"));
        QVERIFY_EXCEPTION_THROWN(mysqlRoutineCallSql(DatabaseKind::MySQL,definition,{{1,{Mode::Value,"1 OR 1=1"}}}),std::runtime_error);
    }
    void oracleQueryEditUsesTheOriginalSnapshotAndStableIdentity() {
        OracleQuerySourceCatalog catalog;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Oracle;
        profile.oracle.addressKind = OracleAddressKind::ServiceName;
        profile.database = "service";
        QueryResult original;
        original.columns = {"ID", "NAME"};
        original.rows = {{8, "A"}, {19, "B"}};
        const auto token = cancellation();
        const QString query = "SELECT * FROM \"Owner\".\"Table\" WHERE ID>1";
        auto source = queryDataSource(catalog, profile, query, token, &original);
        QVERIFY(source && source->editableSnapshot);
        const auto& schema = source->editableSnapshot->table;
        QCOMPARE(schema.node.tableProperties.value("queryEditIdentity").toString(), QString("INSTANCE/4/19"));
        catalog.objectId = 23;
        const auto replacement = queryEditTableIdentity(catalog, schema.node, token);
        QVERIFY(replacement != schema.node.tableProperties.value("queryEditIdentity").toString());

        original.cellTruncated = true;
        source = queryDataSource(catalog, profile, query, token, &original);
        QVERIFY(source && !source->editableSnapshot);
        original.cellTruncated = false;
        catalog.hasPrimaryKey = false;
        source = queryDataSource(catalog, profile, query, token, &original);
        QVERIFY(source && !source->editableSnapshot);
        QVERIFY(!queryDataSource(catalog, profile, "SELECT ID FROM \"Owner\".\"Table\"", token, &original));
    }
    void oceanBaseQueryEditRequiresTheBoundTableIdentity() {
        OracleQuerySourceCatalog catalog;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OceanBaseOracle;
        QueryResult original;
        original.columns = {"ID", "NAME"};
        original.rows = {{8, "A"}, {19, "B"}};
        const auto token = cancellation();
        const auto query = QStringLiteral("SELECT * FROM \"Owner\".\"Table\" WHERE ID>1");
        auto resolved = queryDataSource(catalog, profile, query, token, &original);
        QVERIFY(resolved && resolved->editableSnapshot);
        const auto& node = resolved->editableSnapshot->table.node;
        QCOMPARE(node.tableProperties.value("queryEditIdentity").toString(), QString("oceanbase/19"));
        catalog.objectId = 23;
        QCOMPARE(queryEditTableIdentity(catalog, node, token, profile.driver), QString("oceanbase/23"));
        original.cellTruncated = true;
        resolved = queryDataSource(catalog, profile, query, token, &original);
        QVERIFY(resolved && !resolved->editableSnapshot);
    }
    void oceanBaseTableDataUsesNativeMarkersAndTypedOfflineExport() {
        const auto driver = DatabaseKind::OceanBaseOracle;
        TableColumn field;
        field.type = "NUMBER(38,6)";
        const QString number = "90071992547409930.012345";
        QVector<QVariant> bindings;
        QCOMPARE(bindDataColumn(bindings, number, driver, field), QString("?"));
        QCOMPARE(bindings.front().value<OracleInput>().bytes, number.toUtf8());
        field.type = "DATE";
        QCOMPARE(bindDataColumn(bindings, "2026-12-05", driver, field), QString("TO_DATE(?, 'YYYY-MM-DD')"));
        QueryResult result;
        result.columns = {"Amount", "Text"};
        result.columnTypes = {"NUMBER(38,6)", "NVARCHAR2(40)"};
        result.rows = {{number, QString("O'Hara")}, {QString("12"), QVariant{}}};
        QCOMPARE(filterCachedResult(result, driver, "\"Amount\" > 12", cancellation()), (QVector<int>{0}));
        const auto sql = exportResult(result, ResultExportFormat::Sql, driver, "Sample Table");
        QVERIFY(sql.contains(number.toUtf8()));
        QVERIFY(sql.contains("N'O''Hara'"));
        QVERIFY(sql.contains("INSERT INTO \"Sample Table\""));
    }
    void oceanBaseTablespaceCommandsKeepOnlyLogicalStorageOptions() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::OceanBaseOracle;
        CatalogNode folder;
        folder.kind = "tablespaces";
        TablespaceRequest change;
        change.action = TablespaceAction::Create;
        change.name = "App Space";
        change.encryption = "AES-256";
        QCOMPARE(tablespaceSql(profile, folder, change),
            QString("CREATE TABLESPACE \"App Space\" ENCRYPTION USING 'AES-256'"));
        auto space = folder;
        space.kind = "tablespace";
        space.name = space.object = change.name;
        QCOMPARE(tablespaceActions(profile, space), (QVector<TablespaceAction>{TablespaceAction::Drop}));
        space.tableProperties["canEncrypt"] = true;
        change.action = TablespaceAction::Encrypt;
        QCOMPARE(tablespaceSql(profile, space, change),
            QString("ALTER TABLESPACE \"App Space\" ENCRYPTION USING 'AES-256'"));
        change.action = TablespaceAction::ResizeFile;
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, tablespaceSql(profile, space, change));
        NamespaceDraft user;
        user.kind = NamespaceKind::Schema;
        user.name = "Owner";
        user.password = "offlineSecret";
        user.defaultTablespace = space.name;
        const auto preview = namespaceSql(profile, user);
        QVERIFY(preview.contains("DEFAULT TABLESPACE \"App Space\""));
        QVERIFY(!preview.contains(user.password));
    }
    void damengQueryEditAndExportKeepExactTypes() {
        DamengCatalog db;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Dameng;
        const auto token = cancellation();
        QueryResult rows;
        rows.columns = {"ID","LABEL"};
        rows.rows = {{8,"previous"}};
        const auto simple = QStringLiteral("SELECT * FROM \"Owner\".\"Table\"");
        const auto resolved = queryDataSource(db,profile,simple,token,&rows);
        QVERIFY(resolved && resolved->editableSnapshot);
        const auto& node = resolved->editableSnapshot->table.node;
        QCOMPARE(node.tableProperties.value("queryEditIdentity").toString(),QString("dameng/81"));
        db.objectId = 93;
        QCOMPARE(queryEditTableIdentity(db,node,token,profile.driver),QString("dameng/93"));

        QueryResult values;
        values.columns = {"amount","flag","payload","text"};
        values.columnTypes = {"DECIMAL(38,6)","BIT","BLOB","CLOB"};
        const QString number = "90071992547409930.012345";
        values.rows = {{number,"true",QByteArray::fromHex("1234"),QString("A'B")}};
        const auto sql = exportResult(values,ResultExportFormat::Sql,profile.driver,"Table");
        QVERIFY(sql.contains(number.toUtf8()));
        QVERIFY(sql.contains("WRITEAPPEND(quesail_blob_3, 2, 0x1234)"));
        QVERIFY(sql.contains("LENGTH('A''B')"));
        QCOMPARE(filterCachedResult(values,profile.driver,"amount > 5 AND flag = TRUE",token),(QVector<int>{0}));
        TableColumn field;
        field.type = "DECIMAL(38,6)";
        QVector<QVariant> bindings;
        QCOMPARE(bindDataColumn(bindings,number,profile.driver,field),QString("?"));
        QCOMPARE(bindings.front().value<OracleInput>().bytes,number.toUtf8());
    }
    void damengSchemaExportClosesItsMetadataHandleOnSuccessAndFailure() {
        DamengCatalog catalog;
        QBuffer output;
        QVERIFY(output.open(QIODevice::WriteOnly));
        const TaskContext task{cancellation(),{}};
        QVERIFY(supportsDatabaseSqlDump(DatabaseKind::Dameng,true));
        QVERIFY(!supportsDatabaseSqlDump(DatabaseKind::Dameng,true,true));
        writeDamengSchemaSql(catalog,"Owner",output,task);
        QCOMPARE(catalog.closed,1);
        QVERIFY(output.data().contains("CREATE TABLE \"Owner\".\"Table\" (ID INT);"));
        QVERIFY(output.data().contains("END;\n/"));
        DamengCatalog failure;
        failure.failRead=true;
        QVERIFY_EXCEPTION_THROWN(writeDamengSchemaSql(failure,"Owner",output,task),std::runtime_error);
        QCOMPARE(failure.closed,1);
        prepareDamengCascade(catalog,task.cancel);
        QVERIFY(catalog.cascade);
    }
    void damengFileAndIndexCommandsUseNativeDdl() {
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Dameng;
        CatalogNode node;
        node.kind="tablespace";
        node.name=node.object="APPS";
        node.detail="PERMANENT";
        node.tableProperties={{"status","ONLINE"},{"files",2},{"fileLimit",128}};
        TablespaceRequest request;
        request.action=TablespaceAction::ResizeFile;
        request.location="/server/data/APPS1.DBF";
        request.fileIdentity="file/1";
        request.sizeMiB=200;
        QCOMPARE(tablespaceSql(profile,node,request),QString("ALTER TABLESPACE \"APPS\" RESIZE DATAFILE '/server/data/APPS1.DBF' TO 200"));
        request.action=TablespaceAction::RenameFile;
        request.newFilePath="/server/data/APPS2.DBF";
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile,node,request),std::runtime_error);
        node.tableProperties["status"]="OFFLINE";
        QVERIFY(tablespaceSql(profile,node,request).endsWith("TO '/server/data/APPS2.DBF'"));
        CatalogNode index;
        index.kind="index";
        index.name="ITEM_NAME";
        index.schema="APP";
        index.object="ITEM";
        request.action=TablespaceAction::MoveIndex;
        request.name="APPS";
        request.indexOwner="APP";
        request.indexIdentity="41";
        request.indexDefinition="CREATE UNIQUE INDEX \"APP\".\"ITEM_NAME\" ON \"APP\".\"ITEM\"(UPPER(NAME)) STORAGE(ON \"MAIN\", CLUSTERBTR);";
        request.expectedIndexTablespace="MAIN";
        const auto ddl = tablespaceSql(profile,index,request);
        QVERIFY(ddl.startsWith("CREATE OR REPLACE UNIQUE INDEX"));
        QVERIFY(ddl.endsWith("STORAGE(ON \"APPS\", CLUSTERBTR)"));
        ServerAccountChange user;
        user.principal.name="APP";
        user.password="not-in-preview";
        user.defaultTablespace="APPS";
        user.defaultIndexTablespace="APPS_INDEX";
        user.tablespaceQuotaMiB=256;
        const auto preview = previewServerAccountChange(profile,user);
        QVERIFY(preview.endsWith("DEFAULT TABLESPACE \"APPS\" DEFAULT INDEX TABLESPACE \"APPS_INDEX\" QUOTA 256M ON \"APPS\""));
        QVERIFY(!preview.contains(user.password));
    }
    void damengRoutinePlansKeepOutputParametersAndOmitDefaults() {
        SourceDefinition source;
        source.exists=true;
        source.node.kind="function";
        source.node.schema="APP";
        source.node.object="LOOKUP";
        source.node.tableProperties["packageName"]="API";
        CatalogNode returned, input, output, optional;
        returned.name="RETURN"; returned.detail="RETURN DECIMAL(32,12)";
        input.name="P_ID"; input.detail="IN BIGINT";
        output.name="ROWS_OUT"; output.detail="OUT SYS_REFCURSOR";
        optional.name="P_LABEL"; optional.detail="IN VARCHAR(50)";
        optional.tableProperties["defaulted"]=true;
        source.parameters={input,output,optional,returned};
        const auto call = jdbcRoutineCall(DatabaseKind::Dameng,source,{{0,{JdbcRoutineArgumentMode::Value,"9007199254740993"}},
            {2,{JdbcRoutineArgumentMode::Default,{}}}});
        QCOMPARE(call.sql,QString("{? = call \"APP\".\"API\".\"LOOKUP\"(?, ?)}"));
        QCOMPARE(call.parameters.size(),3);
        QVERIFY(call.parameters[0].output);
        QCOMPARE(call.parameters[1].value.toString(),QString("9007199254740993"));
        QCOMPARE(call.parameters[2].type,2012);
        QVERIFY(call.parameters[2].output);
        QVERIFY(!call.parameters[2].input);
    }
    void yashanBindsAndExportsExactValuesAndPlansNativeCalls() {
        const auto kind = DatabaseKind::YashanDb;
        const QString number = "90071992547409930.012345";
        TableColumn field;
        field.type = "NUMBER(38,6)";
        QVector<QVariant> bindings;
        QCOMPARE(bindDataColumn(bindings, number, kind, field), QString("?"));
        QCOMPARE(bindings.front().value<OracleInput>().bytes, number.toUtf8());
        QueryResult values;
        values.columns = {"amount","payload"};
        values.columnTypes = {"NUMBER","BLOB"};
        values.rows = {{number, QByteArray::fromHex("1234")}};
        QVERIFY(exportResult(values,ResultExportFormat::Sql,kind,"APP.DATA").contains("TO_BLOB(HEXTORAW('1234'))"));
        QCOMPARE(filterCachedResult(values,kind,"amount > 5",cancellation()),(QVector<int>{0}));

        SourceDefinition source;
        source.exists = true;
        source.node.kind = "function";
        source.node.schema = "App";
        source.node.object = "Price";
        CatalogNode result, input, output;
        result.name = "RETURN";
        result.detail = "RETURN NUMBER";
        input.name = "VAL";
        input.detail = "IN NUMBER";
        input.tableProperties["defaulted"] = true;
        output.name = "LABEL";
        output.detail = "OUT VARCHAR(24)";
        source.parameters = {result,input,output};
        const auto call = jdbcRoutineCall(kind,source,{{1,{JdbcRoutineArgumentMode::Default,{}}}});
        QCOMPARE(call.sql,QString("BEGIN ? := \"App\".\"Price\"(\"LABEL\" => ?); END;"));
        QCOMPARE(call.parameters.size(),2);
        QVERIFY(call.parameters[0].output);
        QVERIFY(call.parameters[1].output);
        const auto invocation = jdbcDebugCallSql(kind,source,{{1,"DEFAULT"}});
        QVERIFY(invocation.contains("quesail_debug_return := \"App\".\"Price\"(\"LABEL\" => quesail_debug_arg_3);"));
    }
    void yashanStorageAndAccountPlansUseNativeClauses() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::YashanDb;
        CatalogNode folder;
        folder.kind = "tablespaces";
        TablespaceRequest request;
        request.name = "TempApp";
        request.temporary = true;
        request.location = "/db/temp/app.tmp";
        QCOMPARE(tablespaceSql(profile,folder,request),
                 QString("CREATE TEMPORARY TABLESPACE \"TempApp\" TEMPFILE '/db/temp/app.tmp' SIZE 64M"));
        CatalogNode space;
        space.kind = "tablespace";
        space.object = "AppData";
        space.detail = "PERMANENT";
        space.tableProperties["status"] = "ONLINE";
        request.action = TablespaceAction::Shrink;
        request.sizeMiB = 128;
        QCOMPARE(tablespaceSql(profile,space,request),
                 QString("ALTER TABLESPACE \"AppData\" SHRINK SPACE KEEP 128M"));
        QVERIFY(!tablespaceActions(profile,space).contains(TablespaceAction::SetDatabaseDefault));
        QVERIFY(!tablespaceActions(profile,space).contains(TablespaceAction::ReadOnly));

        ServerAccountChange user;
        user.principal.name = "AppUser";
        user.password = "secret_password";
        user.defaultTablespace = "AppData";
        user.temporaryTablespace = "TempApp";
        user.tablespaceQuotaMiB = -1;
        const auto preview = previewServerAccountChange(profile,user);
        QVERIFY(preview.endsWith("DEFAULT TABLESPACE \"AppData\" TEMPORARY TABLESPACE \"TempApp\" QUOTA UNLIMITED ON \"AppData\""));
        QVERIFY(!preview.contains(user.password));
    }
    void oracleCachedRowsPreserveTypesAndLargeObjects() {
        QueryResult result;
        result.columns = {"Id", "Old time", "when", "Payload", "Details", "Description"};
        result.columnTypes = {"NUMBER(38,6)", "DATE", "TIMESTAMP WITH TIME ZONE", "BLOB", "CLOB", "NVARCHAR2(40)"};
        result.rows = {{QString("90071992547409930.012345"), QString("2026-11-01 01:05:07"),
                        QString("2026-11-01 01:05:07.123456789 -04:00"), QByteArray(2400, char(0x8A)),
                        QString(999, QChar(0x4E2D)) + QString::fromUtf8("🙂 tail'"), QString("quoted '")}};
        const auto sql = exportResult(result, ResultExportFormat::Sql, DatabaseKind::Oracle, "Sample Table");
        QVERIFY(sql.contains("INSERT INTO \"Sample Table\" (\"Id\", \"Old time\", \"when\", \"Payload\", \"Details\", \"Description\")"));
        QVERIFY(sql.contains("90071992547409930.012345, CAST(TIMESTAMP '2026-11-01 01:05:07' AS DATE)"));
        QVERIFY(sql.contains("TIMESTAMP '2026-11-01 01:05:07.123456789 -04:00'"));
        QVERIFY(sql.contains("SYS.DBMS_LOB.WRITEAPPEND(quesail_blob_4, 2000,"));
        QVERIFY(sql.contains("SYS.DBMS_LOB.WRITEAPPEND(quesail_blob_4, 400,"));
        QVERIFY(sql.contains(" || TO_CLOB('" + QString::fromUtf8("🙂 tail''").toUtf8() + "')"));
        QVERIFY(sql.contains("N'quoted '''"));
        QVERIFY(sql.endsWith("END;\n/\n"));

        result.rows.front()[3] = QByteArray::fromHex("0001ff");
        const auto small = exportResult(result, ResultExportFormat::Sql, DatabaseKind::Oracle, "Sample Table");
        QVERIFY(small.contains("TO_BLOB(HEXTORAW('0001ff'))"));
        QVERIFY(!small.contains("DECLARE"));

        result.rows.front()[0] = QString("1,2");
        QVERIFY_EXCEPTION_THROWN(exportResult(result, ResultExportFormat::Sql, DatabaseKind::Oracle, "Sample Table"),
                                 std::runtime_error);
    }
    void oracleSchemaWritesDataBeforeDependentObjectsAndClosesSnapshot() {
        OracleSchemaCatalog catalog;
        QByteArray bytes;
        QBuffer output(&bytes);
        QVERIFY(output.open(QIODevice::WriteOnly));
        QVERIFY(supportsDatabaseSqlDump(DatabaseKind::Oracle, true, true));
        QVERIFY(!supportsDatabaseSqlDump(DatabaseKind::Oracle, false, true));
        writeOracleSchemaSql(catalog, "Owner", output, {cancellation(), {}}, true);
        QCOMPARE(catalog.starts, (QVector<qlonglong>{1,129}));
        QCOMPARE(catalog.rollbacks, 1);
        QVERIFY(!catalog.snapshot);
        const auto load = bytes.indexOf("INSERT INTO \"Owner\".\"Table\" (\"id\") VALUES (129);");
        QVERIFY(load > bytes.indexOf("MODIFY (\"id\" GENERATED BY DEFAULT AS IDENTITY)"));
        QVERIFY(load < bytes.indexOf("MODIFY (\"id\" GENERATED ALWAYS AS IDENTITY (START WITH LIMIT VALUE))"));
        QVERIFY(load < bytes.indexOf("CREATE TRIGGER"));

        OracleSchemaCatalog failed;
        failed.failSecondPage = true;
        QVERIFY_EXCEPTION_THROWN(writeOracleSchemaSql(failed, "Owner", output, {cancellation(), {}}, true),
                                 std::runtime_error);
        QCOMPARE(failed.rollbacks, 1);
        QVERIFY(!failed.snapshot);
    }
    void oracleTablespaceCommandsRespectFileTypesAndContainer() {
        using Action = TablespaceAction;
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Oracle;
        CatalogNode space;
        space.kind = "tablespace";
        space.name = space.object = "User Space";
        space.detail = "TEMPORARY";
        space.tableProperties = {{"status", "ONLINE"}, {"bigfile", "NO"}, {"extents", "LOCAL"}};
        const auto available = tablespaceActions(profile, space);
        QVERIFY(available.contains(Action::ConfigureFileGrowth));
        QVERIFY(available.contains(Action::DropFile));
        QVERIFY(!available.contains(Action::SetForceLogging));
        TablespaceRequest change;
        change.action = Action::ResizeFile;
        change.location = "/private/temp's.dbf";
        change.fileIdentity = "fixture-file";
        change.sizeMiB = 256;
        QCOMPARE(tablespaceSql(profile, space, change), QString("ALTER DATABASE TEMPFILE '/private/temp''s.dbf' RESIZE 256M"));
        change.action = Action::DropFile;
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile, space, change), std::runtime_error);
        change.confirmation = change.location;
        QCOMPARE(tablespaceSql(profile, space, change), QString("ALTER TABLESPACE \"User Space\" DROP TEMPFILE '/private/temp''s.dbf'"));
        change.action = Action::SetDatabaseTemporaryDefault;
        change.expectedDefault = "OLD_TEMP";
        change.expectedDatabase = "3";
        QCOMPARE(tablespaceSql(profile, space, change), QString("ALTER PLUGGABLE DATABASE DEFAULT TEMPORARY TABLESPACE \"User Space\""));
        QCOMPARE(tablespaceActions(ConnectionProfile{}, space).size(), 0);

        space.detail = "PERMANENT";
        change.action = Action::SetForceLogging;
        change.enableSetting = true;
        QCOMPARE(tablespaceSql(profile, space, change), QString("ALTER TABLESPACE \"User Space\" FORCE LOGGING"));
        profile.readOnly = true;
        QVERIFY(tablespaceActions(profile, space).isEmpty());
    }
    void oracleIndexStorageSqlUsesTheSelectedSegment() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Oracle;
        CatalogNode index;
        index.kind = "index";
        index.schema = "Table Owner";
        index.object = "Table";
        index.name = "Index Name";
        TablespaceRequest change;
        change.action = TablespaceAction::MoveIndex;
        change.name = "New Storage";
        change.indexOwner = "Index Owner";
        change.indexIdentity = "133";
        change.expectedIndexTablespace = "Old Storage";
        QCOMPARE(tablespaceSql(profile, index, change),
                 QString("ALTER INDEX \"Index Owner\".\"Index Name\" REBUILD TABLESPACE \"New Storage\""));
        change.indexStorageKind = IndexStorageKind::Subpartition;
        change.indexSegment = "Selected Part";
        QCOMPARE(tablespaceSql(profile, index, change), QString("ALTER INDEX \"Index Owner\".\"Index Name\" "
                 "REBUILD SUBPARTITION \"Selected Part\" TABLESPACE \"New Storage\""));
        change.indexSegment.clear();
        QVERIFY_EXCEPTION_THROWN(tablespaceSql(profile, index, change), std::runtime_error);
    }
    void oracleTypedBindingsKeepExactNumbersAndExplicitLobTypes() {
        QVector<QVariant> bindings;
        TableColumn column;
        column.type = "NUMBER(38,6)";
        const auto number = QString("90071992547409930.012345");
        QCOMPARE(bindDataColumn(bindings, number, DatabaseKind::Oracle, column), QString(":1"));
        const auto numeric = bindings.front().value<OracleInput>();
        QCOMPARE(numeric.kind, OracleInputKind::Number);
        QCOMPARE(numeric.bytes, number.toUtf8());
        column.type = "BLOB";
        QCOMPARE(bindDataColumn(bindings, QByteArray(2500, 'x'), DatabaseKind::Oracle, column), QString(":2"));
        QCOMPARE(bindings.at(1).value<OracleInput>().kind, OracleInputKind::Blob);
        QCOMPARE(bindings.at(1).value<OracleInput>().bytes.size(), 2500);
        column.type = "DATE";
        QCOMPARE(bindDataColumn(bindings, QString("2026-12-05"), DatabaseKind::Oracle, column),
                 QString("TO_DATE(:3, 'YYYY-MM-DD')"));
    }
    void oracleCachedWhereCombinesConditionsWithoutOpeningADatabase() {
        QueryResult result;
        result.columns = {"AMOUNT", "Note Text"};
        result.columnTypes = {"NUMBER", "VARCHAR2"};
        result.rows = {{QString("90071992547409930.012344"), QString("first")},
                       {QString("90071992547409930.012345"), QString("second")},
                       {QVariant{}, QString("")},
                       {QString("7"), QString("other")}};
        const auto cancel = cancellation();
        QCOMPARE(filterCachedResult(result, DatabaseKind::Oracle,
            "WHERE AMOUNT >= 90071992547409930.012345 OR \"Note Text\" IS NULL", cancel), (QVector<int>{1,2}));
        QCOMPARE(filterCachedResult(result, DatabaseKind::Oracle,
            "AMOUNT > 10 AND \"Note Text\" = 'first'", cancel), (QVector<int>{0}));
        QCOMPARE(filterCachedResult(result, DatabaseKind::Oracle,
            "\"Note Text\" LIKE 'se_ond' OR \"Note Text\" LIKE 'fir%'", cancel), (QVector<int>{0,1}));
        result.rows << QVector<QVariant>{QString("4"), QString::fromUtf8("🙂_tail")};
        QCOMPARE(filterCachedResult(result, DatabaseKind::Oracle,
            "\"Note Text\" LIKE '_!_%' ESCAPE '!'", cancel), (QVector<int>{4}));
        QVERIFY_EXCEPTION_THROWN(filterCachedResult(result, DatabaseKind::Oracle,
            "EXISTS (SELECT 1 FROM outside_cache)", cancel), std::runtime_error);
    }
};

QTEST_APPLESS_MAIN(ResultExportTest)
#include "result_export_test.moc"
