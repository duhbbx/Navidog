#include "navidog/node_actions.hpp"
#include "navidog/object_management.hpp"
#include "navidog/sequence_design.hpp"
#include <QRegularExpression>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#ifdef NAVIDOG_SEQUENCE_DUCKDB
#include <duckdb.h>
#endif
#include <functional>

using namespace navidog;
namespace {
class CatalogDatabase final : public Database {
  public:
    QStringList statements;
    QString increment = "1", current = "10", sequenceName = "order.id";
    bool denied = false, truncate = false, unhealthy = false;
    QueryResult execute(const QString &sql, QueryLimits,
                        const Cancellation &) override {
        statements << sql;
        QueryResult r;
        if (denied) {
            r.error = "permission denied";
            return r;
        }
        if (sql.startsWith("ALTER")) {
            increment = "7";
            return r;
        }
        if (sql.startsWith("CREATE") || sql.startsWith("DROP"))
            return r;
        if (sql.startsWith("SELECT sequence_name")) {
            r.columns = {"sequence_name"};
            r.rows = {{sequenceName}, {sequenceName}};
        } else {
            r.columns = {"start_value",   "increment",    "minimum_value",
                         "maximum_value", "cycle_option", "cache_size",
                         "current_value"};
            r.rows = {{"1", increment, "1", "9999999999999999999999999999",
                       "NO", "20", current}};
        }
        r.truncated = truncate;
        return r;
    }
    QueryResult jdbcMetadata(JdbcMetadata kind, const QString &,
                             const QString &, QueryLimits,
                             const Cancellation &) override {
        QueryResult r;
        if (kind == JdbcMetadata::CurrentCatalog) {
            r.columns = {"catalog"};
            r.rows = {{"app"}};
        }
        return r;
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return "test"; }
    bool healthy() const override { return !unhealthy; }
};
ConnectionProfile profile(DatabaseKind kind = DatabaseKind::PostgreSQL) {
    ConnectionProfile p;
    p.driver = kind;
    p.database = "app";
    p.tls = false;
    return p;
}
CatalogNode node() {
    CatalogNode n;
    n.kind = "sequence";
    n.name = n.object = "order.id";
    n.schema = "sales";
    n.database = "app";
    n.expandable = false;
    return n;
}
} // namespace

