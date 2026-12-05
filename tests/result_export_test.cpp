#include "navidog/result_export.hpp"
#include "navidog/oracle_schema_export.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/tablespaces.hpp"
#include "navidog/result_filter.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/query_data_source.hpp"
#include "navidog/namespace_design.hpp"
#include <QBuffer>
#include <QTest>

using namespace navidog;

namespace {
QueryResult mockRows(const QVector<QVector<QVariant>>& rows) {
    QueryResult result;
    result.rows = rows;
    return result;
}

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

class ResultExportTest : public QObject {
    Q_OBJECT
private slots:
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
        const auto replacement = oracleQueryTableIdentity(catalog, schema.node, token);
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
        QCOMPARE(oracleQueryTableIdentity(catalog, node, token, profile.driver), QString("oceanbase/23"));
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
        QVERIFY(sql.contains("SYS.DBMS_LOB.WRITEAPPEND(navidog_blob_4, 2000,"));
        QVERIFY(sql.contains("SYS.DBMS_LOB.WRITEAPPEND(navidog_blob_4, 400,"));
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
        QVERIFY(!supportsDatabaseSqlDump(DatabaseKind::SQLServer, true, true));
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
