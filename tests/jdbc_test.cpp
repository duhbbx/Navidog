#include "quesail/bulk_tables.hpp"
#include "quesail/query_parameters.hpp"
#include "jdbc_bridge.hpp"
#include "quesail/catalog.hpp"
#include "quesail/credentials.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/query_context.hpp"
#include "quesail/query_service.hpp"
#include "quesail/query_plan.hpp"
#include "quesail/estimated_plan.hpp"
#include "quesail/table_design.hpp"
#include "quesail/trigger_design.hpp"
#include "quesail/object_management.hpp"
#include "quesail/profile_store.hpp"
#include "quesail/ssh_tunnel.hpp"
#include "quesail/scheduled_jobs.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QScopeGuard>
#include <QSettings>
#include <QSignalSpy>
#include <QTemporaryDir>
#include <QTest>
#include <QUuid>
#include <algorithm>
#include <future>
#include <thread>

using namespace quesail;

class JdbcTest final : public QObject {
    Q_OBJECT
private slots:
    void javaLaunchSettingsRoundTripAndValidation() {
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto organization = QCoreApplication::organizationName();
        const auto format = QSettings::defaultFormat();
        const auto restore = qScopeGuard([&] {
            QCoreApplication::setOrganizationName(organization);
            QSettings::setDefaultFormat(format);
        });
        QCoreApplication::setOrganizationName("Quesail-JavaLaunch-Contract-Test");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
        QCOMPARE(javaLaunchSettings().maximumHeapMiB, 384);
        QCOMPARE(javaLaunchVmOptions({}), QStringList({"-Xmx384m", "-Djava.awt.headless=true"}));
        JavaLaunchSettings settings;
        settings.initialHeapMiB = 32;
        settings.maximumHeapMiB = 1024;
        settings.vmOptions = {"-Duser.timezone=Asia/Shanghai", "-Downed.value=space remains one argument"};
        settings.environment = {{"QUESAIL_OWNED_ENV", "value with spaces"}, {"EMPTY", ""}};
        settings.removedEnvironment = {"REMOVE_OWNED_ENV"};
        QVERIFY(saveJavaLaunchSettings(settings));
        const auto loaded = javaLaunchSettings();
        QCOMPARE(loaded.initialHeapMiB, 32);
        QCOMPARE(loaded.maximumHeapMiB, 1024);
        QCOMPARE(loaded.vmOptions, settings.vmOptions);
        QCOMPARE(loaded.environment, settings.environment);
        QCOMPARE(loaded.removedEnvironment, settings.removedEnvironment);
        QProcessEnvironment inherited;
        inherited.insert("REMOVE_OWNED_ENV", "inherited");
        inherited.insert("KEEP_OWNED_ENV", "inherited");
        const auto environment = javaLaunchEnvironment(loaded, inherited);
        QVERIFY(!environment.contains("REMOVE_OWNED_ENV"));
        QCOMPARE(environment.value("KEEP_OWNED_ENV"), QString("inherited"));
        QCOMPARE(environment.value("QUESAIL_OWNED_ENV"), QString("value with spaces"));
        QVERIFY(environment.contains("EMPTY"));
        const auto arguments = javaLaunchVmOptions(loaded);
        QCOMPARE(arguments.at(0), QString("-Xms32m"));
        QVERIFY(arguments.contains("-Xmx1024m"));
        QVERIFY(arguments.contains("-Downed.value=space remains one argument"));
        for (const auto& option : {"-Xmx4g", "-Xms32m", "-cp /tmp/replacement", "--class-path=x",
                                   "-jar=x", "--module=x", "--version", "@arguments", "-Dvalue=x\n-Xmx4g"}) {
            auto invalid = loaded;
            invalid.vmOptions = QStringList{option};
            QVERIFY2(!javaLaunchSettingsError(invalid).isEmpty(), option);
            QVERIFY(!saveJavaLaunchSettings(invalid));
            QCOMPARE(javaLaunchSettings().vmOptions, loaded.vmOptions);
        }
        auto invalid = loaded;
        invalid.initialHeapMiB = 2048;
        QVERIFY(!javaLaunchSettingsError(invalid).isEmpty());
        invalid = loaded; invalid.maximumHeapMiB = 0;
        QVERIFY(!javaLaunchSettingsError(invalid).isEmpty());
        invalid = loaded; invalid.environment.insert("BAD=NAME", "x");
        QVERIFY(!javaLaunchSettingsError(invalid).isEmpty());
        invalid = loaded; invalid.removedEnvironment << "QUESAIL_OWNED_ENV";
        QVERIFY(!javaLaunchSettingsError(invalid).isEmpty());
        QVERIFY(saveJavaLaunchSettings({}));
        QCOMPARE(javaLaunchSettings().maximumHeapMiB, 384);
    }

