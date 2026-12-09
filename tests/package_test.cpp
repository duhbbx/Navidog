#include "database_search_internal.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/node_actions.hpp"
#include "quesail/jdbc_routine_call.hpp"
#include "quesail/package_design.hpp"
#include "quesail/package_members.hpp"
#include "quesail/postgres_routine.hpp"
#include "quesail/sql.hpp"
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <functional>
using namespace quesail;
namespace {
ConnectionProfile profile(DatabaseKind k = DatabaseKind::Oracle) {
    ConnectionProfile p;
    p.driver = k;
    p.database = "app";
    p.user = "APP";
    return p;
}
CatalogNode node(QString kind = "package") {
    CatalogNode n;
    n.kind = kind;
    n.name = n.object = "API";
    n.schema = "APP";
    n.database = "app";
    return n;
}
class Fixture final : public Database {
  public:
    QStringList queries, definitions;
    QVector<TransactionAction> actions;
    std::function<QueryResult(const QString &)> reader;
    std::function<QueryResult(const QString &)> writer;
    std::function<QueryResult(const QString &, const QVector<QVariant>&)> boundReader;
    std::function<QueryResult(TransactionAction, const Cancellation &)>
        transactor;
    std::function<QueryResult(JdbcMetadata)> metadataReader;
    QString currentCatalog = "app", version = "fixture";
    QueryResult execute(const QString &s, QueryLimits,
                        const Cancellation &) override {
        if (definitionMode_) {
            definitions << s;
            return writer ? writer(s) : QueryResult{};
        }
        queries << s;
        return reader ? reader(s) : QueryResult{};
    }
    QueryResult executeBound(const QString& sql, const QVector<QVariant>& args, QueryLimits limits,
                             const Cancellation& cancel) override {
        return boundReader ? boundReader(sql,args) : Database::executeBound(sql,args,limits,cancel);
    }
    QueryResult transaction(TransactionAction a,
                            const Cancellation &cancel) override {
        actions << a;
        return transactor ? transactor(a, cancel) : QueryResult{};
    }
    QueryResult jdbcMetadata(JdbcMetadata kind, const QString &,
                             const QString &, QueryLimits,
                             const Cancellation &) override {
        if (metadataReader)
            return metadataReader(kind);
        if (kind == JdbcMetadata::CurrentCatalog) {
            QueryResult r;
            r.columns = {"catalog"};
            r.rows = {{currentCatalog}};
            return r;
        }
        return {};
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return version; }
};
QueryResult rows(QStringList columns, QVector<QVector<QVariant>> rows) {
    QueryResult r;
    r.columns = columns;
    r.rows = rows;
    return r;
}
QString spec() {
    return "CREATE PACKAGE \"APP\".\"API\" AS PROCEDURE run(p IN NUMBER); END;";
}
QString body() {
    return "CREATE PACKAGE BODY \"APP\".\"API\" AS PROCEDURE run(p IN NUMBER) "
           "AS BEGIN NULL; END run; END;";
}
} // namespace
class PackageTest : public QObject {
    Q_OBJECT
  private slots:
    void ownedPackageFixtureBootstrap() {
        if (qEnvironmentVariable("QUESAIL_PACKAGE_TEST_OWNED") != "1" ||
            (qEnvironmentVariable("QUESAIL_PACKAGE_TEST_KIND") != "xugudb" &&
             qEnvironmentVariable("QUESAIL_PACKAGE_TEST_KIND") != "oscar") ||
            qEnvironmentVariable("QUESAIL_PACKAGE_TEST_BOOTSTRAP_PASSWORD")
                .isEmpty())
            QSKIP("Only used to rotate the factory account in a newly owned "
                  "fixture");
        auto p = profile(databaseKindFromKey(
            qEnvironmentVariable("QUESAIL_PACKAGE_TEST_KIND")));
        p.host = "127.0.0.1";
        p.tls = false;
        p.port = qEnvironmentVariableIntValue("QUESAIL_PACKAGE_TEST_PORT");
        p.user = qEnvironmentVariable("QUESAIL_PACKAGE_TEST_USER");
        p.password =
            qEnvironmentVariable("QUESAIL_PACKAGE_TEST_BOOTSTRAP_PASSWORD");
        p.database = qEnvironmentVariable("QUESAIL_PACKAGE_TEST_DATABASE");
        p.jdbcDriverJar = qEnvironmentVariable("QUESAIL_PACKAGE_TEST_JAR");
        p.jdbcDriverClass = qEnvironmentVariable("QUESAIL_PACKAGE_TEST_CLASS");
        p.jdbcConnectionUrl = qEnvironmentVariable("QUESAIL_PACKAGE_TEST_URL");
        p.advanced.connectTimeout = 2;
        p.advanced.readTimeout = 5;
        const auto next = qEnvironmentVariable("QUESAIL_PACKAGE_TEST_PASSWORD");
        QVERIFY(!next.isEmpty());
        const auto safe = [&](QString message) {
            message.replace(p.password, "[redacted]");
            message.replace(next, "[redacted]");
            return message;
        };
        try {
            auto db = connectDatabase(p);
            auto literal = next;
            literal.replace("'", "''");
            const auto changed = db->executeDefinition(
                "ALTER USER " + quoteIdentifier(p.user, p.driver) +
                    (p.driver == DatabaseKind::Oscar
                         ? " WITH PASSWORD '" + literal + "'"
                         : " IDENTIFIED BY " + quoteIdentifier(next, p.driver)),
                {}, cancellation());
            QVERIFY2(changed.error.isEmpty(), qPrintable(safe(changed.error)));
            QVERIFY(!changed.cancelled);
        } catch (const std::exception &e) {
            QFAIL(qPrintable(safe(QString::fromUtf8(e.what()))));
        }
    }
    void ownedNetworkLifecycle() {
        const auto port =
            qEnvironmentVariableIntValue("QUESAIL_PACKAGE_TEST_PORT");
        if (!port || qEnvironmentVariable("QUESAIL_PACKAGE_TEST_OWNED") != "1")
            QSKIP("Run scripts/test-package-objects.py to provision a "
                  "disposable package fixture");
        auto p = profile(databaseKindFromKey(
            qEnvironmentVariable("QUESAIL_PACKAGE_TEST_KIND")));
        p.id = "owned-package-integration";
        p.host = "127.0.0.1";
        p.port = port;
        p.tls = false;
        p.user = qEnvironmentVariable("QUESAIL_PACKAGE_TEST_USER");
        p.password = qEnvironmentVariable("QUESAIL_PACKAGE_TEST_PASSWORD");
        p.database = qEnvironmentVariable("QUESAIL_PACKAGE_TEST_DATABASE");
        p.jdbcDriverJar = qEnvironmentVariable("QUESAIL_PACKAGE_TEST_JAR");
        p.jdbcDriverClass = qEnvironmentVariable("QUESAIL_PACKAGE_TEST_CLASS");
        p.jdbcConnectionUrl = qEnvironmentVariable("QUESAIL_PACKAGE_TEST_URL");
        p.oracle.clientDirectory =
            qEnvironmentVariable("QUESAIL_TEST_ORACLE_CLIENT_DIR");
        p.advanced.connectTimeout = 4;
        p.advanced.readTimeout = 20;
        if (!availableDrivers().contains(p.driver))
            QSKIP("This build does not include the selected package driver");
        const bool fb = p.driver == DatabaseKind::Firebird,
                   maria = p.driver == DatabaseKind::MariaDB,
                   gbase = p.driver == DatabaseKind::GBase8s,
                   xugu = p.driver == DatabaseKind::XuguDb,
                   oscar = p.driver == DatabaseKind::Oscar,
                   tenbase = p.driver == DatabaseKind::OpenTenBase,
                   db2 = p.driver == DatabaseKind::Db2,
                   ivory = p.driver == DatabaseKind::IvorySql,
                   mog = p.driver == DatabaseKind::MogDb,
                   ux = p.driver == DatabaseKind::UxDb;
        const auto longUnicode =
            QString("程序包跨片段中文 空格保留 ").repeated(30);
        if (gbase) {
            auto metadataDb = connectDatabase(p);
            CatalogNode connection;
            connection.kind = "connection";
            connection.database = p.database;
            const auto schemas =
                loadCatalog(*metadataDb, p, connection, cancellation());
            QVERIFY2(std::any_of(schemas.nodes.cbegin(), schemas.nodes.cend(),
                                 [&](const auto &schema) {
                                     return schema.kind == "schema" &&
                                            schema.schema == p.user;
                                 }),
                     qPrintable(schemas.error));
        }
        if (maria)
            p.advanced.initialSql =
                "SET SESSION collation_connection=CONVERT(X'757466386d62345f62696e' USING utf8mb4)";
        auto n = node("packageSpec");
        n.object = n.name =
            "NDG_PACKAGE_" +
            QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
        if (xugu || oscar || tenbase || db2 || ivory || mog ||
            p.driver == DatabaseKind::YashanDb)
            n.object = n.name = n.object + "_中文 包";
        if (fb)
            n.object = n.name = " " + n.object;
        if (ivory)
            n.object = n.name = " Ndg_" + n.object + "_中文 包 ";
        n.database = p.database;
        n.schema = fb                             ? QString{}
                   : maria                        ? p.database
                   : ux                           ? QString("PUBLIC")
                   : gbase || xugu                ? p.user
                   : usesOraclePackages(p.driver) ? p.user.toUpper()
                                                  : QString("public");
        const auto name = (n.schema.isEmpty() || gbase
                               ? QString{}
                               : quoteIdentifier(n.schema, p.driver) + ".") +
                          quoteIdentifier(n.object, p.driver);
        const auto db2CompileSchema =
            "NDG_CONTEXT_" +
            QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
        if (db2) {
            auto setup = connectDatabase(p);
            const auto created = setup->executeDefinition(
                "CREATE SCHEMA " + quoteIdentifier(db2CompileSchema, p.driver),
                {}, cancellation());
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
            p.advanced.initialSql =
                "SET CURRENT SCHEMA = '" + db2CompileSchema +
                "'; SET CURRENT PATH = \"SYSIBM\",\"SYSFUN\",\"DB2INST1\"," +
                quoteIdentifier(db2CompileSchema, p.driver) + ";";
        }
        const auto specSql =
            fb ? "CREATE PACKAGE " + name +
                     " AS BEGIN FUNCTION score(p INTEGER) RETURNS INTEGER; END"
               : "CREATE PACKAGE " + name +
                     " AS FUNCTION score(p INT) RETURN INT; " +
                     (maria ? QString(
                                  "FUNCTION literal_match RETURN INT; FUNCTION "
                                  "unicode_text RETURN VARCHAR(32); ")
                            : QString{}) +
                     ((gbase || ux)
                          ? QString(
                                "FUNCTION unicode_text RETURN VARCHAR(4000); ")
                          : QString{}) +
                     "END;";
        const auto bodySql =
            fb ? "CREATE PACKAGE BODY " + name +
                     " AS BEGIN FUNCTION score(p INTEGER) RETURNS INTEGER AS "
                     "BEGIN RETURN p+1; END END"
               : "CREATE PACKAGE BODY " + name +
                     " AS FUNCTION score(p INT) RETURN INT AS BEGIN RETURN "
                     "p+1; END; " +
                     (maria
                          ? QString(
                                "FUNCTION literal_match RETURN INT AS BEGIN "
                                "RETURN CASE WHEN 'a'='A' THEN 1 ELSE 0 END; "
                                "END; FUNCTION unicode_text RETURN VARCHAR(32) "
                                "AS BEGIN RETURN '包体中文'; END; ")
                          : QString{}) +
                     ((gbase || ux)
                          ? QString("FUNCTION unicode_text RETURN "
                                    "VARCHAR(4000) AS BEGIN RETURN '") +
                                longUnicode + "'; END; "
                          : QString{}) +
                     ((xugu || oscar || tenbase || db2 || ivory || mog ||
                       p.driver == DatabaseKind::YashanDb)
                          ? "/* " + longUnicode + " */ "
                          : QString{}) +
                     (tenbase || ivory || mog ? QString("BEGIN NULL; ") : QString{}) + "END;";
        auto result =
            applySourceChanges(p, {}, n, specSql, false, cancellation());
        QVERIFY2(result.applied, qPrintable(result.error));
        QVERIFY2(result.refreshError.isEmpty(),
                 qPrintable(result.refreshError));
        auto db = connectDatabase(p);
        auto root = n;
        root.kind = "package";
        if (ivory || mog) {
            CatalogNode connection;
            connection.kind = "connection";
            auto browsingProfile = p;
            if (mog) browsingProfile.database.clear();
            connection.database = browsingProfile.database;
            const auto namespaces = loadCatalog(*db, browsingProfile, connection, cancellation());
            QVERIFY2(namespaces.error.isEmpty(), qPrintable(namespaces.error));
            const auto schema = std::find_if(namespaces.nodes.cbegin(), namespaces.nodes.cend(),
                [&](const auto &entry) { return entry.kind == "schema" && entry.schema == n.schema; });
            QVERIFY(schema != namespaces.nodes.cend());
            QCOMPARE(schema->database, p.database);
            const auto schemaItems = loadCatalog(*db, browsingProfile, *schema, cancellation());
            QVERIFY2(schemaItems.error.isEmpty(), qPrintable(schemaItems.error));
            QVERIFY(std::any_of(schemaItems.nodes.cbegin(), schemaItems.nodes.cend(),
                [](const auto &entry) { return entry.kind == "packages"; }));
            if (ivory) {
                const auto switched = db->execute("SET ivorysql.compatible_mode='pg'", {}, cancellation());
                QVERIFY2(switched.error.isEmpty(), qPrintable(switched.error));
                const auto pgItems = loadCatalog(*db, p, *schema, cancellation());
                QVERIFY(pgItems.error.isEmpty());
                QVERIFY(std::none_of(pgItems.nodes.cbegin(), pgItems.nodes.cend(),
                    [](const auto &entry) { return entry.kind == "packages"; }));
                db = connectDatabase(p);
            }
        }
        const auto initial = loadCatalog(*db, p, root, cancellation());
        QCOMPARE(initial.nodes.size(), 1);
        auto b = n;
        b.kind = "packageBody";
        result = applySourceChanges(p, {}, b, bodySql, false, cancellation());
        QVERIFY2(result.applied, qPrintable(result.error));
        QVERIFY2(result.refreshError.isEmpty(),
                 qPrintable(result.refreshError));
        const auto saved = result.definition;
        auto populatedFolder = n;
        populatedFolder.kind = "packages";
        populatedFolder.object.clear();
        const auto listed = loadCatalog(*db, p, populatedFolder, cancellation());
        QVERIFY2(listed.error.isEmpty(), qPrintable(listed.error));
        QVERIFY(std::any_of(listed.nodes.cbegin(), listed.nodes.cend(),
                            [&](const auto &entry) { return entry.object == n.object; }));
        if (db2) {
            QCOMPARE(saved.creationContext["db2Qualifier"].toString(),
                     db2CompileSchema);
            p.advanced.initialSql.clear();
        }
        qInfo("Owned package fixture: source created; checking catalogs and "
              "export");
        if (xugu || oscar || tenbase || db2 || ivory || mog ||
            p.driver == DatabaseKind::YashanDb)
            QVERIFY(saved.sql.contains(longUnicode));
        QVERIFY(saved.sql.contains("p+1") || saved.sql.contains("p + 1"));
        QString grantsQuery, readerRole;
        QVector<QVector<QVariant>> originalGrants;
        if (maria) {
            const auto mode = db->execute("SET SESSION sql_mode='ORACLE'", {},
                                          cancellation());
            QVERIFY2(mode.error.isEmpty(), qPrintable(mode.error));
            readerRole = n.object + "_reader";
            const auto role = quoteIdentifier(readerRole, p.driver);
            for (const auto &statement :
                 {"CREATE ROLE " + role,
                  "GRANT EXECUTE, ALTER ROUTINE ON PACKAGE " + name + " TO " +
                      role + " WITH GRANT OPTION",
                  "GRANT EXECUTE ON PACKAGE BODY " + name + " TO " + role}) {
                const auto grant = db->execute(statement, {}, cancellation());
                QVERIFY2(grant.error.isEmpty(), qPrintable(grant.error));
            }
            grantsQuery = "SELECT Routine_type,Proc_priv FROM mysql.procs_priv "
                          "WHERE Db='" +
                          p.database + "' AND User='" + readerRole +
                          "' AND Routine_name='" + n.object +
                          "' ORDER BY Routine_type";
            const auto privileges =
                db->execute(grantsQuery, {}, cancellation());
            QVERIFY2(privileges.error.isEmpty(), qPrintable(privileges.error));
            originalGrants = privileges.rows;
            QCOMPARE(originalGrants.size(), 2);
        }
        const auto parts = loadCatalog(*db, p, root, cancellation());
        QVERIFY(
            std::any_of(parts.nodes.cbegin(), parts.nodes.cend(),
                        [](const auto &x) { return x.kind == "packageBody"; }));
        const auto exported = packageScript(*db, p, root, cancellation());
        const auto statements = sql::splitStatements(exported.toStdString(),
                                                     scriptDialect(p.driver));
        QCOMPARE(std::count_if(statements.cbegin(), statements.cend(),
                               [](const auto &x) { return x.compound; }),
                 2);
        QVERIFY(exported.contains(name));
        DatabaseSearchRequest search;
        search.schema = n.schema;
        search.text = n.object;
        search.scope = DatabaseSearchScope::ObjectNames;
        search.objectKinds = {"package"};
        if ((p.driver == DatabaseKind::Dameng || xugu || oscar) &&
            p.user == "SYSDBA")
            search.excludeSystemObjects = false;
        QTemporaryDir cache;
        QVERIFY(cache.isValid());
        auto searchProfile = p;
        if (mog) searchProfile.database.clear();
        const auto found = searchDatabaseObjects(
            searchProfile, searchProfile.database, search, cache.filePath("metadata.sqlite"), true,
            cancellation());
        QVERIFY2(std::any_of(found.hits.cbegin(), found.hits.cend(),
                             [&](const auto &hit) {
                                 return hit.node.kind == "package" &&
                                        hit.node.object == n.object &&
                                        (!mog || hit.node.database == p.database);
                             }),
                 qPrintable(found.warnings.join("\n")));
        if (gbase || ux || xugu || oscar || tenbase || db2 || ivory || mog ||
            p.driver == DatabaseKind::YashanDb) {
            search.scope = DatabaseSearchScope::ObjectDefinitions;
            search.text = "程序包跨片段中文 空格保留 程序包跨片段中文";
            const auto code = searchDatabaseObjects(
                searchProfile, searchProfile.database, search, cache.filePath("metadata.sqlite"), false,
                cancellation());
            QVERIFY2(std::any_of(code.hits.cbegin(), code.hits.cend(),
                                 [&](const auto &hit) {
                                     return hit.node.kind == "package" &&
                                            hit.node.object == n.object;
                                 }),
                     qPrintable(code.warnings.join('\n')));
        }
        auto call = "SELECT " + name + "." +
                    quoteIdentifier(
                        fb      ? "SCORE"
                        : ivory ? "SCORE"
                        : maria ? "score"
                        : ux || xugu || p.driver == DatabaseKind::OpenTenBase ||
                                usesOraclePackages(p.driver)
                            ? "SCORE"
                            : "score",
                        p.driver) +
                    "(7)" +
                    (fb ? " FROM RDB$DATABASE"
                     : gbase || ux || xugu || usesOraclePackages(p.driver)
                         ? " FROM dual"
                         : "");
        auto value = db->execute(call, {}, cancellation());
        QVERIFY2(value.error.isEmpty(), qPrintable(value.error));
        QCOMPARE(value.rows.value(0).value(0).toInt(), 8);
        qInfo("Owned package fixture: invocation passed; checking edits and "
              "concurrency");
        if (fb)
            db.reset(); // Firebird attachments retain package metadata after
                        // calls.
        auto edited = saved.sql;
        edited.replace("p+1", "p+2").replace("p + 1", "p + 2");
        result = applySourceChanges(p, saved, b, edited, false, cancellation());
        QVERIFY2(result.applied,
                 qPrintable(result.error + "\nOwned fixture body source:\n" +
                            edited));
        QVERIFY2(result.refreshError.isEmpty(),
                 qPrintable(result.refreshError));
        if (ivory || !db)
            db = connectDatabase(p);
        value = db->execute(call, {}, cancellation());
        QVERIFY2(value.error.isEmpty(), qPrintable(value.error));
        QCOMPARE(value.rows.value(0).value(0).toInt(), 9);
        if (maria) {
            QCOMPARE(db->execute(grantsQuery, {}, cancellation()).rows,
                     originalGrants);
            const auto headerBefore =
                readSourceDefinition(*db, p, n, cancellation());
            const auto replacement = applySourceChanges(
                p, headerBefore, n,
                headerBefore.sql + "\n-- revised interface documentation",
                false, cancellation());
            QVERIFY2(replacement.applied, qPrintable(replacement.error));
            QCOMPARE(replacement.dependentDrafts.size(), 1);
            QCOMPARE(loadCatalog(*db, p, root, cancellation()).nodes.size(), 1);
            const auto recovery = replacement.dependentDrafts[0];
            QVERIFY(!recovery.exists);
            const auto restored = applySourceChanges(
                p, recovery, b, recovery.sql, false, cancellation());
            QVERIFY2(restored.applied, qPrintable(restored.error));
            value = db->execute(call, {}, cancellation());
            QVERIFY2(value.error.isEmpty(), qPrintable(value.error));
            QCOMPARE(value.rows.value(0).value(0).toInt(), 9);
            QCOMPARE(db->execute(grantsQuery, {}, cancellation()).rows,
                     originalGrants);
            const auto duplicate = applySourceChanges(
                p, recovery, b, recovery.sql, false, cancellation());
            QVERIFY(!duplicate.applied);
        } else {
            if (fb)
                db.reset();
            if (!db)
                db = connectDatabase(p);
            const auto interface =
                readSourceDefinition(*db, p, n, cancellation());
            if (fb)
                db.reset();
            const auto replaced = applySourceChanges(
                p, interface, n,
                interface.sql + "\n-- revised interface documentation", false,
                cancellation());
            QVERIFY2(replaced.applied, qPrintable(replaced.error));
            qInfo("Owned package fixture: header replaced; checking "
                  "implementation recovery");
            if (!db)
                db = connectDatabase(p);
            const auto afterHeader = loadCatalog(*db, p, root, cancellation());
            const bool bodyRemains = std::any_of(
                afterHeader.nodes.cbegin(), afterHeader.nodes.cend(),
                [](const auto &part) { return part.kind == "packageBody"; });
            QVERIFY2(bodyRemains || replaced.dependentDrafts.size() == 1,
                     "Replacing a specification must retain the implementation "
                     "or return a recoverable body draft");
            if (bodyRemains)
                QVERIFY(replaced.dependentDrafts.isEmpty());
            const auto retained =
                bodyRemains ? readSourceDefinition(*db, p, b, cancellation())
                            : replaced.dependentDrafts[0];
            if (fb)
                db.reset();
            const auto rebuilt = applySourceChanges(
                p, retained, b, retained.sql, false, cancellation());
            QVERIFY2(rebuilt.applied, qPrintable(rebuilt.error));
            if (ivory || !db)
                db = connectDatabase(p);
            const auto called = db->execute(call, {}, cancellation());
            QVERIFY2(called.error.isEmpty(), qPrintable(called.error));
            QCOMPARE(called.rows.value(0).value(0).toInt(), 9);
            qInfo("Owned package fixture: implementation restored and invoked");
            if (fb || ivory) {
                db.reset();
                db = connectDatabase(p);
            }
        }
        if (supportsPackageCompile(p.driver)) {
            const auto compiled = changeCatalogObject(
                p, b, CatalogObjectChange::Compile, cancellation());
            QVERIFY2(compiled.applied && compiled.error.isEmpty(),
                     qPrintable(compiled.error + "\n" + compiled.diagnostics));
        }
        qInfo("Owned package fixture: checking properties and deletion");
        const auto details =
            readCatalogObjectDetails(*db, p, root, cancellation());
        QVERIFY2(details.sql.contains("PACKAGE BODY"),
                 qPrintable(details.warning));
        // A second editor with the old baseline must never overwrite this
        // update.
        const auto conflict =
            applySourceChanges(p, saved, b, bodySql, false, cancellation());
        QVERIFY(!conflict.applied);
        QVERIFY(conflict.error.contains("其他会话"));
        qInfo("Owned package fixture: stale baseline rejected; reading current "
              "body");
        const auto current = readSourceDefinition(*db, p, b, cancellation());
        if (db2) {
            QCOMPARE(current.creationContext["db2Qualifier"].toString(),
                     db2CompileSchema);
            auto invalidSql = current.sql;
            invalidSql.replace("p+2", "ndg_missing_owned_symbol")
                .replace("p + 2", "ndg_missing_owned_symbol");
            QVERIFY(invalidSql != current.sql);
            const auto invalid = applySourceChanges(p, current, b, invalidSql,
                                                    false, cancellation());
            QVERIFY(!invalid.applied && invalid.rolledBack && !invalid.partial);
            const auto intact = db->execute(call, {}, cancellation());
            QVERIFY2(intact.error.isEmpty(), qPrintable(intact.error));
            QCOMPARE(intact.rows.value(0).value(0).toInt(), 9);
        }
        if (fb)
            db.reset();
        auto dropped =
            applySourceChanges(p, current, b, {}, true, cancellation());
        if (!supportsPackageBodyDrop(p.driver)) {
            QVERIFY(!dropped.applied);
            QVERIFY(dropped.error.contains("不能单独删除包体"));
            const auto head = readSourceDefinition(*db, p, n, cancellation());
            dropped = applySourceChanges(p, head, n, {}, true, cancellation());
            QVERIFY2(dropped.applied, qPrintable(dropped.error));
            const auto recreated =
                applySourceChanges(p, {}, n, specSql, false, cancellation());
            QVERIFY2(recreated.applied, qPrintable(recreated.error));
        }
        QVERIFY2(dropped.applied, qPrintable(dropped.error));
        qInfo("Owned package fixture: body deletion complete; reading "
              "preserved header");
        if (!db)
            db = connectDatabase(p);
        QCOMPARE(loadCatalog(*db, p, root, cancellation()).nodes.size(), 1);
        auto header = readSourceDefinition(*db, p, n, cancellation());
        QVERIFY(header.exists);
        const auto recreate =
            applySourceChanges(p, {}, b, bodySql, false, cancellation());
        QVERIFY2(recreate.applied, qPrintable(recreate.error));
        if (db2) {
            // Recreating a body in a different session legitimately changes
            // the recorded compilation context; the old editor must reload.
            const auto staleHead =
                applySourceChanges(p, header, n, {}, true, cancellation());
            QVERIFY(!staleHead.applied && staleHead.error.contains("其他会话"));
            header = readSourceDefinition(*db, p, n, cancellation());
        }
        const auto drop =
            applySourceChanges(p, header, n, {}, true, cancellation());
        QVERIFY2(drop.applied, qPrintable(drop.error));
        qInfo("Owned package fixture: header deletion complete; checking "
              "directory");
        auto folder = n;
        folder.kind = "packages";
        folder.object.clear();
        const auto objects = loadCatalog(*db, p, folder, cancellation());
        QVERIFY(
            std::none_of(objects.nodes.cbegin(), objects.nodes.cend(),
                         [&](const auto &x) { return x.object == n.object; }));
        // Exported scripts must recreate both parts, including engine
        // delimiters.
        qInfo("Owned package fixture: checking exported script replay");
        db.reset();
        auto replayProfile = p;
        if (maria)
            replayProfile.advanced.initialSql.clear();
        db = connectDatabase(replayProfile);
        const auto originalCollation =
            maria ? db->execute("SELECT @@SESSION.collation_connection", {},
                                cancellation())
                        .rows.value(0)
                        .value(0)
                        .toString()
                  : QString{};
        const auto bytes = exported.toUtf8();
        for (const auto span : statements) {
            const auto part = sql::statementSource(
                std::string_view(bytes.constData(), bytes.size()), span,
                scriptDialect(p.driver));
            const auto text = QString::fromUtf8(part.data(), int(part.size()));
            const auto replay =
                span.compound ? db->executeDefinition(text, {}, cancellation())
                              : db->execute(text, {}, cancellation());
            QVERIFY2(replay.error.isEmpty(),
                     qPrintable(replay.error + "\nOwned replay statement:\n" +
                                text));
        }
        const auto replayed = readSourceDefinition(*db, p, b, cancellation());
        QVERIFY(replayed.exists);
        if (db2) {
            QCOMPARE(replayed.creationContext["db2Qualifier"].toString(),
                     db2CompileSchema);
            QCOMPARE(replayed.creationContext["db2Path"],
                     saved.creationContext["db2Path"]);
            const auto value = db->execute(call, {}, cancellation());
            QVERIFY2(value.error.isEmpty(), qPrintable(value.error));
            QCOMPARE(value.rows.value(0).value(0).toInt(), 8);
        }
        if (xugu || oscar || tenbase || db2 || ivory || mog ||
            p.driver == DatabaseKind::YashanDb)
            QVERIFY(replayed.sql.contains(longUnicode));
        if (tenbase || ivory || mog) {
            QVERIFY(replayed.sql.contains("BEGIN NULL;", Qt::CaseInsensitive));
            const auto initialized = db->execute(call, {}, cancellation());
            QVERIFY2(initialized.error.isEmpty(),
                     qPrintable(initialized.error));
            QCOMPARE(initialized.rows.value(0).value(0).toInt(), 8);
        }
        if (maria) {
            const auto match = db->execute(
                "SELECT " + name + ".`literal_match`()", {}, cancellation());
            QVERIFY2(match.error.isEmpty(), qPrintable(match.error));
            QCOMPARE(match.rows.value(0).value(0).toInt(), 0);
            const auto unicode = db->execute(
                "SELECT " + name + ".`unicode_text`()", {}, cancellation());
            QVERIFY2(unicode.error.isEmpty(), qPrintable(unicode.error));
            QCOMPARE(unicode.rows.value(0).value(0).toString(),
                     QString("包体中文"));
            QCOMPARE(db->execute("SELECT @@SESSION.collation_connection", {},
                                 cancellation())
                         .rows.value(0)
                         .value(0)
                         .toString(),
                     originalCollation);
        }
        if (gbase || ux) {
            const auto unicode =
                db->execute("SELECT " + name +
                                (ux ? ".\"UNICODE_TEXT\"() FROM dual"
                                    : ".\"unicode_text\"() FROM dual"),
                            {}, cancellation());
            QVERIFY2(unicode.error.isEmpty(), qPrintable(unicode.error));
            QCOMPARE(unicode.rows.value(0).value(0).toString(), longUnicode);
        }
        if (ivory) {
            auto restricted = n;
            restricted.object = "ndg_restricted";
            const QString input = "CREATE NONEDITIONABLE PACKAGE public.ndg_restricted AUTHID DEFINER "
                "DEFAULT COLLATION USING_NLS_COMP ACCESSIBLE BY (FUNCTION \"PUBLIC\".\"CALL HERE\", caller) "
                "AS FUNCTION score RETURN INT; END;";
            const auto created = applySourceChanges(p, {}, restricted, input, false, cancellation());
            QVERIFY2(created.applied && created.refreshError.isEmpty(), qPrintable(created.error + created.refreshError));
            const auto baseline = created.definition;
            const auto changed = applySourceChanges(p, baseline, restricted,
                baseline.sql + "\n-- restricted header edit", false, cancellation());
            QVERIFY2(changed.applied && changed.refreshError.isEmpty(), qPrintable(changed.error + changed.refreshError));
            QCOMPARE(changed.definition.creationContext.value("accesssource"), baseline.creationContext.value("accesssource"));
            QCOMPARE(changed.definition.creationContext.value("use_collation"), baseline.creationContext.value("use_collation"));
            QCOMPARE(changed.definition.creationContext.value("packageSecurityDefiner"), QJsonValue(true));
            const auto script = packageScript(*db, p, restricted, cancellation()).toStdString();
            const auto spans = sql::splitStatements(script, scriptDialect(p.driver));
            QCOMPARE(spans.size(), 1u);
            const auto dropped = changeCatalogObject(p, restricted, CatalogObjectChange::Drop, cancellation());
            QVERIFY2(dropped.applied, qPrintable(dropped.error));
            const auto sqlText = sql::statementSource(script, spans.front(), scriptDialect(p.driver));
            const auto replay = db->executeDefinition(QString::fromUtf8(sqlText.data(), int(sqlText.size())), {}, cancellation());
            QVERIFY2(replay.error.isEmpty(), qPrintable(replay.error));
            const auto after = readPackageDefinition(*db, p, restricted, cancellation());
            QVERIFY(after.sql.contains("CREATE OR REPLACE NONEDITIONABLE"));
            QCOMPARE(after.creationContext.value("accesssource"), baseline.creationContext.value("accesssource"));
        }
        if (p.driver == DatabaseKind::Oracle) {
            auto literal = bodySql;
            literal.replace("'", "''");
            const auto wrappedResult = db->execute(
                "SELECT SYS.DBMS_DDL.WRAP('" + literal + "') FROM dual", {},
                cancellation());
            QVERIFY2(wrappedResult.error.isEmpty(),
                     qPrintable(wrappedResult.error));
            const auto wrapped =
                wrappedResult.rows.value(0).value(0).toString();
            QVERIFY(wrapped.contains("wrapped", Qt::CaseInsensitive));
            const auto baseline =
                readPackageDefinition(*db, p, b, cancellation());
            const auto savedWrapped = applySourceChanges(
                p, baseline, b, wrapped, false, cancellation());
            QVERIFY2(savedWrapped.applied, qPrintable(savedWrapped.error));
            const auto encoded =
                readPackageDefinition(*db, p, b, cancellation());
            QVERIFY(encoded.sql.contains("wrapped", Qt::CaseInsensitive));
            QVERIFY(encoded.creationContext["wrapped"].toBool());
            const auto script = packageScript(*db, p, b, cancellation());
            const auto spans = sql::splitStatements(script.toStdString(),
                                                    scriptDialect(p.driver));
            QCOMPARE(spans.size(), size_t(1));
            const auto removed =
                applySourceChanges(p, encoded, b, {}, true, cancellation());
            QVERIFY2(removed.applied, qPrintable(removed.error));
            const auto raw = script.toUtf8();
            for (const auto span : spans) {
                const auto text = sql::statementSource(
                    std::string_view(raw.constData(), raw.size()), span,
                    scriptDialect(p.driver));
                const auto replay = db->executeDefinition(
                    QString::fromUtf8(text.data(), int(text.size())), {},
                    cancellation());
                QVERIFY2(replay.error.isEmpty(), qPrintable(replay.error));
            }
            const auto called = db->execute(call, {}, cancellation());
            QVERIFY2(called.error.isEmpty(), qPrintable(called.error));
            QCOMPARE(called.rows.value(0).value(0).toInt(), 8);
        }
        db.reset();
        db = connectDatabase(p);
        if (oscar) {
            const auto originalHead =
                readPackageDefinition(*db, p, n, cancellation());
            QVERIFY(originalHead.creationContext["packageSecurityDefiner"]
                        .toBool());
            const auto invoker = applySourceChanges(
                p, originalHead, n,
                QString(originalHead.sql)
                    .replace("AUTHID DEFINER", "AUTHID CURRENT_USER"),
                false, cancellation());
            QVERIFY2(invoker.applied && invoker.refreshError.isEmpty(),
                     qPrintable(invoker.error + invoker.refreshError));
            QVERIFY(
                !invoker.definition.creationContext["packageSecurityDefiner"]
                     .toBool());
            for (const auto &draft : invoker.dependentDrafts) {
                const auto restored = applySourceChanges(
                    p, draft, draft.node, draft.sql, false, cancellation());
                QVERIFY2(restored.applied, qPrintable(restored.error));
            }
            const auto stale = applySourceChanges(
                p, originalHead, n, originalHead.sql, false, cancellation());
            QVERIFY(!stale.applied && !stale.partial);
            QVERIFY(stale.error.contains("其他会话"));
            const auto baseline =
                readPackageDefinition(*db, p, b, cancellation());
            auto invalidSql = baseline.sql;
            invalidSql.replace("p+1", "missing_owned_symbol")
                .replace("p + 1", "missing_owned_symbol");
            QVERIFY(invalidSql != baseline.sql);
            const auto invalid = applySourceChanges(p, baseline, b, invalidSql,
                                                    false, cancellation());
            QVERIFY2(invalid.applied, qPrintable(invalid.error));
            QVERIFY(invalid.refreshError.isEmpty());
            QVERIFY(invalid.warning.contains("编译未完成"));
            const auto compile = changeCatalogObject(
                p, b, CatalogObjectChange::Compile, cancellation());
            QVERIFY(!compile.error.isEmpty());
            const auto repaired = applySourceChanges(
                p, invalid.definition, b, baseline.sql, false, cancellation());
            QVERIFY2(repaired.applied && repaired.warning.isEmpty(),
                     qPrintable(repaired.error + repaired.warning));
            const auto called = db->execute(call, {}, cancellation());
            QVERIFY2(called.error.isEmpty(), qPrintable(called.error));
            QCOMPARE(called.rows.value(0).value(0).toInt(), 8);
            const auto script = packageScript(*db, p, root, cancellation());
            QVERIFY(script.contains("AUTHID CURRENT_USER"));
        }
        if (ux) {
            const QString parameter = "程序包 ' ; -- 绑定参数";
            const auto bound =
                db->executeBound("SELECT CAST(? AS VARCHAR(128)) FROM dual",
                                 {parameter}, {}, cancellation());
            QVERIFY2(bound.error.isEmpty(), qPrintable(bound.error));
            QCOMPARE(bound.rows.value(0).value(0).toString(), parameter);
            auto restricted = n;
            restricted.object = restricted.name = n.object + "_ACL";
            const auto target = quoteIdentifier(n.schema, p.driver) + "." +
                                quoteIdentifier(restricted.object, p.driver);
            auto helper = n;
            helper.object = helper.name = n.object + " Helper";
            const auto helperTarget = quoteIdentifier(n.schema, p.driver) +
                                      "." +
                                      quoteIdentifier(helper.object, p.driver);
            const auto helperCreated =
                applySourceChanges(p, {}, helper,
                                   "CREATE PACKAGE " + helperTarget +
                                       " AS PROCEDURE run(p INT); END;",
                                   false, cancellation());
            QVERIFY2(
                helperCreated.applied && helperCreated.refreshError.isEmpty(),
                qPrintable(helperCreated.error + helperCreated.refreshError));
            const auto restrictedSql =
                "CREATE PACKAGE " + target + " ACCESSIBLE BY (PACKAGE " + name +
                ", PROCEDURE \"PUBLIC\".\"Future Caller\") AUTHID "
                "DEFINER AS PROCEDURE run(p INT); END;";
            auto created = applySourceChanges(p, {}, restricted, restrictedSql,
                                              false, cancellation());
            QVERIFY2(created.applied, qPrintable(created.error));
            // UXDB's catalog omits quoting around future accessor names.
            QVERIFY(!created.refreshError.isEmpty());
            auto deleted = changeCatalogObject(
                p, restricted, CatalogObjectChange::Drop, cancellation());
            QVERIFY2(deleted.applied, qPrintable(deleted.error));
            const auto simple =
                QString(restrictedSql)
                    .replace("PROCEDURE \"PUBLIC\".\"Future Caller\"",
                             "PROCEDURE \"PUBLIC\".\"FUTURE_CALLER\", FUNCTION "
                             "\"PUBLIC\".\"FUTURE_FUNCTION\", TRIGGER "
                             "\"PUBLIC\".\"FUTURE_TRIGGER\", TYPE "
                             "\"PUBLIC\".\"FUTURE_TYPE\", PACKAGE " +
                                 helperTarget);
            created = applySourceChanges(p, {}, restricted, simple, false,
                                         cancellation());
            QVERIFY2(created.applied, qPrintable(created.error));
            QVERIFY2(created.refreshError.isEmpty(),
                     qPrintable(created.refreshError));
            const auto original = created.definition;
            QVERIFY(original.sql.contains("AUTHID DEFINER"));
            QVERIFY(original.sql.contains(
                "PROCEDURE \"PUBLIC\".\"FUTURE_CALLER\""));
            QVERIFY(original.sql.contains("PACKAGE " + name));
            QVERIFY(original.sql.contains("PACKAGE " + helperTarget));
            for (const auto &type : {"FUNCTION", "TRIGGER", "TYPE"})
                QVERIFY(original.sql.contains(QString(type) + " \"PUBLIC\"."));
            const auto edited = applySourceChanges(
                p, original, restricted, original.sql + "\n-- retain accessors",
                false, cancellation());
            QVERIFY2(edited.applied, qPrintable(edited.error));
            QVERIFY2(edited.refreshError.isEmpty(),
                     qPrintable(edited.refreshError));
            QCOMPARE(edited.definition.creationContext,
                     original.creationContext);
            const auto restrictedExport =
                packageScript(*db, p, restricted, cancellation());
            QVERIFY(restrictedExport.contains("AUTHID DEFINER"));
            QVERIFY(restrictedExport.contains("ACCESSIBLE BY"));
            deleted = changeCatalogObject(
                p, restricted, CatalogObjectChange::Drop, cancellation());
            QVERIFY2(deleted.applied, qPrintable(deleted.error));
            const auto raw = restrictedExport.toUtf8();
            const auto spans = sql::splitStatements(
                restrictedExport.toStdString(), scriptDialect(p.driver));
            QCOMPARE(spans.size(), size_t(1));
            const auto statement = sql::statementSource(
                std::string_view(raw.constData(), raw.size()), spans[0],
                scriptDialect(p.driver));
            const auto replay = db->executeDefinition(
                QString::fromUtf8(statement.data(), int(statement.size())), {},
                cancellation());
            QVERIFY2(replay.error.isEmpty(), qPrintable(replay.error));
            const auto reconstructed =
                readPackageDefinition(*db, p, restricted, cancellation());
            QCOMPARE(reconstructed.creationContext["packageAccessors"],
                     original.creationContext["packageAccessors"]);
            QVERIFY(reconstructed.creationContext["packageSecurityDefiner"]
                        .toBool());
            const auto invoker = applySourceChanges(
                p, reconstructed, restricted,
                QString(reconstructed.sql)
                    .replace("AUTHID DEFINER", "AUTHID CURRENT_USER"),
                false, cancellation());
            QVERIFY2(invoker.applied && invoker.refreshError.isEmpty(),
                     qPrintable(invoker.error + invoker.refreshError));
            QVERIFY(
                !invoker.definition.creationContext["packageSecurityDefiner"]
                     .toBool());
            const auto stale =
                applySourceChanges(p, reconstructed, restricted,
                                   reconstructed.sql, false, cancellation());
            QVERIFY(!stale.applied && stale.rolledBack);
            QVERIFY(stale.error.contains("其他会话"));
            for (const auto &object : {restricted, helper}) {
                const auto removed = changeCatalogObject(
                    p, object, CatalogObjectChange::Drop, cancellation());
                QVERIFY2(removed.applied, qPrintable(removed.error));
            }
        }
        const auto replayBaseline =
            readSourceDefinition(*db, p, n, cancellation());
        const auto replayHeader =
            applySourceChanges(p, replayBaseline, n, {}, true, cancellation());
        QVERIFY2(replayHeader.applied, qPrintable(replayHeader.error));
        if (maria) {
            const auto removed = db->execute(
                "DROP ROLE " + quoteIdentifier(readerRole, p.driver), {},
                cancellation());
            QVERIFY2(removed.error.isEmpty(), qPrintable(removed.error));
        }
    }
    void ivorySqlReconstructsRestrictedPackageWithoutChangingNames() {
        auto p = profile(DatabaseKind::IvorySql);
        auto n = node("packageSpec");
        n.schema = "public";
        n.object = "owned_包";
        Fixture db;
        db.reader = [](const QString &sql) {
            if (sql.contains("current_setting"))
                return rows({}, {{"oracle", "on", "interchange", "UTF8", true}});
            return rows({"package_oid", "owner_oid", "package_owner", "define_invok", "editable", "use_collation",
                         "accesssource", "pkgacl", "body_oid", "package_source"},
                        {{123, 456, "owner", true, false, true,
                          R"ivy(({ACCESSORITEM :unitname ("public" "call\ here") :unitkind 0} {ACCESSORITEM :unitname ("caller") :unitkind 5}))ivy",
                          QVariant{}, 789, "\n  FUNCTION score RETURN NUMBER;\nEND"}});
        };
        const auto spec = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(spec.sql.contains("NONEDITIONABLE PACKAGE \"PUBLIC\".\"OWNED_包\" AUTHID DEFINER"));
        QVERIFY(spec.sql.contains("DEFAULT COLLATION USING_NLS_COMP"));
        QVERIFY(spec.sql.contains("ACCESSIBLE BY (FUNCTION \"PUBLIC\".\"CALL HERE\", \"CALLER\")"));
        QVERIFY(!preparePackageSql(spec.sql, p, n, true).isEmpty());
        const auto script = packageScript(db, p, n, cancellation()).toStdString();
        const auto statements = sql::splitStatements(script, scriptDialect(p.driver));
        QCOMPARE(statements.size(), 1u);
        QVERIFY(statements.front().compound);
        QVERIFY(supportsPackageCompile(p.driver));
        QVERIFY(supportsPackageBodyDrop(p.driver));
    }
    void ivorySqlValidatesStoredPackageSourceAndAlwaysRollsBack() {
        const auto p=profile(DatabaseKind::IvorySql);
        auto n=node("packageSpec");
        n.schema="public";
        n.object=n.name="owned_api";
        Fixture db;
        db.reader=[](const QString& sql) {
            if (sql.contains("current_setting"))
                return rows({},{{"oracle","on","interchange","UTF8",true}});
            if (sql=="SELECT pg_catalog.current_database()")
                return rows({},{{"app"}});
            return rows({"package_oid","owner_oid","package_owner","define_invok","editable",
                         "use_collation","accesssource","pkgacl","body_oid","package_source"},
                        {{123,456,"owner",true,true,false,QVariant{},QVariant{},789,
                          "PROCEDURE run(p IN NUMBER); END"}});
        };
        validateStoredPgPackage(db,p,n,cancellation());
        QCOMPARE(db.actions,QVector<TransactionAction>({TransactionAction::Begin,TransactionAction::Rollback}));
        QCOMPARE(db.definitions.size(),3);
        QVERIFY(db.definitions.last().startsWith("CREATE OR REPLACE EDITIONABLE PACKAGE"));
        db.actions.clear();
        db.writer=[](const QString& sql) {
            QueryResult result;
            if (sql.startsWith("CREATE")) result.error="stored code failed validation";
            return result;
        };
        QVERIFY_EXCEPTION_THROWN(validateStoredPgPackage(db,p,n,cancellation()),std::runtime_error);
        QCOMPARE(db.actions,QVector<TransactionAction>({TransactionAction::Begin,TransactionAction::Rollback}));
    }
    void ivorySqlReadsOnlyPublicPackageSignaturesAndBindsTheSelectedTypes() {
        const auto p=profile(DatabaseKind::IvorySql);
        auto n=node("package");
        n.schema="public";
        n.object=n.name="owned_api";
        Fixture db;
        db.reader=[](const QString& sql) {
            if (sql.contains("current_setting"))
                return rows({},{{"oracle","on","interchange","UTF8",true}});
            if (sql.contains("pkgsrc"))
                return rows({"package_oid","owner_oid","package_owner","define_invok","editable",
                             "use_collation","accesssource","pkgacl","body_oid","package_source"},
                            {{123,456,"owner",true,true,false,QVariant{},QVariant{},789,
                              "PROCEDURE run(p IN int4); PROCEDURE run(p IN text); END"}});
            return rows({"body_oid","owner_oid","package_owner","package_source"},
                        {{789,456,"owner","PROCEDURE run(p IN int4) AS BEGIN NULL; END run; END"}});
        };
        db.boundReader=[](const QString& sql,const QVector<QVariant>& args) {
            if (args!=QVector<QVariant>{"public","owned_api"}) return QueryResult{};
            if (sql.contains("WITH ORDINALITY"))
                return rows({},{{0,1,"p","i","integer","pg_catalog","int4",false,"b","_NULL_"},
                                {1,1,"p","i","text","pg_catalog","text",false,"b","_NULL_"}});
            return rows({},{{123,0,"run","p",1,QVariant{},"app"},
                            {123,1,"run","p",1,QVariant{},"app"}});
        };
        const auto catalog=loadPackageMembers(db,p,n,cancellation());
        QVERIFY2(catalog.error.isEmpty(),qPrintable(catalog.error));
        QCOMPARE(catalog.nodes.size(),2);
        QVERIFY(catalog.nodes.front().key!=catalog.nodes.back().key);
        const auto definition=readPackageMember(db,p,catalog.nodes.front(),cancellation());
        QVERIFY(definition.creationContext["pgCallOverloaded"].toBool());
        QCOMPARE(definition.parameters.size(),1);
        QHash<int,JdbcRoutineArgument> values{{0,{JdbcRoutineArgumentMode::Value,"12"}}};
        QCOMPARE(postgresRoutineCallSql(definition,values),
                 QString("CALL U&\"public\".U&\"owned_api\".U&\"run\"(E'12'::U&\"pg_catalog\".U&\"int4\");"));
        auto stale=catalog.nodes.front();
        stale.key="123:0:replaced";
        QVERIFY_EXCEPTION_THROWN(readPackageMember(db,p,stale,cancellation()),std::runtime_error);
    }
    void openTenBaseCatalogPreservesSourcesAndCreationContext() {
        auto p = profile(DatabaseKind::OpenTenBase);
        QVERIFY(supportsPackageBodyDrop(p.driver));
        auto n = node("packageSpec");
        bool definer = false, system = false, postgresMode = false;
        QString config, init = "BEGIN state := 11; END",
                        head = "state INT; FUNCTION score(p INT) RETURN INT; "
                               "-- 中文 $quesail$",
                        body = "FUNCTION score(p INT) RETURN INT AS BEGIN "
                               "RETURN p+state; END;\n" +
                               init;
        int oid = 11;
        Fixture db;
        db.reader = [&](const QString &query) {
            if (query == "SHOW sql_mode")
                return rows({"sql_mode"}, {{postgresMode ? "postgresql"
                                                         : "opentenbase_ora"}});
            if (query.startsWith("SELECT CASE WHEN"))
                return rows({"quesail_body_exists"}, {{1}});
            return rows({"oid", "pkgowner", "pkgsecdef", "pkgeditionable",
                         "pkgseriallyreuseable", "pkgcollation",
                         "pkgaccesstype", "pkgaccessobject", "pkgissystem",
                         "pkgconfig", "pkgcost", "pkgrows", "pkgheadersrc",
                         "pkgbodysrc", "pkginitsrc"},
                        {{oid, 7, definer, true, false, "", 0, 0, system,
                          config, -1, -1, head, body, init}});
        };
        auto d = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(d.sql.contains("EDITIONABLE PACKAGE"));
        QVERIFY(d.sql.contains("AUTHID CURRENT_USER"));
        QVERIFY(d.sql.contains("AS $ndg_package$"));
        QVERIFY(d.sql.contains(head));
        QVERIFY(!preparePackageSql(d.sql, p, n, true).isEmpty());
        auto b = n;
        b.kind = "packageBody";
        const auto implementation =
            readPackageDefinition(db, p, b, cancellation());
        QVERIFY(implementation.sql.contains("BEGIN state := 11; END;"));
        QCOMPARE(implementation.sql.count("state := 11"), 1);
        QVERIFY(!preparePackageSql(implementation.sql, p, b, true).isEmpty());
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql(implementation.sql + "\nSELECT 1;", p, b, true),
            std::runtime_error);
        auto root = n;
        root.kind = "package";
        const auto script = packageScript(db, p, root, cancellation());
        QCOMPARE(
            sql::splitStatements(script.toStdString(), scriptDialect(p.driver))
                .size(),
            size_t(2));
        QCOMPARE(
            packageCompileSql(p, b),
            QString(
                "ALTER PACKAGE \"APP\".\"API\" COMPILE BODY REUSE SETTINGS"));
        const auto before = db.definitions.size();
        oid = 12;
        const auto conflict =
            applyPackageChanges(db, p, d, n, d.sql, false, cancellation());
        QVERIFY(!conflict.applied);
        QVERIFY(conflict.error.contains("其他会话"));
        QCOMPARE(db.definitions.size(), before);
        oid = 11;
        config = "{search_path=other}";
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, n, cancellation()),
            std::runtime_error);
        config.clear();
        system = true;
        d = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(d.creationContext["readOnlyDefinition"].toBool());
        const auto protectedResult =
            applyPackageChanges(db, p, d, n, d.sql, false, cancellation());
        QVERIFY(!protectedResult.applied);
        QVERIFY(protectedResult.error.contains("系统程序包"));
        system = false;
        definer = true;
        d = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(d.sql.contains("AUTHID DEFINER"));
        postgresMode = true;
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, n, cancellation()),
            std::runtime_error);
        postgresMode = false;
        body = "WRAPPED\nopaque";
        init.clear();
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, b, cancellation()),
            std::runtime_error);
        head.clear();
        body.clear();
        QVERIFY(!preparePackageSql(
                     readPackageDefinition(db, p, n, cancellation()).sql, p, n,
                     true)
                     .isEmpty());
        QVERIFY(!preparePackageSql(
                     readPackageDefinition(db, p, b, cancellation()).sql, p, b,
                     true)
                     .isEmpty());
    }
    void openTenBasePackageBodyRemovalPreservesSpecificationAndAcl() {
        const auto p=profile(DatabaseKind::OpenTenBase);
        const auto target=node("packageBody");
        const QString header="PROCEDURE run(p IN INT); END;";
        const QString implementation="PROCEDURE run(p IN INT) AS BEGIN NULL; END; END;";
        bool bodyPresent=true;
        QString acl="{APP=X/APP}";
        Fixture db;
        db.reader=[&](const QString& query) {
            if (query=="SHOW sql_mode") return rows({},{{"opentenbase_ora"}});
            if (query.startsWith("SELECT p.pkgacl")) return rows({},{{acl}});
            if (query.startsWith("SELECT CASE WHEN")) return rows({},{{int(bodyPresent)}});
            return rows({"oid","pkgowner","pkgsecdef","pkgeditionable","pkgseriallyreuseable",
                         "pkgcollation","pkgaccesstype","pkgaccessobject","pkgissystem","pkgconfig",
                         "pkgcost","pkgrows","pkgheadersrc","pkgbodysrc","pkginitsrc"},
                        {{11,7,false,true,false,"",0,0,false,"",-1,-1,header,
                          bodyPresent ? QVariant(implementation) : QVariant{},QString{}}});
        };
        db.writer=[&](const QString& statement) {
            if (statement.startsWith("CREATE OR REPLACE") && statement.contains(header)) bodyPresent=false;
            return QueryResult{};
        };
        const auto before=readPackageDefinition(db,p,target,cancellation());
        auto result=applyPackageChanges(db,p,before,target,{},true,cancellation());
        QVERIFY2(result.applied && result.deleted,qPrintable(result.error));
        QVERIFY(!bodyPresent);
        QCOMPARE(db.actions,QVector<TransactionAction>({TransactionAction::Begin,TransactionAction::Commit}));
        QVERIFY(!db.definitions.join('\n').contains("DROP PACKAGE BODY"));
        bodyPresent=true;
        db.actions.clear();
        db.writer=[&](const QString&) {
            bodyPresent=false;
            acl="{APP=X/APP,other=X/APP}";
            return QueryResult{};
        };
        result=applyPackageChanges(db,p,before,target,{},true,cancellation());
        QVERIFY(!result.applied);
        QCOMPARE(db.actions,QVector<TransactionAction>({TransactionAction::Begin,TransactionAction::Rollback}));
    }
    void openTenBasePublicPackageMembersUseLogicalSchemaAndOid() {
        const auto p=profile(DatabaseKind::OpenTenBase);
        Fixture db;
        db.reader=[](const QString& query) {
            if (query=="SHOW sql_mode") return rows({},{{"opentenbase_ora"}});
            return rows({"oid","pkgowner","pkgsecdef","pkgeditionable","pkgseriallyreuseable",
                         "pkgcollation","pkgaccesstype","pkgaccessobject","pkgissystem","pkgconfig",
                         "pkgcost","pkgrows","pkgheadersrc","pkgbodysrc","pkginitsrc"},
                        {{11,7,false,true,false,"",0,0,false,"",-1,-1,
                          "PROCEDURE run(p IN INT); END;",
                          "PROCEDURE run(p IN INT) AS BEGIN NULL; END; END;",""}});
        };
        QStringList boundSql;
        QString packageOid="11";
        db.boundReader=[&](const QString& sql,const QVector<QVariant>& args) {
            boundSql << sql;
            if (sql.contains("p.oid=ANY(k.pkgfunc)") && args==QVector<QVariant>{"APP","API"})
                return rows({},{{"67","run","p","p integer","app",packageOid}});
            if (sql.contains("COALESCE(owner.nspname,n.nspname)") && args==QVector<QVariant>{"67"})
                return rows({},{{"app","APP","run","p","plpgsql",0,false,"BEGIN NULL; END"}});
            if (sql.contains("WITH ORDINALITY") && args==QVector<QVariant>{"67"})
                return rows({},{{1,"p","i","integer","pg_catalog","int4",false,"b",1}});
            return QueryResult{};
        };
        const auto members=loadPackageMembers(db,p,node(),cancellation());
        QVERIFY2(members.error.isEmpty(),qPrintable(members.error));
        QCOMPARE(members.nodes.size(),1);
        const auto definition=readPackageMember(db,p,members.nodes.front(),cancellation());
        QCOMPARE(definition.parameters.size(),1);
        QVERIFY(boundSql.join('\n').contains("n.nspname=$1 AND k.pkgname=$2"));
        QCOMPARE(postgresRoutineCallSql(definition,{{0,{JdbcRoutineArgumentMode::Value,"12"}}}),
                 QString(R"(CALL "APP"."API"."run"(E'12'::"pg_catalog"."int4");)"));
        packageOid="12";
        QVERIFY_EXCEPTION_THROWN(readPackageMember(db,p,members.nodes.front(),cancellation()),std::runtime_error);
    }
    void gaussCatalogWrappersPreserveInitializationAndRights() {
        for (const auto kind :
             {DatabaseKind::OpenGauss, DatabaseKind::GBase8c}) {
            Fixture db;
            db.reader = [](const QString &) {
                return rows(
                    {"pkgspecsrc", "pkgbodydeclsrc", "pkgbodyinitsrc",
                     "pkgsecdef"},
                    {{" PACKAGE DECLARE PROCEDURE run(p IN INTEGER); END",
                      " PACKAGE DECLARE state INTEGER := 7; PROCEDURE run(p IN "
                      "INTEGER) AS BEGIN NULL; END; END",
                      " INSTANTIATION BEGIN state := 11; END", false}});
            };
            auto p = profile(kind);
            auto n = node("packageSpec");
            const auto spec = readPackageDefinition(db, p, n, cancellation());
            QVERIFY(spec.sql.contains(kind == DatabaseKind::GBase8c
                                          ? "AUTHID INVOKER AS"
                                          : "AUTHID CURRENT_USER AS"));
            QVERIFY(!spec.sql.contains("PACKAGE DECLARE"));
            QVERIFY(spec.sql.endsWith("END \"API\";"));
            QVERIFY(!preparePackageSql(spec.sql, p, n, true).isEmpty());
            auto b = n;
            b.kind = "packageBody";
            const auto body = readPackageDefinition(db, p, b, cancellation());
            QVERIFY(body.sql.contains("state := 11;"));
            QVERIFY(!body.sql.contains("INSTANTIATION"));
            QVERIFY(!body.sql.contains("AUTHID"));
            QVERIFY(body.sql.endsWith("END \"API\";"));
            QVERIFY(!preparePackageSql(body.sql, p, b, true).isEmpty());
            auto renamed = b;
            renamed.object = "renamed.api";
            const auto draft = rewriteSourceTarget(body.sql, p, renamed);
            QVERIFY(draft.endsWith("END \"renamed.api\";"));
            QVERIFY(!preparePackageSql(draft, p, renamed, false).isEmpty());
            QCOMPARE(supportsPackageBodyDrop(kind),
                     kind != DatabaseKind::GBase8c);
            QVERIFY(supportsPackageCompile(kind));
            if (kind == DatabaseKind::OpenGauss) {
                QVERIFY(packageCompileSql(p,n).endsWith(" COMPILE SPECIFICATION"));
                QVERIFY(packageCompileSql(p,b).endsWith(" COMPILE BODY"));
            } else {
                QVERIFY(packageCompileSql(p,n).contains("事务内验证并回滚"));
                QVERIFY(packageCompileSql(p,b).contains("事务内验证并回滚"));
            }
        }
    }
    void firebirdHeaderSecuritySurvivesReconstruction() {
        Fixture db;
        db.reader = [](const QString &s) {
            if (s.contains("RDB$RELATION_FIELDS"))
                return rows({"RDB$FIELD_NAME"}, {{"RDB$SQL_SECURITY"}});
            if (s.startsWith("SELECT RDB$SQL_SECURITY"))
                return rows({"RDB$SQL_SECURITY"}, {{true}});
            return rows(
                {"RDB$PACKAGE_HEADER_SOURCE", "RDB$PACKAGE_BODY_SOURCE",
                 "RDB$VALID_BODY_FLAG"},
                {{"BEGIN FUNCTION score(p INTEGER) RETURNS INTEGER; END",
                  "BEGIN FUNCTION score(p INTEGER) RETURNS INTEGER AS BEGIN "
                  "RETURN p+1; END END",
                  1}});
        };
        auto p = profile(DatabaseKind::Firebird);
        auto n = node("packageSpec");
        n.schema.clear();
        const auto d = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(d.sql.contains("SQL SECURITY DEFINER\nAS\nBEGIN"));
        QVERIFY(!preparePackageSql(d.sql, p, n, true).isEmpty());
        n.kind = "packageBody";
        const auto b = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(b.sql.contains("AS\nBEGIN"));
        QVERIFY(!preparePackageSql(b.sql, p, n, true).isEmpty());
    }
    void mariaOracleQuotesAndScriptDelimiters() {
        auto p = profile(DatabaseKind::MariaDB);
        auto n = node("packageBody");
        const auto sql = QString(
            "CREATE DEFINER=\"fixture\"@\"localhost\" PACKAGE BODY "
            "\"app\".\"API\" AS PROCEDURE run AS BEGIN NULL; END; END;");
        QVERIFY(!preparePackageSql(sql, p, n, true).isEmpty());
        QVERIFY(!preparePackageSql("DELIMITER $$\n" + sql + "$$\nDELIMITER ;",
                                   p, n, true)
                     .isEmpty());
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql("DELIMITER $$\n" + sql +
                                  "$$\nSELECT 1$$\nDELIMITER ;",
                              p, n, true),
            std::runtime_error);
    }
    void capabilityAndMenus() {
        for (auto k : {DatabaseKind::Oracle,    DatabaseKind::OceanBaseOracle,
                       DatabaseKind::Dameng,    DatabaseKind::YashanDb,
                       DatabaseKind::MariaDB,   DatabaseKind::Firebird,
                       DatabaseKind::Kingbase,  DatabaseKind::GaussDb,
                       DatabaseKind::OpenGauss, DatabaseKind::HighGo,
                       DatabaseKind::XuguDb,    DatabaseKind::Vastbase,
                       DatabaseKind::GBase8c,   DatabaseKind::OpenTenBase,
                       DatabaseKind::SunDb,     DatabaseKind::GBase8s,
                       DatabaseKind::UxDb,      DatabaseKind::Oscar,
                       DatabaseKind::Db2,       DatabaseKind::PolarDbPostgres,
                       DatabaseKind::GoldenDb,  DatabaseKind::Inceptor,
                       DatabaseKind::ArgoDb, DatabaseKind::IvorySql, DatabaseKind::MogDb}) {
            QVERIFY(supportsPackages(k));
            const auto definition =
                packageTemplate(profile(k), node("packageBody"));
            QVERIFY(sql::isCompoundDefinition(definition.toStdString(),
                                              scriptDialect(k)));
            for (const auto &kind : {"package", "packageSpec", "packageBody"}) {
                QVERIFY(supportsSourceDesign(k, kind));
                const auto actions = nodeActions(kind, false, k);
                QVERIFY(actions.contains(NodeAction::EditSource));
                QVERIFY(actions.contains(NodeAction::EditPackageSplit));
                QCOMPARE(actions.contains(NodeAction::DropSource),
                         QString(kind) != "packageBody" ||
                             supportsPackageBodyDrop(k));
                QVERIFY(actions.contains(NodeAction::Definition));
                QVERIFY(actions.contains(NodeAction::ObjectProperties));
                QVERIFY(!actions.contains(NodeAction::CallSource));
                QVERIFY(!actions.contains(NodeAction::EditConnection));
                QCOMPARE(actions.contains(NodeAction::CompileObject),
                         supportsPackageCompile(k));
            }
            QVERIFY(nodeActions("packages", false, k)
                        .contains(NodeAction::NewSource));
            QVERIFY(nodeActions("package", false, k)
                        .contains(NodeAction::NewPackageBody));
        }
        for (auto k : {DatabaseKind::MySQL, DatabaseKind::PostgreSQL,
                       DatabaseKind::SQLServer, DatabaseKind::SQLite,
                       DatabaseKind::GreatSql}) {
            QVERIFY(!supportsPackages(k));
            QVERIFY(!supportsSourceDesign(k, "package"));
            QVERIFY(!nodeActions("packages", false, k)
                         .contains(NodeAction::NewSource));
            QVERIFY(!nodeActions("package", false, k)
                         .contains(NodeAction::EditPackageSplit));
        }
    }
    void folderPlacement() {
        Fixture db;
        bool oracleMode=true;
        db.reader = [&](const QString &query) {
            if (query=="SHOW sql_mode") return rows({},{{oracleMode ? "opentenbase_ora" : "postgresql"}});
            return query.contains("to_regclass") ? rows({"available"}, {{1}})
                                                 : QueryResult{};
        };
        for (auto k : {DatabaseKind::Oracle,    DatabaseKind::OceanBaseOracle,
                       DatabaseKind::Dameng,    DatabaseKind::YashanDb,
                       DatabaseKind::MariaDB,   DatabaseKind::Firebird,
                       DatabaseKind::Kingbase,  DatabaseKind::GaussDb,
                       DatabaseKind::OpenGauss, DatabaseKind::HighGo,
                       DatabaseKind::XuguDb,    DatabaseKind::Vastbase,
                       DatabaseKind::GBase8c,   DatabaseKind::OpenTenBase,
                       DatabaseKind::SunDb,     DatabaseKind::GBase8s,
                       DatabaseKind::UxDb,      DatabaseKind::Oscar,
                       DatabaseKind::Db2,       DatabaseKind::PolarDbPostgres,
                       DatabaseKind::GoldenDb,  DatabaseKind::Inceptor,
                       DatabaseKind::ArgoDb}) {
            auto p = profile(k);
            auto parent = node();
            parent.kind = k == DatabaseKind::MariaDB ||
                                  k == DatabaseKind::Firebird ||
                                  k == DatabaseKind::GoldenDb
                              ? "database"
                              : "schema";
            const auto r = loadCatalog(db, p, parent, cancellation());
            QCOMPARE(std::count_if(
                         r.nodes.cbegin(), r.nodes.cend(),
                         [](const auto &n) { return n.kind == "packages"; }),
                     1);
        }
        oracleMode=false;
        auto parent=node();
        parent.kind="schema";
        const auto result=loadCatalog(db,profile(DatabaseKind::OpenTenBase),parent,cancellation());
        QVERIFY(result.error.isEmpty());
        QVERIFY(std::none_of(result.nodes.cbegin(),result.nodes.cend(),[](const auto& item) {
            return item.kind=="packages";
        }));
    }
    void exactReadAndPartIdentity() {
        Fixture db;
        db.reader = [](const QString &s) {
            if (s.contains("all_source"))
                return rows(
                    {"TEXT"},
                    {{"PACKAGE BODY \"API\" AS\n"},
                     {"PROCEDURE run(p IN NUMBER) AS BEGIN NULL; END;\n"},
                     {"END;"}});
            if (s.contains("object_type='PACKAGE BODY'"))
                return rows({"OBJECT_NAME", "STATUS"}, {{"API", "INVALID"}});
            return rows({"OBJECT_NAME", "STATUS"}, {{"API", "VALID"}});
        };
        auto p = profile();
        const auto list = loadCatalog(
            db, p,
            [] {
                auto n = node();
                n.kind = "packages";
                return n;
            }(),
            cancellation());
        QCOMPARE(list.nodes.size(), 1);
        QCOMPARE(list.nodes[0].object, QString("API"));
        const auto parts = loadCatalog(db, p, list.nodes[0], cancellation());
        QCOMPARE(parts.nodes.size(), 2);
        QCOMPARE(parts.nodes[0].kind, QString("packageSpec"));
        QCOMPARE(parts.nodes[1].kind, QString("packageBody"));
        QCOMPARE(parts.nodes[0].detail, QString("VALID"));
        QCOMPARE(parts.nodes[1].detail, QString("INVALID"));
        for (const auto &n : parts.nodes) {
            QCOMPARE(n.object, QString("API"));
            QCOMPARE(n.schema, QString("APP"));
            QVERIFY(!n.expandable);
        }
        const auto d =
            readSourceDefinition(db, p, parts.nodes[1], cancellation());
        QVERIFY(d.exists);
        QVERIFY(d.sql.startsWith("CREATE OR REPLACE PACKAGE BODY"));
        QVERIFY(
            db.queries.last().contains("owner='APP' AND name='API' AND "
                                       "type='PACKAGE BODY' ORDER BY line"));
    }
    void xuguDefinitionsStatusAndScopedCatalog() {
        const auto p = profile(DatabaseKind::XuguDb);
        Fixture db;
        const auto head =
            QString("/* docs */\nCREATE OR REPLACE FORCE PACKAGE APP.API "
                    "IS PROCEDURE run(p IN NUMBER); END APP.API;");
        const auto implementation =
            QString("-- body\nCREATE OR REPLACE PACKAGE BODY APP.API "
                    "IS PROCEDURE run(p IN NUMBER) IS BEGIN NULL; END; "
                    "END APP.API;");
        db.reader = [head, implementation](const QString &s) {
            if (s.startsWith("SELECT p.PACK_NAME"))
                return rows({"PACK_NAME", "STATUS"}, {{"API", "VALID"}});
            if (s.contains("AS quesail_body_exists"))
                return rows({"quesail_body_exists"}, {{1}});
            return rows(
                {"SPEC", "BODY", "VALID", "ALL_OK", "CREATE_TIME", "COMMENTS"},
                {{head, implementation, true, true, "2026-12-05",
                  "documented API"}});
        };
        auto folder = node();
        folder.kind = "packages";
        const auto list = loadPackageCatalog(db, p, folder, cancellation());
        QCOMPARE(list.nodes.size(), 1);
        QCOMPARE(list.nodes[0].detail, QString("VALID"));
        QCOMPARE(loadPackageCatalog(db, p, node(), cancellation()).nodes.size(),
                 2);
        QVERIFY(db.queries.last().contains("s.DB_ID=p.DB_ID"));
        QVERIFY(db.queries.last().contains("p.DB_ID=CURRENT_DB_ID"));
        QVERIFY(db.queries.last().contains("s.SCHEMA_NAME='APP'"));
        const auto definition =
            readPackageDefinition(db, p, node("packageBody"), cancellation());
        QCOMPARE(definition.sql, implementation);
        QVERIFY(definition.creationContext["valid"].toBool());
        const auto result =
            applyPackageChanges(db, p, definition, definition.node,
                                implementation, false, cancellation());
        QVERIFY2(result.applied, qPrintable(result.error));
        QVERIFY(result.warning.isEmpty());
        QCOMPARE(db.definitions.size(), 1);
        QVERIFY(db.definitions[0].contains("END APP.API;"));
        auto target = node("packageSpec");
        target.object = "NEW_API";
        target.schema = "NEW_SCHEMA";
        const auto rewritten = rewritePackageTarget(head, p, target);
        QVERIFY(rewritten.contains("END \"NEW_SCHEMA\".\"NEW_API\";"));
        QVERIFY(!preparePackageSql(rewritten, p, target, true).isEmpty());
        const auto script = packageScript(db, p, node(), cancellation());
        const auto spans =
            sql::splitStatements(script.toStdString(), scriptDialect(p.driver));
        QCOMPARE(spans.size(), size_t(2));
        QVERIFY(spans[0].compound && spans[1].compound);
        QVERIFY(
            sql::isPackageDefinition(head.toStdString(), sql::Dialect::Oracle));
        QVERIFY(packageCompileSql(p, node("packageBody")).contains("重新应用现有包体"));
        QCOMPARE(packageCompileSql(p, node()),
                 QString("ALTER PACKAGE \"APP\".\"API\" RECOMPILE"));
        QVERIFY(!supportsObjectBatchDrop(p.driver, "packageBody"));
        QVERIFY_EXCEPTION_THROWN(packageDropSql(p, node("packageBody")),
                                 std::runtime_error);
        const auto details =
            readCatalogObjectDetails(db, p, node(), cancellation());
        QVERIFY(details.error.isEmpty());
        QVERIFY(details.warning.contains("整包删除"));
        db.currentCatalog = "another_database";
        const auto writes = db.definitions.size();
        const auto wrongSession =
            applyPackageChanges(db, p, definition, definition.node,
                                implementation, false, cancellation());
        QVERIFY(!wrongSession.applied);
        QVERIFY(wrongSession.error.contains("所属数据库"));
        QCOMPARE(db.definitions.size(), writes);
        QVERIFY_EXCEPTION_THROWN(
            loadPackageCatalog(db, p, folder, cancellation()),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql(
                QString(implementation).replace("END APP.API", "END WRONG.API"),
                p, node("packageBody"), true),
            std::runtime_error);
    }
    void vastbaseOriginalSourcePreservesSettingsAndInitialization() {
        auto p = profile(DatabaseKind::Vastbase);
        const auto original =
            QString("-- retained settings\nCREATE PACKAGE \"APP\".\"API\" SET "
                    "work_mem TO '64MB' AS PROCEDURE run(p INT); END \"API\";");
        const auto implementation = QString(
            "CREATE PACKAGE BODY \"APP\".\"API\" AS marker INT:=1; PROCEDURE "
            "run(p INT) AS BEGIN NULL; END; BEGIN marker:=42; END \"API\";");
        Fixture db;
        db.reader = [original, implementation](const QString &s) {
            if (s.contains("AS quesail_body_exists"))
                return rows({"quesail_body_exists"}, {{1}});
            if (s.contains("pg_class"))
                return rows({"oid"}, {{7}});
            if (s.startsWith("SELECT source"))
                return rows({"source"}, {{original}, {implementation}});
            return rows({"oid", "pkgspecsrc", "pkgbodydeclsrc",
                         "pkgbodyinitsrc", "pkgsecdef", "pkgconfig"},
                        {{1234, "PACKAGE DECLARE PROCEDURE run(p INT); END",
                          "PACKAGE DECLARE marker INT:=1; PROCEDURE run(p INT) "
                          "AS BEGIN NULL; END; END",
                          "INSTANTIATION BEGIN marker:=42; END", false,
                          "{work_mem=64MB}"}});
        };
        const auto spec =
            readPackageDefinition(db, p, node("packageSpec"), cancellation());
        QVERIFY(
            spec.sql.contains("AUTHID CURRENT_USER SET work_mem TO '64MB'"));
        const auto body =
            readPackageDefinition(db, p, node("packageBody"), cancellation());
        QCOMPARE(body.sql, implementation);
        QCOMPARE(body.sql.count("marker:=42"), 1);
        QVERIFY(!preparePackageSql(spec.sql, p, spec.node, true).isEmpty());
        const auto script = packageScript(db, p, node(), cancellation());
        QVERIFY(script.contains("SET work_mem TO '64MB'"));
        const auto spans =
            sql::splitStatements(script.toStdString(), scriptDialect(p.driver));
        QCOMPARE(spans.size(), size_t(2));
        QVERIFY(spans[0].compound && spans[1].compound);
        QCOMPARE(packageCompileSql(p, node("packageBody")),
                 QString("ALTER PACKAGE \"APP\".\"API\" COMPILE BODY"));
        QCOMPARE(
            packageCompileSql(p, node("packageSpec")),
            QString("ALTER PACKAGE \"APP\".\"API\" COMPILE SPECIFICATION"));
        QCOMPARE(packageCompileSql(p, node()),
                 QString("ALTER PACKAGE \"APP\".\"API\" COMPILE PACKAGE"));
        db.reader = [](const QString &s) {
            if (s.contains("pg_class"))
                return QueryResult{};
            return rows({"oid", "pkgspecsrc", "pkgbodydeclsrc",
                         "pkgbodyinitsrc", "pkgsecdef", "pkgconfig"},
                        {{1234, "PACKAGE DECLARE PROCEDURE run(p INT); END",
                          "PACKAGE DECLARE PROCEDURE run(p INT) AS BEGIN NULL; "
                          "END; END",
                          "INSTANTIATION BEGIN NULL; END", true, "{}"}});
        };
        const auto fallback =
            readPackageDefinition(db, p, node("packageSpec"), cancellation());
        QVERIFY(fallback.sql.contains("AUTHID DEFINER"));
        db.reader = [](const QString &s) {
            if (s.contains("pg_class"))
                return QueryResult{};
            return rows({"oid", "pkgspecsrc", "pkgconfig"},
                        {{1234, "PACKAGE DECLARE END", "{work_mem=64MB}"}});
        };
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, node("packageSpec"), cancellation()),
            std::runtime_error);
        db.reader = [](const QString &s) {
            if (s.contains("pg_class"))
                return rows({"oid"}, {{7}});
            if (s.startsWith("SELECT source")) {
                auto r = rows({"source"}, {{"CREATE PACKAGE API AS END API;"}});
                r.cellTruncated = true;
                return r;
            }
            return rows({"oid", "pkgspecsrc"}, {{1234, "PACKAGE DECLARE END"}});
        };
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, node("packageSpec"), cancellation()),
            std::runtime_error);
    }
    void sundbCatalogScopesBySchemaInsteadOfOwner() {
        auto p = profile(DatabaseKind::SunDb);
        p.user = "DIFFERENT_OWNER";
        Fixture db;
        db.reader = [](const QString &s) {
            if (s.contains("ALL_SOURCE"))
                return rows({"TEXT"},
                            {{s.contains("type='PACKAGE BODY'")
                                  ? "PACKAGE BODY \"API\" AS PROCEDURE run(p "
                                    "IN NUMBER) AS BEGIN NULL; END; END;"
                                  : "PACKAGE \"API\" AS PROCEDURE run(p IN "
                                    "NUMBER); END;"}});
            return rows({"OBJECT_NAME", "STATUS"}, {{"API", "VALID"}});
        };
        auto folder = node();
        folder.kind = "packages";
        const auto list = loadPackageCatalog(db, p, folder, cancellation());
        QCOMPARE(list.nodes.size(), 1);
        QCOMPARE(loadPackageCatalog(db, p, node(), cancellation()).nodes.size(),
                 2);
        const auto before =
            readPackageDefinition(db, p, node("packageBody"), cancellation());
        const auto saved = applyPackageChanges(
            db, p, before, before.node, before.sql, false, cancellation());
        QVERIFY2(saved.applied, qPrintable(saved.error));
        QVERIFY(saved.warning.isEmpty());
        for (const auto &query : db.queries) {
            QVERIFY(query.contains("DICTIONARY_SCHEMA."));
            QVERIFY(query.contains("schema_name='APP'"));
            QVERIFY(!query.contains("owner='APP'"));
            QVERIFY(!query.contains("all_errors"));
        }
        QCOMPARE(packageCompileSql(p, node("packageBody")),
                 QString("ALTER PACKAGE \"APP\".\"API\" COMPILE BODY"));
        QCOMPARE(
            packageCompileSql(p, node("packageSpec")),
            QString("ALTER PACKAGE \"APP\".\"API\" COMPILE SPECIFICATION"));
        const auto script = packageScript(db, p, node(), cancellation());
        const auto spans =
            sql::splitStatements(script.toStdString(), scriptDialect(p.driver));
        QCOMPARE(spans.size(), size_t(2));
        QVERIFY(spans[0].compound && spans[1].compound);
        const auto details =
            readCatalogObjectDetails(db, p, node(), cancellation());
        QVERIFY(details.error.isEmpty());
        QVERIFY(details.warning.isEmpty());
    }
    void highGoOracleCatalogAndScriptReplay() {
        auto p = profile(DatabaseKind::HighGo);
        Fixture db;
        db.reader = [](const QString &s) {
            if (s.startsWith("SELECT pg_catalog.to_regclass"))
                return rows({"pg_catalog", "ora_catalog"}, {{true, false}});
            if (s.startsWith("SELECT (SELECT b.bodysrc"))
                return rows({"bodysrc", "schema", "package"}, {{"-- retained body comment\n" + body(), "APP", "API"}});
            if (s.startsWith("SELECT (SELECT b.oid"))
                return rows({"oid"}, {{7}});
            if (s.startsWith("SELECT p.pkgsrc"))
                return rows({"pkgsrc", "editable", "define_invok", "accesssource", "use_collation", "schema", "package"},
                            {{"/* retained header */\n" + spec(), true, true, QVariant{}, false, "APP", "API"}});
            return rows({"pkgname", "schema", "package"}, {{"API", "APP", "API"}});
        };
        auto folder = node();
        folder.kind = "packages";
        const auto list = loadPackageCatalog(db, p, folder, cancellation());
        QCOMPARE(list.nodes.size(), 1);
        QCOMPARE(list.nodes[0].object, QString("API"));
        QCOMPARE(loadPackageCatalog(db, p, list.nodes[0], cancellation()).nodes.size(),
                 2);
        const auto definition =
            readPackageDefinition(db, p, node("packageBody"), cancellation());
        QVERIFY(definition.sql.startsWith("-- retained body comment\nCREATE"));
        const auto result =
            applyPackageChanges(db, p, definition, definition.node,
                                definition.sql, false, cancellation());
        QVERIFY2(result.applied, qPrintable(result.error));
        QVERIFY(result.warning.isEmpty());
        QVERIFY(std::none_of(
            db.queries.cbegin(), db.queries.cend(),
            [](const auto &s) { return s.contains("all_errors"); }));
        QCOMPARE(
            packageCompileSql(p, node("packageBody")),
            QString(
                "ALTER PACKAGE U&\"APP\".U&\"API\" COMPILE BODY REUSE SETTINGS"));
        QCOMPARE(packageDropSql(p, node("packageBody")),
                 QString("DROP PACKAGE BODY U&\"APP\".U&\"API\""));
        const auto script = packageScript(db, p, node(), cancellation());
        QCOMPARE(scriptDialect(p.driver), sql::Dialect::PostgreSQL);
        const auto spans =
            sql::splitStatements(script.toStdString(), scriptDialect(p.driver));
        QCOMPARE(spans.size(), size_t(2));
        QVERIFY(spans[0].compound && spans[1].compound);
    }
    void yashanReadsWholeClobWithoutOracleLineOrErrorsViews() {
        const auto p = profile(DatabaseKind::YashanDb);
        Fixture db;
        db.reader = [](const QString &query) {
            if (query.contains("all_errors") || query.contains("ORDER BY line"))
                throw std::runtime_error(
                    "Yashan does not expose Oracle line/error catalogs");
            if (query.contains("all_source"))
                return rows({"TEXT"}, {{body().mid(7)}});
            return rows({"OBJECT_NAME", "STATUS"}, {{"API", "VALID"}});
        };
        const auto n = node("packageBody");
        const auto definition = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(definition.sql.startsWith("CREATE OR REPLACE PACKAGE BODY"));
        const auto saved = applyPackageChanges(
            db, p, definition, n, definition.sql, false, cancellation());
        QVERIFY2(saved.applied, qPrintable(saved.error));
        QVERIFY(saved.refreshError.isEmpty());
        QVERIFY(saved.warning.isEmpty());
        const auto details = readCatalogObjectDetails(db, p, n, cancellation());
        QVERIFY(details.error.isEmpty());
        QVERIFY(details.warning.isEmpty());
        QVERIFY(details.sql.contains("PACKAGE BODY"));
        db.reader = [](const QString &) {
            return rows({"TEXT"}, {{body().mid(7)}, {body().mid(7)}});
        };
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, n, cancellation()),
            std::runtime_error);
    }
    void yashanListsOnlyPublicDeclarationsAndKeepsParameterOrder() {
        const QString specification = "PACKAGE API AS\n"
            "  TYPE entry IS RECORD(id INT, label VARCHAR(32));\n"
            "  PROCEDURE find(p_key IN VARCHAR DEFAULT 'a,b', p_out OUT NUMBER);\n"
            "  FUNCTION \"display Price\"(val NUMBER) RETURN NUMBER DETERMINISTIC;\n"
            "  PROCEDURE find(p_key IN NUMBER);\n"
            "END;";
        Fixture db;
        db.reader = [&](const QString& query) {
            if (query.contains("all_source")) {
                if (query.contains("PACKAGE BODY"))
                    return rows({"TEXT"}, {{body().mid(7)}});
                return rows({"TEXT"}, {{specification}});
            }
            return rows({"OBJECT_NAME","STATUS"}, {{"API","VALID"}});
        };
        const auto p = profile(DatabaseKind::YashanDb);
        const auto catalog = loadPackageMembers(db,p,node(),cancellation());
        QVERIFY2(catalog.error.isEmpty(),qPrintable(catalog.error));
        QCOMPARE(catalog.nodes.size(),3);
        QCOMPARE(catalog.nodes[0].name,QString("FIND"));
        QCOMPARE(catalog.nodes[1].name,QString("display Price"));
        QVERIFY(catalog.nodes[0].key != catalog.nodes[2].key);
        const auto procedure = readPackageMember(db,p,catalog.nodes[0],cancellation());
        QCOMPARE(procedure.parameters.size(),2);
        QVERIFY(procedure.parameters[0].tableProperties.value("defaulted").toBool());
        QCOMPARE(procedure.parameters[1].detail,QString("OUT NUMBER"));
        const auto function = readPackageMember(db,p,catalog.nodes[1],cancellation());
        QCOMPARE(function.parameters[0].detail,QString("RETURN NUMBER"));
    }
    void transwarpCatalogKeepsCompleteSourcesAndNativeDropSyntax() {
        for (const auto kind : {DatabaseKind::Inceptor, DatabaseKind::ArgoDb}) {
            const auto p = profile(kind);
            auto n = node("packageSpec");
            n.schema = "app";
            n.object = n.name = "api";
            Fixture db;
            QString owner = "owned_authorization",
                    head =
                        "CREATE PACKAGE api AS PROCEDURE run(p IN INT); END;";
            const QString implementation =
                "CREATE PACKAGE BODY api AS PROCEDURE run(p IN INT) AS BEGIN "
                "NULL; END; END;";
            bool present = true;
            db.reader = [&](const QString &query) {
                if (query.contains("FROM system.databases_v"))
                    return rows({"database_name"}, {{"app"}, {"another"}});
                if (query.startsWith("SELECT package_name FROM"))
                    return query.contains("package_body IS NOT NULL") &&
                                   !present
                               ? QueryResult{}
                               : rows({"package_name"}, {{"api"}});
                if (!query.contains("system.packages_v") ||
                    !query.contains("LOWER(database_name)=LOWER('app')"))
                    throw std::runtime_error(
                        "Wrong Transwarp package namespace");
                return rows(
                    {"full_text", "package_body", "owner_name", "owner_type",
                     "create_time"},
                    {{head, present ? QVariant(implementation) : QVariant{},
                      owner, "user", "2026-12-04"}});
            };
            db.writer = [&](const QString &query) {
                if (query.startsWith("CREATE") &&
                    !query.contains("PACKAGE BODY")) {
                    head = query;
                    present = false;
                }
                return QueryResult{};
            };
            auto connection = n;
            connection.kind = "connection";
            const auto databases =
                loadCatalog(db, p, connection, cancellation());
            QStringList schemas;
            for (const auto& child : databases.nodes)
                if (child.kind=="schema") schemas << child.schema;
            QCOMPARE(schemas.size(), 2);
            QCOMPARE(schemas.front(), QString("app"));
            auto root = n;
            root.kind = "package";
            QCOMPARE(
                loadPackageCatalog(db, p, root, cancellation()).nodes.size(),
                2);
            const auto original =
                readPackageDefinition(db, p, n, cancellation());
            const auto script = packageScript(db, p, root, cancellation());
            QVERIFY(script.contains("!set plsqlUseSlash true"));
            QVERIFY(script.contains("USE `app`;"));
            const auto spans =
                sql::splitStatements(script.toStdString(), scriptDialect(kind));
            QCOMPARE(spans.size(), size_t(5));
            QCOMPARE(std::count_if(spans.cbegin(), spans.cend(),
                                   [](const auto &s) { return s.compound; }),
                     2);
            for (const auto &span : spans)
                QVERIFY(
                    !QString::fromStdString(
                         std::string(sql::statementSource(
                             script.toStdString(), span, scriptDialect(kind))))
                         .contains("!set"));
            QCOMPARE(packageDropSql(p, n),
                     QString("DROP PLSQL PACKAGE `app`.`api`"));
            QVERIFY(supportsPackageCompile(kind));
            if (usesTranswarpWarehouse(kind))
                QVERIFY(packageCompileSql(p,n).startsWith("--"));
            QVERIFY(!supportsPackageBodyDrop(kind));
            auto bodyNode = n;
            bodyNode.kind = "packageBody";
            QVERIFY_EXCEPTION_THROWN(packageDropSql(p, bodyNode),
                                     std::runtime_error);
            const auto saved = applyPackageChanges(
                db, p, original, n, original.sql, false, cancellation());
            QVERIFY2(saved.applied, qPrintable(saved.error));
            QCOMPARE(saved.dependentDrafts.size(), 1);
            QVERIFY(db.definitions.contains("USE `app`"));
            QVERIFY(db.definitions.contains("SET plsql.use.slash=true"));
            QVERIFY(db.actions.isEmpty());
            const auto current = saved.definition;
            owner = "changed_owner";
            const auto count = db.definitions.size();
            const auto stale = applyPackageChanges(
                db, p, current, n, current.sql, false, cancellation());
            QVERIFY(!stale.applied && stale.error.contains("其他会话"));
            QCOMPARE(db.definitions.size(),
                     count + 2); // Private session setup is allowed before the
                                 // fresh baseline check.
            const auto details =
                readCatalogObjectDetails(db, p, n, cancellation());
            QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
            head = "N/A";
            QVERIFY_EXCEPTION_THROWN(
                readPackageDefinition(db, p, n, cancellation()),
                std::runtime_error);
        }
        const std::string script =
            "!SET plsqlUseSlash true\nBEGIN\n SELECT 12 / 3;\n SELECT '!set "
            "plsqlUseSlash false';\nEND;\n/\n!set plsqlUseSlash false\nSELECT "
            "4;";
        const auto blocks = sql::splitStatements(script, sql::Dialect::MySQL);
        QCOMPARE(blocks.size(), size_t(2));
        QVERIFY(blocks[0].compound);
        QVERIFY(!blocks[1].compound);
        QVERIFY_EXCEPTION_THROWN(
            sql::splitStatements("SELECT 1\n!set plsqlUseSlash true\n",
                                 sql::Dialect::MySQL),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            sql::splitStatements("!set plsqlUseSlash true\nBEGIN NULL; "
                                 "END;\n/\n!set plsqlUseSlash false\nCREATE "
                                 "PROCEDURE ordinary() BEGIN SELECT 1; END;",
                                 sql::Dialect::MySQL),
            std::runtime_error);
    }
    void oracleCompatibleCloudPackagesPreserveLinesAndOwnerScope() {
        for (const auto k :
             {DatabaseKind::PolarDbPostgres, DatabaseKind::GoldenDb}) {
            const auto p = profile(k);
            auto n = node("packageBody");
            Fixture db;
            bool implementation = true, gap = false;
            QString owner = "DIFFERENT_AUTHORIZATION_OWNER";
            QString head = spec();
            const auto implementationSql =
                QString("CREATE PACKAGE BODY \"APP\".\"API\" AS\nFUNCTION "
                        "text_value RETURN VARCHAR(40) AS BEGIN RETURN "
                        "'跨行\n中文'; END;\nBEGIN NULL; END;");
            db.reader = [&](const QString &query) {
                if (query.contains("all_objects") ||
                    query.contains("all_errors"))
                    throw std::runtime_error(
                        "Use only documented source view columns");
                if (query.contains("WHERE 1=0"))
                    return QueryResult{};
                if (query.startsWith("SELECT DISTINCT name"))
                    return query.contains("PACKAGE BODY") && !implementation
                               ? QueryResult{}
                               : rows({"NAME"}, {{"API"}});
                const auto predicate = k == DatabaseKind::PolarDbPostgres
                                           ? QString("schema_name=E'APP'")
                                           : QString("owner='APP'");
                if (!query.contains(predicate))
                    throw std::runtime_error("Wrong namespace predicate");
                const bool body = query.contains("PACKAGE BODY");
                if (body && !implementation)
                    return QueryResult{};
                const auto lines =
                    (body ? implementationSql : head).split('\n');
                QueryResult out;
                out.columns = {"LINE", "TEXT", "OWNER"};
                for (int i = 0; i < lines.size(); ++i)
                    out.rows << QVector<QVariant>{i + 1 + (gap ? 1 : 0),
                                                  lines[i], owner};
                return out;
            };
            db.writer = [&](const QString &query) {
                if (!query.contains("PACKAGE BODY")) {
                    head = query;
                    implementation = false;
                }
                return QueryResult{};
            };
            const auto baseline =
                readPackageDefinition(db, p, n, cancellation());
            QVERIFY(baseline.sql.contains("'跨行\n中文'"));
            QVERIFY(baseline.sql.contains("BEGIN NULL; END;"));
            QCOMPARE(baseline.creationContext["packageSourceOwner"].toString(),
                     owner);
            auto root = n;
            root.kind = "package";
            QCOMPARE(
                loadPackageCatalog(db, p, root, cancellation()).nodes.size(),
                2);
            auto folder = root;
            folder.kind = "packages";
            QCOMPARE(
                loadPackageCatalog(db, p, folder, cancellation()).nodes.size(),
                1);
            const auto script = packageScript(db, p, root, cancellation());
            const auto spans =
                sql::splitStatements(script.toStdString(), scriptDialect(k));
            QCOMPARE(spans.size(), size_t(2));
            QVERIFY(spans[0].compound && spans[1].compound);
            if (k == DatabaseKind::GoldenDb)
                QVERIFY(script.contains("DELIMITER"));
            QVERIFY(script.contains("跨行\n中文"));
            const auto details =
                readCatalogObjectDetails(db, p, n, cancellation());
            QVERIFY2(details.error.isEmpty(), qPrintable(details.error));
            QVERIFY(details.warning.isEmpty());
            owner = "REPLACED_AUTHORIZATION_OWNER";
            const auto stale = applyPackageChanges(
                db, p, baseline, n, baseline.sql, false, cancellation());
            QVERIFY(!stale.applied && stale.error.contains("其他会话"));
            QVERIFY(db.definitions.isEmpty());
            owner = "DIFFERENT_AUTHORIZATION_OWNER";
            auto headerNode = n;
            headerNode.kind = "packageSpec";
            const auto originalHead =
                readPackageDefinition(db, p, headerNode, cancellation());
            const auto saved =
                applyPackageChanges(db, p, originalHead, headerNode,
                                    originalHead.sql, false, cancellation());
            QVERIFY2(saved.applied, qPrintable(saved.error));
            QCOMPARE(saved.dependentDrafts.size(), 1);
            QVERIFY(saved.dependentDrafts[0].sql.contains("跨行\n中文"));
            QVERIFY(!saved.dependentDrafts[0].exists);
            if (k == DatabaseKind::PolarDbPostgres)
                QVERIFY(db.actions.contains(TransactionAction::Commit));
            gap = true;
            implementation = true;
            QVERIFY_EXCEPTION_THROWN(
                readPackageDefinition(db, p, n, cancellation()),
                std::runtime_error);
            QVERIFY(supportsPackageCompile(k));
        }
        Fixture plainPostgres;
        plainPostgres.reader = [](const QString &query) {
            return query.contains("to_regclass") ? rows({"available"}, {{0}})
                                                 : QueryResult{};
        };
        auto schema = node("schema");
        const auto plain =
            loadCatalog(plainPostgres, profile(DatabaseKind::PolarDbPostgres),
                        schema, cancellation());
        QVERIFY(
            std::none_of(plain.nodes.cbegin(), plain.nodes.cend(),
                         [](const auto &n) { return n.kind == "packages"; }));
        auto p = profile(DatabaseKind::GoldenDb);
        auto namespaceNode = node("packageSpec");
        namespaceNode.schema.clear();
        namespaceNode.database = "TENANT_SCHEMA";
        QVERIFY(packageDefinitionSql(p, namespaceNode)
                    .contains("owner='TENANT_SCHEMA'"));
        QVERIFY(packageTemplate(p, namespaceNode)
                    .contains("\"TENANT_SCHEMA\".\"API\""));
        Fixture unavailable;
        unavailable.reader = [](const QString &) {
            QueryResult r;
            r.error = "Oracle compatibility source view unavailable";
            return r;
        };
        const auto denied = applyPackageChanges(
            unavailable, p, {}, namespaceNode,
            packageTemplate(p, namespaceNode), false, cancellation());
        QVERIFY(!denied.applied && !denied.partial);
        QVERIFY(unavailable.definitions.isEmpty());
    }
    void db2UsesCompleteClobAndRecordedCompilationContext() {
        const auto p = profile(DatabaseKind::Db2);
        const auto n = node("packageBody");
        Fixture db;
        int moduleId = 17;
        bool mixed = false, duplicate = false;
        db.reader = [&](const QString &query) {
            if (query.contains("all_errors", Qt::CaseInsensitive) ||
                query.contains("ORDER BY line") ||
                query.contains("subobject_name"))
                throw std::runtime_error("Db2 compatibility catalogs have no "
                                         "Oracle lines/subobjects/errors");
            if (query.contains("SYSIBMADM.ALL_SOURCE")) {
                if (!query.contains("\"SCHEMA\"='APP'"))
                    throw std::runtime_error(
                        "Use Schema instead of authorization owner");
                auto result = rows({"TEXT"}, {{body()}});
                if (duplicate)
                    result.rows << result.rows[0];
                return result;
            }
            if (query.contains("SYSCAT.MODULES"))
                return rows({"MODULEID", "OWNER", "OWNERTYPE", "CREATE_TIME",
                             "MODULETYPE"},
                            {{moduleId, "DBOWNER", "U", "2026-12-04", "P"}});
            if (query.contains("SYSCAT.ROUTINES")) {
                auto result =
                    rows({"QUALIFIER", "FUNC_PATH", "DIALECT"},
                         {{"COMPILE_SCHEMA", "\"SYSIBM\",\"COMPILE_SCHEMA\"",
                           "PL/SQL"}});
                if (mixed)
                    result.rows << QVector<QVariant>{
                        "OTHER", "\"SYSIBM\",\"OTHER\"", "PL/SQL"};
                return result;
            }
            return rows({"OBJECT_NAME", "STATUS"}, {{"API", "VALID"}});
        };
        const auto original = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(original.sql.contains("PACKAGE BODY"));
        QCOMPARE(original.creationContext["db2Qualifier"].toString(),
                 QString("COMPILE_SCHEMA"));
        const auto saved = applyPackageChanges(db, p, original, n, original.sql,
                                               false, cancellation());
        QVERIFY2(saved.applied, qPrintable(saved.error));
        QVERIFY(saved.refreshError.isEmpty());
        QCOMPARE(db.actions,
                 QVector<TransactionAction>(
                     {TransactionAction::Begin, TransactionAction::Commit}));
        QVERIFY(
            db.definitions.contains("SET CURRENT SCHEMA = 'COMPILE_SCHEMA'"));
        QVERIFY(db.definitions.contains(
            "SET CURRENT PATH = \"SYSIBM\",\"COMPILE_SCHEMA\""));
        const auto details = readCatalogObjectDetails(db, p, n, cancellation());
        QVERIFY2(details.warning.isEmpty(), qPrintable(details.warning));
        QVERIFY(details.error.isEmpty());
        const auto script = packageScript(db, p, n, cancellation());
        QVERIFY(script.contains("SET CURRENT SCHEMA = 'COMPILE_SCHEMA';"));
        QVERIFY(script.contains(
            "SET CURRENT PATH = \"SYSIBM\",\"COMPILE_SCHEMA\";"));
        ++moduleId;
        db.definitions.clear();
        const auto stale = applyPackageChanges(db, p, original, n, original.sql,
                                               false, cancellation());
        QVERIFY(!stale.applied && stale.rolledBack);
        QVERIFY(stale.error.contains("其他会话"));
        QVERIFY(db.definitions.isEmpty());
        mixed = true;
        const auto readOnly = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(readOnly.creationContext["readOnlyDefinition"].toBool());
        const auto refused = applyPackageChanges(
            db, p, readOnly, n, readOnly.sql, false, cancellation());
        QVERIFY(!refused.applied);
        duplicate = true;
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, n, cancellation()),
            std::runtime_error);
        QVERIFY(supportsPackageCompile(p.driver));
        QCOMPARE(packageCompileSql(p,n),
                 QString("CALL SYSPROC.ADMIN_REVALIDATE_DB_OBJECTS('MODULE', 'APP', 'API')"));
        QVERIFY(catalogObjectChangeSql(p,n,CatalogObjectChange::Compile).contains("重新编译 Db2 包体"));
    }
    void oscarCatalogPreservesLineBreaksAndPublicRoutineSecurity() {
        const auto p = profile(DatabaseKind::Oscar);
        Fixture db;
        bool definer = false, unknown = false, gap = false;
        int oid = 17;
        db.reader = [&](const QString &query) {
            if (query.contains("all_errors"))
                throw std::runtime_error("Oscar does not expose ALL_ERRORS");
            if (query.startsWith("SELECT DISTINCT c.oid"))
                return rows(
                    {"oid", "relowner", "prosecdef"},
                    {{oid, 1, unknown ? QVariant{} : QVariant(definer)}});
            if (query.startsWith("SELECT DISTINCT name"))
                return rows({"NAME"}, {{"API"}});
            if (query.startsWith("SELECT line,text"))
                return query.contains("type='PACKAGEBODY'")
                           ? rows(
                                 {"LINE", "TEXT"},
                                 {{1, "-- retained comment\n"},
                                  {gap ? 3 : 2, "PROCEDURE run(p IN NUMBER) AS "
                                                "BEGIN NULL; END;\n"},
                                  {3, "END;"}})
                           : rows({"LINE", "TEXT"},
                                  {{1, "PROCEDURE run(p IN NUMBER);\n"},
                                   {2, "END;"}});
            return rows({"OBJECT_NAME", "STATUS"}, {{"API", "VALID"}});
        };
        const auto head =
            readPackageDefinition(db, p, node("packageSpec"), cancellation());
        QVERIFY(head.sql.contains("AUTHID CURRENT_USER AS"));
        definer = true;
        QVERIFY(
            readPackageDefinition(db, p, node("packageSpec"), cancellation())
                .sql.contains("AUTHID DEFINER AS"));
        const auto b = node("packageBody");
        const auto body = readPackageDefinition(db, p, b, cancellation());
        QVERIFY(body.sql.contains("-- retained comment\nPROCEDURE"));
        QVERIFY(!body.sql.contains("AUTHID"));
        const auto saved = applyPackageChanges(db, p, body, b, body.sql, false,
                                               cancellation());
        QVERIFY2(saved.applied, qPrintable(saved.error));
        QVERIFY(saved.warning.isEmpty());
        QVERIFY(db.definitions.last().endsWith("COMPILE BODY"));
        QVERIFY(!packageCompileSql(p, b).contains("REUSE"));
        auto root = node();
        root.detail = "VALID";
        const auto parts = loadPackageCatalog(db, p, root, cancellation());
        QCOMPARE(parts.nodes.size(), 2);
        QVERIFY(parts.nodes[1].detail.isEmpty());
        QVERIFY(db.queries.last().contains("type='PACKAGEBODY'"));
        db.definitions.clear();
        oid = 18;
        const auto conflict = applyPackageChanges(db, p, body, b, body.sql,
                                                  false, cancellation());
        QVERIFY(!conflict.applied);
        QVERIFY(conflict.error.contains("其他会话"));
        QVERIFY(db.definitions.isEmpty());
        unknown = true;
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, node("packageSpec"), cancellation()),
            std::runtime_error);
        gap = true;
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, b, cancellation()),
            std::runtime_error);
    }
    void packageExpansionReadsBodyPresenceWithoutCopyingSource() {
        for (const auto kind : {DatabaseKind::OpenGauss, DatabaseKind::GaussDb,
                                DatabaseKind::Kingbase, DatabaseKind::UxDb,
                                DatabaseKind::Vastbase, DatabaseKind::GBase8c,
                                DatabaseKind::XuguDb}) {
            Fixture db;
            auto root = node();
            root.detail = "head status";
            bool exists = true;
            db.reader = [&](const QString &query) {
                if (!query.startsWith("SELECT CASE WHEN"))
                    throw std::runtime_error(
                        "Expansion must only read body presence");
                return rows({"quesail_body_exists"}, {{exists ? 1 : 0}});
            };
            const auto parts =
                loadPackageCatalog(db, profile(kind), root, cancellation());
            QCOMPARE(parts.nodes.size(), 2);
            QVERIFY(parts.nodes[1].detail.isEmpty());
            const auto query = db.queries.last();
            QVERIFY(!query.contains("SELECT p.*"));
            QVERIFY(!query.contains("pg_vastbase_source"));
            exists = false;
            QCOMPARE(loadPackageCatalog(db, profile(kind), root, cancellation())
                         .nodes.size(),
                     1);
        }
        for (const auto kind :
             {DatabaseKind::Db2, DatabaseKind::PolarDbPostgres,
              DatabaseKind::GoldenDb}) {
            Fixture sourceCatalog;
            bool exists = true;
            sourceCatalog.reader = [&](const QString &query) {
                if (!query.startsWith("SELECT DISTINCT name") ||
                    query.contains("text", Qt::CaseInsensitive))
                    throw std::runtime_error("Presence lookup must never copy "
                                             "multi-line/CLOB package sources");
                return exists ? rows({"NAME"}, {{"API"}}) : QueryResult{};
            };
            QCOMPARE(loadPackageCatalog(sourceCatalog, profile(kind), node(),
                                        cancellation())
                         .nodes.size(),
                     2);
            exists = false;
            QCOMPARE(loadPackageCatalog(sourceCatalog, profile(kind), node(),
                                        cancellation())
                         .nodes.size(),
                     1);
        }
        Fixture db;
        db.reader = [](const QString &query) {
            if (!query.contains("RDB$PACKAGE_BODY_SOURCE IS NOT NULL"))
                throw std::runtime_error(
                    "Body presence must be checked on the server");
            return rows({"RDB$VALID_BODY_FLAG"}, {{0}});
        };
        auto root = node();
        root.schema.clear();
        const auto parts = loadPackageCatalog(
            db, profile(DatabaseKind::Firebird), root, cancellation());
        QCOMPARE(parts.nodes.size(), 2);
        QCOMPARE(parts.nodes[1].detail, QString("INVALID"));
    }
    void firebirdWholePackageCompileIsTransactional() {
        const auto p=profile(DatabaseKind::Firebird);
        auto root=node();
        root.schema.clear();
        Fixture db;
        bool valid=true;
        db.reader=[&](const QString& sql) {
            if (sql.contains("RDB$RELATION_FIELDS")) return QueryResult{};
            if (sql.startsWith("SELECT RDB$VALID_BODY_FLAG"))
                return rows({"RDB$VALID_BODY_FLAG"},{{valid?1:0}});
            if (sql.contains("RDB$PACKAGE_HEADER_SOURCE"))
                return rows({"RDB$PACKAGE_HEADER_SOURCE","RDB$PACKAGE_BODY_SOURCE","RDB$VALID_BODY_FLAG"},
                    {{"BEGIN PROCEDURE RUN; END","BEGIN PROCEDURE RUN AS BEGIN END END",1}});
            throw std::runtime_error("Unexpected Firebird package catalog query");
        };
        recompileFirebirdPackage(db,p,root,cancellation());
        QCOMPARE(db.actions,(QVector<TransactionAction>{TransactionAction::Begin,TransactionAction::Commit}));
        QCOMPARE(db.definitions.size(),2);
        QVERIFY(db.definitions.at(0).startsWith("ALTER PACKAGE"));
        QVERIFY(db.definitions.at(1).startsWith("RECREATE PACKAGE BODY"));
        auto header=root;
        header.kind="packageSpec";
        db.actions.clear();
        db.definitions.clear();
        recompileFirebirdPackage(db,p,header,cancellation());
        QCOMPARE(db.actions,(QVector<TransactionAction>{TransactionAction::Begin,TransactionAction::Commit}));
        QCOMPARE(db.definitions.size(),2);
        QVERIFY(db.definitions.at(0).startsWith("ALTER PACKAGE"));
        QVERIFY(db.definitions.at(1).startsWith("RECREATE PACKAGE BODY"));
        db.actions.clear();
        valid=false;
        QVERIFY_EXCEPTION_THROWN(recompileFirebirdPackage(db,p,root,cancellation()),std::runtime_error);
        QCOMPARE(db.actions,(QVector<TransactionAction>{TransactionAction::Begin,TransactionAction::Rollback}));
    }

    void scriptTerminatorsSurviveTrailingComments() {
        for (const auto kind : {DatabaseKind::Oracle, DatabaseKind::MariaDB,
                                DatabaseKind::Firebird, DatabaseKind::HighGo}) {
            const auto p = profile(kind);
            Fixture db;
            const auto text =
                kind == DatabaseKind::Firebird
                    ? QString(
                          "BEGIN PROCEDURE run; END; -- trailing annotation")
                    : QString("CREATE PACKAGE \"APP\".\"API\" AS PROCEDURE "
                              "run; END -- trailing annotation");
            db.reader = [kind, text](const QString &query) {
                if (kind == DatabaseKind::HighGo && query.startsWith("SELECT pg_catalog.to_regclass"))
                    return rows({"pg_catalog", "ora_catalog"}, {{true, false}});
                if (kind == DatabaseKind::Firebird)
                    return rows({"RDB$PACKAGE_HEADER_SOURCE",
                                 "RDB$PACKAGE_BODY_SOURCE",
                                 "RDB$VALID_BODY_FLAG"},
                                {{text, QVariant{}, 1}});
                if (kind == DatabaseKind::MariaDB)
                    return rows(
                        {"Create Package", "sql_mode", "collation_connection"},
                        {{QString(text).replace("\"APP\"", "\"app\""), "ORACLE",
                          "utf8mb4_bin"}});
                return rows({"TEXT"}, {{text}});
            };
            auto n = node("packageSpec");
            const auto script = packageScript(db, p, n, cancellation());
            const auto spans =
                sql::splitStatements(script.toStdString(), scriptDialect(kind));
            QCOMPARE(std::count_if(spans.cbegin(), spans.cend(),
                                   [](const auto &s) { return s.compound; }),
                     1);
            QVERIFY(script.contains("trailing annotation\n"));
            if (kind != DatabaseKind::Firebird)
                QVERIFY(script.contains("END; -- trailing annotation"));
            else
                QVERIFY(script.contains("END -- trailing annotation"));
            if (kind == DatabaseKind::MariaDB) {
                QVERIFY(script.contains("SET @quesail_package_collation = "
                                        "@@SESSION.collation_connection;"));
                QVERIFY(script.contains(
                    "SET SESSION "
                    "collation_connection=@quesail_package_collation"));
            }
        }
    }
    void gbase8sPublicPackageMembersUseStoredSignatures() {
        const auto p=profile(DatabaseKind::GBase8s);
        auto package=node("package");
        package.schema="app";
        package.object=package.name="api";
        Fixture db;
        db.reader=[](const QString& sql) {
            if (sql.contains("DBINFO")) return rows({"database"},{{"app"}});
            if (sql.startsWith("SELECT USER")) return rows({"user"},{{"app"}});
            if (sql.contains("p.type=2")) return rows({"seqno","data","procid"},
                {{1,"CREATE PACKAGE BODY api AS FUNCTION read_value(n IN INT) RETURN INT AS BEGIN RETURN n; END;"
                    " PROCEDURE hidden AS BEGIN NULL; END; END;",35}});
            return rows({"seqno","data","procid"},
                {{1,"CREATE PACKAGE api AS FUNCTION read_value(n IN INT) RETURN INT; END;",31}});
        };
        const auto catalog=loadPackageMembers(db,p,package,cancellation());
        QVERIFY2(catalog.error.isEmpty(),qPrintable(catalog.error));
        QCOMPARE(catalog.nodes.size(),1);
        const auto member=readPackageMember(db,p,catalog.nodes.first(),cancellation());
        QVERIFY(member.exists);
        QVERIFY(member.parameters.size()>=2);
        const auto command=sourceCallSql(p,member);
        QVERIFY(command.contains("SET ENVIRONMENT SQLMODE 'ORACLE'"));
        QVERIFY(command.contains("\"api\".read_value"));
        QVERIFY(supportsPackageCompile(p.driver));
    }
    void gbaseCatalogFragmentsPreserveUnicodeAndWhitespace() {
        const auto p = profile(DatabaseKind::GBase8s);
        auto n = node("packageBody");
        n.schema = "app";
        n.object = "api";
        const auto first =
            QString("CREATE PACKAGE BODY api AS FUNCTION text_value RETURN "
                    "VARCHAR(4000) AS BEGIN RETURN '程序包 ");
        const auto second = QString(" 跨片段中文'; END; END;");
        Fixture db;
        db.reader = [&](const QString &query) {
            if (query.contains("DBINFO"))
                return rows({"database"}, {{db.currentCatalog}});
            if (query.contains("sysprocbody"))
                return rows({"seqno", "data", "procid"},
                            {{1, first + QString(11, QChar(0)), 17},
                             {2, second + QString(5, QChar(0)), 17}});
            return rows({"procname"}, {{"api"}});
        };
        const auto d = readPackageDefinition(db, p, n, cancellation());
        QCOMPARE(d.sql, first + second);
        QVERIFY(!preparePackageSql(d.sql, p, n, true).isEmpty());
        QVERIFY(db.queries.join('\n').contains("p.type=2"));
        QVERIFY(packageCompileSql(p,n).contains("PACKAGE BODY"));
        QVERIFY(supportsPackageBodyDrop(p.driver));
        auto root = n;
        root.kind = "package";
        QCOMPARE(loadPackageCatalog(db, p, root, cancellation()).nodes.size(),
                 2);
        db.currentCatalog = "other_database";
        const auto count = db.queries.size();
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, n, cancellation()),
            std::runtime_error);
        QCOMPARE(db.queries.size(), count + 1);
        db.currentCatalog = "app";
        for (const auto invalid :
             {rows({"seqno", "data", "procid"}, {{2, first, 17}}),
              rows({"seqno", "data", "procid"},
                   {{1, first, 17}, {2, second, 18}}),
              rows({"seqno", "data", "procid"},
                   {{1, first + QChar(0) + "unexpected", 17}})}) {
            db.reader = [invalid](const QString &query) {
                return query.contains("DBINFO") ? rows({"database"}, {{"app"}})
                                                : invalid;
            };
            QVERIFY_EXCEPTION_THROWN(
                readPackageDefinition(db, p, n, cancellation()),
                std::runtime_error);
        }
    }
    void manualJdbcRoutineNamesKeepDistinctCacheIdentities() {
        Fixture db;
        db.metadataReader = [](JdbcMetadata kind) {
            if (kind == JdbcMetadata::Functions)
                return rows(
                    {"FUNCTION_SCHEM", "FUNCTION_NAME", "SPECIFIC_NAME"},
                    {{"app", "first", ""},
                     {"app", "second", ""},
                     {"app", "first", ""}});
            return QueryResult{};
        };
        auto p = profile(DatabaseKind::GBase8s);
        p.id = "owned-manual-jdbc-cache";
        const auto snapshot =
            collectMetadata(db, p, "app", cancellation(), true);
        QCOMPARE(snapshot.objects.size(), 2);
        QVERIFY(snapshot.objects[0].key != snapshot.objects[1].key);
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        MetadataStore cache(directory.filePath("metadata.sqlite"));
        cache.replace(snapshot);
        const auto restored = cache.load(snapshot.key);
        QVERIFY(restored);
        QCOMPARE(restored->objects.size(), 2);
    }
    void packageSearchWorksWithManualAndExtendedWireProfiles() {
        for (const auto kind :
             {DatabaseKind::GBase8s, DatabaseKind::HighGo,
              DatabaseKind::Vastbase, DatabaseKind::GBase8c,
              DatabaseKind::OpenTenBase, DatabaseKind::GoldenDb,
              DatabaseKind::Inceptor, DatabaseKind::ArgoDb,
              DatabaseKind::PolarDbPostgres, DatabaseKind::IvorySql}) {
            Fixture db;
            const auto source =
                QString("CREATE PACKAGE API AS -- 跨片段中文\nEND;");
            db.reader = [kind, source](const QString &query) {
                if (query.startsWith("SELECT pg_catalog.to_regclass"))
                    return rows({"pg_catalog", "ora_catalog"}, {{true, false}});
                if (query.contains("to_regclass('all_source')")) return rows({},{{true}});
                if (query.contains("ivorysql.compatible_mode"))
                    return rows({},{{"oracle","on","interchange","UTF8",true}});
                if (query.contains("b.data"))
                    return rows({"schema", "name", "kind", "text"},
                                {{"app", "API", "package",
                                  source.left(28) + QString(7, QChar(0))},
                                 {"app", "API", "package",
                                  source.mid(28) + QString(3, QChar(0))}});
                if (query.startsWith("SELECT TRIM(owner)") ||
                    query.startsWith("SELECT owner,object_name") ||
                    query.startsWith("SELECT DISTINCT owner,name") ||
                    query.startsWith("SELECT DISTINCT schema_name,name") ||
                    query.startsWith("SELECT database_name,package_name") ||
                    query.startsWith("SELECT n.nspname,p.pkgname,'package'"))
                    return rows(
                        {"schema", "name", "kind", "text", "comment", "parent"},
                        {{"app", "API", "package",
                          kind == DatabaseKind::HighGo ||
                                  kind == DatabaseKind::Vastbase ||
                                  kind == DatabaseKind::GBase8c ||
                                  kind == DatabaseKind::OpenTenBase ||
                                  kind == DatabaseKind::Inceptor ||
                                  kind == DatabaseKind::ArgoDb ||
                                  kind == DatabaseKind::IvorySql
                              ? source
                              : QString{},
                          "", ""}});
                if (query.contains("FROM all_source"))
                    return rows({"schema", "name", "kind", "text"},
                                {{"app", "API", "package", source}});
                return QueryResult{};
            };
            const auto snapshot = search_detail::collect(
                db, profile(kind), "app", cancellation(), false);
            const auto found = std::find_if(
                snapshot.objects.cbegin(), snapshot.objects.cend(),
                [](const auto &object) {
                    return object.kind == "package" && object.name == "API";
                });
            QVERIFY2(found != snapshot.objects.cend(),qPrintable(databaseKindName(kind)));
            QCOMPARE(found->definition, source);
            QCOMPARE(snapshot.driver, kind);
            if (kind == DatabaseKind::HighGo || kind == DatabaseKind::Vastbase || kind == DatabaseKind::GBase8c ||
                kind == DatabaseKind::OpenTenBase)
                QVERIFY(snapshot.tablesComplete);
            else if (kind != DatabaseKind::GBase8s &&
                kind != DatabaseKind::Inceptor &&
                kind != DatabaseKind::ArgoDb &&
                kind != DatabaseKind::PolarDbPostgres &&
                kind != DatabaseKind::IvorySql)
                QVERIFY(!snapshot.tablesComplete);
        }
    }
    void gbaseWritesRequireTheServerUserToOwnThePackage() {
        const auto p = profile(DatabaseKind::GBase8s);
        auto n = node("packageSpec");
        n.schema = "app";
        Fixture db;
        db.reader = [](const QString &query) {
            return query.contains("DBINFO")
                       ? rows({"database"}, {{"app"}})
                       : rows({"user"}, {{"another_owner                 "}});
        };
        auto result = applyPackageChanges(db, p, {}, n, packageTemplate(p, n),
                                          false, cancellation());
        QVERIFY(!result.applied);
        QVERIFY(result.error.contains("所属用户"));
        QVERIFY(db.definitions.isEmpty());
        db.reader = [](const QString &query) {
            return query.contains("DBINFO")
                       ? rows({"database"}, {{"app"}})
                       : rows({"user"}, {{"app                             "}});
        };
        verifyPackageWriteScope(db, p, n, cancellation());
        QCOMPARE(packageDropSql(p, n), QString("DROP PACKAGE \"API\""));
        QVERIFY(!packageTemplate(p, n).contains("\"app\"."));
    }
    void commentedCatalogSourcePreservesText() {
        Fixture db;
        const auto source =
            QString("-- package documentation\n/* public API */\n") +
            spec().mid(7);
        db.reader = [source](const QString &) {
            return rows({"TEXT"}, {{source}});
        };
        auto definition =
            readPackageDefinition(db, profile(), node(), cancellation());
        QCOMPARE(definition.sql,
                 QString("-- package documentation\n/* public API */\n"
                         "CREATE OR REPLACE ") +
                     spec().mid(7));
        QVERIFY(preparePackageSql(definition.sql, profile(), node(), true)
                    .contains("/* public API */\nCREATE OR REPLACE PACKAGE"));
        db.reader = [](const QString &) {
            return rows({"TEXT"}, {{"/* only documentation */"}});
        };
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, profile(), node(), cancellation()),
            std::runtime_error);
    }
    void boundedCatalogKeepsUsableNamesAndReportsTruncation() {
        Fixture db;
        db.reader = [](const QString &) {
            auto r = rows({"OBJECT_NAME", "STATUS"}, {{"API", "VALID"}});
            r.truncated = true;
            return r;
        };
        auto folder = node();
        folder.kind = "packages";
        const auto list =
            loadPackageCatalog(db, profile(), folder, cancellation());
        QVERIFY(list.truncated);
        QCOMPARE(list.nodes.size(), 1);
        QCOMPARE(list.nodes[0].object, QString("API"));
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, profile(), node(), cancellation()),
            std::runtime_error);
        db.reader = [](const QString &) {
            auto r = rows({"OBJECT_NAME", "STATUS"}, {{"API", "VALID"}});
            r.cellTruncated = true;
            return r;
        };
        QVERIFY_EXCEPTION_THROWN(
            loadPackageCatalog(db, profile(), folder, cancellation()),
            std::runtime_error);
    }
    void absentBodyAndPermissionErrors() {
        Fixture db;
        db.reader = [](const QString &) { return QueryResult{}; };
        QCOMPARE(loadPackageCatalog(db, profile(), node(), cancellation())
                     .nodes.size(),
                 1);
        db.reader = [](const QString &) {
            QueryResult r;
            r.error = "permission denied";
            return r;
        };
        QVERIFY_EXCEPTION_THROWN(
            loadPackageCatalog(db, profile(), node(), cancellation()),
            std::runtime_error);
        db.reader = [](const QString &) {
            auto r = rows({"TEXT"}, {{"PACKAGE API AS END;"}});
            r.cellTruncated = true;
            return r;
        };
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, profile(), node(), cancellation()),
            std::runtime_error);
    }
    void uxPackageSourcesUseNamespaceAndPreserveHeaderClauses() {
        auto p = profile(DatabaseKind::UxDb);
        auto n = node("packageSpec");
        n.schema = "REAL_SCHEMA";
        Fixture db;
        QString head = "AS PROCEDURE run(p INT); END API;";
        QString implementation =
            "AS PROCEDURE run(p INT) AS BEGIN NULL; END; BEGIN NULL; END API;";
        QString config, accessors;
        QStringList accessorEntries{"p OTHER RUN"};
        bool resolveComplex = true;
        bool securityDefiner = false;
        db.reader = [&](const QString &query) {
            if (query=="SELECT ux_catalog.current_database()") return rows({"db"},{{"app"}});
            if (query.startsWith("SELECT DISTINCT n.nspname"))
                return resolveComplex
                           ? rows({"schema", "name"},
                                  {{"Other Schema", "Trusted Package"}})
                           : QueryResult{};
            if (query.startsWith("SELECT 0 AS quesail_position")) {
                auto result = rows({"position", "entry"}, {{0, accessors}});
                for (int i = 0; i < accessorEntries.size(); ++i)
                    result.rows << QVector<QVariant>{i + 1, accessorEntries[i]};
                return result;
            }
            if (query.contains("ux_catalog.ux_class"))
                return rows({"oid"}, {{19}});
            if (query.startsWith("SELECT accessors"))
                return accessors.isEmpty() ? QueryResult{}
                                           : rows({"accessors"}, {{accessors}});
            return rows(
                {"oid", "pkgspecsrc", "pkgbodysrc", "pkgsecdef", "pkgconfig"},
                {{17, head, implementation, securityDefiner, config}});
        };
        auto definition = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(definition.sql.contains(
            "\"REAL_SCHEMA\".\"API\" AUTHID CURRENT_USER AS PROCEDURE"));
        QVERIFY(!definition.sql.contains("AS\nAS"));
        QVERIFY(definition.sql.endsWith("END \"API\";"));
        QVERIFY(!preparePackageSql(definition.sql, p, n, true).isEmpty());
        QVERIFY(db.queries.join('\n').contains("n.nspname=E'REAL_SCHEMA'"));
        auto b = n;
        b.kind = "packageBody";
        const auto bodyDefinition =
            readPackageDefinition(db, p, b, cancellation());
        QVERIFY(bodyDefinition.sql.contains("BEGIN NULL; END \"API\";"));
        QVERIFY(!preparePackageSql(bodyDefinition.sql, p, b, true).isEmpty());
        QVERIFY(supportsPackageCompile(p.driver));
        QVERIFY(packageCompileSql(p,b).startsWith("--"));
        Fixture operations;
        operations.reader=db.reader;
        validateStoredPgPackage(operations,p,b,cancellation());
        QCOMPARE(operations.actions.front(),TransactionAction::Begin);
        QCOMPARE(operations.actions.back(),TransactionAction::Rollback);
        QVERIFY(operations.definitions.last().contains("CREATE OR REPLACE PACKAGE BODY"));
        operations.boundReader=[&](const QString& sql,const QVector<QVariant>& bindings) {
            if (sql.contains("ux_catalog.to_regtype") && bindings==QVector<QVariant>{"INT"})
                return rows({"schema","type","array","kind"},{{"UX_CATALOG","INT4",false,"b"}});
            return QueryResult{};
        };
        const auto members=loadPackageMembers(operations,p,n,cancellation());
        QVERIFY2(members.error.isEmpty(),qPrintable(members.error));
        QCOMPARE(members.nodes.size(),1);
        const auto member=readPackageMember(operations,p,members.nodes.front(),cancellation());
        QCOMPARE(member.parameters.size(),1);
        QVERIFY(member.creationContext.contains("pgCallDriver"));
        QCOMPARE(member.parameters.front().tableProperties.value("pgArgTypeName").toString(),QString("INT4"));
        QVERIFY(supportsPackageBodyDrop(p.driver));
        head = "CREATE PACKAGE API ACCESSIBLE BY (PROCEDURE \"OTHER\".\"RUN\") "
               "AUTHID CURRENT_USER SET search_path='safe' AS PROCEDURE run(p "
               "INT); END API;";
        config = "{search_path=safe}";
        accessors = "{\"1 OTHER RUN\"}";
        securityDefiner = false;
        definition = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(definition.sql.contains(
            "ACCESSIBLE BY (PROCEDURE \"OTHER\".\"RUN\") AUTHID CURRENT_USER "
            "SET search_path='safe'"));
        QCOMPARE(definition.creationContext["packageAccessors"].toString(),
                 accessors);
        accessors = "{\"1 ANOTHER RUN\"}";
        const auto conflict = applyPackageChanges(
            db, p, definition, n, definition.sql + "\n-- local edit", false,
            cancellation());
        QVERIFY(conflict.error.contains("其他会话"));
        QVERIFY(db.definitions.isEmpty());
        QVERIFY(conflict.rolledBack);
        head = "AS PROCEDURE run(p INT); END;";
        securityDefiner = false;
        accessors.clear();
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, n, cancellation()),
            std::runtime_error);
        config.clear();
        accessors = "{\"p OTHER RUN\"}";
        auto reconstructed = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(reconstructed.sql.contains(
            "ACCESSIBLE BY (PROCEDURE \"OTHER\".\"RUN\") AUTHID CURRENT_USER"));
        accessorEntries = {"f OTHER F", "p OTHER P", "k OTHER K",
                           "r OTHER R", "t OTHER T", "1 OTHER LEGACY"};
        accessors = "{\"" + accessorEntries.join("\",\"") + "\"}";
        reconstructed = readPackageDefinition(db, p, n, cancellation());
        for (const auto &type :
             {"FUNCTION", "PROCEDURE", "PACKAGE", "TRIGGER", "TYPE"})
            QVERIFY(reconstructed.sql.contains(QString(type) + " \"OTHER\"."));
        accessorEntries = {"k Other Schema Trusted Package"};
        accessors = "{\"k Other Schema Trusted Package\"}";
        reconstructed = readPackageDefinition(db, p, n, cancellation());
        QVERIFY(reconstructed.sql.contains(
            "PACKAGE \"Other Schema\".\"Trusted Package\""));
        resolveComplex = false;
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, n, cancellation()),
            std::runtime_error);
        accessors = "{}";
        QVERIFY_EXCEPTION_THROWN(
            readPackageDefinition(db, p, n, cancellation()),
            std::runtime_error);
        accessors.clear();
        securityDefiner = true;
        QVERIFY(readPackageDefinition(db, p, n, cancellation())
                    .sql.contains("AUTHID DEFINER"));
    }
    void oracleWrappedDefinitionsKeepTheirOpaquePayload() {
        const auto text =
            QString("CREATE PACKAGE BODY \"APP\".\"API\" "
                    "wrapped\na000000\n369\nabcd\nb\n10 10\nYWJjZA==\n");
        const auto p = profile();
        const auto prepared =
            preparePackageSql(text + "\n/\n", p, node("packageBody"), true);
        QVERIFY(prepared.startsWith("CREATE OR REPLACE PACKAGE BODY"));
        QVERIFY(prepared.endsWith("YWJjZA=="));
        QVERIFY_EXCEPTION_THROWN(preparePackageSql(text + "DROP TABLE secret;",
                                                   p, node("packageBody"),
                                                   true),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(preparePackageSql(text + "SELECT 1 FROM dual",
                                                   p, node("packageBody"),
                                                   true),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql(QString(text).replace("YWJjZA==", "bad@encoding"),
                              p, node("packageBody"), true),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql(QString(text).replace("a000000", "unknown"), p,
                              node("packageBody"), true),
            std::runtime_error);
        Fixture db;
        db.reader = [text](const QString &) {
            return rows({"TEXT"}, {{text.mid(7)}});
        };
        const auto source =
            readPackageDefinition(db, p, node("packageBody"), cancellation());
        QVERIFY(source.creationContext["wrapped"].toBool());
        const auto script =
            packageScript(db, p, node("packageBody"), cancellation());
        QVERIFY(script.contains("YWJjZA==\n/"));
        QVERIFY(!script.contains("YWJjZA==;"));
    }
    void definitionValidation() {
        const auto p = profile();
        const auto n = node();
        QVERIFY(preparePackageSql(spec(), p, n, true)
                    .startsWith("CREATE OR REPLACE PACKAGE"));
        QVERIFY(preparePackageSql(body() + "\n/\n-- final comment", p,
                                  node("packageBody"), true)
                    .contains("END;"));
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql(spec() + " SELECT 1 FROM dual;", p, n, true),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql(spec() + " DROP TABLE demo;", p, n, true),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql(spec() + " CREATE PACKAGE API2 AS END;", p, n,
                              true),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql("CREATE PACKAGE API; DROP TABLE demo; AS END;", p,
                              n, true),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(preparePackageSql(body(), p, n, true),
                                 std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql(spec(), p, node("packageBody"), true),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql("CREATE PACKAGE OTHER AS END;", p, n, true),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql("CREATE PACKAGE API AS END WRONG;", p, n, true),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql("CREATE PACKAGE API AS", p, n, true),
            std::runtime_error);
        QVERIFY_EXCEPTION_THROWN(
            preparePackageSql("CREATE PACKAGE IF NOT EXISTS API AS END;", p, n,
                              true),
            std::runtime_error);
        const auto complicated =
            "CREATE PACKAGE BODY API AS PROCEDURE run IS BEGIN IF 1=1 THEN "
            "NULL; END IF; FOR i IN 1..2 LOOP NULL; END LOOP; CASE 1 WHEN 1 "
            "THEN NULL; END CASE; BEGIN NULL; END; END run; BEGIN NULL; END "
            "API;\n/";
        QVERIFY(!preparePackageSql(complicated, p, node("packageBody"), true)
                     .isEmpty());
        const auto comments = "CREATE PACKAGE BODY API AS PROCEDURE run AS x "
                              "VARCHAR2(100):='END; DROP TABLE x'; BEGIN NULL; "
                              "/* END; */ END; END API;";
        QVERIFY(!preparePackageSql(comments, p, node("packageBody"), false)
                     .isEmpty());
    }
    void targetRewriteAndQuoting() {
        auto n = node();
        n.object = "api.with\"quote";
        n.schema = "owner.with.dot";
        const auto rewritten = rewriteSourceTarget(spec(), profile(), n);
        QVERIFY(rewritten.contains("\"owner.with.dot\".\"api.with\"\"quote\""));
        QVERIFY(!preparePackageSql(rewritten, profile(), n, false).isEmpty());
        QCOMPARE(sourceDropSql(profile(), node("packageBody")),
                 QString("DROP PACKAGE BODY \"APP\".\"API\""));
        QCOMPARE(sourceDropSql(profile(), node("packageSpec")),
                 QString("DROP PACKAGE \"APP\".\"API\""));
        QCOMPARE(
            catalogObjectChangeSql(profile(), node("packageBody"),
                                   CatalogObjectChange::Compile),
            QString(
                "ALTER PACKAGE \"APP\".\"API\" COMPILE BODY REUSE SETTINGS"));
        QCOMPARE(catalogObjectChangeSql(profile(), node("packageSpec"),
                                        CatalogObjectChange::Compile),
                 QString("ALTER PACKAGE \"APP\".\"API\" COMPILE SPECIFICATION "
                         "REUSE SETTINGS"));
        QCOMPARE(catalogObjectChangeSql(profile(DatabaseKind::Dameng),
                                        node("packageBody"),
                                        CatalogObjectChange::Compile),
                 QString("ALTER PACKAGE \"APP\".\"API\" COMPILE"));
    }
    void optimisticConcurrencyAndWritableGuards() {
        Fixture db;
        db.reader = [](const QString &) {
            return rows({"TEXT"}, {{"PACKAGE API AS PROCEDURE changed; END;"}});
        };
        SourceDefinition before;
        before.node = node();
        before.sql = "CREATE OR REPLACE PACKAGE API AS END;";
        before.exists = true;
        auto r = applyPackageChanges(db, profile(), before, node(), spec(),
                                     false, cancellation());
        QVERIFY(r.error.contains("其他会话"));
        QVERIFY(db.definitions.isEmpty());
        QVERIFY(!r.applied);
        auto p = profile();
        p.readOnly = true;
        r = applyPackageChanges(db, p, before, node(), spec(), false,
                                cancellation());
        QVERIFY(!r.error.isEmpty());
        QVERIFY(db.definitions.isEmpty());
        p.readOnly = false;
        p.http.enabled = true;
        r = applyPackageChanges(db, p, before, node(), spec(), false,
                                cancellation());
        QVERIFY(!r.error.isEmpty());
        QVERIFY(db.definitions.isEmpty());
        auto cancel = cancellation();
        cancel->store(true);
        r = applyPackageChanges(db, profile(), before, node(), spec(), false,
                                cancel);
        QVERIFY(r.cancelled);
        QVERIFY(db.definitions.isEmpty());
    }
    void bodySavePreservesHeaderAndReportsCompilation() {
        Fixture db;
        const auto source = body().mid(7);
        db.reader = [source](const QString &s) {
            return s.contains("all_errors") ? rows({"LINE", "POSITION", "TEXT"},
                                                   {{7, 9, "PLS fixture"}})
                                            : rows({"TEXT"}, {{source}});
        };
        SourceDefinition before;
        before.node = node("packageBody");
        before.sql = "CREATE OR REPLACE " + source;
        before.exists = true;
        const auto r = applyPackageChanges(db, profile(), before, before.node,
                                           body(), false, cancellation());
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QVERIFY(r.applied);
        QVERIFY(r.warning.contains("7:9 PLS fixture"));
        QCOMPARE(db.definitions.size(), 1);
        QVERIFY(db.definitions[0].startsWith("CREATE OR REPLACE PACKAGE BODY"));
        QVERIFY(!db.definitions.join('\n').contains("DROP"));
    }
    void firebirdDialectAndRollback() {
        auto p = profile(DatabaseKind::Firebird);
        auto n = node("packageBody");
        n.schema.clear();
        const auto sql = sourceTemplate(p, n);
        QVERIFY(sql.contains("AS\nBEGIN"));
        QVERIFY(preparePackageSql(sql, p, n, true)
                    .startsWith("RECREATE PACKAGE BODY"));
        auto headerNode = n;
        headerNode.kind = "packageSpec";
        QVERIFY(preparePackageSql(sourceTemplate(p, headerNode), p, headerNode,
                                  true)
                    .startsWith("ALTER PACKAGE"));
        Fixture db;
        db.writer = [](const QString &) {
            QueryResult r;
            r.error = "fixture compile failure";
            return r;
        };
        SourceDefinition before;
        before.node = n;
        const auto r =
            applyPackageChanges(db, p, before, n, sql, false, cancellation());
        QVERIFY(!r.error.isEmpty());
        QVERIFY(r.rolledBack);
        QVERIFY(!r.applied);
        QCOMPARE(db.actions,
                 QVector<TransactionAction>(
                     {TransactionAction::Begin, TransactionAction::Rollback}));
        db.reader = [](const QString &) {
            return rows({"RDB$PACKAGE_HEADER_SOURCE", "RDB$PACKAGE_BODY_SOURCE",
                         "RDB$VALID_BODY_FLAG"},
                        {{"AS BEGIN PROCEDURE run; END",
                          "AS BEGIN PROCEDURE run AS BEGIN END END", 1}});
        };
        QVERIFY(readPackageDefinition(db, p, n, cancellation())
                    .sql.startsWith("CREATE PACKAGE BODY \"API\"\nAS BEGIN"));
    }
    void cancellationAndUncertainCommitDoNotClaimSuccess() {
        const auto p = profile(DatabaseKind::Firebird);
        auto n = node("packageBody");
        n.schema.clear();
        SourceDefinition before;
        before.node = n;
        const auto source = sourceTemplate(p, n);
        Fixture db;
        auto cancel = cancellation();
        db.writer = [&](const QString &) {
            cancel->store(true);
            return QueryResult{};
        };
        bool rollbackWasCancelable = true;
        db.transactor = [&](TransactionAction action,
                            const Cancellation &token) {
            if (action == TransactionAction::Rollback)
                rollbackWasCancelable = token->load();
            return QueryResult{};
        };
        auto result =
            applyPackageChanges(db, p, before, n, source, false, cancel);
        QVERIFY(result.cancelled);
        QVERIFY(result.rolledBack);
        QVERIFY(!result.partial);
        QVERIFY(!result.applied);
        QVERIFY(!rollbackWasCancelable);
        QCOMPARE(db.actions,
                 QVector<TransactionAction>(
                     {TransactionAction::Begin, TransactionAction::Rollback}));

        // A lost commit acknowledgement cannot be disproved by a later
        // rollback.
        cancel = cancellation();
        db.writer = {};
        db.actions.clear();
        db.transactor = [](TransactionAction action, const Cancellation &) {
            QueryResult r;
            if (action == TransactionAction::Commit)
                r.error = "connection lost while acknowledging commit";
            return r;
        };
        result = applyPackageChanges(db, p, before, n, source, false, cancel);
        QVERIFY(result.partial);
        QVERIFY(!result.rolledBack);
        QVERIFY(!result.applied);
        QVERIFY(result.error.contains("acknowledging commit"));
        QCOMPARE(db.actions,
                 QVector<TransactionAction>({TransactionAction::Begin,
                                             TransactionAction::Commit,
                                             TransactionAction::Rollback}));

        // Oracle DDL may have committed before cancellation reaches the client.
        Fixture oracleDb;
        oracleDb.writer = [&](const QString &) {
            cancel->store(true);
            return QueryResult{};
        };
        before.node = node("packageBody");
        result = applyPackageChanges(oracleDb, profile(), before, before.node,
                                     body(), false, cancel);
        QVERIFY(result.cancelled);
        QVERIFY(result.partial);
        QVERIFY(!result.applied);
        QVERIFY(!result.rolledBack);
    }
    void mariaUsesRecordedModeAndFullShowCreate() {
        auto p = profile(DatabaseKind::MariaDB);
        auto n = node();
        n.object = "api";
        const auto sql = "CREATE DEFINER=`fixture`@`localhost` PACKAGE "
                         "`app`.`api` AS PROCEDURE run(p IN INT); END";
        Fixture db;
        db.reader = [sql](const QString &s) {
            if (s.startsWith("SHOW PACKAGE BODY STATUS"))
                return QueryResult{};
            return rows({"Package", "sql_mode", "Create Package"},
                        {{"api", "ORACLE,ANSI_QUOTES", sql}});
        };
        const auto before = readSourceDefinition(db, p, n, cancellation());
        QCOMPARE(before.sql, QString(sql));
        QCOMPARE(before.sqlMode, QString("ORACLE,ANSI_QUOTES"));
        const auto r =
            applyPackageChanges(db, p, before, n, sql, false, cancellation());
        QVERIFY2(r.error.isEmpty(), qPrintable(r.error));
        QVERIFY(r.applied);
        QCOMPARE(db.definitions.size(), 2);
        QVERIFY(db.definitions[0].startsWith("SET SESSION sql_mode="));
        QVERIFY(db.definitions[1].contains("OR REPLACE DEFINER="));
        QVERIFY(sql::isCompoundDefinition(db.definitions[1].toStdString(),
                                          sql::Dialect::MySQL));
        const auto psm = "CREATE PACKAGE BODY `app`.`api` PROCEDURE run(IN p "
                         "INT) BEGIN SELECT p; END; END";
        QVERIFY(!preparePackageSql(
                     psm, p,
                     [] {
                         auto n = node("packageBody");
                         n.object = "api";
                         return n;
                     }(),
                     true)
                     .isEmpty());
    }
    void mariaSqlPsmPackagePreservesModeAndExposesPublicParameters() {
        auto p = profile(DatabaseKind::MariaDB);
        auto specNode = node("packageSpec");
        const auto head = QString("CREATE PACKAGE `app`.`API` COMMENT 'AS in a string' "
                                  "FUNCTION total(IN n INT, INOUT sum_value DECIMAL(8,2)) RETURNS INT; END");
        const auto implementation = QString(
            "CREATE PACKAGE BODY `app`.`API` "
            "FUNCTION total(IN n INT, INOUT sum_value DECIMAL(8,2)) RETURNS INT "
            "BEGIN WHILE n > 0 DO SET sum_value = sum_value + IF(n > 1, 2, 1); "
            "SET n=n-1; END WHILE; RETURN n; END; END");
        Fixture db;
        db.version = "11.4.9-MariaDB";
        bool bodyCreated = false;
        db.reader = [&](const QString &s) {
            if (s == "SELECT @@sql_mode")
                return rows({"@@sql_mode"}, {{"STRICT_TRANS_TABLES,ORACLE"}});
            if (s.startsWith("SHOW PACKAGE BODY STATUS"))
                return bodyCreated ? rows({"Name"}, {{"API"}}) : QueryResult{};
            if (s.startsWith("SHOW CREATE PACKAGE BODY"))
                return rows({"Create Package Body", "sql_mode", "collation_connection"},
                            {{implementation, "STRICT_TRANS_TABLES", "utf8mb4_bin"}});
            if (s.startsWith("SHOW CREATE PACKAGE"))
                return rows({"Create Package", "sql_mode", "collation_connection"},
                            {{head, "STRICT_TRANS_TABLES", "utf8mb4_bin"}});
            return QueryResult{};
        };
        db.writer = [&](const QString &s) {
            bodyCreated |= s.startsWith("CREATE PACKAGE BODY");
            return QueryResult{};
        };

        const auto cancel = cancellation();
        SourceDefinition empty;
        auto result = applyPackageChanges(db, p, empty, specNode, head, false, cancel);
        QVERIFY2(result.applied, qPrintable(result.error));
        QCOMPARE(db.definitions.front(), QString("SET SESSION sql_mode=CONVERT(X'5354524943545f5452414e535f5441424c4553' USING utf8mb4)"));
        auto root = specNode;
        root.kind = "package";
        const auto catalog = loadCatalog(db, p, root, cancel);
        QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
        QCOMPARE(catalog.nodes.size(), 2);
        QVERIFY(catalog.nodes.front().tableProperties.value("mariaPackagePsm").toBool());

        auto bodyNode = specNode;
        bodyNode.kind = "packageBody";
        db.definitions.clear();
        result = applyPackageChanges(db, p, empty, bodyNode, implementation, false, cancel);
        QVERIFY2(result.applied, qPrintable(result.error));
        QVERIFY(bodyCreated);
        QCOMPARE(db.definitions.front(), QString("SET SESSION sql_mode=CONVERT(X'5354524943545f5452414e535f5441424c4553' USING utf8mb4)"));
        QVERIFY(db.definitions.contains("SET SESSION collation_connection=CONVERT(X'757466386d62345f62696e' USING utf8mb4)"));
        QVERIFY_EXCEPTION_THROWN(preparePackageSql(implementation + "; DROP TABLE items", p, bodyNode, false),
                                 std::runtime_error);

        const auto members = loadPackageMembers(db, p, root, cancel);
        QVERIFY2(members.error.isEmpty(), qPrintable(members.error));
        QCOMPARE(members.nodes.size(), 1);
        const auto member = readPackageMember(db, p, members.nodes.front(), cancel);
        QCOMPARE(member.parameters.size(), 3);
        QCOMPARE(member.parameters[1].name, QString("n"));
        QCOMPARE(member.parameters[2].name, QString("sum_value"));
        QVERIFY(member.parameters[2].detail.startsWith("INOUT DECIMAL"));
        using Mode = JdbcRoutineArgumentMode;
        const auto call = mysqlRoutineCallSql(p.driver, member,
            {{1, {Mode::Value, "3"}}, {2, {Mode::Value, "9.00"}}});
        QVERIFY(call.contains("SET @quesail_return = `app`.`API`.`total`(@quesail_arg_2, @quesail_arg_3)"));
        QVERIFY(call.contains("SELECT @quesail_return AS `result`, @quesail_arg_3 AS `sum_value`"));

        db.version = "10.6.22-MariaDB";
        db.definitions.clear();
        result = applyPackageChanges(db, p, empty, specNode, head, false, cancel);
        QVERIFY(!result.applied);
        QVERIFY(result.error.contains("11.4"));
        QVERIFY(db.definitions.isEmpty());
    }
    void mariaHeaderReplacementReturnsBodyRecoveryDraft() {
        auto p = profile(DatabaseKind::MariaDB);
        auto n = node("packageSpec");
        const auto head =
            QString("CREATE PACKAGE `app`.`API` AS PROCEDURE run(p INT); END");
        const auto implementation =
            QString("CREATE PACKAGE BODY `app`.`API` AS PROCEDURE run(p INT) "
                    "AS BEGIN SELECT p; END; END");
        Fixture db;
        bool hasBody = true;
        db.writer = [&](const QString &s) {
            if (s.startsWith("CREATE OR REPLACE PACKAGE "))
                hasBody = false;
            else if (s.startsWith("CREATE PACKAGE BODY"))
                hasBody = true;
            return QueryResult{};
        };
        db.reader = [head, implementation, &hasBody](const QString &s) {
            if (s.startsWith("SHOW PACKAGE BODY STATUS"))
                return hasBody ? rows({"Name"}, {{"API"}}) : QueryResult{};
            return rows(
                {"Create Package", "Create Package Body", "sql_mode",
                 "character_set_client", "collation_connection"},
                {{head, implementation, "ORACLE", "utf8mb4", "utf8mb4_bin"}});
        };
        const auto before = readPackageDefinition(db, p, n, cancellation());
        const auto result =
            applyPackageChanges(db, p, before, n, head, false, cancellation());
        QVERIFY2(result.applied, qPrintable(result.error));
        QCOMPARE(result.dependentDrafts.size(), 1);
        const auto recovery = result.dependentDrafts[0];
        QCOMPARE(recovery.sql, implementation);
        QCOMPARE(recovery.node.kind, QString("packageBody"));
        QVERIFY(!recovery.exists);
        QCOMPARE(recovery.sqlMode, QString("ORACLE"));
        QVERIFY(recovery.creationContext["packageRecovery"].toBool());
        QVERIFY(result.warning.contains("已删除原包体"));
        db.definitions.clear();
        const auto recreated =
            applyPackageChanges(db, p, recovery, recovery.node, recovery.sql,
                                false, cancellation());
        QVERIFY2(recreated.applied, qPrintable(recreated.error));
        QCOMPARE(db.definitions.size(), 3);
        QVERIFY(db.definitions[0].startsWith("SET SESSION sql_mode="));
        QVERIFY(
            db.definitions[1].startsWith("SET SESSION collation_connection="));
        QVERIFY(db.definitions[2].startsWith("CREATE PACKAGE BODY"));
        QVERIFY(!db.definitions[2].contains("OR REPLACE"));
        db.reader = [](const QString &s) {
            if (s.startsWith("SHOW PACKAGE BODY STATUS"))
                return rows({"Name"}, {{"API"}});
            if (s.startsWith("SHOW CREATE PACKAGE BODY")) {
                QueryResult r;
                r.error = "body source denied";
                return r;
            }
            return rows(
                {"Create Package", "sql_mode"},
                {{"CREATE PACKAGE `app`.`API` AS PROCEDURE run(p INT); END",
                  "ORACLE"}});
        };
        db.definitions.clear();
        const auto denied = applyPackageChanges(
            db, p, readPackageDefinition(db, p, n, cancellation()), n, head,
            false, cancellation());
        QVERIFY(!denied.applied);
        QVERIFY(denied.error.contains("body source denied"));
        QVERIFY(db.definitions.isEmpty());
    }
};
QTEST_GUILESS_MAIN(PackageTest)
#include "package_test.moc"
