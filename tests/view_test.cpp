#include "navidog/node_actions.hpp"
#include "navidog/source_design.hpp"
#include <QTemporaryDir>
#include <QTest>
#include <functional>
#ifdef NAVIDOG_VIEW_DUCKDB
#include <duckdb.h>
#endif

using namespace navidog;
namespace {
class ViewCatalog final : public Database {
public:
    std::function<QueryResult(const QString&)> answer;
    QStringList statements;
    QueryResult execute(const QString& sql, QueryLimits, const Cancellation&) override {
        statements << sql;
        return answer(sql);
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "owned fixture"; }
};
QueryResult rows(QVector<QVector<QVariant>> values, QStringList columns={"definition"}) {
    QueryResult r; r.columns=columns; r.rows=values; return r;
}
CatalogNode viewNode(QString schema="main", QString name="view_owned") {
    CatalogNode n; n.kind="view"; n.schema=schema; n.name=n.object=name; return n;
}
}
class ViewTest final : public QObject {
    Q_OBJECT
private slots:
    void menusFollowCapabilities() {
        for(auto kind:{DatabaseKind::SQLite, DatabaseKind::MySQL, DatabaseKind::MariaDB,
                      DatabaseKind::TiDB, DatabaseKind::OceanBase, DatabaseKind::PolarDbMySql,
                      DatabaseKind::PostgreSQL, DatabaseKind::PolarDbPostgres, DatabaseKind::TimescaleDb,
                      DatabaseKind::CockroachDb, DatabaseKind::YugabyteDb, DatabaseKind::Kingbase,
                      DatabaseKind::UxDb, DatabaseKind::GaussDb, DatabaseKind::OpenGauss,
                      DatabaseKind::Oracle, DatabaseKind::OceanBaseOracle, DatabaseKind::SQLServer,
                      DatabaseKind::H2, DatabaseKind::Db2, DatabaseKind::DuckDb, DatabaseKind::Dameng}) {
            QVERIFY2(supportsSourceDesign(kind,"view"),qPrintable(databaseKindKey(kind)));
            const auto actions=nodeActions("view",true,kind);
            for(auto action:{NodeAction::Preview,NodeAction::NewQuery,NodeAction::EditSource,
                             NodeAction::NewSource,NodeAction::DropSource,NodeAction::ObjectProperties})
                QVERIFY(actions.contains(action));
            QVERIFY(!actions.contains(NodeAction::EditConnection));
            QVERIFY(nodeActions("views",true,kind).contains(NodeAction::NewSource));
            QVERIFY(nodeActions("schema",true,kind).contains(NodeAction::NewSourceList));
        }
        for(auto kind:{DatabaseKind::Redis,DatabaseKind::MongoDb,DatabaseKind::Unknown})
            QVERIFY(!supportsSourceDesign(kind,"view"));
        QVERIFY(nodeActions("view",true,DatabaseKind::MySQL).contains(NodeAction::RenameObject));
        for(auto kind:{DatabaseKind::SQLite,DatabaseKind::MySQL,DatabaseKind::PostgreSQL,DatabaseKind::Oracle,DatabaseKind::SQLServer})
            QVERIFY(nodeActions("view",true,kind).contains(NodeAction::GenerateSql));
    }
    void h2DefinitionPreservesColumnAliasesAndRejectsTruncation() {
        ConnectionProfile p; p.driver=DatabaseKind::H2;
        auto n=viewNode("PUBLIC","VIEW_OWNED"); ViewCatalog db;
        bool truncated=false;
        db.answer=[&](const QString& sql) {
            if(sql.contains("INFORMATION_SCHEMA.COLUMNS")) {
                auto r=rows({{"RENAMED"}});r.truncated=truncated;return r;
            }
            return rows({{"SELECT 1 AS ORIGINAL"}});
        };
        auto d=readSourceDefinition(db,p,n,cancellation());
        QVERIFY(d.sql.contains("(\"RENAMED\") AS\nSELECT 1 AS ORIGINAL"));
        QVERIFY(d.sql.contains("\"PUBLIC\".\"VIEW_OWNED\""));
        truncated=true;
        QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,n,cancellation()),std::runtime_error);
    }
    void postgresCompatibleDefinitionsPreserveOptionsAndColumns() {
        for(auto kind:{DatabaseKind::PostgreSQL,DatabaseKind::Kingbase,DatabaseKind::UxDb,
                      DatabaseKind::GaussDb,DatabaseKind::OpenGauss,DatabaseKind::YugabyteDb}) {
            ConnectionProfile p;p.driver=kind;auto n=viewNode("public");ViewCatalog db;
            QString option="security_barrier=true";
            db.answer=[&](const QString& sql){
                if(sql.contains("unnest"))return rows({{option}});
                if(sql.contains("pg_attribute"))return rows({{"alias"}});
                return rows({{"SELECT 1 AS original;"}});
            };
            auto d=readSourceDefinition(db,p,n,cancellation());
            QVERIFY(d.sql.contains("(\"alias\") WITH (security_barrier=true)"));
            option="unknown_option=true";
            QVERIFY_EXCEPTION_THROWN(readSourceDefinition(db,p,n,cancellation()),std::runtime_error);
        }
    }
    void mysqlViewRetainsSecurityAndCharacterContext() {
        ConnectionProfile p;p.driver=DatabaseKind::MySQL;auto n=viewNode();n.database="owned";
        ViewCatalog db;const QString sql="CREATE ALGORITHM=MERGE DEFINER=`owner`@`localhost` SQL SECURITY INVOKER VIEW `owned`.`view_owned` AS SELECT 1 AS id";
        db.answer=[&](const QString&){return rows({{"view_owned",sql,"utf8mb4","utf8mb4_bin"}},
            {"View","Create View","character_set_client","collation_connection"});};
        const auto d=readSourceDefinition(db,p,n,cancellation());QCOMPARE(d.sql,sql);
        QCOMPARE(d.creationContext["character_set_client"].toString(),QString("utf8mb4"));
        QCOMPARE(d.creationContext["collation_connection"].toString(),QString("utf8mb4_bin"));
    }
    void fullDefinitionSourcesAndSqlServerSessionOptions() {
        auto n=viewNode("app");ViewCatalog db;
        const QString sql="CREATE VIEW app.view_owned AS SELECT 1 AS id";
        db.answer=[&](const QString& query){
            if(query.contains("sys.sql_modules"))return rows({{false,true}},{"uses_ansi_nulls","uses_quoted_identifier"});
            if(query.startsWith("SHOW CREATE"))return rows({{"view_owned",sql}},{"view_name","create_statement"});
            return rows({{sql}});
        };
        for(auto kind:{DatabaseKind::Db2,DatabaseKind::Dameng,DatabaseKind::DuckDb,DatabaseKind::CockroachDb,DatabaseKind::SQLServer}) {
            ConnectionProfile p;p.driver=kind;
            auto d=readSourceDefinition(db,p,n,cancellation());QCOMPARE(d.sql,sql);
            if(kind==DatabaseKind::SQLServer) {
                QVERIFY(!d.creationContext["ansiNulls"].toBool());
                QVERIFY(d.creationContext["quotedIdentifier"].toBool());
            }
        }
        QVERIFY(db.statements.join('\n').contains("SYSCAT.VIEWS"));
        QVERIFY(db.statements.join('\n').contains("DBMS_METADATA.GET_DDL('VIEW'"));
    }
    void sqliteCrudConflictAndTargetValidation() {
        QTemporaryDir own;ConnectionProfile p;p.database=ensureDemoDatabase(own.path());
        const auto cancel=cancellation();auto n=viewNode();auto db=connectDatabase(p);
        auto result=applySourceChanges(p,{},n,"CREATE VIEW view_owned(alias) AS SELECT 1",false,cancel);
        QVERIFY2(result.applied,qPrintable(result.error));QVERIFY(result.refreshError.isEmpty());
        const auto before=result.definition;
        // Creation must not replace an already existing view, even with OR REPLACE.
        result=applySourceChanges(p,{},n,"CREATE OR REPLACE VIEW view_owned AS SELECT 9",false,cancel);
        QVERIFY(!result.applied);
        result=applySourceChanges(p,{},n,"CREATE VIEW IF NOT EXISTS view_owned AS SELECT 9",false,cancel);
        QVERIFY(!result.applied);
        auto wrong=n;wrong.object=wrong.name="other_owned";
        result=applySourceChanges(p,before,wrong,"CREATE VIEW other_owned AS SELECT 9",false,cancel);
        QVERIFY(!result.applied);
        result=applySourceChanges(p,before,n,"CREATE VIEW temp.view_owned AS SELECT 9",false,cancel);
        QVERIFY(!result.applied);
        result=applySourceChanges(p,before,n,"CREATE VIEW view_owned AS SELECT 9; DROP TABLE orders;",false,cancel);
        QVERIFY(!result.applied);
        result=applySourceChanges(p,before,n,"CREATE VIEW view_owned AS SELECT FROM bad",false,cancel);
        QVERIFY(!result.applied);QVERIFY(result.rolledBack);
        QCOMPARE(db->execute("SELECT alias FROM main.view_owned",{},cancel).rows[0][0].toInt(),1);
        result=applySourceChanges(p,before,n,"CREATE VIEW view_owned(alias) AS SELECT 2",false,cancel);
        QVERIFY2(result.applied,qPrintable(result.error));
        const auto latest=result.definition;
        result=applySourceChanges(p,before,n,"CREATE VIEW view_owned(alias) AS SELECT 3",false,cancel);
        QVERIFY(!result.applied);QVERIFY(result.error.contains("其他会话"));
        result=applySourceChanges(p,latest,n,{},true,cancel);
        QVERIFY2(result.deleted,qPrintable(result.error));
        QVERIFY(db->execute("SELECT * FROM main.view_owned",{},cancel).rows.isEmpty());
    }
    void duckDbOwnFileCrud() {
#ifndef NAVIDOG_VIEW_DUCKDB
        QSKIP("DuckDB SDK unavailable");
#else
        QTemporaryDir own;ConnectionProfile p;p.driver=DatabaseKind::DuckDb;p.tls=false;
        p.database=own.filePath("views.duckdb");duckdb_database fixture=nullptr;
        QCOMPARE(duckdb_open(p.database.toUtf8().constData(),&fixture),DuckDBSuccess);duckdb_close(&fixture);
        const auto n=viewNode("main","Mixed_View_Owned");const auto cancel=cancellation();
        auto result=applySourceChanges(p,{},n,sourceTemplate(p,n),false,cancel);
        QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
        auto before=result.definition;
        result=applySourceChanges(p,before,n,"CREATE VIEW Mixed_View_Owned AS SELECT 7 AS id",false,cancel);
        QVERIFY2(result.applied,qPrintable(result.error));
        auto db=connectDatabase(p);const auto selected=db->execute("SELECT id FROM main.Mixed_View_Owned",{},cancel);
        QVERIFY2(selected.error.isEmpty(),qPrintable(selected.error));QCOMPARE(selected.rows.size(),1);
        QCOMPARE(selected.rows[0][0].toInt(),7);
        before=result.definition;
        result=applySourceChanges(p,before,n,"CREATE VIEW Mixed_View_Owned AS SELECT FROM invalid_owned",false,cancel);
        QVERIFY(!result.applied);QVERIFY(result.rolledBack);
        QCOMPARE(db->execute("SELECT id FROM main.Mixed_View_Owned",{},cancel).rows[0][0].toInt(),7);
        result=applySourceChanges(p,before,n,{},true,cancel);QVERIFY2(result.deleted,qPrintable(result.error));
#endif
    }
};
QTEST_GUILESS_MAIN(ViewTest)
#include "view_test.moc"