    void javaLaunchSettingsApplyToNewHelpersWithoutInterruptingExistingSessions() {
        const auto jar = qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
        if (jar.isEmpty()) QSKIP("Select an official H2 JAR for the owned temporary launch test");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto organization = QCoreApplication::organizationName();
        const auto format = QSettings::defaultFormat();
        const auto original = qgetenv("QUESAIL_OWNED_REMOVE");
        const auto restore = qScopeGuard([&] {
            QCoreApplication::setOrganizationName(organization);
            QSettings::setDefaultFormat(format);
            if (original.isNull()) qunsetenv("QUESAIL_OWNED_REMOVE");
            else qputenv("QUESAIL_OWNED_REMOVE", original);
        });
        QCoreApplication::setOrganizationName("Quesail-JavaLaunch-Service-Test");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());
        qputenv("QUESAIL_OWNED_REMOVE", "inherited test value");
        JavaLaunchSettings settings;
        settings.initialHeapMiB = 32;
        settings.maximumHeapMiB = 128;
        settings.vmOptions = {"-XX:+UseG1GC", "-Xlog:gc:stderr", "-Dquesail.owned.marker=first marker"};
        settings.environment = {{"QUESAIL_OWNED_VALUE", "first env"}};
        settings.removedEnvironment = {"QUESAIL_OWNED_REMOVE"};
        QVERIFY(saveJavaLaunchSettings(settings));
        const JdbcConnectionSpec spec{jar, "org.h2.Driver", "jdbc:h2:mem:owned_launch_settings",
            {{"user", "sa"}}, sql::Dialect::PostgreSQL, 5, 5};
        const auto token = cancellation();
        const QString create = R"(CREATE ALIAS OWNED_JAVA_STATE AS $$ String state() {
            return Runtime.getRuntime().maxMemory() + "|" + System.getProperty("quesail.owned.marker")
                + "|" + System.getenv("QUESAIL_OWNED_VALUE") + "|" + System.getenv("QUESAIL_OWNED_REMOVE");
        } $$)";
        auto first = connectJdbc(spec);
        auto created = first->execute(create, {}, token);
        QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        const auto snapshot = [&](Database& database) {
            const auto result = database.execute("CALL OWNED_JAVA_STATE()", {}, token);
            if (!result.error.isEmpty() || result.rows.isEmpty()) return QStringList{};
            return result.rows.at(0).at(0).toString().split('|');
        };
        const auto before = snapshot(*first);
        QCOMPARE(before.size(), 4);
        QVERIFY(before.at(0).toLongLong() >= 120LL * 1024 * 1024);
        QVERIFY(before.at(0).toLongLong() <= 136LL * 1024 * 1024);
        QCOMPARE(before.at(1), QString("first marker"));
        QCOMPARE(before.at(2), QString("first env"));
        QCOMPARE(before.at(3), QString("null"));
        auto shared = connectJdbc(spec);
        QCOMPARE(snapshot(*shared), before);
        settings.maximumHeapMiB = 192;
        settings.vmOptions = {"-XX:+UseG1GC", "-Dquesail.owned.marker=second marker"};
        settings.environment["QUESAIL_OWNED_VALUE"] = "second env";
        QVERIFY(saveJavaLaunchSettings(settings));
        auto second = connectJdbc(spec);
        created = second->execute(create, {}, token);
        QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
        const auto after = snapshot(*second);
        QCOMPARE(after.size(), 4);
        QVERIFY(after.at(0).toLongLong() >= 184LL * 1024 * 1024);
        QVERIFY(after.at(0).toLongLong() <= 200LL * 1024 * 1024);
        QCOMPARE(after.at(1), QString("second marker"));
        QCOMPARE(after.at(2), QString("second env"));
        QCOMPARE(after.at(3), QString("null"));
        QCOMPARE(snapshot(*first), before);
        QCOMPARE(snapshot(*shared), before);
    }

    void bundledRuntimeLoadsDb2NetworkingClasses() {
        QDir root(QCoreApplication::applicationDirPath());
        auto home=root.filePath("jdbc/runtime");
        if(!QFileInfo::exists(home))home=root.absoluteFilePath("../jdbc/runtime");
        QTemporaryDir directory;QVERIFY(directory.isValid());
        const auto source=directory.filePath("DriverNetworking.java");
        QFile file(source);QVERIFY(file.open(QIODevice::WriteOnly));
        file.write("class DriverNetworking { public static void main(String[] a) throws Exception { Class.forName(\"jdk.net.ExtendedSocketOptions\"); Class.forName(\"java.rmi.Remote\"); } }");file.close();
        QProcess process;
#ifdef Q_OS_WIN
        process.start(QDir(home).filePath("bin/java.exe"),{source});
#else
        process.start(QDir(home).filePath("bin/java"),{source});
#endif
        QVERIFY(process.waitForFinished(15000));
        QCOMPARE(process.exitStatus(),QProcess::NormalExit);
        QVERIFY2(process.exitCode()==0,process.readAllStandardError().constData());
    }
    void savedJavaRuntimeAppliesToNewJdbcSessions() {
        const auto jar = qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
        if (jar.isEmpty()) QSKIP("Set QUESAIL_JDBC_TEST_H2_JAR for the owned H2 test");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto organization = QCoreApplication::organizationName();
        const auto format = QSettings::defaultFormat();
        const auto originalJavaHome = qgetenv("JAVA_HOME");
        const auto restore = qScopeGuard([&] {
            QCoreApplication::setOrganizationName(organization);
            QSettings::setDefaultFormat(format);
            if (originalJavaHome.isNull()) qunsetenv("JAVA_HOME");
            else qputenv("JAVA_HOME", originalJavaHome);
        });
        QCoreApplication::setOrganizationName("Quesail-JdbcRuntime-Test");
        QSettings::setDefaultFormat(QSettings::IniFormat);
        QSettings::setPath(QSettings::IniFormat, QSettings::UserScope, directory.path());

        QDir root(QCoreApplication::applicationDirPath());
        auto home = root.filePath("jdbc/runtime");
        if (!QFileInfo::exists(home)) home = root.absoluteFilePath("../jdbc/runtime");
        QVERIFY(QFileInfo::exists(QDir(home).filePath("release")));
        const JavaRuntimePreference custom{JavaRuntimeSource::Custom, home};
        QVERIFY(saveJavaRuntimePreference(custom));
        QCOMPARE(javaRuntimePreference()->path, home);
        const auto java = javaRuntimeExecutable(javaRuntimePreference());
        QVERIFY(!java.isEmpty());
        QVERIFY(javaRuntimeVersion(java).startsWith("25"));

        const JdbcConnectionSpec spec{jar, "org.h2.Driver", "jdbc:h2:mem:selected_java",
            {{"user", "sa"}}, sql::Dialect::SQLite, 5, 5};
        auto existing = connectJdbc(spec);
        auto result = existing->execute("SELECT 42", {}, cancellation());
        QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        QCOMPARE(result.rows.at(0).at(0).toInt(), 42);

        {
            QSettings settings;
            settings.setValue("jdbc/javaRuntime", QVariantMap{
                {"source", "custom"}, {"path", directory.filePath("missing-java")}
            });
            settings.sync();
        }
        QVERIFY(javaRuntimeExecutable(javaRuntimePreference()).isEmpty());
        QVERIFY_EXCEPTION_THROWN(connectJdbc(spec), std::runtime_error);
        QCOMPARE(existing->execute("SELECT 43", {}, cancellation()).rows.at(0).at(0).toInt(), 43);

        qputenv("JAVA_HOME", QFile::encodeName(home));
        QVERIFY(saveJavaRuntimePreference({JavaRuntimeSource::System, {}}));
        QCOMPARE(javaRuntimePreference()->source, JavaRuntimeSource::System);
        QCOMPARE(javaRuntimeExecutable(javaRuntimePreference()), java);
        auto system = connectJdbc(spec);
        QCOMPARE(system->execute("SELECT 44", {}, cancellation()).rows.at(0).at(0).toInt(), 44);
    }

    void damengProfile() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Dameng;
        profile.version = DatabaseVersion::Dameng8;
        profile.port = 5236;
        profile.jdbcDriverJar = "/drivers/dm.jar";
        auto restored = profile;
        restored.jdbcDriverJar.clear();
        readConnectionOptions(restored, connectionOptionsJson(profile));
        QCOMPARE(restored, profile);
        QCOMPARE(databaseKindFromKey("dameng"), profile.driver);
        QCOMPARE(detectVersion(profile.driver, "8.1.3.162"), profile.version);
        QVERIFY(availableDrivers().contains(profile.driver));
    }

    void damengSslProfileKeepsPasswordEncrypted() {
        QTemporaryDir dir;
        QVERIFY(dir.isValid());
        ProfileStore store(dir.filePath("workspace.sqlite"));
        ConnectionProfile profile;
        profile.id = "dm";
        profile.name = "DM8";
        profile.driver = DatabaseKind::Dameng;
        profile.port = 5236;
        profile.tls = true;
        profile.ssl.damengKeystoreDirectory = "/fixtures/client";
        profile.ssl.damengKeystorePassword = "synthetic-keystore-pass";
        profile.ssl.saveDamengKeystorePassword = true;
        profile.credentialSource = CredentialSource::LocalEncrypted;
        QVERIFY(!QJsonDocument(connectionOptionsJson(profile)).toJson().contains("synthetic-keystore-pass"));
        store.save({profile});
        auto restored = store.load().at(0);
        QCOMPARE(restored.ssl.damengKeystoreDirectory, profile.ssl.damengKeystoreDirectory);
        QVERIFY(restored.ssl.damengKeystorePassword.isEmpty());
        QVERIFY(restored.ssl.saveDamengKeystorePassword);
        QCOMPARE(resolveCredentials(restored).ssl.damengKeystorePassword, profile.ssl.damengKeystorePassword);
    }

    void damengSsl() {
        const auto directory = qEnvironmentVariable("QUESAIL_DM_TEST_TLS_DIR");
        if (directory.isEmpty())
            QSKIP("Set QUESAIL_DM_TEST_TLS_DIR and TLS/localhost plain DM8 fixture ports");
        try {
            ConnectionProfile profile;
            profile.driver = DatabaseKind::Dameng;
            profile.host = "127.0.0.1";
            profile.port = qEnvironmentVariableIntValue("QUESAIL_DM_TEST_TLS_PORT");
            profile.user = qEnvironmentVariable("QUESAIL_DM_TEST_USER");
            profile.password = qEnvironmentVariable("QUESAIL_DM_TEST_PASSWORD");
            profile.jdbcDriverJar = qEnvironmentVariable("QUESAIL_DM_TEST_JAR");
            profile.ssl.damengKeystoreDirectory = directory;
            profile.ssl.damengKeystorePassword = qEnvironmentVariable("QUESAIL_DM_TEST_TLS_STORE_PASSWORD");
            QVERIFY(profile.port > 0);
            auto tls = connectDatabase(profile);
            QCOMPARE(tls->execute("SELECT 1 FROM DUAL", {}, cancellation()).rows.at(0).at(0).toInt(), 1);

            auto wrongPassword = profile;
            wrongPassword.ssl.damengKeystorePassword = "wrong-keystore-password";
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(wrongPassword));

            auto untrusted = profile;
            untrusted.ssl.damengKeystoreDirectory = qEnvironmentVariable("QUESAIL_DM_TEST_TLS_UNTRUSTED_DIR");
            if (!untrusted.ssl.damengKeystoreDirectory.isEmpty())
                QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectDatabase(untrusted));

            auto noFallback = profile;
            noFallback.port = qEnvironmentVariableIntValue("QUESAIL_DM_TEST_PORT");
            QVERIFY(noFallback.port > 0);
            try {
                connectDatabase(noFallback);
                QFAIL("DM8 server without SSL was accepted by an SSL profile");
            } catch (const std::runtime_error& error) {
                QVERIFY(QString::fromUtf8(error.what()).contains("ENABLE_ENCRYPT"));
            }

            const int sshPort = qEnvironmentVariableIntValue("QUESAIL_DM_TEST_SSH_PORT");
            if (sshPort && sshAvailable()) {
                profile.ssh.enabled = true;
                profile.ssh.host = "127.0.0.1";
                profile.ssh.port = sshPort;
                profile.ssh.user = "bridge";
                profile.ssh.password = qEnvironmentVariable("QUESAIL_DM_TEST_SSH_PASSWORD");
                try {
                    connectDatabase(profile);
                    QFAIL("Unknown SSH host key was accepted");
                } catch (const SshHostKeyError& error) {
                    QCOMPARE(error.publicKey, qEnvironmentVariable("QUESAIL_DM_TEST_SSH_KEY"));
                    profile.ssh.hostKey = error.publicKey;
                }
                auto tunnel = connectDatabase(profile);
                QCOMPARE(tunnel->execute("SELECT 1 FROM DUAL", {}, cancellation()).rows.at(0).at(0).toInt(), 1);
            }
        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
    }

    void damengScheduledJobRoundTrip() {
        const auto jar = qEnvironmentVariable("QUESAIL_DM_TEST_JAR");
        const auto port = qEnvironmentVariableIntValue("QUESAIL_DM_TEST_PORT");
        if (jar.isEmpty() || port <= 0 || port > 65535 || !qEnvironmentVariableIsSet("QUESAIL_DM_TEST_SCHEDULER"))
            QSKIP("Use an isolated DM8 instance with the job environment initialized");
        try {
            using namespace quesail;
            ConnectionProfile profile;
            profile.driver = DatabaseKind::Dameng;
            profile.host = "127.0.0.1";
            profile.port = port;
            profile.user = qEnvironmentVariable("QUESAIL_DM_TEST_USER");
            profile.password = qEnvironmentVariable("QUESAIL_DM_TEST_PASSWORD");
            profile.jdbcDriverJar = jar;
            profile.tls = false;
            auto db = connectDatabase(profile);
            const auto cancel = cancellation();
            const auto run = [&](const ScheduledJobRequest &request) {
                return runScheduledJobRequest(*db, profile, request, cancel);
            };
            ScheduledJob job;
            job.name = "QUESAIL_" + QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
            job.body = "SELECT 1;";
            job.startAt = "2032-08-02 07:20:00";
            job.once = true;
            run({ScheduledJobAction::Save, {}, job});
            const auto listed = run({}).jobs;
            const auto found = std::find_if(listed.cbegin(), listed.cend(), [&](const auto &row) { return row.name == job.name; });
            QVERIFY(found != listed.cend());
            const auto stored = run({ScheduledJobAction::Read, *found, {}}).jobs.front();
            QVERIFY(stored.editable);
            QCOMPARE(stored.startAt, job.startAt);
            QVERIFY(stored.once);
            QVERIFY(!stored.enabled);
            auto draft = stored;
            draft.body = "SELECT 2;";
            draft.once = false;
            draft.intervalDays = 2;
            run({ScheduledJobAction::Save, stored, draft});
            auto revised = run({ScheduledJobAction::Read, stored, {}}).jobs.front();
            QCOMPARE(revised.startAt, draft.startAt);
            QCOMPARE(revised.intervalDays, 2);
            QVERIFY(revised.body.contains("SELECT 2"));
            QVERIFY(!revised.once);
            run({ScheduledJobAction::Enable, revised, {}});
            QVERIFY(run({ScheduledJobAction::Read, revised, {}}).jobs.front().enabled);
            run({ScheduledJobAction::Disable, revised, {}});
            run({ScheduledJobAction::Remove, revised, {}});
            QVERIFY_THROWS_EXCEPTION(std::runtime_error, run({ScheduledJobAction::Read, revised, {}}));
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void damengTableDesigner() {
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Dameng;
        profile.host = "127.0.0.1";
        profile.port = qEnvironmentVariableIntValue("QUESAIL_DM_TEST_PORT");
        profile.tls = false;
        profile.user = qEnvironmentVariable("QUESAIL_DM_TEST_USER");
        profile.password = qEnvironmentVariable("QUESAIL_DM_TEST_PASSWORD");
        profile.jdbcDriverJar = qEnvironmentVariable("QUESAIL_DM_TEST_JAR");
        if (profile.jdbcDriverJar.isEmpty())
            QSKIP("Set the credentials and driver for a disposable loopback DM8 server");
        QVERIFY(profile.port > 0 && !profile.user.isEmpty() && !profile.password.isEmpty());
        profile.secretsLoaded = true;

        try {
            auto db = connectDatabase(profile);
            const auto cancel = cancellation();
            const auto schema = "ND_DESIGN_" + QUuid::createUuid().toString(QUuid::Id128).left(10).toUpper();
            const auto schemaSql = quoteIdentifier(schema, profile.driver);
            const auto created = db->execute("CREATE SCHEMA " + schemaSql + " AUTHORIZATION " +
                                             quoteIdentifier(profile.user, profile.driver), {}, cancel);
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
            const auto cleanup = qScopeGuard([&] {
                try {
                    applyQuerySchema(*db, profile, profile.user, cancellation());
                    db->execute("DROP SCHEMA " + schemaSql + " CASCADE", {}, cancellation());
                } catch (...) {}
            });
            CatalogNode root;
            root.kind = "connection";
            root.database = "legacy_context";
            const auto scopes = loadCatalog(*db, profile, root, cancel);
            QVERIFY2(scopes.error.isEmpty(), qPrintable(scopes.error));
            const auto found = std::find_if(scopes.nodes.cbegin(), scopes.nodes.cend(), [&](const auto& node) {
                return node.kind == "schema" && node.schema == schema;
            });
            QVERIFY(found != scopes.nodes.cend());
            QVERIFY(found->database.isEmpty());
            const auto properties = db->execute(definitionSql(profile, *found), {}, cancel);
            QVERIFY2(properties.error.isEmpty(), qPrintable(properties.error));
            QCOMPARE(properties.rows.value(0).value(1).toString(), profile.user);
            TableDefinition parent;
            parent.node.kind = "table";
            parent.node.schema = schema;
            parent.node.object = "PARENT_ITEM";
            parent.columns = {{.name="ID", .type="INT", .nullable=false, .primaryKey=1}};
            const auto parentResult = applyTableChanges(profile, {}, parent, cancel);
            QVERIFY2(parentResult.error.isEmpty(), qPrintable(parentResult.error));
            QVERIFY2(parentResult.refreshError.isEmpty(), qPrintable(parentResult.refreshError));

            using O = TableObjectKind;
            TableDefinition table;
            table.node = parent.node;
            table.node.object = "CHILD_ITEM";
            const auto qualified = schemaSql + ".\"CHILD_ITEM\"";
            table.comment = "表注释";
            table.primaryKeyName = "PK_CHILD";
            table.columns = {{.name="ID", .type="INT", .autoIncrement=true, .nullable=false, .primaryKey=1},
                             {.name="PARENT_ID", .type="INT"},
                             {.name="CODE", .type="VARCHAR(60)", .nullable=false},
                             {.name="QTY", .type="INT", .defaultExpression="7", .comment="数量", .nullable=false}};
            table.objects = {
                {.kind=O::Index, .name="IDX_QTY", .expression="QTY DESC"},
                {.kind=O::Index, .name="IDX_CODE", .expression="UPPER(CODE)"},
                {.kind=O::Index, .name="IDX_TEXT", .expression="CODE", .method="FULLTEXT"},
                {.kind=O::Index, .name="UQ_CODE", .expression="CODE", .unique=true, .constraint=true},
                {.kind=O::ForeignKey, .name="FK_PARENT", .columns={"PARENT_ID"}, .referenceColumns={"ID"},
                 .referenceSchema=schema, .referenceTable="PARENT_ITEM", .onDelete="CASCADE", .onUpdate="SET NULL"},
                {.kind=O::Check, .name="CK_QTY", .expression="QTY >= 0"},
                {.kind=O::Trigger, .name="TR_CHILD", .sql="CREATE OR REPLACE TRIGGER " + schemaSql +
                     ".\"TR_CHILD\" AFTER INSERT ON " + qualified + " FOR EACH ROW BEGIN NULL; END;"},
            };
            const auto saved = applyTableChanges(profile, {}, table, cancel);
            QVERIFY2(saved.error.isEmpty(), qPrintable(saved.error));
            QVERIFY2(saved.refreshError.isEmpty(), qPrintable(saved.refreshError));
            const auto before = saved.definition;
            QVERIFY(before.detailsLoaded);
            QCOMPARE(before.comment, table.comment);
            QCOMPARE(before.columns.at(3).comment, QString("数量"));
            QCOMPARE(before.primaryKeyName, table.primaryKeyName);
            QVERIFY(before.columns.at(0).autoIncrement);
            QVERIFY(!before.columns.at(3).nullable);
            QCOMPARE(before.objects.size(), table.objects.size());
            QVERIFY(tableChangeSql(profile, before, before).isEmpty());

            auto draft = before;
            draft.comment = "修改后的表";
            draft.columns[3].defaultExpression.clear();
            draft.columns[3].nullable = true;
            draft.columns[3].comment = "修改后的数量";
            draft.columns.append(TableColumn{.name="EXTRA_NOTE", .type="VARCHAR(48)"});
            for (auto& object : draft.objects) {
                if (object.name == "FK_PARENT") {
                    QCOMPARE(object.referenceSchema, schema);
                    QCOMPARE(object.referenceTable, QString("PARENT_ITEM"));
                    QCOMPARE(object.onDelete, QString("CASCADE"));
                    QCOMPARE(object.onUpdate, QString("SET NULL"));
                } else if (object.name == "IDX_CODE") {
                    QVERIFY2(object.protectedReason.isEmpty(), qPrintable(object.protectedReason));
                    QVERIFY(object.expression.contains("UPPER", Qt::CaseInsensitive));
                    object.expression = "LOWER(CODE)";
                } else if (object.name == "IDX_TEXT") {
                    QCOMPARE(object.method, QString("FULLTEXT"));
                    QVERIFY(object.sql.contains("CREATE CONTEXT INDEX"));
                    object.sql.replace("CHINESE_LEXER", "ENGLISH_LEXER", Qt::CaseInsensitive);
                } else if (object.kind == O::Trigger || object.kind == O::Check) {
                    QVERIFY(object.enabled);
                    object.enabled = false;
                }
            }
            const auto altered = applyTableChanges(profile, before, draft, cancel);
            QVERIFY2(altered.error.isEmpty(), qPrintable(altered.error));
            QVERIFY2(altered.refreshError.isEmpty(), qPrintable(altered.refreshError));
            QCOMPARE(altered.definition.comment, draft.comment);
            QCOMPARE(altered.definition.columns.at(3).comment, draft.columns.at(3).comment);
            QVERIFY(altered.definition.columns.at(3).defaultExpression.isEmpty());
            QVERIFY(altered.definition.columns.at(3).nullable);
            QCOMPARE(altered.definition.columns.at(4).name, QString("EXTRA_NOTE"));
            for (const auto& object : altered.definition.objects) {
                if (object.kind == O::Trigger || object.kind == O::Check) QVERIFY(!object.enabled);
                if (object.name == "IDX_CODE") QVERIFY(object.expression.contains("LOWER", Qt::CaseInsensitive));
                if (object.name == "IDX_TEXT") QVERIFY(object.sql.contains("ENGLISH_LEXER"));
            }

            applyQuerySchema(*db, profile, schema, cancel);
            table.node.schema.clear();
            const auto readDefaultSchema = readTableDefinition(*db, profile, table.node, cancel);
            QCOMPARE(readDefaultSchema.node.schema, schema);
            QVERIFY(readDefaultSchema.node.database.isEmpty());
            QVERIFY(sameTableStructure(readDefaultSchema, altered.definition));
        } catch (const std::exception& e) {
            QFAIL(e.what());
        }
    }
    void damengIntegration() {
        try {
            const auto jar = qEnvironmentVariable("QUESAIL_DM_TEST_JAR");
            if (jar.isEmpty())
                QSKIP("Set QUESAIL_DM_TEST_JAR and the credentials for a disposable loopback DM8 server");
            bool validPort = false;
            const int port = qEnvironmentVariableIntValue("QUESAIL_DM_TEST_PORT", &validPort);
            QVERIFY(validPort && port > 0 && port <= 65535);
            ConnectionProfile profile;
            profile.driver = DatabaseKind::Dameng;
            profile.host = "127.0.0.1";
            profile.port = port;
            profile.tls = false;
            profile.user = qEnvironmentVariable("QUESAIL_DM_TEST_USER");
            profile.password = qEnvironmentVariable("QUESAIL_DM_TEST_PASSWORD");
            profile.jdbcDriverJar = jar;
            QVERIFY(!profile.user.isEmpty() && !profile.password.isEmpty());
            profile.secretsLoaded = true;

            auto db = connectDatabase(profile);
            QCOMPARE(detectVersion(profile.driver, db->serverVersion()), DatabaseVersion::Dameng8);
            qInfo().noquote() << "DM8 service version" << db->serverVersion();
            auto cancel = cancellation();
            const auto name = "ND_JDBC_" + QUuid::createUuid().toString(QUuid::Id128).left(12).toUpper();
            const auto created = db->execute("CREATE TABLE " + name +
                        " (ID INT PRIMARY KEY, NAME VARCHAR(100), VALUE DECIMAL(18,4), EXTRA BLOB)", {}, cancel);
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
            struct Drop {
                Database& db;
                QString name;
                ~Drop() {
                    try { db.execute("DROP TABLE " + name, {}, cancellation()); } catch (...) {}
                }
            } drop{*db, name};

            QCOMPARE(db->executeBound("INSERT INTO " + name + " VALUES (?, ?, ?, ?)",
                {1, QStringLiteral("武汉"), QStringLiteral("12345678901234.5678"), QByteArray::fromHex("0001ff")},
                {}, cancel).affectedRows, 1);
            db->transaction(TransactionAction::Begin, cancel);
            db->executeBound("INSERT INTO " + name + " VALUES (?, ?, ?, ?)",
                {2, QStringLiteral("回滚"), QStringLiteral("0.1"), QVariant{}}, {}, cancel);
            QCOMPARE(db->transactionState(), TransactionState::Active);
            QCOMPARE(db->execute("SELECT COUNT(*) FROM " + name, {}, cancel).rows.at(0).at(0).toString(), "2");

            auto concurrent = std::async(std::launch::async, [&] {
                auto db2 = connectDatabase(profile);
                return db2->execute("SELECT COUNT(*) FROM " + name, {}, cancellation()).rows.at(0).at(0).toString();
            });
            QCOMPARE(concurrent.get(), "1");
            db->transaction(TransactionAction::Rollback, cancel);
            QCOMPARE(db->transactionState(), TransactionState::Idle);
            db->setAutoCommit(true);
            auto row = db->execute("SELECT NAME, VALUE, EXTRA, NULL FROM " + name, {}, cancel).rows.at(0);
            QCOMPARE(row[0].toString(), "武汉");
            QCOMPARE(row[1].toString(), "12345678901234.5678");
            QCOMPARE(row[2].toByteArray(), QByteArray::fromHex("0001ff"));
            QVERIFY(row[3].isNull());

            const auto sql = "SELECT DISTINCT TOP (1+0) ID, VALUE FROM " + name + " ORDER BY ID";
            const auto frontend = compilerProfileFor(profile.driver);
            QVERIFY(frontend);
            sql::compiler::LanguageOptions language;
            language.extension = frontend->extension;
            const auto compiled = sql::compiler::compile(frontend->dialect, sql.toStdString(), language);
            QVERIFY(compiled->ok());
            const auto generated = sql::compiler::generateSql(compiled->model, *frontend);
            QVERIFY(generated.ok());
            const auto original = db->execute(sql, {}, cancel);
            const auto replay = db->execute(QString::fromStdString(generated.sql), {}, cancel);
            QVERIFY2(original.error.isEmpty(), qPrintable(original.error));
            QVERIFY2(replay.error.isEmpty(), qPrintable(replay.error));
            QCOMPARE(replay.rows, original.rows);

            const auto identityTable = name + "_IDENTITY";
            const auto runCompiled = [&](const QString &command) {
                const auto parsed = sql::compiler::compile(frontend->dialect, command.toStdString(), language);
                if (!parsed->ok()) throw std::runtime_error(parsed->diagnostics.front().message);
                const auto emitted = sql::compiler::generateSql(parsed->model, *frontend);
                if (!emitted.ok()) throw std::runtime_error(emitted.diagnostics.front().message);
                return db->execute(QString::fromStdString(emitted.sql), {}, cancel);
            };
            const auto createIdentity = "CREATE TABLE " + identityTable +
                " (ID INT IDENTITY(5,3) PRIMARY KEY, AMOUNT INT)";
            const auto identityCreated = runCompiled(createIdentity);
            QVERIFY2(identityCreated.error.isEmpty(), qPrintable(identityCreated.error));
            Drop dropIdentity{*db, identityTable};
            const auto setIdentity = "SET IDENTITY_INSERT " + identityTable;
            const auto automatic = runCompiled("INSERT INTO " + identityTable + " VALUES (11)");
            QVERIFY2(automatic.error.isEmpty(), qPrintable(automatic.error));
            const auto enabled = runCompiled(setIdentity + " ON WITH REPLACE NULL");
            QVERIFY2(enabled.error.isEmpty(), qPrintable(enabled.error));
            const auto replaced = runCompiled("INSERT INTO " + identityTable + " (ID, AMOUNT) VALUES (NULL,12)");
            QVERIFY2(replaced.error.isEmpty(), qPrintable(replaced.error));
            const auto explicitId = runCompiled("INSERT INTO " + identityTable + " (ID, AMOUNT) VALUES (41,13)");
            QVERIFY2(explicitId.error.isEmpty(), qPrintable(explicitId.error));
            const auto disabled = runCompiled(setIdentity + " OFF");
            QVERIFY2(disabled.error.isEmpty(), qPrintable(disabled.error));
            const auto after = runCompiled("INSERT INTO " + identityTable + " (AMOUNT) VALUES (14)");
            QVERIFY2(after.error.isEmpty(), qPrintable(after.error));
            const auto identityRows = db->execute("SELECT ID FROM " + identityTable + " ORDER BY AMOUNT", {}, cancel);
            QVERIFY2(identityRows.error.isEmpty(), qPrintable(identityRows.error));
            QStringList identities;
            for (const auto &record : identityRows.rows) identities.push_back(record.at(0).toString());
            QCOMPARE(identities, (QStringList{"5", "8", "41", "44"}));
            const auto identityFunctions = runCompiled("SELECT IDENT_SEED('" + identityTable +
                "'), IDENT_INCR('" + identityTable + "'), IDENT_CURRENT('" + identityTable + "') FROM DUAL");
            QVERIFY2(identityFunctions.error.isEmpty(), qPrintable(identityFunctions.error));
            QCOMPARE(identityFunctions.rows.at(0).at(0).toString(), QStringLiteral("5"));
            QCOMPARE(identityFunctions.rows.at(0).at(1).toString(), QStringLiteral("3"));
            QCOMPARE(identityFunctions.rows.at(0).at(2).toString(), QStringLiteral("44"));
            const auto partitionTable = name + "_PARTITIONED";
            const auto createdPartition = db->execute("CREATE TABLE " + partitionTable +
                " (AMOUNT INT, ID INT IDENTITY) PARTITION BY RANGE (ID) "
                "(PARTITION P1 VALUES LESS THAN (100), PARTITION P2 VALUES LESS THAN (MAXVALUE))", {}, cancel);
            QVERIFY2(createdPartition.error.isEmpty(), qPrintable(createdPartition.error));
            Drop dropPartition{*db, partitionTable};
            const auto autoTable = name + "_AUTO";
            const auto createdAuto = runCompiled("CREATE TABLE " + autoTable +
                " (ID INT AUTO_INCREMENT PRIMARY KEY, AMOUNT INT) AUTO_INCREMENT=20");
            QVERIFY2(createdAuto.error.isEmpty(), qPrintable(createdAuto.error));
            Drop dropAuto{*db, autoTable};
            const auto autoSeed = runCompiled("INSERT INTO " + autoTable + " (AMOUNT) VALUES (1)");
            QVERIFY2(autoSeed.error.isEmpty(), qPrintable(autoSeed.error));
            const auto changedBoundary = runCompiled("ALTER TABLE " + autoTable + " AUTO_INCREMENT 100");
            QVERIFY2(changedBoundary.error.isEmpty(), qPrintable(changedBoundary.error));
            const auto autoNull = runCompiled("INSERT INTO " + autoTable + " VALUES (NULL,2)");
            QVERIFY2(autoNull.error.isEmpty(), qPrintable(autoNull.error));
            const auto autoRows = db->execute("SELECT ID FROM " + autoTable + " ORDER BY AMOUNT", {}, cancel);
            QVERIFY2(autoRows.error.isEmpty(), qPrintable(autoRows.error));
            QCOMPARE(autoRows.rows.at(0).at(0).toString(), QStringLiteral("20"));
            QCOMPARE(autoRows.rows.at(1).at(0).toString(), QStringLiteral("100"));
            QVERIFY_EXCEPTION_THROWN(db->execute(
                "INSERT INTO " + identityTable + " (ID, AMOUNT) VALUES (45,15)", {}, cancel), std::runtime_error);

            const auto wrongDialect = sql::compiler::generateSql(
                sql::compiler::compile(frontend->dialect, createIdentity.toStdString(), language)->model,
                sql::compiler::Dialect::SQLServer);
            QVERIFY(!wrongDialect.ok());

            const auto merge = "MERGE INTO " + name +
                " D USING (SELECT 1 AS ID) S ON(D.ID=S.ID) WHEN MATCHED THEN UPDATE SET D.NAME='not-executed'";
            PlanRequestTrace mergeTrace;
            const auto mergePlan = decodeEstimatedPlan(profile.driver,
                readQueryPlan(profile, merge, {}, cancel, {}, {}, &mergeTrace));
            QVERIFY2(mergePlan.complete, qPrintable(mergePlan.warning));
            QCOMPARE(mergePlan.format, QString("dameng-plan-text"));
            QVERIFY(mergeTrace.issued && mergeTrace.received);
            QCOMPARE(mergeTrace.commands.value(0), "EXPLAIN " + merge);
            QCOMPARE(mergePlan.nodes.front().object, name);
            const auto boundMerge = "MERGE INTO " + name +
                " D USING (SELECT CAST(? AS INT) AS ID) S ON(D.ID=S.ID) WHEN MATCHED THEN UPDATE SET D.NAME=?";
            const auto markers = bindQueryParameters(inspectQueryParameters(profile.driver, boundMerge, {}, {}),
                                                     {1, QStringLiteral("parameter-value")});
            QCOMPARE(markers.size(), 1);
            PlanRequestTrace boundTrace;
            const auto boundPlan = decodeEstimatedPlan(profile.driver,
                readQueryPlan(profile, boundMerge, {}, cancel, {}, {}, &boundTrace, &markers.front()));
            QVERIFY2(boundPlan.complete, qPrintable(boundPlan.warning));
            QVERIFY(boundTrace.issued && boundTrace.received && boundTrace.genericParameters);
            QCOMPARE(boundTrace.commands.value(0), "EXPLAIN " + boundMerge);
            QCOMPARE(boundPlan.nodes.front().object, name);
            const auto explicitPlan = db->execute("-- textual plan\nEXPLAIN SELECT ID FROM " + name, {}, cancel);
            QVERIFY2(explicitPlan.error.isEmpty(), qPrintable(explicitPlan.error));
            QCOMPARE(explicitPlan.columns, QStringList{"PLAN"});
            QVERIFY(decodeEstimatedPlan(profile.driver, explicitPlan).complete);
            QCOMPARE(db->execute("SELECT NAME FROM " + name + " WHERE ID=1", {}, cancel).rows[0][0].toString(), QString("武汉"));

            QueryLimits clipped;
            clipped.maxRows = 1;
            clipped.maxCellBytes = 2;
            auto tiny = db->execute("SELECT NAME, EXTRA FROM " + name, clipped, cancel);
            QVERIFY(tiny.cellTruncated);
            QCOMPARE(tiny.rows.at(0).at(1).toByteArray(), QByteArray::fromHex("0001"));

            auto current = db->execute("SELECT SYS_CONTEXT('USERENV','CURRENT_SCHEMA') FROM dual", {}, cancel);
            const auto schema = current.rows.at(0).at(0).toString();
            applyQuerySchema(*db, profile, schema, cancel);
            QVERIFY(db->tables().contains(name));
            const auto designedTable = name + "_DESIGN";
            quesail::TableDefinition draft;
            draft.node.kind = "table";
            draft.node.schema = schema;
            draft.node.object = designedTable;
            TableColumn identityField;
            identityField.name = "ID";
            identityField.type = "INT";
            identityField.autoIncrement = true;
            identityField.primaryKey = 1;
            identityField.nullable = false;
            TableColumn amountField;
            amountField.name = "AMOUNT";
            amountField.type = "INT";
            amountField.defaultExpression = "7";
            amountField.nullable = false;
            draft.columns = {identityField, amountField};
            const auto preview = tableChangeSql(profile, {}, draft);
            QCOMPARE(preview.size(), 1);
            QVERIFY(preview.front().contains("INT IDENTITY NOT NULL"));
            QVERIFY(sql::compiler::compile(frontend->dialect, preview.front().toStdString(), language)->ok());
            Drop dropDesigned{*db, designedTable};
            const auto createdDesign = applyTableChanges(profile, {}, draft, cancel);
            QVERIFY2(createdDesign.error.isEmpty(), qPrintable(createdDesign.error));
            QVERIFY2(createdDesign.refreshError.isEmpty(), qPrintable(createdDesign.refreshError));
            QVERIFY(createdDesign.definition.detailsLoaded);
            QVERIFY(createdDesign.definition.columns.at(0).autoIncrement);
            QCOMPARE(createdDesign.definition.columns.at(0).primaryKey, 1);
            auto edited = createdDesign.definition;
            edited.columns[1].name = "QTY";
            edited.columns[1].type = "BIGINT";
            edited.columns[1].defaultExpression = "9";
            const auto altered = applyTableChanges(profile, createdDesign.definition, edited, cancel);
            QVERIFY2(altered.error.isEmpty(), qPrintable(altered.error));
            QVERIFY2(altered.refreshError.isEmpty(), qPrintable(altered.refreshError));
            QCOMPARE(altered.definition.columns.at(1).name, QStringLiteral("QTY"));
            QCOMPARE(altered.definition.columns.at(1).type, QStringLiteral("BIGINT"));
            db->execute("INSERT INTO " + designedTable + " (QTY) VALUES (27)", {}, cancel);
            const auto designRow = db->execute("SELECT ID, QTY FROM " + designedTable, {}, cancel);
            QCOMPARE(designRow.rows.at(0).at(0).toInt(), 1);
            QCOMPARE(designRow.rows.at(0).at(1).toInt(), 27);

            CatalogNode node;
            node.kind = "connection";
            auto find = [](const CatalogResult& result, const QString& key) {
                return std::find_if(result.nodes.cbegin(), result.nodes.cend(),
                    [&](const auto& entry) { return entry.name == key; });
            };
            const auto schemas = loadCatalog(*db, profile, node, cancel);
            QVERIFY(find(schemas, schema) != schemas.nodes.end());
            node = *find(schemas, schema);
            node.kind = "tables";
            const auto tables = loadCatalog(*db, profile, node, cancel);
            QVERIFY(find(tables, name) != tables.nodes.end());
            node = *find(tables, name);
            QCOMPARE(db->execute(previewSql(profile, node), {}, cancel).rows.size(), 1);
            const auto tableComment = db->execute("COMMENT ON TABLE " + name + " IS '项目自建表'", {}, cancel);
            QVERIFY2(tableComment.error.isEmpty(), qPrintable(tableComment.error));
            const auto fieldComment = db->execute("COMMENT ON COLUMN " + name + ".NAME IS '备注字段'", {}, cancel);
            QVERIFY2(fieldComment.error.isEmpty(), qPrintable(fieldComment.error));
            const auto definition = db->execute(definitionSql(profile, node), {}, cancel);
            QVERIFY2(definition.error.isEmpty(), qPrintable(definition.error));
            QVERIFY(std::any_of(definition.rows.cbegin(), definition.rows.cend(), [](const auto &row) {
                return row.value(0).toString() == "NAME" && row.value(4).toString() == "备注字段" &&
                    row.value(5).toString() == "项目自建表";
            }));
            const auto sequence = name + "_SEQ";
            const auto createSequence = db->execute("CREATE SEQUENCE " + sequence + " START WITH 7 INCREMENT BY 3", {}, cancel);
            QVERIFY2(createSequence.error.isEmpty(), qPrintable(createSequence.error));
            const auto dropSequence = qScopeGuard([&] {
                try { db->execute("DROP SEQUENCE " + sequence, {}, cancellation()); } catch (...) {}
            });
            CatalogNode sequenceFolder;
            sequenceFolder.kind = "sequences";
            sequenceFolder.schema = schema;
            const auto sequences = loadCatalog(*db, profile, sequenceFolder, cancel);
            const auto sequenceNode = find(sequences, sequence);
            QVERIFY(sequenceNode != sequences.nodes.end());
            const auto properties = db->execute(definitionSql(profile, *sequenceNode), {}, cancel);
            QVERIFY2(properties.error.isEmpty(), qPrintable(properties.error));
            const auto increment = std::find_if(properties.columns.cbegin(), properties.columns.cend(),
                [](const auto& column) { return column.compare("INCREMENT_BY", Qt::CaseInsensitive) == 0; });
            QVERIFY(increment != properties.columns.cend());
            QCOMPARE(properties.rows.value(0).value(std::distance(properties.columns.cbegin(), increment)).toInt(), 3);
            const auto next = db->execute("SELECT " + sequence + ".NEXTVAL FROM dual", {}, cancel);
            QVERIFY2(next.error.isEmpty(), qPrintable(next.error));
            QCOMPARE(next.rows.value(0).value(0).toInt(), 7);
            node.kind = "columns";
            const auto columns = loadCatalog(*db, profile, node, cancel);
            QVERIFY(find(columns, "VALUE") != columns.nodes.end());
            const auto snapshot = collectMetadata(*db, profile, schema, cancel);
            QVERIFY(std::any_of(snapshot.objects.cbegin(), snapshot.objects.cend(),
                [&](const auto& object) { return object.name == name && object.columns.size() == 4; }));
            const auto verifyIdentity = [&](const MetadataSnapshot &metadata) {
                using Identity = sql::compiler::IdentityKind;
                const auto verifyColumn = [&](const QString &table, const QString &expected, Identity kind) {
                    const auto object = std::find_if(metadata.objects.cbegin(), metadata.objects.cend(),
                        [&](const auto &entry) { return entry.name == table && entry.kind == "table"; });
                    QVERIFY(object != metadata.objects.cend());
                    QCOMPARE(object->damengGeneratedColumn, expected);
                    QCOMPARE(object->damengGeneratedKind, kind);
                };
                verifyColumn(identityTable, "ID", Identity::Identity);
                verifyColumn(partitionTable, "ID", Identity::Identity);
                verifyColumn(autoTable, "ID", Identity::AutoIncrement);
                verifyColumn(name, {}, Identity::None);
                QCOMPARE(std::count_if(metadata.objects.cbegin(), metadata.objects.cend(),
                    [&](const auto& object) { return object.kind == "table" && object.name == partitionTable; }), 1);
            };
            verifyIdentity(snapshot);
            QTemporaryDir cacheDirectory;
            QVERIFY(cacheDirectory.isValid());
            MetadataStore cache(cacheDirectory.filePath("dameng-catalog.sqlite"));
            cache.replace(snapshot);
            const auto cached = cache.load(snapshot.key);
            QVERIFY(cached);
            verifyIdentity(*cached);
            QVERIFY(!cached->verified);
            const MetadataCatalog live(std::make_shared<const MetadataSnapshot>(snapshot));
            const sql::compiler::NameResolutionContext scope{profile.database.toStdString(), schema.toStdString(),
                                                             frontend->dialect};
            const auto updateIdentity = sql::compiler::compile(frontend->dialect,
                ("UPDATE " + partitionTable + " SET ID=7 WHERE AMOUNT=4").toStdString(), language, &live, scope);
            QVERIFY(!updateIdentity->ok());
            QVERIFY(std::any_of(updateIdentity->diagnostics.cbegin(), updateIdentity->diagnostics.cend(),
                [](const auto &diagnostic) { return diagnostic.message == "Dameng identity columns cannot be updated"; }));


            const auto plan = readQueryPlan(profile, "SELECT NAME FROM " + name + " WHERE ID=1",
                                            {}, cancel, {}, schema);
            const auto tree = decodeEstimatedPlan(profile.driver, plan);
            QVERIFY2(tree.complete, qPrintable(tree.warning));
            QVERIFY(!tree.roots.isEmpty());

            auto independent = connectDatabase(profile);
            auto stopped = cancellation();
            auto interrupt = std::async(std::launch::async, [stopped] {
                std::this_thread::sleep_for(std::chrono::milliseconds(180));
                stopped->store(true);
            });
            const auto longQuery = db->execute(
                "WITH sample AS (SELECT LEVEL n FROM DUAL CONNECT BY LEVEL <= 800) "
                "SELECT SUM(SIN(a.n+b.n+c.n)) FROM sample a CROSS JOIN sample b CROSS JOIN sample c", {}, stopped);
            interrupt.get();
            QVERIFY2(longQuery.cancelled, qPrintable(longQuery.error));
            QVERIFY(independent->healthy());
            QCOMPARE(independent->execute("SELECT 1 FROM DUAL", {}, cancel).rows.size(), 1);
            if (!db->healthy()) {
                auto reconnected = connectDatabase(profile);
                QCOMPARE(reconnected->execute("SELECT 1 FROM DUAL", {}, cancel).rows.size(), 1);
            }
        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
    }

    void h2TableDesignerRoundTrip() {
        const auto jar = qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
        if (jar.isEmpty()) QSKIP("Set QUESAIL_JDBC_TEST_H2_JAR for an owned H2 fixture");
        QTemporaryDir directory;
        const auto path = directory.filePath("table_fixture");
        const auto token = cancellation();
        try {
            JdbcConnectionSpec setup{jar, "org.h2.Driver", "jdbc:h2:file:" + path, {{"user", "sa"}},
                                     sql::Dialect::PostgreSQL, 5, 5};
            auto initial = connectJdbc(setup);
            const auto prepared = initial->execute("CREATE SCHEMA OWNED", {}, token);
            QVERIFY2(prepared.error.isEmpty(), qPrintable(prepared.error));
            initial.reset();
            ConnectionProfile p;
            p.id = "h2-owned-table";
            p.driver = DatabaseKind::H2;
            p.tls = false;
            p.h2File = true;
            p.database = path + ".mv.db";
            p.jdbcDriverJar = jar;
            p.user = "sa";
            p.credentialSource = CredentialSource::Passwordless;
            TableDefinition parent;
            parent.node.kind = "table";
            parent.node.schema = "OWNED";
            parent.node.object = "PARENT_ID";
            parent.columns = {{.name="ID", .type="INTEGER", .nullable=false, .primaryKey=1}};
            const auto parentResult = applyTableChanges(p, {}, parent, token);
            QVERIFY2(parentResult.error.isEmpty(), qPrintable(parentResult.error));
            QVERIFY2(parentResult.refreshError.isEmpty(), qPrintable(parentResult.refreshError));

            using O = TableObjectKind;
            TableDefinition child;
            child.node = parent.node;
            child.node.object = "CHILD_ID";
            child.comment = "owned rows";
            child.columns = {{.name="ID", .type="INTEGER", .nullable=false, .primaryKey=1},
                             {.name="PID", .type="INTEGER"},
                             {.name="LABEL", .type="VARCHAR(50)"},
                             {.name="QTY", .type="INTEGER", .defaultExpression="7", .comment="quantity"},
                             {.name="CALC", .type="INTEGER", .generatedExpression="ID * 2"}};
            child.objects = {
                {.kind=O::Index, .name="ND_UQ", .expression="LABEL", .unique=true, .constraint=true},
                {.kind=O::Index, .name="ND_IX", .expression="QTY DESC"},
                {.kind=O::ForeignKey, .name="ND_FK", .columns={"PID"}, .referenceColumns={"ID"},
                 .referenceSchema="OWNED", .referenceTable="PARENT_ID", .onDelete="SET NULL", .onUpdate="CASCADE"},
                {.kind=O::Check, .name="ND_CK", .expression="QTY >= 0"},
            };
            const auto created = applyTableChanges(p, {}, child, token);
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
            QVERIFY2(created.refreshError.isEmpty(), qPrintable(created.refreshError));
            QCOMPARE(created.definition.comment, child.comment);
            QCOMPARE(created.definition.columns.at(3).comment, QString("quantity"));
            QCOMPARE(created.definition.objects.size(), 4);
            QVERIFY(!created.definition.columns.at(4).generatedExpression.isEmpty());
            auto draft = created.definition;
            draft.columns[3].type = "BIGINT";
            draft.columns[3].defaultExpression.clear();
            draft.columns[3].comment = "updated quantity";
            draft.comment = "updated rows";
            for (auto& object : draft.objects) {
                if (object.kind == O::ForeignKey) {
                    QCOMPARE(object.referenceSchema, QString("OWNED"));
                    QCOMPARE(object.referenceTable, QString("PARENT_ID"));
                    QCOMPARE(object.referenceColumns, QStringList{"ID"});
                    QCOMPARE(object.onDelete, QString("SET NULL"));
                    QCOMPARE(object.onUpdate, QString("CASCADE"));
                }
                if (object.name == "ND_IX") object.expression = "QTY ASC";
            }
            const auto changed = applyTableChanges(p, created.definition, draft, token);
            QVERIFY2(changed.error.isEmpty(), qPrintable(changed.error));
            QVERIFY2(changed.refreshError.isEmpty(), qPrintable(changed.refreshError));
            QCOMPARE(changed.definition.columns.at(3).comment, QString("updated quantity"));
            QVERIFY(changed.definition.columns.at(3).defaultExpression.isEmpty());
            QCOMPARE(changed.definition.comment, draft.comment);

            auto db = connectDatabase(p);
            auto scope = changed.definition.node;
            scope.kind = "indexes";
            const auto catalog = loadCatalog(*db, p, scope, token);
            QVERIFY2(catalog.error.isEmpty(), qPrintable(catalog.error));
            QVERIFY(std::any_of(catalog.nodes.cbegin(), catalog.nodes.cend(), [](const auto& item) {
                return item.kind == "index" && item.name == "ND_IX";
            }));
        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
    }

    void h2ViewDesignerCrudAliasesAndDependencies() {
        const auto jar=qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
        if(jar.isEmpty())QSKIP("Set QUESAIL_JDBC_TEST_H2_JAR for an owned H2 fixture");
        QTemporaryDir own;const auto path=own.filePath("views");const auto token=cancellation();
        const JdbcConnectionSpec setup{jar,"org.h2.Driver","jdbc:h2:file:"+path,{{"user","sa"}},sql::Dialect::PostgreSQL,5,5};
        auto init=connectJdbc(setup);init.reset();
        ConnectionProfile p;p.id="owned-view-h2";p.driver=DatabaseKind::H2;p.h2File=true;p.tls=false;
        p.database=path+".mv.db";p.jdbcDriverJar=jar;p.user="sa";p.credentialSource=CredentialSource::Passwordless;
        CatalogNode n;n.kind="view";n.schema="PUBLIC";n.name=n.object="VIEW_OWNED";
        auto result=applySourceChanges(p,{},n,"CREATE VIEW VIEW_OWNED(ALIAS_OWNED) AS SELECT 1 AS ORIGINAL",false,token);
        QVERIFY2(result.applied,qPrintable(result.error));QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
        QVERIFY(result.definition.sql.contains("ALIAS_OWNED"));const auto original=result.definition;
        const auto changed="CREATE VIEW VIEW_OWNED(ALIAS_OWNED) AS SELECT 7 AS ORIGINAL";
        result=applySourceChanges(p,original,n,changed,false,token);QVERIFY2(result.applied,qPrintable(result.error));
        QVERIFY(result.refreshError.isEmpty());const auto latest=result.definition;
        auto db=connectDatabase(p);const auto data=db->execute("SELECT ALIAS_OWNED FROM PUBLIC.VIEW_OWNED",{},token);
        QVERIFY2(data.error.isEmpty(),qPrintable(data.error));QCOMPARE(data.rows[0][0].toInt(),7);
        result=applySourceChanges(p,latest,n,"CREATE VIEW VIEW_OWNED AS SELECT FROM invalid_owned",false,token);
        QVERIFY(!result.applied);QCOMPARE(readSourceDefinition(*db,p,n,token).sql,latest.sql);
        result=applySourceChanges(p,original,n,changed,false,token);QVERIFY(!result.applied);QVERIFY(result.error.contains("其他会话"));
        QVERIFY(db->execute("CREATE VIEW DEPENDENT_OWNED AS SELECT * FROM PUBLIC.VIEW_OWNED",{},token).error.isEmpty());
        result=applySourceChanges(p,latest,n,{},true,token);QVERIFY(!result.applied);
        QVERIFY2(db->execute("SELECT * FROM DEPENDENT_OWNED",{},token).error.isEmpty(),qPrintable(result.error));
        QVERIFY(db->execute("DROP VIEW DEPENDENT_OWNED",{},token).error.isEmpty());
        result=applySourceChanges(p,latest,n,{},true,token);QVERIFY2(result.deleted,qPrintable(result.error));
    }
    void h2TriggerDesignerJavaSourceAndRecovery() {
        const auto jar=qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
        if(jar.isEmpty())QSKIP("Set QUESAIL_JDBC_TEST_H2_JAR for an owned H2 fixture");
        QTemporaryDir directory;const auto path=directory.filePath("trigger_fixture");auto token=cancellation();
        try{
            JdbcConnectionSpec setup{jar,"org.h2.Driver","jdbc:h2:file:"+path,{{"user","sa"}},sql::Dialect::PostgreSQL,5,5};
            auto first=connectJdbc(setup);auto table=first->execute("CREATE TABLE TARGET_OWNED(N INT)",{},token);
            QVERIFY2(table.error.isEmpty(),qPrintable(table.error));first.reset();
            ConnectionProfile p;p.id="h2-owned-trigger";p.driver=DatabaseKind::H2;p.tls=false;p.h2File=true;
            p.database=path+".mv.db";p.jdbcDriverJar=jar;p.user="sa";p.credentialSource=CredentialSource::Passwordless;
            auto db=connectDatabase(p);
            CatalogNode n;n.kind="trigger";n.schema="PUBLIC";n.key="TARGET_OWNED";n.object=n.name="TRIGGER_OWNED";
            auto sql=sourceTemplate(p,n);
            sql.replace("throws java.sql.SQLException {","throws java.sql.SQLException { newRow[0]=((Number)newRow[0]).intValue()+1;");
            auto result=applySourceChanges(p,{},n,sql,false,token);QVERIFY2(result.applied,qPrintable(result.error));
            QVERIFY2(result.refreshError.isEmpty(),qPrintable(result.refreshError));
            auto insert=db->execute("INSERT INTO TARGET_OWNED VALUES(5)",{},token);QVERIFY2(insert.error.isEmpty(),qPrintable(insert.error));
            QCOMPARE(db->execute("SELECT N FROM TARGET_OWNED",{},token).rows[0][0].toInt(),6);
            auto before=result.definition;QVERIFY(before.sql.contains("newRow"));
            CatalogNode folder;folder.kind="triggers";folder.schema="PUBLIC";
            auto list=loadCatalog(*db,p,folder,token);QCOMPARE(list.nodes.size(),1);QCOMPARE(list.nodes[0].key,n.key);
            auto changed=before.sql;changed.replace("intValue()+1","intValue()+2");
            result=applySourceChanges(p,before,n,changed,false,token);QVERIFY2(result.applied,qPrintable(result.error));
            before=result.definition;
            auto broken=before.sql;broken.replace("intValue()+2","notAnExistingMethod()");
            result=applySourceChanges(p,before,n,broken,false,token);QVERIFY(!result.applied);QVERIFY2(result.restored,qPrintable(result.error+result.warning));
            QCOMPARE(readSourceDefinition(*db,p,n,token).sql,before.sql);
            auto removed=changeCatalogObject(p,n,CatalogObjectChange::Drop,token);QVERIFY2(removed.applied,qPrintable(removed.error));
            QCOMPARE(loadCatalog(*db,p,folder,token).nodes.size(),0);
        }catch(const std::exception& e){QFAIL(e.what());}
    }
    void h2SearchIncludesOtherSchemasAndComments() {
        const auto jar=qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
        if(jar.isEmpty())QSKIP("Set QUESAIL_JDBC_TEST_H2_JAR for an owned H2 fixture");
        QTemporaryDir temp;const auto token=cancellation();const auto path=temp.filePath("search");
        const JdbcConnectionSpec setup{jar,"org.h2.Driver","jdbc:h2:file:"+path,{{"user","sa"}},sql::Dialect::PostgreSQL,5,5};
        auto create=connectJdbc(setup);
        for(const auto& text:QStringList{"CREATE SCHEMA OTHER", "CREATE TABLE PUBLIC.ITEMS(VALUE_TEXT VARCHAR(100))",
            "CREATE TABLE OTHER.ITEMS(VALUE_TEXT VARCHAR(100))", "INSERT INTO PUBLIC.ITEMS VALUES('h2_search_marker')",
            "INSERT INTO OTHER.ITEMS VALUES('h2_search_marker')", "COMMENT ON COLUMN OTHER.ITEMS.VALUE_TEXT IS 'h2_comment_marker'"})
            QVERIFY2(create->execute(text,{},token).error.isEmpty(),qPrintable(text));
        create.reset();
        ConnectionProfile profile;profile.id="owned-h2-search";profile.driver=DatabaseKind::H2;profile.h2File=true;
        profile.database=path+".mv.db";profile.user="sa";profile.jdbcDriverJar=jar;profile.tls=false;
        DatabaseSearchRequest request{{},"h2_search_marker",DatabaseSearchScope::Data};
        const auto cache=temp.filePath("cache.sqlite");
        auto result=searchDatabaseObjects(profile,{},request,cache,true,token);
        QVERIFY2(result.hits.size()==2,qPrintable(result.warnings.join('\n')+QString(" scanned=%1 scopes=%2").arg(result.scanned).arg(result.refreshedScopes)));
        request.schema="OTHER";request.scope=DatabaseSearchScope::Comments;request.text="h2_comment_marker";
        result=searchDatabaseObjects(profile,{},request,cache,false,token);
        QCOMPARE(result.hits.size(),1);QCOMPARE(result.hits.front().node.schema,QString("OTHER"));
    }
    void h2BulkClearRestoresCircularConstraints() {
        const auto jar=qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
        if(jar.isEmpty()) QSKIP("Set QUESAIL_JDBC_TEST_H2_JAR for an owned H2 fixture");
        QTemporaryDir temp;
        const auto path=temp.filePath("bulk");
        const auto token=cancellation();
        const JdbcConnectionSpec setup{jar,"org.h2.Driver","jdbc:h2:file:"+path,{{"user","sa"}},sql::Dialect::PostgreSQL,5,5};
        auto create=connectJdbc(setup);
        for (const auto& sql:QStringList{
            "CREATE TABLE A(ID INT PRIMARY KEY, B_ID INT)",
            "CREATE TABLE B(ID INT PRIMARY KEY, A_ID INT REFERENCES A(ID))",
            "ALTER TABLE A ADD CONSTRAINT A_REF_B FOREIGN KEY(B_ID) REFERENCES B(ID)",
            "INSERT INTO A VALUES(1,NULL)", "INSERT INTO B VALUES(1,1)", "UPDATE A SET B_ID=1"})
            QVERIFY2(create->execute(sql,{},token).error.isEmpty(),qPrintable(sql));
        create.reset();
        ConnectionProfile profile;
        profile.id="owned-h2-bulk";profile.driver=DatabaseKind::H2;profile.h2File=true;
        profile.database=path+".mv.db";profile.user="sa";profile.jdbcDriverJar=jar;profile.tls=false;
        CatalogNode scope;scope.kind="schema";scope.schema="PUBLIC";
        const auto plan=planBulkTables(profile,inspectBulkTables(profile,scope,token),BulkTableAction::DeleteRows);
        QVERIFY2(plan.blockers.isEmpty(),qPrintable(plan.blockers.join(' ')));
        QCOMPARE(plan.sessionExternalConstraints.size(),2);
        const auto cleared=executeBulkTablePlan(profile,scope,plan,{token,{}});
        QVERIFY2(cleared.error.isEmpty(),qPrintable(cleared.error));
        QCOMPARE(cleared.completed.size(),2);
        auto db=connectDatabase(profile);
        QCOMPARE(db->execute("SELECT COUNT(*) FROM A",{},token).rows[0][0].toInt(),0);
        bool constraintEnforced=false;
        try { constraintEnforced=!db->execute("INSERT INTO A VALUES(2,999)",{},token).error.isEmpty(); }
        catch (const std::exception&) { constraintEnforced=true; }
        QVERIFY(constraintEnforced);
    }
    void hsqldbTemporalCatalogCachesTableAndPeriodFacts() {
        using namespace quesail::sql::compiler;
        const auto jar = qEnvironmentVariable("QUESAIL_JDBC_TEST_HSQLDB_JAR");
        if (jar.isEmpty()) QSKIP("Select the official HyperSQL JAR for an owned memory database");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.id = "hsqldb-temporal-fixture";
        profile.driver = DatabaseKind::HsqlDb;
        profile.tls = false;
        profile.database = "PUBLIC";
        profile.jdbcDriverJar = jar;
        profile.jdbcDriverClass = "org.hsqldb.jdbc.JDBCDriver";
        profile.jdbcConnectionUrl = "jdbc:hsqldb:mem:quesail_temporal_" + QUuid::createUuid().toString(QUuid::Id128);
        profile.user = "SA";
        profile.credentialSource = CredentialSource::Passwordless;
        const auto cancel = cancellation();
        auto database = connectDatabase(profile);
        const std::string definitions =
            "(id INT, opened TIMESTAMP GENERATED ALWAYS AS ROW START, "
            "closed TIMESTAMP GENERATED ALWAYS AS ROW END, PERIOD FOR SYSTEM_TIME(opened,closed))";
        for (const auto& sql : {QString("CREATE TABLE ordinary (id INT)"),
              QString::fromStdString("CREATE TABLE draft " + definitions),
              QString::fromStdString("CREATE TABLE versioned " + definitions + " WITH SYSTEM VERSIONING")}) {
            const auto result = database->execute(sql, {}, cancel);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        }
        const auto snapshot = std::make_shared<MetadataSnapshot>(collectMetadata(*database, profile, "PUBLIC", cancel));
        QVERIFY(snapshot->usable() && snapshot->tablesComplete && snapshot->columnsComplete);
        MetadataCatalog catalog(snapshot);
        const NameResolutionContext names{"PUBLIC", "PUBLIC", Dialect::HsqlDb};
        const auto active = catalog.findTable(names, {"VERSIONED"});
        QVERIFY(active && active->hsqlDbTemporal && active->hsqlDbTemporal->versioned == true);
        QVERIFY(active->hsqlDbTemporal->period && active->hsqlDbTemporal->period->start == "OPENED");
        QVERIFY(active->columns.at(1).hsqlDbBoundary == HsqlDbRowBoundary::Start);
        QVERIFY(active->columns.at(2).hsqlDbBoundary == HsqlDbRowBoundary::End);
        const auto draft = catalog.findTable(names, {"DRAFT"});
        QVERIFY(draft && draft->hsqlDbTemporal && draft->hsqlDbTemporal->versioned == false);
        QVERIFY(draft->hsqlDbTemporal->period && draft->hsqlDbTemporal->period->end == "CLOSED");
        const auto ordinary = catalog.findTable(names, {"ORDINARY"});
        QVERIFY(ordinary && ordinary->hsqlDbTemporal && ordinary->hsqlDbTemporal->versioned == false);
        QVERIFY(!ordinary->hsqlDbTemporal->period);
        const auto good = compile(Dialect::HsqlDb, "SELECT id FROM versioned FOR SYSTEM_TIME AS OF CURRENT_TIMESTAMP",
                                  {}, &catalog, names);
        QVERIFY2(good->ok() && good->model.at(0).catalogChecked, dumpModel(*good).c_str());
        const auto bad = compile(Dialect::HsqlDb, "SELECT id FROM ordinary FOR SYSTEM_TIME AS OF CURRENT_TIMESTAMP",
                                 {}, &catalog, names);
        QVERIFY(std::any_of(bad->diagnostics.cbegin(), bad->diagnostics.cend(), [](const auto& error) {
            return error.code == DiagnosticCode::InvalidQueryShape;
        }));
        const auto write = compile(Dialect::HsqlDb,
            "INSERT INTO versioned (id,opened) VALUES (1,CURRENT_TIMESTAMP)", {}, &catalog, names);
        QVERIFY2(!write->ok(), dumpModel(*write).c_str());

        MetadataStore store(directory.filePath("metadata.sqlite"));
        store.replace(*snapshot);
        const auto cached = store.load(snapshot->key);
        QVERIFY(cached && !cached->verified);
        const auto stored = std::find_if(cached->objects.cbegin(), cached->objects.cend(),
            [](const auto& object) { return object.name == "VERSIONED"; });
        QVERIFY(stored != cached->objects.cend() && stored->hsqlDbPeriod && stored->hsqlDbPeriod->versioned);
        QCOMPARE(stored->hsqlDbPeriod->end, "CLOSED");
        const auto changed = database->execute("ALTER TABLE versioned DROP SYSTEM VERSIONING", {}, cancel);
        QVERIFY2(changed.error.isEmpty(), qPrintable(changed.error));
        const auto refreshed = std::make_shared<MetadataSnapshot>(collectMetadata(*database, profile, "PUBLIC", cancel));
        const auto withoutVersioning = MetadataCatalog(refreshed).findTable(names, {"VERSIONED"});
        QVERIFY(withoutVersioning && withoutVersioning->hsqlDbTemporal &&
                withoutVersioning->hsqlDbTemporal->versioned == false &&
                withoutVersioning->hsqlDbTemporal->period);
        store.replace(*refreshed);
        const auto replaced = store.load(snapshot->key);
        QVERIFY(replaced);
        const auto replacedObject = std::find_if(replaced->objects.cbegin(), replaced->objects.cend(),
            [](const auto& object) { return object.name == "VERSIONED"; });
        QVERIFY(replacedObject != replaced->objects.cend() && replacedObject->hsqlDbPeriod &&
                !replacedObject->hsqlDbPeriod->versioned);
        store.invalidate(profile.id, "PUBLIC");
        const auto invalidated = store.load(snapshot->key);
        QVERIFY(!invalidated || invalidated->invalidated);
    }

    void derbyCatalogPersistsGeneratedColumnModes() {
        using namespace quesail::sql::compiler;
        const auto jar = qEnvironmentVariable("QUESAIL_JDBC_TEST_DERBY_EMBEDDED_JAR");
        if (jar.isEmpty()) QSKIP("Select the official Derby engine JAR for an owned memory database");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.id = "derby-generation-fixture";
        profile.driver = DatabaseKind::Derby;
        profile.tls = false;
        profile.database = "owned";
        profile.jdbcDriverJar = jar;
        profile.jdbcDriverClass = "org.apache.derby.iapi.jdbc.AutoloadedDriver";
        profile.jdbcConnectionUrl = "jdbc:derby:memory:quesail_derby_generation_" +
            QUuid::createUuid().toString(QUuid::Id128) + ";create=true";
        profile.user = "APP";
        profile.credentialSource = CredentialSource::Passwordless;
        const auto cancel = cancellation();
        auto database = connectDatabase(profile);
        for (const auto& sql : {QString("CREATE TABLE GENERATED_ONLY (id INT GENERATED ALWAYS AS IDENTITY, "
              "quantity INT NOT NULL, scaled INT GENERATED ALWAYS AS (quantity * 2))"),
              QString("CREATE TABLE FLEXIBLE_ID (id INT GENERATED BY DEFAULT AS IDENTITY, quantity INT, "
                      "tag VARCHAR(40) DEFAULT 'AUTOINCREMENT: ordinary text')"),
              QString("CREATE TABLE SOURCE_ROWS (id INT, quantity INT)"),
              QString("CREATE TABLE \"source_rows\" (other_id INT)")}) {
            const auto result = database->execute(sql, {}, cancel);
            QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
        }
        const auto snapshot = std::make_shared<MetadataSnapshot>(collectMetadata(*database, profile, {}, cancel));
        QVERIFY(snapshot->usable() && snapshot->tablesComplete && snapshot->columnsComplete);
        QCOMPARE(snapshot->searchPath, QStringList({"APP"}));
        const NameResolutionContext names{"owned", "APP", Dialect::Derby};
        const MetadataCatalog catalog(snapshot);
        const auto lowerCase = catalog.findTable(names, {"source_rows"});
        QVERIFY(lowerCase && lowerCase->columns.size() == 1 && lowerCase->columns.front().name == "OTHER_ID");
        const auto generated = catalog.findTable(names, {"GENERATED_ONLY"});
        QVERIFY(generated && generated->columns.size() == 3);
        QVERIFY(generated->columns[0].derbyIdentityAlways && !generated->columns[0].derbyGeneratedExpression);
        QVERIFY(generated->columns[1].nonNullKnown);
        QVERIFY(!generated->columns[2].derbyIdentityAlways && generated->columns[2].derbyGeneratedExpression);
        const auto flexible = catalog.findTable(names, {"FLEXIBLE_ID"});
        QVERIFY(flexible && flexible->columns.size() == 3);
        QVERIFY(!flexible->columns[0].derbyIdentityAlways && !flexible->columns[2].derbyIdentityAlways);
        const auto checks = [&](const MetadataCatalog& current) {
            const auto accepted = compile(Dialect::Derby,
                "INSERT INTO GENERATED_ONLY (id, quantity, scaled) VALUES (DEFAULT, 2, DEFAULT); "
                "INSERT INTO FLEXIBLE_ID (id, quantity) VALUES (3, 2);", {}, &current, names);
            QVERIFY2(accepted->ok(), dumpModel(*accepted).c_str());
            for (const auto sql : {"INSERT INTO GENERATED_ONLY (id, quantity) VALUES (1, 2)",
                                   "UPDATE GENERATED_ONLY SET scaled=12",
                                   "MERGE INTO GENERATED_ONLY d USING SOURCE_ROWS s ON d.id=s.id "
                                   "WHEN MATCHED THEN UPDATE SET scaled=s.quantity"}) {
                const auto rejected = compile(Dialect::Derby, sql, {}, &current, names);
                QVERIFY(std::any_of(rejected->diagnostics.cbegin(), rejected->diagnostics.cend(),
                    [](const auto& error) {
                        return error.code == DiagnosticCode::InvalidQueryShape &&
                               error.message.find("accepts only DEFAULT") != std::string::npos;
                    }));
            }
        };
        checks(catalog);

        MetadataStore store(directory.filePath("metadata.sqlite"));
        store.replace(*snapshot);
        const auto cached = store.load(snapshot->key);
        QVERIFY(cached && !cached->verified);
        const auto row = std::find_if(cached->objects.cbegin(), cached->objects.cend(),
            [](const auto& object) { return object.name == "FLEXIBLE_ID"; });
        QVERIFY(row != cached->objects.cend());
        QCOMPARE(row->columns[0].derbyGeneration, DerbyColumnGeneration::IdentityByDefault);
        QCOMPARE(row->columns[2].derbyGeneration, DerbyColumnGeneration::Unknown);
        auto restored = std::make_shared<MetadataSnapshot>(*cached);
        restored->verified = true;
        checks(MetadataCatalog(restored));

        const auto alter = database->execute("ALTER TABLE GENERATED_ONLY DROP COLUMN SCALED", {}, cancel);
        QVERIFY2(alter.error.isEmpty(), qPrintable(alter.error));
        const auto refreshed = collectMetadata(*database, profile, {}, cancel);
        QCOMPARE(refreshed.key, snapshot->key);
        store.replace(refreshed);
        const auto replaced = store.load(snapshot->key);
        QVERIFY(replaced);
        const auto after = std::find_if(replaced->objects.cbegin(), replaced->objects.cend(),
            [](const auto& object) { return object.name == "GENERATED_ONLY"; });
        QVERIFY(after != replaced->objects.cend());
        QCOMPARE(after->columns.size(), 2);
        QCOMPARE(after->columns[0].derbyGeneration, DerbyColumnGeneration::IdentityAlways);
    }

    void h2ConnectionCatalogAndAlter() {
        const auto jar = qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
        if (jar.isEmpty()) QSKIP("Set QUESAIL_JDBC_TEST_H2_JAR");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto path = directory.filePath("quesail_fixture");
        const auto token = cancellation();
        try {
            const JdbcConnectionSpec setup{jar, "org.h2.Driver", "jdbc:h2:file:" + path,
                {{"user", "sa"}}, sql::Dialect::SQLite, 5, 5};
            const auto created = connectJdbc(setup)->execute(
                "CREATE TABLE INVENTORY (ID INTEGER PRIMARY KEY, QUANTITY DECIMAL(12,3))", {}, token);
            QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
            ConnectionProfile profile;
            profile.id = "h2-fixture";
            profile.driver = DatabaseKind::H2;
            profile.tls = false;
            profile.h2File = true;
            profile.database = path + ".mv.db";
            profile.jdbcDriverJar = jar;
            profile.user = "sa";
            profile.credentialSource = CredentialSource::Passwordless;
            auto db = connectDatabase(profile);
            const auto plan = inspectQueryParameters(profile.driver,
                "SELECT CAST(? AS BIGINT), CAST(? AS VARCHAR), '?'", profile.database, "PUBLIC");
            QCOMPARE(plan.parameters.size(), 2);
            QCOMPARE(plan.parameters[0].type, QueryParameterType::Integer);
            const auto bound = bindQueryParameters(plan, {qlonglong(51), QString("武汉's")}).front();
            const auto tested = db->executeBound(bound.sql, bound.values, {}, token);
            QVERIFY2(tested.error.isEmpty(), qPrintable(tested.error));
            QCOMPARE(tested.rows[0][0].toInt(), 51);
            QCOMPARE(tested.rows[0][1].toString(), QString("武汉's"));
            QCOMPARE(tested.rows[0][2].toString(), QString("?"));
            const auto schemas = loadCatalog(*db, profile, {}, token);
            QVERIFY(std::any_of(schemas.nodes.begin(), schemas.nodes.end(),
                [](const auto& node) { return node.kind == "schema" && node.name == "PUBLIC"; }));
            const CatalogNode folder{"tables", "表", profile.database, "PUBLIC"};
            const auto tables = loadCatalog(*db, profile, folder, token);
            QCOMPARE(tables.nodes.size(), 1);
            const auto table = tables.nodes.first();
            QCOMPARE(table.name, "INVENTORY");
            auto fields = table;
            fields.kind = "columns";
            QCOMPARE(loadCatalog(*db, profile, fields, token).nodes.size(), 2);
            const auto metadata = collectMetadata(*db, profile, "PUBLIC", token);
            QVERIFY(metadata.tablesComplete && metadata.columnsComplete && metadata.usable());
            QVERIFY(metadata.typeFacts.count("DECIMAL(12,3)"));
            MetadataCatalog sqlCatalog(std::make_shared<const MetadataSnapshot>(metadata));
            const auto invalid = sql::compiler::compile(sql::compiler::Dialect::H2, "SELECT missing FROM inventory",
                {}, &sqlCatalog, {profile.database.toStdString(), "PUBLIC", sql::compiler::Dialect::H2});
            QVERIFY(!invalid->ok());
            QVERIFY(std::any_of(invalid->diagnostics.cbegin(), invalid->diagnostics.cend(), [](const auto &error) {
                return error.code == sql::compiler::DiagnosticCode::UnknownColumn;
            }));
            QVERIFY(std::any_of(metadata.objects.begin(), metadata.objects.end(), [](const auto& object) {
                return object.name == "INVENTORY" && object.columns.size() == 2;
            }));
            auto before = readTableDefinition(*db, profile, table, token);
            QCOMPARE(before.columns.first().primaryKey, 1);
            QCOMPARE(before.columns.at(1).type, "DECIMAL(12,3)");
            // A query session remains open while metadata and table design use separate helpers.
            auto second = connectDatabase(profile);
            QCOMPARE(second->execute("SELECT COUNT(*) FROM INVENTORY", {}, token).rows.first().first().toInt(), 0);
            second.reset();
            auto after = before;
            TableColumn added;
            added.name = "NOTE";
            added.type = "VARCHAR(64)";
            after.columns << added;
            const auto applied = applyTableChanges(profile, before, after, token);
            QVERIFY2(applied.error.isEmpty(), qPrintable(applied.error));
            const auto edited = readTableDefinition(*db, profile, table, token);
            QCOMPARE(edited.columns.size(), 3);
            const auto rows = db->execute(previewSql(profile, table), {}, token);
            QVERIFY2(rows.error.isEmpty(), qPrintable(rows.error));
            QVERIFY(rows.columns.contains("NOTE"));
            const auto seeded = db->execute("INSERT INTO INVENTORY(ID, QUANTITY) VALUES(1, 27)", {}, token);
            QVERIFY2(seeded.error.isEmpty(), qPrintable(seeded.error));
            PlanRequestTrace trace;
            const auto estimated = readQueryPlan(profile, "DELETE FROM INVENTORY WHERE ID=1",
                {}, token, {}, "PUBLIC", &trace);
            QCOMPARE(estimated.columns, QStringList{"PLAN"});
            QVERIFY(trace.issued && trace.received);
            QCOMPARE(trace.commands, QStringList{"EXPLAIN PLAN FOR DELETE FROM INVENTORY WHERE ID=1"});
            const auto decoded = decodeEstimatedPlan(profile.driver, estimated);
            QCOMPARE(decoded.format, QString("h2-text"));
            QVERIFY(decoded.raw.contains("DELETE"));
            QVERIFY(!decoded.complete && decoded.nodes.isEmpty());
            QCOMPARE(db->execute("SELECT COUNT(*) FROM INVENTORY", {}, token).rows.first().first().toInt(), 1);
            const auto values = readQueryPlan(profile, "VALUES (27)", {}, token);
            QCOMPARE(values.columns, QStringList{"PLAN"});
            QVERIFY(values.rows.front().front().toString().startsWith("VALUES"));

        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
    }

    void h2TcpConnection() {
        const auto jar = qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
        if (jar.isEmpty()) QSKIP("Set QUESAIL_JDBC_TEST_H2_JAR for an owned H2 fixture");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto password = QUuid::createUuid().toString(QUuid::Id128);
        const auto token = cancellation();
        const JdbcConnectionSpec setup{jar, "org.h2.Driver", "jdbc:h2:file:" + directory.filePath("owned"),
            {{"user", "sa"}, {"password", password}}, sql::Dialect::SQLite, 5, 5};
        const auto initialized = connectJdbc(setup)->execute("CREATE TABLE NDG_TCP (ID BIGINT PRIMARY KEY)", {}, token);
        QVERIFY2(initialized.error.isEmpty(), qPrintable(initialized.error));

        QProcess server;
        server.setProcessChannelMode(QProcess::MergedChannels);
        server.start(qEnvironmentVariable("QUESAIL_JAVA", "java"),
            {"-Dh2.bindAddress=127.0.0.1", "-cp", jar, "org.h2.tools.Server",
             "-tcp", "-tcpPort", "0", "-ifExists", "-baseDir", directory.path()});
        QVERIFY2(server.waitForStarted(5000), qPrintable(server.errorString()));
        const auto stop = qScopeGuard([&] {
            server.terminate();
            if (!server.waitForFinished(3000)) {
                server.kill();
                server.waitForFinished();
            }
        });
        const QRegularExpression address(R"(tcp://(?:localhost|127[.]0[.]0[.]1):([0-9]+))");
        QByteArray startup;
        QRegularExpressionMatch listening;
        QElapsedTimer deadline;
        deadline.start();
        while (deadline.elapsed() < 5000 && server.state() != QProcess::NotRunning) {
            server.waitForReadyRead(250);
            startup += server.readAll();
            listening = address.match(QString::fromUtf8(startup));
            if (listening.hasMatch()) break;
        }
        QVERIFY2(listening.hasMatch(), startup.constData());

        ConnectionProfile profile;
        profile.driver = DatabaseKind::H2;
        profile.host = "127.0.0.1";
        profile.port = listening.captured(1).toInt();
        profile.database = "./owned";
        profile.jdbcDriverJar = jar;
        profile.tls = false;
        profile.user = "sa";
        profile.password = password;
        auto db = connectDatabase(profile);
        const auto inserted = db->execute("INSERT INTO PUBLIC.NDG_TCP VALUES (42)", {}, token);
        QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));
        const auto read = db->execute("SELECT ID FROM PUBLIC.NDG_TCP", {}, token);
        QVERIFY2(read.error.isEmpty(), qPrintable(read.error));
        QCOMPARE(read.rows.value(0).value(0).toInt(), 42);
        const auto catalog = loadCatalog(*db, profile, {"tables", "表", profile.database, "PUBLIC"}, token);
        QCOMPARE(catalog.nodes.value(0).name, QString("NDG_TCP"));
    }

    void ignite2OwnedFixture() {
        const auto jar=qEnvironmentVariable("QUESAIL_TEST_IGNITE2_JAR");
        const auto port=qEnvironmentVariableIntValue("QUESAIL_TEST_IGNITE2_PORT");
        if (!port || jar.isEmpty()) QSKIP("需要独立 Ignite 2 服务和 JDBC Thin");
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Ignite2;
        profile.host="127.0.0.1";
        profile.port=port;
        profile.database="PUBLIC";
        profile.jdbcDriverJar=jar;
        profile.tls=false;
        const auto token=cancellation();
        try {
            const auto db=connectDatabase(profile);
            QCOMPARE(detectVersion(profile.driver,db->serverVersion()),DatabaseVersion::Ignite2_17);
            const auto check=[&](const QString &sql) {
                const auto result=db->execute(sql,{},token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            check("CREATE TABLE IF NOT EXISTS QUESAIL_OWNED (ID INT PRIMARY KEY, PAYLOAD BINARY, AMOUNT DECIMAL(20,2), DESCRIPTION VARCHAR)");
            const auto inserted=db->executeBound("MERGE INTO QUESAIL_OWNED (ID, PAYLOAD, AMOUNT, DESCRIPTION) VALUES (?,?,12.34,?)",
                {42,QByteArray::fromHex("00ff"),QString("自建数据")},{},token);
            QVERIFY2(inserted.error.isEmpty(),qPrintable(inserted.error));
            const auto catalog=loadCatalog(*db,profile,{},token);
            const auto publicSchema=std::find_if(catalog.nodes.cbegin(),catalog.nodes.cend(),
                [](const auto &node){return node.name=="PUBLIC";});
            QVERIFY(publicSchema!=catalog.nodes.cend());
            auto folder=*publicSchema;
            folder.kind="tables";
            const auto tables=loadCatalog(*db,profile,folder,token);
            const auto table=std::find_if(tables.nodes.cbegin(),tables.nodes.cend(),
                [](const auto &node){return node.name=="QUESAIL_OWNED";});
            QVERIFY(table!=tables.nodes.cend());
            const auto data=check(previewSql(profile,*table));
            QCOMPARE(data.rows.value(0).value(0).toInt(),42);
            QCOMPARE(data.rows.value(0).value(1).toByteArray(),QByteArray::fromHex("00ff"));
            QCOMPARE(data.rows.value(0).value(2).toString(),QString("12.34"));
            QCOMPARE(data.rows.value(0).value(3).toString(),QString("自建数据"));
            auto columns=*table;
            columns.kind="columns";
            const auto fields=loadCatalog(*db,profile,columns,token);
            QCOMPARE(fields.nodes.size(),4);
            const auto keys=db->jdbcMetadata(JdbcMetadata::PrimaryKeys,"PUBLIC","QUESAIL_OWNED",{},token);
            QVERIFY2(keys.error.isEmpty(),qPrintable(keys.error));
            QCOMPARE(keys.rows.value(0).value(keys.columns.indexOf("COLUMN_NAME")).toString(),QString("ID"));
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void accessOwnedFiles_data() {
        QTest::addColumn<QString>("format");
        QTest::newRow("MDB") << QString("MDB");
        QTest::newRow("ACCDB") << QString("ACCDB");
    }

    void accessOwnedFiles() {
        QFETCH(QString,format);
        const auto jar = qEnvironmentVariable("QUESAIL_TEST_ACCESS_JAR");
        const auto file = qEnvironmentVariable(QString("QUESAIL_TEST_ACCESS_%1").arg(format).toLatin1());
        if (jar.isEmpty() || file.isEmpty()) QSKIP("需要 UCanAccess 和自建 Access 文件");
        ConnectionProfile profile;
        profile.driver=DatabaseKind::Access;
        profile.jdbcDriverJar=jar;
        profile.database=file;
        profile.readOnly=true;
        profile.tls=false;
        const auto token=cancellation();
        QFile databaseFile(file);
        QVERIFY(databaseFile.open(QIODevice::ReadOnly));
        const auto original=databaseFile.readAll();
        databaseFile.close();
        try {
            const auto db=connectDatabase(profile);
            QCOMPARE(detectVersion(profile.driver,db->serverVersion()),
                     format=="MDB" ? DatabaseVersion::AccessMdb : DatabaseVersion::AccessAccdb);
            QCOMPARE(db->transactionState(),TransactionState::Unavailable);
            const auto root=loadCatalog(*db,profile,{},token);
            QCOMPARE(root.nodes.size(),2);
            const auto tables=loadCatalog(*db,profile,root.nodes.value(0),token);
            QVERIFY2(tables.error.isEmpty(),qPrintable(tables.error));
            const auto table=std::find_if(tables.nodes.cbegin(),tables.nodes.cend(),
                [](const auto &node){ return node.name.compare("OwnedOrders",Qt::CaseInsensitive)==0; });
            QVERIFY(table!=tables.nodes.cend());
            const auto orders=db->execute(previewSql(profile,*table),{},token);
            QVERIFY2(orders.error.isEmpty(),qPrintable(orders.error));
            QCOMPARE(orders.rows.size(),1);
            QCOMPARE(orders.rows.first().value(0).toInt(),42);
            QCOMPARE(orders.rows.first().value(1).toString(),QString("12345.6789"));
            QVERIFY(orders.rows.first().value(2).toString().startsWith("2026-01-03"));
            const auto bound=db->executeBound("SELECT id FROM OwnedOrders WHERE id=?", {42}, {}, token);
            QVERIFY2(bound.error.isEmpty(),qPrintable(bound.error));
            QCOMPARE(bound.rows.first().value(0).toInt(),42);
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,db->execute("UPDATE OwnedOrders SET amount=0",{},token));
            QVERIFY_THROWS_EXCEPTION(std::runtime_error,db->execute("SELECT id INTO copied FROM OwnedOrders",{},token));
            auto columns=*table;
            columns.kind="columns";
            const auto fields = loadCatalog(*db,profile,columns,token);
            QVERIFY2(fields.error.isEmpty(),qPrintable(fields.error));
            QCOMPARE(fields.nodes.size(),3);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
        QVERIFY(databaseFile.open(QIODevice::ReadOnly));
        QCOMPARE(databaseFile.readAll(),original);
    }

    void spannerOwnedDialects_data() {
        QTest::addColumn<bool>("postgres");
        QTest::newRow("GoogleSQL") << false;
        QTest::newRow("PostgreSQL") << true;
    }

    void spannerOwnedDialects() {
        QFETCH(bool,postgres);
        const auto port = qEnvironmentVariableIntValue(postgres ? "QUESAIL_TEST_SPANNER_PG_PORT" : "QUESAIL_TEST_SPANNER_PORT");
        const auto jar = qEnvironmentVariable("QUESAIL_TEST_SPANNER_JAR");
        if (!port || jar.isEmpty()) QSKIP("需要对应方言的自建 Spanner 模拟器和官方 JDBC JAR");
        ConnectionProfile p;
        p.id = postgres ? "spanner-pg-owned" : "spanner-google-owned";
        p.driver = postgres ? DatabaseKind::SpannerPostgres : DatabaseKind::Spanner;
        p.host = "127.0.0.1";
        p.port = port;
        p.database = QString("projects/quesail-owned/instances/owned-instance/databases/owned-%1").arg(postgres ? "postgres" : "google");
        p.tls = false;
        p.jdbcDriverJar = jar;
        p.credentialSource = CredentialSource::Passwordless;
        p.advanced.connectTimeout = 12;
        const auto token = cancellation();
        try {
            auto db = connectDatabase(p);
            QCOMPARE(db->serverVersion(),postgres ? QString("Cloud Spanner PostgreSQL") : QString("Cloud Spanner GoogleSQL"));
            const auto run = [&](const QString &sql, const QVector<QVariant> &args = {}, QueryLimits limits = {}) {
                const auto result = args.isEmpty() ? db->execute(sql,limits,token) : db->executeBound(sql,args,limits,token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            const auto name = "navowned" + QUuid::createUuid().toString(QUuid::Id128).left(12);
            const QString spec = postgres
                ? " (id bigint PRIMARY KEY, amount numeric, payload bytea, note varchar(80))"
                : " (id INT64 NOT NULL, amount NUMERIC, payload BYTES(MAX), note STRING(80)) PRIMARY KEY(id)";
            run("CREATE TABLE " + name + spec);
            QScopeGuard cleanup([&] { try { db->execute("DROP TABLE " + name,{},cancellation()); } catch (...) {} });
            const auto insert = "INSERT INTO " + name + " (id,amount,payload,note) VALUES (?,CAST(? AS NUMERIC),?,?)";
            const auto payload = QByteArray::fromHex("0080ff1142");
            run(insert,{1,"12345678901234567890.123456789",payload,"自建测试"});
            const auto namespaces = loadCatalog(*db,p,{"connection","Spanner",p.database},token);
            const auto current = std::find_if(namespaces.nodes.cbegin(),namespaces.nodes.cend(),[&](const auto &node) {
                return node.schema == (postgres ? QString("public") : QString{});
            });
            QVERIFY(current!=namespaces.nodes.cend());
            auto folder = *current;
            folder.kind = "tables";
            const auto tables = loadCatalog(*db,p,folder,token);
            const auto table = std::find_if(tables.nodes.cbegin(),tables.nodes.cend(),[&](const auto &node) {
                return node.object == name;
            });
            QVERIFY(table!=tables.nodes.cend());
            const auto result = run(previewSql(p,*table));
            QCOMPARE(result.rows.size(),1);
            QCOMPARE(result.rows[0][1].toString(),QString("12345678901234567890.123456789"));
            QCOMPARE(result.rows[0][2].toByteArray(),payload);
            QCOMPARE(result.rows[0][3].toString(),QString("自建测试"));
            const auto columns = readTableDefinition(*db,p,*table,token);
            QCOMPARE(columns.columns.size(),4);
            QCOMPARE(columns.columns[0].primaryKey,1);
            QVERIFY(db->transaction(TransactionAction::Begin,token).error.isEmpty());
            run(insert,{2,"2.456",payload,"rollback"});
            QVERIFY(db->transaction(TransactionAction::Rollback,token).error.isEmpty());
            QCOMPARE(run("SELECT count(*) FROM " + name).rows[0][0].toInt(),1);
            const auto clipped = run("SELECT note FROM " + name,{}, {1,4096,2});
            QVERIFY(clipped.cellTruncated);
            auto wrong = p;
            wrong.driver = postgres ? DatabaseKind::Spanner : DatabaseKind::SpannerPostgres;
            QString mismatch;
            try { connectDatabase(wrong); }
            catch (const std::runtime_error &error) { mismatch = QString::fromUtf8(error.what()); }
            QVERIFY2(mismatch.contains("数据库方言"),qPrintable(mismatch));
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void irisOwnedNamespace() {
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_IRIS_PORT");
        const auto jar = qEnvironmentVariable("QUESAIL_TEST_IRIS_JAR");
        QFile secret(qEnvironmentVariable("QUESAIL_TEST_IRIS_PASSWORD_FILE"));
        if (!port || jar.isEmpty() || !secret.open(QIODevice::ReadOnly))
            QSKIP("需要自建 IRIS 服务、官方 JDBC JAR 和临时凭据文件");
        ConnectionProfile p;
        p.driver = DatabaseKind::Iris;
        p.id = "iris-owned";
        p.host = "127.0.0.1";
        p.port = port;
        p.database = "USER";
        p.user = "_SYSTEM";
        p.password = QString::fromUtf8(secret.readAll()).trimmed();
        p.jdbcDriverJar = jar;
        p.tls = false;
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(p);
            QCOMPARE(detectVersion(p.driver,db->serverVersion()),DatabaseVersion::Iris2026);
            const auto checked = [&](const QString &sql, const QVector<QVariant>& args = {}) {
                const auto result = args.isEmpty() ? db->execute(sql,{},token) : db->executeBound(sql,args,{},token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            QCOMPARE(checked("SELECT $NAMESPACE").rows.value(0).value(0).toString(),p.database);
            const auto suffix = QUuid::createUuid().toString(QUuid::Id128).left(10);
            const auto tableName = "NavOwnedRows" + suffix;
            const auto table = "SQLUser." + tableName;
            const auto restricted = "NavRead" + suffix;
            const auto readerPassword = "Nv0" + QUuid::createUuid().toString(QUuid::Id128).left(22);
            QScopeGuard cleanup([&] {
                try { db->execute("DROP USER " + restricted,{},cancellation()); } catch (...) {}
                try { db->execute("DROP TABLE " + table,{},cancellation()); } catch (...) {}
            });
            checked("CREATE TABLE " + table +
                    " (itemId INTEGER PRIMARY KEY, amount DECIMAL(20,4), rawBits LONGVARBINARY, note VARCHAR(100))");
            const auto insert = "INSERT INTO " + table + " (itemId,amount,rawBits,note) VALUES (?,CAST(? AS DECIMAL(20,4)),?,?)";
            const auto bytes = QByteArray::fromHex("0000ff8011");
            checked(insert,{1,"123456789012345.1234",bytes,"Quesail 中文"});
            const CatalogNode ns{"connection","IRIS",p.database};
            const auto list = loadCatalog(*db,p,ns,token);
            const auto schema = std::find_if(list.nodes.cbegin(),list.nodes.cend(),[](const auto &n) {
                return n.schema.compare("SQLUser",Qt::CaseInsensitive)==0;
            });
            QVERIFY(schema!=list.nodes.cend());
            auto folder = *schema;
            folder.kind = "tables";
            const auto objects = loadCatalog(*db,p,folder,token);
            const auto match = std::find_if(objects.nodes.cbegin(),objects.nodes.cend(),[&](const auto &n) {
                return n.object.compare(tableName,Qt::CaseInsensitive)==0;
            });
            QVERIFY(match!=objects.nodes.cend());
            auto preview = checked(previewSql(p,*match));
            QCOMPARE(preview.rows.size(),1);
            QCOMPARE(preview.rows[0][1].toString(),QString("123456789012345.1234"));
            QCOMPARE(preview.rows[0][2].toByteArray(),bytes);
            QCOMPARE(preview.rows[0][3].toString(),QString("Quesail 中文"));
            const auto fields = readTableDefinition(*db,p,*match,token);
            QVERIFY(fields.detailsLoaded);
            QCOMPARE(fields.columns.size(),4);
            QCOMPARE(fields.columns.first().primaryKey,1);
            const auto metadata = collectMetadata(*db,p,{},token);
            QVERIFY(metadata.searchPath.contains("SQLUSER",Qt::CaseInsensitive));
            QVERIFY(db->transaction(TransactionAction::Begin,token).error.isEmpty());
            checked(insert,{2,"1.1250",bytes,"rollback"});
            QVERIFY(db->transaction(TransactionAction::Rollback,token).error.isEmpty());
            QCOMPARE(checked("SELECT COUNT(*) FROM " + table).rows[0][0].toInt(),1);
            checked("CREATE USER " + restricted + " IDENTIFIED BY '" + readerPassword + "'");
            checked("GRANT SELECT ON " + table + " TO " + restricted);
            auto reader = p;
            reader.user = restricted;
            reader.password = readerPassword;
            auto ro = connectDatabase(reader);
            QCOMPARE(ro->execute(previewSql(p,*match),{},token).rows.size(),1);
            const auto permitted = loadCatalog(*ro,reader,folder,token);
            QVERIFY(std::any_of(permitted.nodes.cbegin(),permitted.nodes.cend(),[&](const auto &n) {
                return n.object.compare(tableName,Qt::CaseInsensitive)==0;
            }));
            QString denied;
            try {
                denied = ro->execute("DELETE FROM " + table,{},token).error;
            } catch (const std::runtime_error &error) {
                denied = QString::fromUtf8(error.what());
            }
            QVERIFY2(denied.contains("Privilege violation",Qt::CaseInsensitive),qPrintable(denied));
            reader.database = "NAV_OWNED_NONEXISTENT";
            QVERIFY_EXCEPTION_THROWN(connectDatabase(reader),std::runtime_error);
            p.driver = DatabaseKind::Cache;
            QVERIFY_EXCEPTION_THROWN(connectDatabase(p),std::runtime_error);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void neo4jOwnedFixture() {
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_NEO4J_PORT");
        const auto jar = qEnvironmentVariable("QUESAIL_TEST_NEO4J_JAR");
        const auto password = qEnvironmentVariable("QUESAIL_TEST_NEO4J_PASSWORD");
        if (!port || jar.isEmpty() || password.isEmpty()) QSKIP("需要项目自建 Neo4j Bolt 服务和官方 JDBC Bundle");
        ConnectionProfile p;
        p.driver = DatabaseKind::Neo4j;
        p.id = "neo4j-owned-fixture";
        p.host = "127.0.0.1";
        p.port = port;
        p.database = "neo4j";
        p.user = "neo4j";
        p.password = password;
        p.jdbcDriverJar = jar;
        p.tls = false;
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(p);
            QCOMPARE(detectVersion(p.driver,db->serverVersion()),DatabaseVersion::Neo4j5);
            const auto label = "QuesailOwned_" + QUuid::createUuid().toString(QUuid::Id128).left(12);
            const auto checked = [&](const QString &cypher, QueryLimits limits={}) {
                const auto result = db->execute(cypher,limits,token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                return result;
            };
            checked("CREATE (a:" + label + " {name:'自建节点', precise:9007199254740993})-[:QUESAIL_LINK {score:3}]->(:" + label + ")");
            QScopeGuard cleanup([&] {
                try { db->execute("MATCH (n:" + label + ") DETACH DELETE n",{},cancellation()); }
                catch (...) {}
            });
            auto rows = checked("MATCH p=(a:" + label + ")-[r:QUESAIL_LINK]->(b) RETURN a, r, p, a.precise, [1, 2] AS items");
            QCOMPARE(rows.rows.size(),1);
            QCOMPARE(rows.columnTypes.mid(0,3),QStringList({"NODE","RELATIONSHIP","PATH"}));
            const auto node = QJsonDocument::fromJson(rows.rows[0][0].toString().toUtf8()).object();
            const auto relationship = QJsonDocument::fromJson(rows.rows[0][1].toString().toUtf8()).object();
            const auto path = QJsonDocument::fromJson(rows.rows[0][2].toString().toUtf8()).object();
            QVERIFY(!node["id"].toString().isEmpty());
            QCOMPARE(node["properties"].toObject()["name"].toString(),QString("自建节点"));
            QCOMPARE(relationship["source"].toString(),node["id"].toString());
            QCOMPARE(relationship["type"].toString(),QString("QUESAIL_LINK"));
            QCOMPARE(path["nodes"].toArray().size(),2);
            QCOMPARE(path["relationships"].toArray().size(),1);
            QCOMPARE(rows.rows[0][3].toString(),QString("9007199254740993"));
            QCOMPARE(rows.rows[0][4].toString(),QString("[1,2]"));
            const auto capped = checked("UNWIND range(1,200) AS number RETURN number",{128,64*1024,1024});
            QCOMPARE(capped.rows.size(),128);
            QVERIFY(capped.truncated);
            QVERIFY(checked("RETURN '" + QString(300,QChar(0x957f)) + "' AS value",{2,2048,32}).cellTruncated);
            const auto catalogs = loadCatalog(*db,p,{},token);
            QVERIFY2(catalogs.error.isEmpty(),qPrintable(catalogs.error));
            const auto catalog = std::find_if(catalogs.nodes.cbegin(),catalogs.nodes.cend(),[](const auto &n) { return n.database=="neo4j"; });
            QVERIFY(catalog!=catalogs.nodes.cend());
            const auto folders = loadCatalog(*db,p,*catalog,token);
            QCOMPARE(folders.nodes.size(),2);
            const auto labels = loadCatalog(*db,p,folders.nodes.first(),token);
            QVERIFY2(labels.error.isEmpty(),qPrintable(labels.error));
            const auto object = std::find_if(labels.nodes.cbegin(),labels.nodes.cend(),[&](const auto &n) { return n.object==label; });
            QVERIFY(object!=labels.nodes.cend());
            QCOMPARE(checked(previewSql(p,*object)).rows.size(),2);
            const auto types = loadCatalog(*db,p,folders.nodes.last(),token);
            QVERIFY(std::any_of(types.nodes.cbegin(),types.nodes.cend(),[](const auto &n) { return n.object=="QUESAIL_LINK"; }));
            QueryService service;
            QSignalSpy completed(&service,&QueryService::completed);
            QVERIFY(service.run(p,"MATCH (n:" + label + ") RETURN n LIMIT 1"));
            QTRY_COMPARE_WITH_TIMEOUT(completed.count(),1,15000);
            const auto outcome = qvariant_cast<QueryOutcome>(completed.first().value(0));
            QVERIFY2(outcome.result.error.isEmpty(),qPrintable(outcome.result.error));
            QCOMPARE(outcome.result.columnTypes,QStringList({"NODE"}));
            auto readProfile = p;
            readProfile.readOnly = true;
            const auto read = connectDatabase(readProfile);
            QCOMPARE(read->execute("RETURN 7",{},token).rows.value(0).value(0).toInt(),7);
            QVERIFY_EXCEPTION_THROWN(read->execute("CREATE (:" + label + ")",{},token),std::runtime_error);
        } catch (const std::exception &error) { QFAIL(error.what()); }
    }

    void hiveKerberosOwnedFixture() {
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_HIVE_KRB_PORT");
        const auto java = qEnvironmentVariable("QUESAIL_TEST_HIVE_KRB_JAVA");
        const auto config = qEnvironmentVariable("QUESAIL_TEST_HIVE_KRB_CONFIG");
        const auto jar = qEnvironmentVariable("QUESAIL_TEST_HIVE_JAR");
        if (!port || java.isEmpty() || config.isEmpty() || jar.isEmpty() || !qEnvironmentVariableIsSet("KRB5CCNAME"))
            QSKIP("需要项目自建 Hive Kerberos 服务、Java 17 和临时票据缓存");
        ConnectionProfile p;
        p.driver = DatabaseKind::Hive;
        p.host = "localhost";
        p.port = port;
        p.database = "default";
        p.tls = false;
        p.jdbcDriverJar = jar;
        p.hivePrincipal = "hive/localhost@QUESAIL.TEST";
        p.hiveJava = java;
        p.hiveKrb5Config = config;
        try {
            const auto db = connectDatabase(p);
            const auto result = db->execute("SELECT logged_in_user()",{},cancellation());
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            QCOMPARE(result.rows.value(0).value(0).toString(),QString("quesail_fixture"));
            auto noJava = p;
            noJava.hiveJava.clear();
            QVERIFY_EXCEPTION_THROWN(connectDatabase(noJava),std::runtime_error);
            auto wrongPrincipal = p;
            wrongPrincipal.hivePrincipal = "hive/wrong.example@QUESAIL.TEST";
            QVERIFY_EXCEPTION_THROWN(connectDatabase(wrongPrincipal),std::runtime_error);
        } catch (const std::exception &error) { QFAIL(error.what()); }
    }

    void hiveThriftOwnedFixture_data() {
        QTest::addColumn<QByteArray>("portVariable");
        QTest::addColumn<bool>("spark");
        QTest::addColumn<QString>("httpPath");
        QTest::newRow("hive-binary") << QByteArray("QUESAIL_TEST_HIVE_PORT") << false << QString{};
        QTest::newRow("hive-http") << QByteArray("QUESAIL_TEST_HIVE_HTTP_PORT") << false << QString("quesail/hive");
        QTest::newRow("spark-binary") << QByteArray("QUESAIL_TEST_SPARK_THRIFT_PORT") << true << QString{};
    }

    void hiveThriftOwnedFixture() {
        QFETCH(QByteArray, portVariable);
        QFETCH(bool, spark);
        QFETCH(QString, httpPath);
        const auto port = qEnvironmentVariableIntValue(portVariable);
        const auto jar = qEnvironmentVariable("QUESAIL_TEST_HIVE_JAR");
        if (!port || jar.isEmpty()) QSKIP("需要项目自建 Thrift Server 和官方 Hive JDBC standalone JAR");
        ConnectionProfile p;
        p.driver = spark ? DatabaseKind::SparkSql : DatabaseKind::Hive;
        p.host = "127.0.0.1";
        p.port = port;
        p.user = "quesail_fixture";
        p.database = "default";
        p.hiveHttpPath = httpPath;
        p.jdbcDriverJar = jar;
        p.tls = false;
        const auto token = cancellation();
        try {
            const auto db = connectDatabase(p);
            QCOMPARE(detectVersion(p.driver,db->serverVersion()),spark ? DatabaseVersion::Spark3_5 : DatabaseVersion::Hive4);
            QCOMPARE(db->transactionState(),TransactionState::Unavailable);
            const auto checked = [&](const QString &sql, QueryLimits limits=QueryLimits{}) {
                try {
                    const auto result = db->execute(sql,limits,token);
                    if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
                    return result;
                } catch (const std::exception &error) {
                    throw std::runtime_error(sql.toStdString() + ": " + error.what());
                }
            };
            auto current = checked("SELECT current_database()");
            QCOMPARE(current.rows.value(0).value(0).toString(),QString("default"));
            const auto schema = "quesail_owned_" + QUuid::createUuid().toString(QUuid::Id128).left(12);
            checked("CREATE DATABASE " + schema);
            QScopeGuard cleanup([&] {
                try {
                    if (db->healthy()) db->execute("DROP DATABASE IF EXISTS " + schema + " CASCADE",{},cancellation());
                } catch (...) {}
            });
            applyQuerySchema(*db,p,schema,token);
            current = checked("SELECT current_database()");
            QCOMPARE(current.rows.value(0).value(0).toString(),schema);
            checked("CREATE TABLE partitioned (id BIGINT, amount DECIMAL(20,6)) PARTITIONED BY (region STRING) STORED AS PARQUET");
            checked("ALTER TABLE partitioned ADD PARTITION (region='fixture')");
            checked("CREATE VIEW fixture_view AS SELECT id FROM partitioned");
            if (spark) {
                QCOMPARE(checked("SHOW CATALOGS").rows.value(0).value(0).toString(),QString("spark_catalog"));
                checked("CREATE TEMPORARY VIEW fixture_temp AS SELECT 7 AS id");
                QCOMPARE(checked("SELECT id FROM fixture_temp").rows.value(0).value(0).toLongLong(),7);
                const auto second = connectDatabase(p);
                QVERIFY_EXCEPTION_THROWN(second->execute("SELECT id FROM fixture_temp",{},token),std::runtime_error);
            }
            CatalogNode node;
            const auto catalogs = loadCatalog(*db,p,node,token);
            QVERIFY2(catalogs.error.isEmpty(),qPrintable(catalogs.error));
            const auto found = std::find_if(catalogs.nodes.cbegin(),catalogs.nodes.cend(),[&](const auto &entry) {
                return entry.kind == "schema" && entry.schema == schema;
            });
            QVERIFY(found != catalogs.nodes.cend());
            node = *found;
            node.kind = "tables";
            const auto tables = loadCatalog(*db,p,node,token);
            QVERIFY2(tables.error.isEmpty(),qPrintable(tables.error));
            QCOMPARE(tables.nodes.size(),1);
            QCOMPARE(tables.nodes.first().object,QString("partitioned"));
            node.kind = "views";
            const auto views = loadCatalog(*db,p,node,token);
            QVERIFY2(views.error.isEmpty(),qPrintable(views.error));
            QCOMPARE(views.nodes.size(),1);
            QCOMPARE(views.nodes.first().object,QString("fixture_view"));
            const auto &table = tables.nodes.first();
            QVERIFY(checked(definitionSql(p,table)).rows.value(0).value(0).toString().contains("CREATE",Qt::CaseInsensitive));
            QVERIFY(checked(previewSql(p,table)).rows.isEmpty());
            const auto children = loadCatalog(*db,p,table,token);
            QVERIFY2(children.error.isEmpty(),qPrintable(children.error));
            QCOMPARE(children.nodes.size(),2);
            const auto fields = loadCatalog(*db,p,children.nodes.first(),token);
            QVERIFY2(fields.error.isEmpty(),qPrintable(fields.error));
            QCOMPARE(fields.nodes.size(),3);
            QCOMPARE(fields.nodes[1].detail,QString("decimal(20,6)"));
            const auto partitions = loadCatalog(*db,p,children.nodes.last(),token);
            QVERIFY2(partitions.error.isEmpty(),qPrintable(partitions.error));
            QCOMPARE(partitions.nodes.size(),1);
            QCOMPARE(partitions.nodes.first().name,QString("region=fixture"));
            const auto values = db->executeBound("SELECT CAST(? AS DECIMAL(20,6)), ?, unhex('00ff')",
                {QString("12345678901234.123456"),QString("测'试")},{},token);
            QVERIFY2(values.error.isEmpty(),qPrintable(values.error));
            QCOMPARE(values.rows[0][0].toString(),QString("12345678901234.123456"));
            QCOMPARE(values.rows[0][1].toString(),QString("测'试"));
            QCOMPARE(values.rows[0][2].toByteArray(),QByteArray::fromHex("00ff"));
            const auto capped = checked("SELECT repeat('a',400)",{1,8192,32});
            QVERIFY(capped.cellTruncated);
            if (spark) {
                const auto stop = cancellation();
                std::jthread cancelQuery([stop] {
                    QThread::msleep(200);
                    stop->store(true);
                });
                const auto cancelled = db->execute("SELECT count(*) FROM range(0,1000000000) WHERE pmod(hash(id),7)=1",{},stop);
                QVERIFY(cancelled.cancelled);
                QCOMPARE(checked("SELECT 42").rows[0][0].toLongLong(),42);
                auto wrongProfile = p;
                wrongProfile.driver = DatabaseKind::Hive;
                QVERIFY_EXCEPTION_THROWN(connectDatabase(wrongProfile),std::runtime_error);
            }
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void trinoParametricIntervals() {
        const auto jar = qEnvironmentVariable("QUESAIL_TEST_TRINO_484_JAR");
        bool configured = false;
        const auto port = qEnvironmentVariableIntValue("QUESAIL_TEST_TRINO_484_PORT", &configured);
        if (jar.isEmpty() || !configured) QSKIP("Set an official Trino 484 JDBC jar and a disposable loopback server");
        QVERIFY(port > 0 && port <= 65535);
        try {
            ConnectionProfile profile;
            profile.driver = DatabaseKind::Trino;
            profile.host = "127.0.0.1";
            profile.port = port;
            profile.user = "quesail";
            profile.tls = false;
            profile.jdbcDriverJar = jar;
            profile.credentialSource = CredentialSource::Passwordless;
            const auto frontend = compilerProfileFor(profile.driver);
            QVERIFY(frontend);
            auto db = connectDatabase(profile);
            QCOMPARE(db->serverVersion(), QStringLiteral("484"));
            sql::compiler::LanguageOptions language;
            language.extension = frontend->extension;
            language.nativeProductVersion = sql::compiler::parseEngineVersion(db->serverVersion().toStdString());
            const auto parsed = sql::compiler::compile(frontend->dialect,
                "SELECT INTERVAL '1.123456789012' SECOND(13,12) AS precise_interval", language);
            QVERIFY2(parsed->ok(), parsed->diagnostics.empty() ? "" : parsed->diagnostics.front().message.c_str());
            const auto emitted = sql::compiler::generateSql(parsed->model, *frontend);
            QVERIFY(emitted.ok());
            QueryService service;
            QSignalSpy completed(&service, &QueryService::completed);
            QVERIFY(service.run(profile, QString::fromStdString(emitted.sql)));
            QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, 10000);
            const auto outcome = qvariant_cast<QueryOutcome>(completed.first().first());
            QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
            QCOMPARE(outcome.result.rows.size(), 1);
            QCOMPARE(outcome.result.rows.front().front().toString(), QStringLiteral("0 00:00:01.123456789012"));
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void trinoOwnedIntegration_data() {
        QTest::addColumn<QString>("product");
        QTest::newRow("trino") << QString("TRINO");
        QTest::newRow("prestosql") << QString("PRESTOSQL");
    }

    void trinoOwnedIntegration() {
        QFETCH(QString, product);
        const auto prefix = QString("QUESAIL_TEST_%1").arg(product).toLatin1();
        const auto port = qEnvironmentVariableIntValue(prefix + "_PORT");
        const auto jar = qEnvironmentVariable(prefix + "_JAR");
        if (!port || jar.isEmpty()) QSKIP("需要独立分析引擎和官方 JDBC JAR");
        const bool trino = product == "TRINO";
        ConnectionProfile profile;
        profile.driver = trino ? DatabaseKind::Trino : DatabaseKind::PrestoSql;
        profile.host = "127.0.0.1";
        profile.port = port;
        profile.user = "quesail";
        profile.database = "tpch";
        profile.jdbcDriverJar = jar;
        profile.tls = false;
        try {
            const auto db = connectDatabase(profile);
            const auto token = cancellation();
            QCOMPARE(detectVersion(profile.driver,db->serverVersion()),
                     trino ? DatabaseVersion::TrinoModern : DatabaseVersion::PrestoSql350);
            const auto find = [](const CatalogResult &result,const QString &name) {
                return std::find_if(result.nodes.cbegin(),result.nodes.cend(),[&](const auto &node) { return node.name == name; });
            };
            const auto catalogs = loadCatalog(*db,profile,{},token);
            QVERIFY2(catalogs.error.isEmpty(),qPrintable(catalogs.error));
            const auto catalog = find(catalogs,"tpch");
            QVERIFY(catalog != catalogs.nodes.cend());
            const auto schemas = loadCatalog(*db,profile,*catalog,token);
            QVERIFY2(schemas.error.isEmpty(),qPrintable(schemas.error));
            const auto tiny = find(schemas,"tiny");
            QVERIFY(tiny != schemas.nodes.cend());
            auto folder = *tiny;
            folder.kind = "tables";
            const auto tables = loadCatalog(*db,profile,folder,token);
            QVERIFY2(tables.error.isEmpty(),qPrintable(tables.error));
            const auto orders = find(tables,"orders");
            QVERIFY(orders != tables.nodes.cend());
            auto columns = *orders;
            columns.kind = "columns";
            const auto fields = loadCatalog(*db,profile,columns,token);
            QVERIFY2(fields.error.isEmpty(),qPrintable(fields.error));
            QVERIFY(find(fields,"orderkey") != fields.nodes.cend());
            const auto preview = db->execute(previewSql(profile,*orders),{2},token);
            QVERIFY2(preview.error.isEmpty(),qPrintable(preview.error));
            QVERIFY(preview.truncated);
            QCOMPARE(preview.rows.size(),2);
            applyQuerySchema(*db,profile,"tiny",token);
            {
                const auto snapshot = std::make_shared<const MetadataSnapshot>(collectMetadata(*db, profile, "tiny", token));
                QVERIFY(snapshot->usable());
                const auto frontend = compilerProfileFor(profile.driver);
                QVERIFY(frontend);
                using sql::compiler::SqlExtension;
                QCOMPARE(frontend->extension, trino ? SqlExtension::None : SqlExtension::PrestoSql);
                sql::compiler::LanguageOptions language;
                language.extension = frontend->extension;
                const MetadataCatalog sqlCatalog(snapshot);
                const sql::compiler::NameResolutionContext names{"tpch", "tiny", frontend->dialect};
                using CatalogObjectKind = sql::compiler::CatalogObjectKind;
                const auto schemas = sqlCatalog.listObjects(names, CatalogObjectKind::Schema, 200);
                QVERIFY(std::any_of(schemas.begin(), schemas.end(), [](const auto &entry) { return entry.name == "tiny"; }));
                const auto catalogs = sqlCatalog.listObjects({"", "", frontend->dialect}, CatalogObjectKind::Database, 200);
                QVERIFY(std::any_of(catalogs.begin(), catalogs.end(), [](const auto &entry) { return entry.name == "tpch"; }));
                const auto query = QStringLiteral("SELECT ORDERKEY FROM tpch.tiny.orders ORDER BY orderkey OFFSET 1 LIMIT 2");
                const auto compiled = sql::compiler::compile(frontend->dialect, query.toStdString(), language, &sqlCatalog, names);
                QVERIFY(compiled->ok());
                const auto generated = sql::compiler::generateSql(compiled->model, *frontend);
                QVERIFY(generated.ok());
                const auto result = db->execute(query, {}, token);
                QVERIFY2(result.error.isEmpty(), qPrintable(result.error));
                QueryService replay;
                QSignalSpy completed(&replay, &QueryService::completed);
                QVERIFY(replay.run(profile, QString::fromStdString(generated.sql)));
                QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, 10000);
                const auto outcome = qvariant_cast<QueryOutcome>(completed.first().first());
                QVERIFY2(outcome.result.error.isEmpty(), qPrintable(outcome.result.error));
                QCOMPARE(outcome.result.rows, result.rows);
                const auto validation = sql::compiler::compile(frontend->dialect,
                    "EXPLAIN (FORMAT JSON, TYPE VALIDATE) SELECT orderkey FROM tpch.tiny.orders",
                    language, &sqlCatalog, names);
                QVERIFY(validation->ok());
                const auto validationSql = sql::compiler::generateSql(validation->model, *frontend);
                QVERIFY(validationSql.ok());
                completed.clear();
                QVERIFY(replay.run(profile, QString::fromStdString(validationSql.sql)));
                QTRY_COMPARE_WITH_TIMEOUT(completed.size(), 1, 10000);
                const auto validationResult = qvariant_cast<QueryOutcome>(completed.first().first());
                QVERIFY2(validationResult.result.error.isEmpty(), qPrintable(validationResult.result.error));
                QCOMPARE(validationResult.result.rows.size(), 1);
                QVERIFY(validationResult.result.rows.front().front().toBool());
                const auto runCompiled = [&](const QString &text) {
                    const auto compiled = sql::compiler::compile(frontend->dialect, text.toStdString(), language, &sqlCatalog, names);
                    if (!compiled->ok()) throw std::runtime_error(compiled->diagnostics.front().message);
                    const auto native = sql::compiler::generateSql(compiled->model, *frontend);
                    if (!native.ok()) throw std::runtime_error(native.diagnostics.front().message);
                    const auto dialect = scriptDialect(profile.driver);
                    const auto spans = sql::splitStatements(native.sql, dialect);
                    if (spans.size() != 1) throw std::runtime_error("expected one Trino family statement");
                    const auto command = sql::statementSource(native.sql, spans.front(), dialect);
                    return db->execute(QString::fromUtf8(command.data(), qsizetype(command.size())), {}, token);
                };
                const auto catalogResult = runCompiled("SHOW CATALOGS LIKE 'tp%' ESCAPE '!'");
                QVERIFY2(catalogResult.error.isEmpty(), qPrintable(catalogResult.error));
                QVERIFY(std::any_of(catalogResult.rows.cbegin(), catalogResult.rows.cend(), [](const auto &row) {
                    return row.value(0).toString() == "tpch";
                }));
                const auto showColumns = runCompiled("SHOW COLUMNS FROM tpch.tiny.orders LIKE 'orderkey'");
                QVERIFY2(showColumns.error.isEmpty(), qPrintable(showColumns.error));
                QCOMPARE(showColumns.rows.size(), 1);
                QCOMPARE(showColumns.rows.value(0).value(1).toString(), QStringLiteral("bigint"));
                const auto stats = runCompiled("SHOW STATS FOR (SELECT orderkey FROM tpch.tiny.orders WHERE orderkey <= 10)");
                QVERIFY2(stats.error.isEmpty(), qPrintable(stats.error));
                QCOMPARE(stats.rows.size(), 2);
                const auto use = runCompiled("USE tpch.sf1");
                QVERIFY2(use.error.isEmpty(), qPrintable(use.error));
                const auto session = db->execute("SHOW CREATE TABLE orders", {}, token);
                QVERIFY2(session.error.isEmpty(), qPrintable(session.error));
                QVERIFY(session.rows.value(0).value(0).toString().contains("tpch.sf1.orders"));
                const auto currentCatalog = db->jdbcMetadata(JdbcMetadata::CurrentCatalog, {}, {}, {}, token);
                const auto currentSchema = db->jdbcMetadata(JdbcMetadata::CurrentSchema, {}, {}, {}, token);
                QVERIFY2(currentCatalog.error.isEmpty(), qPrintable(currentCatalog.error));
                QVERIFY2(currentSchema.error.isEmpty(), qPrintable(currentSchema.error));
                QCOMPARE(currentCatalog.rows.value(0).value(0).toString(), QStringLiteral("tpch"));
                QCOMPARE(currentSchema.rows.value(0).value(0).toString(), QStringLiteral("sf1"));
                const auto restored = runCompiled("USE tiny");
                QVERIFY2(restored.error.isEmpty(), qPrintable(restored.error));
                const auto namespaceValues = runCompiled(trino
                    ? "SELECT CURRENT_PATH, CURRENT_CATALOG, CURRENT_SCHEMA, DATE '2026-01-02' - INTERVAL '1' DAY"
                    : "SELECT CURRENT_PATH, DATE '2026-01-02' - INTERVAL '1' DAY");
                QVERIFY2(namespaceValues.error.isEmpty(), qPrintable(namespaceValues.error));
                QCOMPARE(namespaceValues.rows.size(), 1);
                QVERIFY(!namespaceValues.rows[0][0].isNull());
                if (trino) {
                    QCOMPARE(namespaceValues.rows[0][1].toString(), QStringLiteral("tpch"));
                    QCOMPARE(namespaceValues.rows[0][2].toString(), QStringLiteral("tiny"));
                }
                QCOMPARE(namespaceValues.rows[0].back().toString(), QStringLiteral("2026-01-01"));
                const auto path = runCompiled("SET PATH tiny, tpch.sf1");
                QVERIFY2(path.error.isEmpty(), qPrintable(path.error));
                const auto pathValue = runCompiled("SELECT CURRENT_PATH");
                QVERIFY2(pathValue.error.isEmpty(), qPrintable(pathValue.error));
                QVERIFY(pathValue.rows.value(0).value(0).toString().contains("tiny"));
                QVERIFY(pathValue.rows.value(0).value(0).toString().contains("sf1"));
                const auto role = runCompiled("SET ROLE ALL");
                QVERIFY2(role.error.isEmpty(), qPrintable(role.error));
                if (trino) {
                    const auto zone = runCompiled("SET TIME ZONE INTERVAL -'08:30' HOUR TO MINUTE");
                    QVERIFY2(zone.error.isEmpty(), qPrintable(zone.error));
                    QCOMPARE(runCompiled("SELECT current_timezone()").rows.value(0).value(0).toString(), QStringLiteral("-08:30"));
                    const auto restoredZone = runCompiled("SET TIME ZONE LOCAL");
                    QVERIFY2(restoredZone.error.isEmpty(), qPrintable(restoredZone.error));
                }
                const auto parameterized = QStringLiteral("SELECT orderkey + CAST(? AS BIGINT) FROM orders WHERE orderkey = 1");
                const auto inspected = inspectQueryParameters(profile.driver, parameterized, profile.database, "tiny", snapshot);
                const auto bound = bindQueryParameters(inspected, {41});
                QCOMPARE(bound.size(), 1);
                const auto value = db->executeBound(bound.front().sql, bound.front().values, {}, token);
                QVERIFY2(value.error.isEmpty(), qPrintable(value.error));
                QCOMPARE(value.rows.value(0).value(0).toInt(), 42);
                const auto prepared = runCompiled("PREPARE LiveReport FROM SELECT CAST(? AS BIGINT) + 1 AS answer");
                QVERIFY2(prepared.error.isEmpty(), qPrintable(prepared.error));
                const auto inputs = runCompiled("DESCRIBE INPUT LiveReport");
                QVERIFY2(inputs.error.isEmpty(), qPrintable(inputs.error));
                QCOMPARE(inputs.rows.size(), 1);
                QCOMPARE(inputs.rows.value(0).value(0).toInt(), 0);
                const auto outputs = runCompiled("DESCRIBE OUTPUT LiveReport");
                QVERIFY2(outputs.error.isEmpty(), qPrintable(outputs.error));
                QCOMPARE(outputs.rows.value(0).value(0).toString(), QStringLiteral("answer"));
                const auto executed = runCompiled("EXECUTE LiveReport USING abs(-41)");
                QVERIFY2(executed.error.isEmpty(), qPrintable(executed.error));
                QCOMPARE(executed.rows.value(0).value(0).toInt(), 42);
                if (trino) {
                    const auto immediate = runCompiled("EXECUTE IMMEDIATE 'SELECT CAST(? AS BIGINT) * 2' USING 21");
                    QVERIFY2(immediate.error.isEmpty(), qPrintable(immediate.error));
                    QCOMPARE(immediate.rows.value(0).value(0).toInt(), 42);
                }
                const auto deallocated = runCompiled("DEALLOCATE PREPARE LiveReport");
                QVERIFY2(deallocated.error.isEmpty(), qPrintable(deallocated.error));
                QVERIFY_EXCEPTION_THROWN(db->execute("EXECUTE LiveReport USING 1", {}, token), std::runtime_error);
                const auto fixture = QStringLiteral("memory.ndg_ddl_") + QUuid::createUuid().toString(QUuid::Id128).left(12);
                const auto cleanSchema = qScopeGuard([&] {
                    for (const auto &statement : {QStringLiteral("DROP VIEW IF EXISTS %1.summary"),
                        QStringLiteral("DROP TABLE IF EXISTS %1.empty_result"),
                        QStringLiteral("DROP TABLE IF EXISTS %1.composed"),
                        QStringLiteral("DROP TABLE IF EXISTS %1.base_rows"),
                        QStringLiteral("DROP SCHEMA IF EXISTS %1")}) {
                        try { db->execute(statement.arg(fixture), {}, token); } catch (...) {}
                    }
                });
                const auto schemaDdl = runCompiled("CREATE SCHEMA " + fixture);
                QVERIFY2(schemaDdl.error.isEmpty(), qPrintable(schemaDdl.error));
                const auto baseDdl = runCompiled(QStringLiteral("CREATE TABLE %1.base_rows "
                    "(id BIGINT COMMENT 'primary label', amount BIGINT%2) COMMENT 'test source'")
                    .arg(fixture, trino ? QStringLiteral(" DEFAULT 42") : QString{}));
                QVERIFY2(baseDdl.error.isEmpty(), qPrintable(baseDdl.error));
                const auto inserted = runCompiled(trino
                    ? QStringLiteral("INSERT INTO %1.base_rows (id) VALUES (1)").arg(fixture)
                    : QStringLiteral("INSERT INTO %1.base_rows VALUES (1, 42)").arg(fixture));
                QVERIFY2(inserted.error.isEmpty(), qPrintable(inserted.error));
                const auto copied = runCompiled(QStringLiteral("CREATE TABLE %1.composed "
                    "(lead_column VARCHAR, LIKE %1.base_rows INCLUDING PROPERTIES, trailing_flag BOOLEAN)").arg(fixture));
                QVERIFY2(copied.error.isEmpty(), qPrintable(copied.error));
                const auto describe = runCompiled("DESCRIBE " + fixture + ".composed");
                QCOMPARE(describe.rows.size(), 4);
                QCOMPARE(describe.rows[0][0].toString(), QStringLiteral("lead_column"));
                QCOMPARE(describe.rows[1][0].toString(), QStringLiteral("id"));
                QCOMPARE(describe.rows[3][0].toString(), QStringLiteral("trailing_flag"));
                const auto ctas = runCompiled(QStringLiteral("CREATE TABLE %1.empty_result (new_name) "
                    "AS SELECT amount FROM %1.base_rows WITH NO DATA").arg(fixture));
                QVERIFY2(ctas.error.isEmpty(), qPrintable(ctas.error));
                const auto view = runCompiled(QStringLiteral("CREATE OR REPLACE VIEW %1.summary "
                    "COMMENT 'fixture view' SECURITY INVOKER AS SELECT amount FROM %1.base_rows").arg(fixture));
                QVERIFY2(view.error.isEmpty(), qPrintable(view.error));
                QCOMPARE(db->execute("SELECT count(*) FROM " + fixture + ".empty_result", {}, token)
                    .rows.value(0).value(0).toInt(), 0);
                QCOMPARE(db->execute("SELECT amount FROM " + fixture + ".summary", {}, token)
                    .rows.value(0).value(0).toInt(), 42);

                const auto iceberg = qEnvironmentVariable("QUESAIL_TEST_TRINO_ICEBERG_CATALOG");
                auto warehouse = qEnvironmentVariable("QUESAIL_TEST_TRINO_ICEBERG_WAREHOUSE");
                if (trino && !iceberg.isEmpty() && !warehouse.isEmpty()) {
                    const auto owner = QStringLiteral("ndg_mv_") + QUuid::createUuid().toString(QUuid::Id128).left(12);
                    const auto schema = quoteIdentifier(iceberg, profile.driver) + '.' + owner;
                    const auto cleanup = qScopeGuard([&] {
                        for (const auto &statement : {QStringLiteral("DROP MATERIALIZED VIEW IF EXISTS %1.renamed"),
                            QStringLiteral("DROP MATERIALIZED VIEW IF EXISTS %1.totals"),
                            QStringLiteral("DROP TABLE IF EXISTS %1.base_rows"),
                            QStringLiteral("DROP SCHEMA IF EXISTS %1")}) {
                            try { db->execute(statement.arg(schema), {}, token); } catch (...) {}
                        }
                    });
                    warehouse.replace('\'', "''");
                    QVERIFY(runCompiled(QStringLiteral("CREATE SCHEMA %1 WITH (location = '%2/%3')")
                                        .arg(schema, warehouse, owner)).error.isEmpty());
                    QVERIFY(runCompiled("CREATE TABLE " + schema + ".base_rows (amount BIGINT)").error.isEmpty());
                    QVERIFY(runCompiled("INSERT INTO " + schema + ".base_rows VALUES (17), (25)").error.isEmpty());
                    const auto created = runCompiled(QStringLiteral("CREATE MATERIALIZED VIEW %1.totals "
                        "GRACE PERIOD INTERVAL '1' DAY WHEN STALE INLINE COMMENT 'fixture totals' "
                        "AS SELECT SUM(amount) AS total FROM %1.base_rows").arg(schema));
                    QVERIFY2(created.error.isEmpty(), qPrintable(created.error));
                    QVERIFY(runCompiled("REFRESH MATERIALIZED VIEW " + schema + ".totals").error.isEmpty());
                    QCOMPARE(runCompiled("SELECT total FROM " + schema + ".totals").rows.value(0).value(0).toInt(), 42);
                    const auto renamed = runCompiled(QStringLiteral("ALTER MATERIALIZED VIEW IF EXISTS %1.totals "
                        "RENAME TO %1.renamed").arg(schema));
                    QVERIFY2(renamed.error.isEmpty(), qPrintable(renamed.error));

                    auto fixtureProfile = profile;
                    fixtureProfile.database = iceberg;
                    CatalogNode folder;
                    folder.kind = "materializedViews";
                    folder.database = iceberg;
                    folder.schema = owner;
                    const auto views = loadCatalog(*db, fixtureProfile, folder, token);
                    QVERIFY2(views.error.isEmpty(), qPrintable(views.error));
                    QCOMPARE(views.nodes.size(), 1);
                    QCOMPARE(views.nodes.front().object, QStringLiteral("renamed"));
                    const auto definition = db->execute(definitionSql(fixtureProfile, views.nodes.front()), {}, token);
                    QVERIFY2(definition.error.isEmpty(), qPrintable(definition.error));
                    QVERIFY(definition.rows.value(0).value(0).toString().contains("GRACE PERIOD"));
                    folder.kind = "tables";
                    const auto tables = loadCatalog(*db, fixtureProfile, folder, token);
                    QVERIFY2(tables.error.isEmpty(), qPrintable(tables.error));
                    QCOMPARE(tables.nodes.size(), 1);
                    QCOMPARE(tables.nodes.front().object, QStringLiteral("base_rows"));
                    const auto typed = std::make_shared<const MetadataSnapshot>(collectMetadata(*db, fixtureProfile, owner, token));
                    const MetadataCatalog materializations(typed);
                    const sql::compiler::NameResolutionContext fixtureNames{
                        iceberg.toStdString(), owner.toStdString(), frontend->dialect};
                    const auto view = materializations.findTable(fixtureNames, {"renamed"});
                    QVERIFY(view && view->kindKnown && view->kind == sql::compiler::ObjectKind::MaterializedView);
                    QVERIFY(sql::compiler::compile(frontend->dialect, "REFRESH MATERIALIZED VIEW renamed",
                                                    language, &materializations, fixtureNames)->ok());
                    QVERIFY(!sql::compiler::compile(frontend->dialect, "REFRESH MATERIALIZED VIEW base_rows",
                                                     language, &materializations, fixtureNames)->ok());
                }

                const auto missing = sql::compiler::compile(frontend->dialect,
                    "SELECT nonexisting_field FROM tpch.tiny.orders", language, &sqlCatalog, names);
                QVERIFY(missing->syntaxValid);
                QVERIFY(!missing->ok());
                PlanRequestTrace trace;
                const auto plan = decodeEstimatedPlan(profile.driver, readQueryPlan(profile,
                    "SELECT sum(orderkey) FROM orders WHERE orderkey < 200", {}, token, {}, "tiny", &trace));
                QVERIFY2(plan.complete, qPrintable(plan.warning));
                QVERIFY(trace.issued);
                QCOMPARE(plan.format, QString(trino ? "trino-distributed-json" : "prestosql-distributed-text"));
                QVERIFY(trace.commands.join(' ').contains(trino ? "EXPLAIN (TYPE DISTRIBUTED, FORMAT JSON)" :
                                                                  "EXPLAIN (TYPE DISTRIBUTED, FORMAT TEXT)"));
                QVERIFY(plan.roots.size() >= 2);
            }
            const auto data = db->execute("SELECT CAST(12345678901234567890.12 AS DECIMAL(22,2)), ARRAY[1,2], MAP(ARRAY['n'],ARRAY[7]), X'00FF', CAST(NULL AS VARCHAR)",{},token);
            QVERIFY2(data.error.isEmpty(),qPrintable(data.error));
            QCOMPARE(data.rows.value(0).value(0).toString(),QString("12345678901234567890.12"));
            QCOMPARE(data.rows.value(0).value(3).toByteArray(),QByteArray::fromHex("00ff"));
            QVERIFY(data.rows.value(0).value(4).isNull());
            const auto stopped = cancellation();
            auto interrupt = std::async(std::launch::async,[stopped] {
                std::this_thread::sleep_for(std::chrono::milliseconds(300));
                stopped->store(true);
            });
            const auto running = db->execute("SELECT COUNT(*) FROM tpch.sf100.lineitem",{},stopped);
            interrupt.get();
            QVERIFY2(running.cancelled,qPrintable(running.error));
            auto again = connectDatabase(profile);
            QCOMPARE(again->execute("SELECT 42",{},token).rows.value(0).value(0).toInt(),42);
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void h2OwnedFileMigration() {
        const auto oldJar = qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_1X_JAR");
        const auto newJar = qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
        if (oldJar.isEmpty() || newJar.isEmpty()) QSKIP("Set both H2 JARs for the owned 1.x to 2.x migration fixture");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        const auto token = cancellation();
        const auto sourcePath = directory.filePath("old");
        const auto copiedPath = directory.filePath("copy");
        const auto script = QFileInfo(directory.filePath("export.sql")).absoluteFilePath().replace("'", "''");
        const auto spec = [](const QString &jar, const QString &path) {
            return JdbcConnectionSpec{jar, "org.h2.Driver", "jdbc:h2:file:" + path,
                {{"user", "sa"}}, sql::Dialect::SQLite, 5, 5};
        };
        {
            auto db = connectJdbc(spec(oldJar, sourcePath));
            auto run = [&](const QString &sql) {
                const auto result = db->execute(sql, {}, token);
                if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
            };
            run("CREATE TABLE SAMPLE (ID INTEGER PRIMARY KEY, AMOUNT DECIMAL(20,4))");
            run("INSERT INTO SAMPLE VALUES (1, 9007199254740991.4321)");
        }
        QVERIFY(QFile::copy(sourcePath + ".mv.db", copiedPath + ".mv.db"));
        QVERIFY_THROWS_EXCEPTION(std::runtime_error, connectJdbc(spec(newJar, copiedPath)));
        const auto exported = connectJdbc(spec(oldJar, copiedPath))->execute("SCRIPT TO '" + script + "'", {}, token);
        QVERIFY2(exported.error.isEmpty(), qPrintable(exported.error));
        auto migrated = connectJdbc(spec(newJar, directory.filePath("migrated")));
        const auto imported = migrated->execute("RUNSCRIPT FROM '" + script + "' FROM_1X", {}, token);
        QVERIFY2(imported.error.isEmpty(), qPrintable(imported.error));
        const auto read = migrated->execute("SELECT CAST(AMOUNT AS VARCHAR) FROM SAMPLE WHERE ID = 1", {}, token);
        QVERIFY2(read.error.isEmpty(), qPrintable(read.error));
        QCOMPARE(read.rows.value(0).value(0).toString(), QString("9007199254740991.4321"));
    }

    void manualJdbcConnections_data() {
        QTest::addColumn<DatabaseKind>("kind");
        QTest::addColumn<QByteArray>("jarEnv");
        QTest::newRow("custom") << DatabaseKind::CustomJdbc << QByteArray("QUESAIL_JDBC_TEST_H2_JAR");
        QTest::newRow("jdbcx") << DatabaseKind::JdbcX << QByteArray("QUESAIL_JDBC_TEST_H2_JAR");
        QTest::newRow("legacy-2-1") << DatabaseKind::H2Legacy << QByteArray("QUESAIL_JDBC_TEST_H2_21_JAR");
    }

    void manualJdbcConnections() {
        QFETCH(DatabaseKind,kind);
        QFETCH(QByteArray,jarEnv);
        const auto jar = qEnvironmentVariable(jarEnv);
        if (jar.isEmpty()) QSKIP("需要官方 H2 JAR 验证自选驱动");
        QTemporaryDir directory;
        QVERIFY(directory.isValid());
        ConnectionProfile profile;
        profile.id = "manual-jdbc-owned";
        profile.driver = kind;
        profile.jdbcDriverJar = jar;
        profile.jdbcDriverClass = "org.h2.Driver";
        profile.jdbcConnectionUrl = "jdbc:h2:file:" + directory.path() + "/owned";
        profile.user = "sa";
        profile.password = QUuid::createUuid().toString(QUuid::Id128);
        profile.tls = false;
        const auto token = cancellation();
        try {
            auto db = connectDatabase(profile);
            QVERIFY(!db->serverVersion().isEmpty());
            if (kind == DatabaseKind::H2Legacy) QVERIFY(db->serverVersion().startsWith("2.1."));
            const auto result = db->execute("SELECT 7 AS sample",{},token);
            QVERIFY2(result.error.isEmpty(),qPrintable(result.error));
            QCOMPARE(result.rows.value(0).value(0).toInt(),7);
            db.reset();

            auto restored = profile;
            restored.jdbcConnectionUrl.clear();
            restored.jdbcDriverClass.clear();
            readConnectionOptions(restored,connectionOptionsJson(profile));
            QCOMPARE(restored.jdbcConnectionUrl,profile.jdbcConnectionUrl);
            QCOMPARE(restored.jdbcDriverClass,profile.jdbcDriverClass);
            QVERIFY(!QJsonDocument(connectionOptionsJson(profile)).toJson().contains(profile.password.toUtf8()));
            auto unsafe = profile;
            unsafe.jdbcConnectionUrl += ";%50WD=ignored";
            QVERIFY_EXCEPTION_THROWN(connectDatabase(unsafe),std::runtime_error);
            auto wrong = profile;
            wrong.password = QUuid::createUuid().toString(QUuid::Id128);
            QVERIFY_EXCEPTION_THROWN(connectDatabase(wrong),std::runtime_error);

            QueryService service;
            QSignalSpy finished(&service,&QueryService::connectionTestCompleted);
            QVERIFY(service.testConnection(profile,"manual-jdbc-owned"));
            QTRY_COMPARE_WITH_TIMEOUT(finished.size(),1,10000);
            const auto outcome = finished.front().at(1).value<QueryOutcome>();
            QVERIFY2(outcome.result.error.isEmpty(),qPrintable(outcome.result.error));
        } catch (const std::exception &error) {
            QFAIL(error.what());
        }
    }

    void genericH2Integration() {
        try {
            const auto jar = qEnvironmentVariable("QUESAIL_JDBC_TEST_H2_JAR");
            if (jar.isEmpty())
                QSKIP("Set QUESAIL_JDBC_TEST_H2_JAR to check a second JDBC vendor using an in-memory database");
            const JdbcConnectionSpec spec{jar, "org.h2.Driver", "jdbc:h2:mem:quesail_bridge_test",
                {{"user", "sa"}}, sql::Dialect::SQLite, 5, 5};
            auto db = connectJdbc(spec);
            auto token = cancellation();
            auto numbered = db->execute("SELECT X FROM SYSTEM_RANGE(1, 10)", {2}, token);
            QCOMPARE(numbered.rows.size(), 2);
            QVERIFY(numbered.truncated);

            auto interrupted = cancellation();
            auto cancelSoon = std::async(std::launch::async, [interrupted] {
                std::this_thread::sleep_for(std::chrono::milliseconds(200));
                interrupted->store(true);
            });
            auto stopped = db->execute(
                "SELECT SUM(MOD(X, 1234567)) FROM SYSTEM_RANGE(1, 2000000000)", {}, interrupted);
            cancelSoon.get();
            QVERIFY(stopped.cancelled);
            QVERIFY(db->healthy());
            QCOMPARE(db->execute("SELECT 42", {}, token).rows.at(0).at(0).toInt(), 42);
        } catch (const std::exception& error) {
            QFAIL(error.what());
        }
    }
};

QTEST_GUILESS_MAIN(JdbcTest)
#include "jdbc_test.moc"