class SequenceTest final : public QObject {
    Q_OBJECT
  private slots:
    void capabilityMenusDoNotTreatProtocolsOrCountersAsSequences() {
        for (auto k : {DatabaseKind::MySQL, DatabaseKind::SQLite,
                       DatabaseKind::Redis, DatabaseKind::MongoDb,
                       DatabaseKind::CustomJdbc, DatabaseKind::CustomPostgres,
                       DatabaseKind::CustomMySql, DatabaseKind::ClickHouse,
                       DatabaseKind::Redshift, DatabaseKind::RisingWave,
                       DatabaseKind::Materialize, DatabaseKind::Ignite2,
                       DatabaseKind::Iris, DatabaseKind::QuestDb}) {
            QVERIFY(!supportsSequences(k));
            QVERIFY(!nodeActions("sequence", false, k)
                         .contains(NodeAction::EditSource));
        }
        for (const auto &entry : driverRegistry()) {
            if (!supportsSequences(entry.id))
                continue;
            const auto p = profile(entry.id);
            const auto n = node();
            QVERIFY2(sequenceTemplate(p, n).contains("SEQUENCE"),
                     qPrintable(entry.name));
            QVERIFY2(!sequenceListSql(p, n).isEmpty(), qPrintable(entry.name));
            QVERIFY2(!sequenceDetailsSql(p, n).isEmpty(),
                     qPrintable(entry.name));
            QVERIFY2(nodeActions("sequences", false, entry.id)
                         .contains(NodeAction::NewSource),
                     qPrintable(entry.name));
            QVERIFY2(nodeActions("sequence", false, entry.id)
                         .contains(NodeAction::DropSource),
                     qPrintable(entry.name));
            QCOMPARE(nodeActions("sequence", false, entry.id)
                         .contains(NodeAction::EditSource),
                     supportsSequenceAlter(entry.id));
        }
        auto p = profile(DatabaseKind::SQLServer);
        p.version = DatabaseVersion::SQLServer2008;
        auto n = node();
        n.kind = "schema";
        QVERIFY(!sequenceFolderParent(p, n));
        QVERIFY_EXCEPTION_THROWN(sequenceTemplate(p, node()),
                                 std::runtime_error);
    }
    void xuguMetadataNeverReadsAnotherCatalog() {
        CatalogDatabase db;
        auto p = profile(DatabaseKind::XuguDb);
        auto n = node();
        n.database = "another_database";
        QVERIFY_EXCEPTION_THROWN(
            readSequenceDefinition(db, p, n, cancellation()),
            std::runtime_error);
        QVERIFY(db.statements.isEmpty());
        n.database.clear();
        const auto d = readSequenceDefinition(db, p, n, cancellation());
        QCOMPARE(d.node.database, "app");
        QVERIFY(db.statements.back().contains("sys_databases"));
    }
    void exactIdentityAndSingleStatementValidation() {
        const auto p = profile();
        auto n = node();
        SourceDefinition before;
        before.node = n;
        QCOMPARE(sequenceChangeSql(
                     p, before, n,
                     "CREATE SEQUENCE \"sales\".\"order.id\" START WITH 4;"),
                 "CREATE SEQUENCE \"sales\".\"order.id\" START WITH 4;");
        QCOMPARE(
            sequenceChangeSql(p, before, n, "CREATE SEQUENCE \"order.id\";"),
            "CREATE SEQUENCE \"sales\".\"order.id\";");
        for (const auto &bad : QStringList{
                 "CREATE SEQUENCE sales.other",
                 "CREATE SEQUENCE other.\"order.id\"",
                 "CREATE OR REPLACE SEQUENCE sales.\"order.id\"",
                 "DROP SEQUENCE sales.\"order.id\"",
                 "CREATE SEQUENCE sales.\"order.id\"; DROP TABLE sales.t;",
                 "CREATE SEQUENCE sales.\"order.id\"; /* hidden */ SELECT "
                 "nextval('secret');",
                 "CREATE TABLE sales.\"order.id\"(a int)",
                 "CREATE SEQUENCE sales.\"order.id\" OWNED BY sales.other.id"})
            QVERIFY_EXCEPTION_THROWN(sequenceChangeSql(p, before, n, bad),
                                     std::runtime_error);
        before.exists = true;
        QVERIFY_EXCEPTION_THROWN(
            sequenceChangeSql(p, before, n,
                              "CREATE SEQUENCE sales.\"order.id\""),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            sequenceChangeSql(
                p, before, n,
                "ALTER SEQUENCE sales.\"order.id\" RENAME TO other"),
            std::runtime_error);
        const auto changed = sequenceChangeSql(
            p, before, n, "ALTER SEQUENCE sales.\"order.id\" INCREMENT BY 7;");
        QVERIFY(changed.startsWith("ALTER SEQUENCE"));
        n.schema = "other";
        QVERIFY_EXCEPTION_THROWN(sequenceChangeSql(p, before, n, changed),
                                 std::runtime_error);
        auto readonly = p;
        readonly.readOnly = true;
        QVERIFY_EXCEPTION_THROWN(sequenceDropSql(readonly, node()),
                                 std::runtime_error);
        readonly = p;
        readonly.http.enabled = true;
        QVERIFY_EXCEPTION_THROWN(sequenceChangeSql(readonly, {}, node(),
                                                   sequenceTemplate(p, node())),
                                 std::runtime_error);
    }
    void metadataReadsDoNotConsumeOrResetValues() {
        CatalogDatabase db;
        const auto p = profile();
        const auto n = node();
        auto d = readSequenceDefinition(db, p, n, cancellation());
        QVERIFY(d.sql.contains("9999999999999999999999999999"));
        QVERIFY(d.sql.contains("START WITH 1"));
        const auto edit = sequenceEditSql(d);
        QVERIFY(edit.startsWith("ALTER SEQUENCE"));
        QVERIFY(!edit.contains("START"));
        QVERIFY(!edit.contains("RESTART"));
        QVERIFY(edit.contains("INCREMENT BY 1"));
        db.current = "11";
        auto result = applySequenceChanges(
            db, p, d, n, "ALTER SEQUENCE sales.\"order.id\" INCREMENT BY 7;",
            false, cancellation());
        QVERIFY2(result.applied, qPrintable(result.error));
        QVERIFY(
            !db.statements.join('\n').contains("NEXTVAL", Qt::CaseInsensitive));
        QVERIFY(!db.statements.join('\n').contains("DROP SEQUENCE",
                                                   Qt::CaseInsensitive));
        QVERIFY(!db.statements.join('\n').contains("CREATE SEQUENCE",
                                                   Qt::CaseInsensitive));
        d = result.definition;
        db.increment = "9";
        result = applySequenceChanges(
            db, p, d, n, "ALTER SEQUENCE sales.\"order.id\" INCREMENT BY 7;",
            false, cancellation());
        QVERIFY(!result.applied);
        QVERIFY(result.error.contains("其他会话"));
    }
    void catalogFailuresAndCancellationRemainVisible() {
        CatalogDatabase db;
        auto n = node();
        n.kind = "sequences";
        auto r = loadSequenceCatalog(db, profile(), n, cancellation());
        QCOMPARE(r.nodes.size(), 1);
        QCOMPARE(r.nodes.front().object, "order.id");
        QVERIFY(!r.nodes.front().expandable);
        db.sequenceName = " leading.sequence ";
        r = loadSequenceCatalog(db, profile(), n, cancellation());
        QCOMPARE(r.nodes.front().object, db.sequenceName);
        db.denied = true;
        r = loadSequenceCatalog(db, profile(), n, cancellation());
        QVERIFY(r.nodes.isEmpty());
        QVERIFY(r.error.contains("permission denied"));
        db.denied = false;
        db.truncate = true;
        r = loadSequenceCatalog(db, profile(), n, cancellation());
        QVERIFY(r.nodes.isEmpty());
        QVERIFY(!r.error.isEmpty());
        auto cancel = cancellation();
        cancel->store(true);
        const auto size = db.statements.size();
        r = loadSequenceCatalog(db, profile(), n, cancel);
        QVERIFY(r.cancelled);
        QCOMPARE(db.statements.size(), size);
    }
    void quotedNamesAndDialectBoundaries() {
        auto n = node();
        n.object = "q\".a`b]";
        n.schema = "s\".a`b]";
        for (auto kind : {DatabaseKind::PostgreSQL, DatabaseKind::MariaDB,
                          DatabaseKind::SQLServer, DatabaseKind::Oracle,
                          DatabaseKind::Spanner}) {
            const auto p = profile(kind);
            const auto text = sequenceTemplate(p, n);
            QVERIFY2(!sequenceChangeSql(p, {}, n, text).isEmpty(),
                     qPrintable(text));
        }
        QVERIFY(sequenceTemplate(profile(DatabaseKind::Spanner), node())
                    .contains("bit_reversed_positive"));
        QVERIFY(sequenceTemplate(profile(DatabaseKind::SpannerPostgres), node())
                    .contains("BIT_REVERSED_POSITIVE"));
        for (auto kind : {DatabaseKind::DuckDb, DatabaseKind::Databend,
                          DatabaseKind::Phoenix}) {
            SourceDefinition d;
            d.node = node();
            d.exists = true;
            QVERIFY_EXCEPTION_THROWN(
                sequenceChangeSql(profile(kind), d, node(),
                                  "ALTER SEQUENCE x INCREMENT BY 2"),
                std::runtime_error);
        }
    }
    void ownedDuckDbLifecycle() {
        if (!availableDrivers().contains(DatabaseKind::DuckDb))
            QSKIP("DuckDB adapter not compiled");
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        auto p = profile(DatabaseKind::DuckDb);
        p.database = temp.filePath("sequences.duckdb");
#ifdef NAVIDOG_SEQUENCE_DUCKDB
        duckdb_database createdFile = nullptr;
        QCOMPARE(duckdb_open(p.database.toUtf8().constData(), &createdFile),
                 DuckDBSuccess);
        duckdb_close(&createdFile);
#else
        QSKIP("DuckDB SDK not configured");
#endif
        auto db = connectDatabase(p);
        auto n = node();
        n.database = p.database;
        n.schema = "main";
        const auto token = cancellation();
        auto result = applySequenceChanges(
            *db, p, {}, n, sequenceTemplate(p, n), false, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        QVERIFY2(result.refreshError.isEmpty(),
                 qPrintable(result.refreshError));
        auto folder = n;
        folder.kind = "schema";
        const auto groups = loadCatalog(*db, p, folder, token);
        QCOMPARE(std::count_if(
                     groups.nodes.cbegin(), groups.nodes.cend(),
                     [](const auto &item) { return item.kind == "sequences"; }),
                 1);
        folder.kind = "sequences";
        const auto listed = loadCatalog(*db, p, folder, token);
        QVERIFY2(listed.error.isEmpty(), qPrintable(listed.error));
        QCOMPARE(listed.nodes.size(), 1);
        const auto first =
            db->execute("SELECT nextval('main.\"order.id\"')", {}, token);
        QVERIFY2(first.error.isEmpty(), qPrintable(first.error));
        QCOMPARE(first.rows.front().front().toString(), "1");
        const auto details = readCatalogObjectDetails(*db, p, n, token);
        QVERIFY(!details.sql.isEmpty());
        const auto second =
            db->execute("SELECT nextval('main.\"order.id\"')", {}, token);
        QCOMPARE(second.rows.front().front().toString(), "2");
        result =
            applySequenceChanges(*db, p, result.definition, n, {}, true, token);
        QVERIFY2(result.applied, qPrintable(result.error));
        QVERIFY(result.deleted);
        QVERIFY(loadCatalog(*db, p, folder, token).nodes.isEmpty());
    }
    void ownedNetworkLifecycle_data() {
        QTest::addColumn<QString>("key");
        QTest::addColumn<QString>("portVariable");
        QTest::newRow("postgres")
            << QString("postgres") << QString("NAVIDOG_SEQUENCE_PG_PORT");
        QTest::newRow("mariadb")
            << QString("mariadb") << QString("NAVIDOG_SEQUENCE_MARIA_PORT");
        QTest::newRow("tidb")
            << QString("tidb") << QString("NAVIDOG_SEQUENCE_TIDB_PORT");
        QTest::newRow("cockroach")
            << QString("cockroachdb")
            << QString("NAVIDOG_SEQUENCE_COCKROACH_PORT");
        QTest::newRow("databend")
            << QString("databend") << QString("NAVIDOG_SEQUENCE_DATABEND_PORT");
        QTest::newRow("firebird")
            << QString("firebird") << QString("NAVIDOG_SEQUENCE_FIREBIRD_PORT");
    }
    void ownedNetworkLifecycle() {
        QFETCH(QString, key);
        QFETCH(QString, portVariable);
        const auto port =
            qEnvironmentVariableIntValue(portVariable.toUtf8().constData());
        if (!port)
            QSKIP("Set the port of an explicitly provisioned, disposable "
                  "sequence test service");
        QString phase = "connect";
        try {
            auto p = profile(databaseKindFromKey(key));
            p.host = "127.0.0.1";
            p.port = port;
            p.tls = false;
            p.user = (key == "postgres" || key == "databend")
                         ? "navidog_sequence_owner"
                     : key == "firebird" ? "SYSDBA"
                                         : "root";
            p.password = qEnvironmentVariable("NAVIDOG_SEQUENCE_TEST_PASSWORD");
            p.database = key == "postgres"   ? "navidog_sequences"
                         : key == "mariadb"  ? "navidog_sequences"
                         : key == "databend" ? "default"
                         : key == "firebird"
                             ? "/var/lib/firebird/data/navidog_sequences.fdb"
                         : key == "cockroachdb" ? "defaultdb"
                                                : "";
            const auto token = cancellation();
            auto db = connectDatabase(p);
            if (key == "tidb") {
                const auto result =
                    db->execute("CREATE DATABASE navidog_sequences", {}, token);
                QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
                db.reset();
                p.database = "navidog_sequences";
                db = connectDatabase(p);
            }
            auto n = node();
            n.database = p.database;
            n.schema = "public";
            if (key == "tidb")
                n.name = n.object = "owned_sequence";
            phase = "create";
            auto created = applySequenceChanges(
                *db, p, {}, n, sequenceTemplate(p, n), false, token);
            QVERIFY2(created.applied, qPrintable(created.error));
            QVERIFY2(created.refreshError.isEmpty(),
                     qPrintable(created.refreshError));
            auto folder = n;
            folder.kind = "sequences";
            phase = "catalog";
            auto listed = loadCatalog(*db, p, folder, token);
            QVERIFY2(listed.error.isEmpty(), qPrintable(listed.error));
            QVERIFY(std::any_of(
                listed.nodes.cbegin(), listed.nodes.cend(),
                [&](const auto &item) { return item.object == n.object; }));
            auto baseline = created.definition;
            const auto next =
                key == "databend"
                    ? "SELECT nextval(" + sequenceQualifiedName(p, n) + ")"
                    : "SELECT NEXT VALUE FOR " + sequenceQualifiedName(p, n);
            const auto pgNext = "SELECT nextval('public.\"order.id\"')";
            const auto sql = usesNativePostgres(p.driver) ? pgNext : next;
            phase = "initial next value";
            const auto first = db->execute(sql, {}, token);
            QVERIFY2(first.error.isEmpty(), qPrintable(first.error));
            QCOMPARE(first.rows.front().front().toString(), "1");
            phase = "alter";
            if (supportsSequenceAlter(p.driver)) {
                auto draft = sequenceEditSql(baseline);
                draft.replace(
                    QRegularExpression("INCREMENT\\s+BY\\s+[+-]?[0-9]+"),
                    "INCREMENT BY 7");
                QVERIFY(draft.contains("INCREMENT BY 7"));
                const auto altered = applySequenceChanges(*db, p, baseline, n,
                                                          draft, false, token);
                QVERIFY2(altered.applied, qPrintable(altered.error));
                QVERIFY2(altered.refreshError.isEmpty(),
                         qPrintable(altered.refreshError));
                QCOMPARE(altered.definition.creationContext["parameters"]
                             .toObject()["increment"]
                             .toString(),
                         "7");
                baseline = altered.definition;
            }
            phase = "metadata and next values";
            readSequenceDefinition(*db, p, n, token);
            const auto second = db->execute(sql, {}, token);
            QVERIFY2(second.error.isEmpty(), qPrintable(second.error));
            const auto value = second.rows.front().front().toLongLong();
            QVERIFY(value > 1);
            readSequenceDefinition(*db, p, n, token);
            const auto third = db->execute(sql, {}, token);
            QVERIFY2(third.error.isEmpty(), qPrintable(third.error));
            QCOMPARE(third.rows.front().front().toLongLong() - value,
                     supportsSequenceAlter(p.driver) ? 7 : 1);
            if (supportsSequenceRename(p.driver)) {
                const auto renamed = db->execute(
                    sequenceRenameSql(p, n, "renamed.sequence"), {}, token);
                QVERIFY2(renamed.error.isEmpty(), qPrintable(renamed.error));
                n.name = n.object = "renamed.sequence";
                baseline = readSequenceDefinition(*db, p, n, token);
            }
            phase = "drop";
            const auto dropped =
                applySequenceChanges(*db, p, baseline, n, {}, true, token);
            QVERIFY2(dropped.applied, qPrintable(dropped.error));
            QVERIFY(loadCatalog(*db, p, folder, token).nodes.isEmpty());
        } catch (const std::exception &error) {
            QFAIL(qPrintable(phase + ": " + QString::fromUtf8(error.what())));
        }
    }
    void ownedH2Lifecycle() {
        const auto jar = qEnvironmentVariable("NAVIDOG_JDBC_TEST_H2_JAR");
        if (jar.isEmpty())
            QSKIP("Set H2 jar for owned temporary-file test");
        QTemporaryDir temp;
        QVERIFY(temp.isValid());
        auto p = profile(DatabaseKind::H2Legacy);
        p.jdbcDriverClass = "org.h2.Driver";
        p.jdbcConnectionUrl = "jdbc:h2:mem:navidog_sequence_" +
                              QUuid::createUuid().toString(QUuid::Id128);
        p.database = "owned_sequences";
        p.jdbcDriverJar = jar;
        p.user = "sa";
        auto db = connectDatabase(p);
        auto n = node();
        n.schema = "PUBLIC";
        n.database = p.database;
        const auto token = cancellation();
        auto created = applySequenceChanges(
            *db, p, {}, n, sequenceTemplate(p, n), false, token);
        QVERIFY2(created.applied, qPrintable(created.error));
        QVERIFY2(created.refreshError.isEmpty(),
                 qPrintable(created.refreshError));
        auto altered = applySequenceChanges(
            *db, p, created.definition, n,
            "ALTER SEQUENCE PUBLIC.\"order.id\" INCREMENT BY 7;", false, token);
        QVERIFY2(altered.applied, qPrintable(altered.error));
        QVERIFY2(altered.refreshError.isEmpty(),
                 qPrintable(altered.refreshError));
        QCOMPARE(altered.definition.creationContext["parameters"]
                     .toObject()["increment"]
                     .toString(),
                 "7");
        const auto q = "SELECT NEXT VALUE FOR PUBLIC.\"order.id\"";
        QCOMPARE(db->execute(q, {}, token).rows.front().front().toString(),
                 "1");
        readSequenceDefinition(*db, p, n, token);
        QCOMPARE(db->execute(q, {}, token).rows.front().front().toString(),
                 "8");
        QVERIFY(!supportsSequenceRename(p.driver));
        auto before = readSequenceDefinition(*db, p, n, token);
        const auto dropped =
            applySequenceChanges(*db, p, before, n, {}, true, token);
        QVERIFY2(dropped.applied, qPrintable(dropped.error));
    }
};
QTEST_GUILESS_MAIN(SequenceTest)
#include "sequence_test.moc"
