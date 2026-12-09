#include "quesail/analytical_jdbc.hpp"
#include "quesail/olap_workbench.hpp"
#include "quesail/package_design.hpp"
#include "trigger_design.hpp"
#pragma once
#include "catalog.hpp"
#include "namespace_design.hpp"
#include "document_commands.hpp"
#include "bulk_tables.hpp"
#include "database_tools.hpp"
#include "source_design.hpp"
#include "view_design.hpp"
#include "routine_design.hpp"
#include "sequence_design.hpp"
#include "object_management.hpp"
#include "tablespaces.hpp"
#include "http_documents.hpp"
#include "vector_service.hpp"
#include "innodb_tablespace_transport.hpp"
#include "debugger.hpp"
#include "server_accounts.hpp"
#include "sql_file_task.hpp"
#include "sqlserver_indexed_views.hpp"
#include "cql_table_design.hpp"
#include "search_index.hpp"
#include "manticore.hpp"
#include "access.hpp"
#include "db2_materialized_query.hpp"
#include "table_design.hpp"
#include <QUuid>
namespace quesail {
enum class NodeAction { GenerateSql, Separator, NewConnection, DuplicateConnection, NewGroup, ServerAccounts, Connect, Disconnect, EditConnection, RenameConnection, MoveConnection, DeleteConnection, RenameGroup, DeleteGroup, OpenDatabase, CloseDatabase, NewDatabase, NewSchema, DropNamespace, NamespaceProperties, EditDatabase, DatabaseConsole, RunDatabaseSqlFile, DumpDatabaseSql, DatabaseDictionary, SearchDatabase, NewQuery, NewTable, AlterTable, Refresh, CopyName, Preview, Definition, FastOpen, RenameTable, DropTable, DeleteRows, TruncateTable, CopyTable, ImportTable, ExportTable, DumpTable, Dictionary, MaintainTable, CopyTableReference, PasteTable, TablePermissions, GenerateTableData, TableModel, TableBI, ShareTable, ManageTableGroup, TableViews, RenameTableGroup, DeleteTableGroup, NewTableChild, EditTableChild, DeleteTableChild, EnableTableChild, DisableTableChild, NewSource, NewPackageBody, EditPackageSplit, NewSourceList, EditSource, DropSource, DropCascade, CompileObject, RenameObject, ObjectProperties, DebugSource, CallSource, MongoCreateCollection, MongoInsertDocument, MongoCreateIndex, MongoEditIndex, MongoDropIndex, MongoDropCollection, ImportConnections, ExportConnection, EnableTrigger, DisableTrigger, TriggerFunction, OpenQueryLibrary, NewSnippet, NewSnippetGroup, RenameSnippetGroup, RemoveSnippetGroup, EditSnippet, OpenSnippet, ReferenceSnippet, ArchiveSnippet, ArchivedSnippets, ExportSnippet, ClearAllTables, DropAllTables, BrowseRedisKeys, NewSequence, EditSequence, RefreshMaterializedView, NewTablespace, ManageTablespace, EditMaterializedViewSettings, NewCqlIndex, DropCqlIndex, SetDatabaseTablespace, NewCqlView, EditCqlView, MoveDb2Table, NewSqlServerIndexedView, BuildSqlServerIndexedView, NewDb2Mqt, EditDb2Mqt, RefreshDb2Mqt, DropDb2Mqt, NewCqlTable, EditCqlTableOptions, AddCqlColumn, DropCqlColumn, RenameCqlKeyColumn, InnoDbTablespaceTransport, ManageSearchIndex, ManticoreManageObject, DynamoManageTable, ManageHttpDocuments, DesignGraphObject, VectorCommands, EtcdKeyCommands, ZooKeeperCommands, ConsulAclCommands, NacosCommands, KafkaCommands, PulsarCommands, RocketMqCommands, RabbitMqCommands, NatsCommands, ArtemisCommands, SqsCommands, ServiceBusCommands, PubSubCommands, MqttCommands, SalesforceQuery };
inline QVector<NodeAction> baseNodeActions(const QString& kind,bool opened=false,DatabaseKind driver=DatabaseKind::Unknown) {
    using A=NodeAction;
    const auto details = [&](QVector<A> actions) {
        if (supportsObjectProperties(driver, kind)) actions << A::ObjectProperties;
        return actions;
    };
    if (isGenericJdbc(driver)) {
        if (kind=="schema")
            return {A::NewQuery,A::SearchDatabase,A::ObjectProperties,A::Refresh,A::CopyName};
        if (kind=="table")
            return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::ExportTable,
                A::Dictionary,A::MaintainTable,A::Refresh,A::CopyName};
        if (kind=="view" || kind=="materializedView")
            return {A::Preview,A::ObjectProperties,A::NewQuery,A::Refresh,A::CopyName};
        if (kind=="function" || kind=="procedure")
            return {A::ObjectProperties,A::NewQuery,A::Refresh,A::CopyName};
        if (QStringList{"column","primaryKey","index","foreignKey"}.contains(kind))
            return {A::ObjectProperties,A::CopyName};
        if (QStringList{"tables","views","materializedViews","columns","primaryKeys","indexes","foreignKeys",
            "functions","procedures","parameters"}.contains(kind))
            return {A::Refresh,A::CopyName};
    }
    if (driver == DatabaseKind::MariaDB) {
        if (kind == "tablespaces") return {A::Refresh, A::CopyName};
        if (kind == "tablespace") return {A::ObjectProperties, A::CopyName};
    }
    if (kind == "serverAccounts") return {A::ServerAccounts};
    if (tablespaceFamily(driver) != TablespaceFamily::Unsupported) {
        if (kind == "tablespaces") {
            if (driver == DatabaseKind::OceanBase)
                return {A::NewTablespace, A::ManageTablespace, A::Separator, A::Refresh, A::CopyName};
            return {A::NewTablespace, A::Separator, A::Refresh, A::CopyName};
        }
        if (kind == "tablespace") return {A::ObjectProperties, A::ManageTablespace, A::Separator, A::CopyName};
    }
    if(supportsPackages(driver)) {
        if(kind=="packages")return {A::NewSource,A::Separator,A::Refresh,A::CopyName};
        if(isPackageObject(kind)) {
            QVector<A> actions{A::EditSource, A::EditPackageSplit};
            if(kind=="package")actions<<A::NewPackageBody<<A::NewSource;
            if(supportsObjectCompile(driver,kind))actions<<A::CompileObject;
            if(kind!="packageBody" || supportsPackageBodyDrop(driver))actions<<A::DropSource;
            return actions<<A::Separator<<A::Definition<<A::ObjectProperties<<A::Refresh<<A::CopyName;
        }
    }
    if (supportsSequences(driver) && kind == "sequences")
        return {A::NewSequence,A::NewSource,A::Separator,A::Refresh,A::CopyName};
    if (supportsSequences(driver) && kind == "sequence") {
        QVector<A> actions{A::EditSequence};
        if (supportsSequenceAlter(driver)) actions << A::EditSource;
        actions << A::NewSequence << A::NewSource << A::DropSource;
        if (supportsSequenceCascade(driver)) actions << A::DropCascade;
        if (supportsSequenceRename(driver)) actions << A::RenameObject;
        return actions << A::Separator << A::Definition << A::ObjectProperties << A::Refresh << A::CopyName;
    }
    if (kind=="views" && supportsSourceDesign(driver,"view"))
        return {A::NewSource,A::Separator,A::Refresh,A::CopyName};
    if (kind=="view" && supportsSourceDesign(driver,"view")) {
        QVector<A> actions{A::Preview,A::NewQuery};
        if(driver==DatabaseKind::SQLite || isMySqlFamily(driver) || driver==DatabaseKind::PostgreSQL ||
           driver==DatabaseKind::PolarDbPostgres || driver==DatabaseKind::IvorySql || driver==DatabaseKind::TimescaleDb ||
           usesOracleSql(driver) || driver==DatabaseKind::YashanDb || driver==DatabaseKind::SQLServer ||
           usesTranswarpWarehouse(driver))actions<<A::GenerateSql;
        actions<<A::EditSource<<A::NewSource<<A::DropSource;
        if(supportsObjectRename(driver,kind))actions<<A::RenameObject;
        if(supportsObjectCascade(driver,kind))actions<<A::DropCascade;
        if(supportsObjectCompile(driver,kind))actions<<A::CompileObject;
        return actions<<A::Separator<<A::Definition<<A::ObjectProperties<<A::Refresh<<A::CopyName;
    }
    if (kind == "queryLibrary" || kind == "queryLibraryFile") return {A::OpenQueryLibrary};
    if(isMySqlFamily(driver)) {
        if(kind=="querySnippets") return {A::OpenQueryLibrary,A::Separator,A::NewSnippet,A::NewSnippetGroup,A::ArchivedSnippets,A::Refresh};
        if(kind=="snippetGroup") return {A::OpenQueryLibrary,A::Separator,A::NewSnippet,A::NewSnippetGroup,A::RenameSnippetGroup,A::RemoveSnippetGroup,A::ArchivedSnippets,A::Refresh};
        if(kind=="querySnippet") return {A::OpenSnippet,A::ReferenceSnippet,A::EditSnippet,A::ExportSnippet,A::Separator,A::ArchiveSnippet};
    }
    if(kind=="root") return {A::NewConnection,A::NewGroup,A::ImportConnections};
    if(kind=="group") return {A::NewConnection,A::NewGroup,A::Separator,A::RenameGroup,A::DeleteGroup,A::Refresh};
    if(kind=="connection" && driver==DatabaseKind::Ssh) {
        QVector<A> actions{A::Connect};
        if (opened) actions << A::Disconnect;
        return actions << A::Separator << A::EditConnection << A::DeleteConnection <<
            A::DuplicateConnection << A::RenameConnection << A::ExportConnection << A::MoveConnection;
    }
    if(kind=="connection") {
        QVector<A> a={opened?A::Disconnect:A::Connect,A::Separator,A::EditConnection,A::NewConnection,A::DeleteConnection,A::DuplicateConnection,A::RenameConnection,A::ExportConnection,A::Separator};
        if(supportsNamespace(driver,NamespaceKind::Database))a<<A::NewDatabase;
        if(usesOracleSql(driver) || driver==DatabaseKind::Hive || usesTranswarpWarehouse(driver) || driver==DatabaseKind::DuckDb || driver==DatabaseKind::OpenGauss ||
           driver==DatabaseKind::Iris || supportsRestrictedSchemaDdl(driver) || isCqlFamily(driver) || driver==DatabaseKind::BigQuery || isSpanner(driver) || driver==DatabaseKind::SapHana || driver==DatabaseKind::Ignite3)a<<A::NewSchema;
        if (driver==DatabaseKind::IoTDb || driver==DatabaseKind::CnosDb) a<<A::NewDatabase;
        a<<A::NewQuery;
        if (supportsVectorService(driver)) a<<A::VectorCommands<<A::SearchDatabase;
        if (isEtcd(driver) || driver==DatabaseKind::ZooKeeper || driver==DatabaseKind::Consul || driver==DatabaseKind::Nacos) a<<A::SearchDatabase;
        if (driver==DatabaseKind::ManticoreSearch || driver==DatabaseKind::Access || driver==DatabaseKind::QuestDb || driver==DatabaseKind::KwDb || driver==DatabaseKind::Tdengine || driver==DatabaseKind::IoTDb || driver==DatabaseKind::CnosDb) a<<A::DatabaseConsole<<A::RunDatabaseSqlFile;
        if (driver==DatabaseKind::BigQuery || isSpanner(driver) || driver==DatabaseKind::SapHana) a<<A::DatabaseConsole<<A::RunDatabaseSqlFile;
        if (driver==DatabaseKind::Ignite3 || driver==DatabaseKind::Ignite2) a<<A::DatabaseConsole<<A::SearchDatabase;
        if (isStreamingSql(driver)) a<<A::DatabaseConsole<<A::RunDatabaseSqlFile<<A::SearchDatabase;
        if (isInterSystems(driver)) a<<A::DatabaseConsole<<A::RunDatabaseSqlFile;
        if (driver==DatabaseKind::NebulaGraph) a<<A::DesignGraphObject;
        if(isRedisFamily(driver))a<<A::BrowseRedisKeys;
        if(accountEngine(driver)!=AccountEngine::None)a<<A::ServerAccounts;
        if(driver!=DatabaseKind::Unknown && driver!=DatabaseKind::RabbitMq && driver!=DatabaseKind::Kafka && driver!=DatabaseKind::RocketMq && driver!=DatabaseKind::ZooKeeper && !isEtcd(driver) && !isGraphDatabase(driver) && !isHttpMetadataService(driver) && driver!=DatabaseKind::Mqtt && driver!=DatabaseKind::Nats && !isStreamingSql(driver) && (!isManualJdbc(driver) || usesSparkObjectDialect(driver) || driver==DatabaseKind::Impala || driver==DatabaseKind::Kylin || driver==DatabaseKind::SapHana || usesTranswarpWarehouse(driver) || usesSchemaOnlyJdbc(driver) || driver == DatabaseKind::MogDb || driver==DatabaseKind::Snowflake || driver==DatabaseKind::DatabricksSql) && !isTrinoFamily(driver) && (!isHiveThrift(driver) || driver==DatabaseKind::Hive || driver==DatabaseKind::SparkSql) && driver != DatabaseKind::Databend && driver!=DatabaseKind::Tdengine && driver!=DatabaseKind::Ignite2 && driver!=DatabaseKind::Ignite3)a<<A::SearchDatabase;
        return a<<A::Separator<<A::MoveConnection<<A::Separator<<A::Refresh;
    }
    if (driver==DatabaseKind::ManticoreSearch) {
        if (kind=="tables") return {A::NewTable,A::ManticoreManageObject,A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,A::ManticoreManageObject,
            A::AlterTable,A::RenameTable,A::DropTable,A::DeleteRows,A::CopyTable,A::ImportTable,A::ExportTable,A::DumpTable,
            A::Dictionary,A::MaintainTable,A::TablePermissions,A::GenerateTableData,A::TableModel,A::TableViews,A::Refresh,A::CopyName};
        if (kind=="functions" || kind=="materializedViews") return {A::ManticoreManageObject,A::Refresh};
        if (kind=="function" || kind=="materializedView") return {A::Preview,A::Definition,A::ObjectProperties,A::ManticoreManageObject,A::Refresh,A::CopyName};
        if (kind=="columns" || kind=="indexes") return {A::Preview,A::ManticoreManageObject,A::Refresh};
        if (kind=="column" || kind=="index") return {A::ObjectProperties,A::ManticoreManageObject,A::CopyName};
        if (kind=="manticoreAccounts" || kind=="manticoreAccount") return {A::ServerAccounts,A::Preview,A::Refresh};
        if (kind=="nativeWireInfo") return {A::Preview,A::CopyName};
    }
    if (driver==DatabaseKind::QuestDb) {
        if (kind=="tables") return {A::NewTable,A::Refresh,A::CopyName};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,
            A::AlterTable,A::RenameTable,A::DropTable,A::DeleteRows,A::CopyTable,A::ImportTable,A::ExportTable,
            A::DumpTable,A::Dictionary,A::MaintainTable,A::TablePermissions,A::GenerateTableData,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="columns" || kind=="indexes") return {A::NewTableChild,A::Refresh,A::CopyName};
        if (kind=="column" || kind=="index")
            return {A::ObjectProperties,A::EditTableChild,A::DeleteTableChild,A::Refresh,A::CopyName};
    }
    if (usesRemoteSqliteDialect(driver)) {
        if (kind == "table")
            return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,
                    A::ExportTable,A::Dictionary,A::MaintainTable,A::Refresh,A::CopyName};
        if (kind == "view")
            return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::Refresh,A::CopyName};
        if (kind == "index" || kind == "trigger")
            return {A::Definition,A::ObjectProperties,A::CopyName};
        if (kind == "tables" || kind == "views" || kind == "columns" || kind == "indexes" || kind == "triggers")
            return {A::Refresh,A::CopyName};
    }
    if ((driver==DatabaseKind::SQLite || driver==DatabaseKind::PrestoSql) && kind=="builtin")
        return {A::ObjectProperties,A::Separator,A::Refresh,A::CopyName};
    if (driver==DatabaseKind::PrestoSql && kind=="prestoBuiltins") return {A::Refresh,A::CopyName};
    if(supportsSourceDesign(driver,"trigger")) {
        if(kind=="triggers")return {A::NewSource,A::Separator,A::Refresh,A::CopyName};
        if(kind=="trigger"){
            QVector<A> a{A::EditSource,A::NewSource,A::DropSource};
            if(supportsTriggerState(driver))a<<A::Separator<<A::EnableTrigger<<A::DisableTrigger;
            if(usesPostgresTriggers(driver))a<<A::TriggerFunction;
            if(supportsObjectCompile(driver,kind))a<<A::CompileObject;
            return a<<A::Separator<<A::Definition<<A::ObjectProperties<<A::Refresh<<A::CopyName;
        }
    }
    if (driver==DatabaseKind::GBase8a && kind=="trigger")
        return {A::Definition,A::Refresh,A::CopyName};
    if (driver==DatabaseKind::Informix || driver==DatabaseKind::GBase8s) {
        if (kind=="triggers") return {A::NewSource,A::Refresh,A::CopyName};
        if (kind=="trigger") return {A::EditSource,A::DropSource,A::Definition,A::Refresh,A::CopyName};
    }
    if(kind=="trigger" || kind=="triggers")return {A::Refresh,A::CopyName};
    const auto routineKind = kind=="functions" ? QString("function") :
                             kind=="procedures" ? QString("procedure") : kind;
    if (isRoutineObject(routineKind) && supportsSourceDesign(driver,routineKind)) {
        if (!isRoutineObject(kind)) return {A::NewSource,A::Separator,A::Refresh,A::CopyName};
        QVector<A> actions{A::EditSource,A::CallSource};
        if(debugCapabilities(driver).backend!=DebugBackend::None || supportsAssistedRoutineDebug(driver) ||
            driver==DatabaseKind::CockroachDb || driver==DatabaseKind::SunDb)actions<<A::DebugSource;
        if(supportsObjectCompile(driver,kind))actions<<A::CompileObject;
        actions<<A::NewSource<<A::DropSource;
        if(supportsObjectCascade(driver,kind))actions<<A::DropCascade;
        if(supportsObjectRename(driver,kind))actions<<A::RenameObject;
        return actions<<A::Separator<<A::Definition<<A::ObjectProperties<<A::Refresh<<A::CopyName;
    }
    if(isRoutineObject(kind) && supportsObjectProperties(driver,kind))
        return {A::ObjectProperties,A::Separator,A::Refresh,A::CopyName};
    if(kind=="functions" || kind=="procedures")return {A::Refresh,A::CopyName};
    if (driver == DatabaseKind::TimescaleDb && kind == "timescaleHypertables")
        return {A::NewTable,A::Separator,A::Refresh,A::CopyName};
    if (driver == DatabaseKind::TimescaleDb && kind == "timescaleAggregates")
        return {A::NewSource,A::Separator,A::Refresh,A::CopyName};
    if (driver == DatabaseKind::TimescaleDb && kind == "timescaleChunks")
        return {A::Refresh,A::CopyName};
    if (driver == DatabaseKind::TimescaleDb && kind == "timescaleChunk")
        return {A::Preview,A::NewQuery,A::CopyName};
    if (kind == "materializedViews") {
        if (supportsSourceDesign(driver, "materializedView"))
            return {A::NewSource, A::Separator, A::Refresh, A::CopyName};
        return {A::Refresh, A::CopyName};
    }
    if (kind == "materializedView" &&
        (supportsSourceDesign(driver, kind) || supportsMaterializedViewRefresh(driver))) {
        QVector<A> actions{A::Preview, A::NewQuery};
        if (supportsMaterializedViewRevision(driver) || driver == DatabaseKind::Trino || driver == DatabaseKind::QuestDb || driver==DatabaseKind::GBase8s || driver == DatabaseKind::ClickHouse || driver==DatabaseKind::Databend || driver == DatabaseKind::MySQL || driver==DatabaseKind::BigQuery || driver==DatabaseKind::Snowflake || driver==DatabaseKind::DatabricksSql || driver==DatabaseKind::Oscar || usesNativePostgres(driver) ||
            hasGaussDatabaseNode(driver) || usesPostgresDatabaseCatalogJdbc(driver) || isStreamingSql(driver)) actions << A::EditSource;
        if (supportsMaterializedViewRefresh(driver)) actions << A::RefreshMaterializedView;
        if (supportsObjectRename(driver, kind)) actions << A::RenameObject;
        if (!materializedViewSettings(driver).isEmpty()) actions << A::EditMaterializedViewSettings;
        if (supportsObjectCompile(driver, kind)) actions << A::CompileObject;
        if (supportsSourceDesign(driver, kind)) {
            actions << A::NewSource << A::DropSource;
            if (supportsObjectCascade(driver, kind)) actions << A::DropCascade;
        }
        return actions << A::Separator << A::Definition << A::ObjectProperties << A::Refresh << A::CopyName;
    }
    if (isCqlFamily(driver) && kind == "schema")
        return {opened ? A::CloseDatabase : A::OpenDatabase, A::NamespaceProperties,
            A::EditDatabase, A::NewSchema, A::DropNamespace, A::Separator, A::NewQuery, A::NewCqlTable, A::DumpDatabaseSql,
            A::SearchDatabase, A::TableModel, A::Refresh, A::CopyName};
    if (isCqlFamily(driver)) {
        if (kind == "tables") return {A::NewCqlTable, A::Separator, A::Refresh, A::CopyName};
        if (kind == "views") return {A::NewCqlView, A::Separator, A::Refresh, A::CopyName};
        if (kind == "table") return {A::Preview, A::TableViews, A::Definition, A::ObjectProperties, A::NewQuery,
                                     A::ImportTable, A::ExportTable, A::DumpTable, A::Dictionary, A::CopyTable,
                                     A::GenerateSql, A::GenerateTableData, A::TruncateTable, A::TablePermissions, A::TableModel,
                                     A::EditCqlTableOptions, A::AddCqlColumn, A::DropCqlColumn, A::RenameCqlKeyColumn,
                                     A::NewCqlIndex, A::NewCqlView, A::DropSource, A::Refresh, A::CopyName};
        if (kind == "view") return {A::Preview, A::TableViews, A::Definition, A::ObjectProperties, A::NewQuery,
                                    A::EditCqlView, A::DropSource, A::Refresh, A::CopyName};
        if (kind == "indexes") return {A::NewCqlIndex, A::Refresh, A::CopyName};
        if (kind == "index") return {A::ObjectProperties, A::DropCqlIndex, A::Refresh, A::CopyName};
    }
    if (driver==DatabaseKind::Phoenix) {
        if (kind=="connection") return {A::NewSchema,A::NewQuery,A::DatabaseConsole,A::SearchDatabase,A::Refresh};
        if (kind=="schema") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewSchema,
            A::DropNamespace,A::NewQuery,A::DatabaseConsole,A::NewTable,A::NewSourceList,A::DumpDatabaseSql,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="tables") return {A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="views" || kind=="functions") return {A::NewSource,A::Refresh};
        if (kind=="function") return {A::EditSource,A::CallSource,A::Definition,A::ObjectProperties,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="view") return {A::Preview,A::EditSource,A::Definition,A::ObjectProperties,A::NewQuery,A::DropSource,A::DropCascade,A::Refresh,A::CopyName};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::GenerateSql,A::AlterTable,
            A::DropTable,A::DropCascade,A::DeleteRows,A::CopyTable,A::DumpTable,A::ImportTable,A::ExportTable,A::Dictionary,
            A::MaintainTable,A::GenerateTableData,A::TablePermissions,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="columns" || kind=="indexes") return {A::NewTableChild,A::Refresh};
        if (kind=="column" || kind=="index") return details({A::DeleteTableChild,A::Definition,A::CopyName});
        if (kind=="primaryKey") return details({A::Definition,A::ObjectProperties,A::CopyName});
    }
    if (driver==DatabaseKind::Dremio) {
        if (kind=="connection") return {A::NewQuery,A::DatabaseConsole,A::ServerAccounts,A::SearchDatabase,A::Refresh};
        if (kind=="schema") return {A::NamespaceProperties,A::NewQuery,A::DatabaseConsole,A::NewTable,
            A::NewSourceList,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="tables") return {A::NewTable,A::Refresh};
        if (kind=="views") return {A::NewSource,A::Refresh};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,
            A::AlterTable,A::DropTable,A::TruncateTable,A::CopyTable,A::ImportTable,A::ExportTable,
            A::DumpTable,A::Dictionary,A::GenerateTableData,A::MaintainTable,A::TablePermissions,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="view") return {A::Preview,A::NewQuery,A::EditSource,A::DropSource,A::Definition,A::ObjectProperties,A::Refresh,A::CopyName};
        if (kind=="columns") return {A::NewTableChild,A::Refresh,A::CopyName};
        if (kind=="column") return {A::EditTableChild,A::DeleteTableChild,A::Definition,A::Refresh,A::CopyName};
        if (kind=="primaryKeys") return {A::NewTableChild,A::Refresh};
        if (kind=="primaryKey") return {A::EditTableChild,A::DeleteTableChild,A::ObjectProperties,A::CopyName};
    }
    if (hasAnalyticalJdbcWorkbench(driver)) {
        if (kind=="database" && driver==DatabaseKind::GBase8a) return {opened?A::CloseDatabase:A::OpenDatabase,
            A::NamespaceProperties,A::EditDatabase,A::NewDatabase,A::DropNamespace,A::DropCascade,A::SetDatabaseTablespace,A::DumpDatabaseSql,
            A::NewQuery,A::DatabaseConsole,A::NewTable,A::NewSourceList,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="database" && driver==DatabaseKind::Teradata) return {opened?A::CloseDatabase:A::OpenDatabase,
            A::NamespaceProperties,A::NewDatabase,A::DropNamespace,A::DropCascade,A::DumpDatabaseSql,
            A::NewQuery,A::DatabaseConsole,A::NewTable,A::NewSourceList,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="database" && analyticalJdbcDatabaseScope(driver)) return {opened?A::CloseDatabase:A::OpenDatabase,
            A::NamespaceProperties,A::NewQuery,A::DatabaseConsole,A::NewTable,A::NewSourceList,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="connection") {
            QVector<A> actions{A::NewQuery,A::DatabaseConsole,A::SearchDatabase,A::Refresh};
            if (supportsNamespace(driver,NamespaceKind::Schema)) actions.prepend(A::NewSchema);
            if (supportsNamespace(driver,NamespaceKind::Database)) actions.prepend(A::NewDatabase);
            return actions;
        }
        if (kind=="schema") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewQuery,
            A::NewTable,A::NewSourceList,A::DropNamespace,A::DropCascade,A::DumpDatabaseSql,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="tables") return {A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="table") {
            QVector<A> actions{A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,A::AlterTable,A::RenameTable,
                A::DropTable,A::TruncateTable,A::CopyTable,A::ImportTable,A::ExportTable,A::DumpTable,A::Dictionary,A::MaintainTable,A::TablePermissions};
            if (driver==DatabaseKind::Teradata || driver==DatabaseKind::Vertica || driver==DatabaseKind::Exasol || driver==DatabaseKind::GBase8a) actions<<A::GenerateTableData;
            return actions<<A::TableModel<<A::Refresh<<A::CopyName;
        }
        const bool indexes=driver==DatabaseKind::GBase8a || driver==DatabaseKind::Teradata;
        if (kind=="columns" || kind=="foreignKeys" || kind=="checks" || (kind=="indexes" && indexes)) return {A::NewTableChild,A::Refresh,A::CopyName};
        if (kind=="column" || kind=="foreignKey" || kind=="check" || (kind=="index" && indexes))
            return details({A::EditTableChild,A::DeleteTableChild,A::Definition,A::Refresh,A::CopyName});
    }
    if (hasOlapWorkbench(driver)) {
        if (kind=="database") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewQuery,
            A::DatabaseConsole,A::NewDatabase,A::DropNamespace,A::DropCascade,A::NewTable,A::NewSourceList,A::DumpDatabaseSql,
            A::SearchDatabase,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="tables") return {A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="views" || kind=="materializedViews") return {A::NewSource,A::Refresh,A::CopyName};
        if (kind=="view") return {A::Preview,A::Definition,A::ObjectProperties,A::EditSource,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,A::AlterTable,A::RenameTable,
            A::DropTable,A::TruncateTable,A::CopyTable,A::ImportTable,A::ExportTable,A::DumpTable,A::Dictionary,A::MaintainTable,
            A::GenerateTableData,A::TablePermissions,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="columns" || kind=="indexes" || (kind=="foreignKeys" && isAnalyticalMySql(driver))) return {A::NewTableChild,A::Refresh,A::CopyName};
        if (kind=="column" || kind=="index" || (kind=="foreignKey" && isAnalyticalMySql(driver))) return details({A::EditTableChild,A::DeleteTableChild,A::Definition,A::Refresh,A::CopyName});
    }
    if (driver==DatabaseKind::Databend) {
        if (kind=="database") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewQuery,A::DatabaseConsole,
            A::NewDatabase,A::DropNamespace,A::DropCascade,A::NewTable,A::NewSourceList,A::NewSequence,A::SearchDatabase,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="tables") return {A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="views" || kind=="materializedViews") return {A::NewSource,A::Refresh,A::CopyName};
        if (kind=="view") return {A::Preview,A::Definition,A::ObjectProperties,A::EditSource,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,A::AlterTable,
            A::RenameTable,A::DropTable,A::TruncateTable,A::CopyTable,A::ImportTable,A::ExportTable,A::DumpTable,
            A::Dictionary,A::MaintainTable,A::GenerateTableData,A::TablePermissions,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="columns" || kind=="indexes") return {A::NewTableChild,A::Refresh,A::CopyName};
        if (kind=="column" || kind=="index") return details({A::EditTableChild,A::DeleteTableChild,A::Definition,A::Refresh,A::CopyName});
    }
    if (isTrinoFamily(driver)) {
        if (kind=="database") return {opened ? A::CloseDatabase : A::OpenDatabase,A::NewQuery,A::DatabaseConsole,A::SearchDatabase,A::NewSchema,A::ServerAccounts,A::Refresh,A::CopyName};
        if (kind=="schema") {
            QVector<A> actions{opened ? A::CloseDatabase : A::OpenDatabase,A::NamespaceProperties,
                A::NewQuery,A::DatabaseConsole,A::SearchDatabase,A::NewTable,A::NewSchema,A::DropNamespace};
            if (driver==DatabaseKind::Trino) actions << A::DropCascade;
            return actions << A::DumpDatabaseSql << A::ClearAllTables << A::DropAllTables << A::Refresh << A::CopyName;
        }
        if (kind=="tables") return {A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh,A::CopyName};
        if (kind=="views") return {A::NewSource,A::Refresh,A::CopyName};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,
            A::AlterTable,A::RenameTable,A::DropTable,A::DeleteRows,A::CopyTable,A::ImportTable,A::ExportTable,
            A::DumpTable,A::GenerateSql,A::Dictionary,A::MaintainTable,A::TablePermissions,A::GenerateTableData,
            A::TableModel,A::Refresh,A::CopyName};
        if (kind=="view") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,
            A::EditSource,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="columns") return {A::Refresh,A::CopyName};
    }
    if(isTrinoFamily(driver) || (isHiveThrift(driver) && driver!=DatabaseKind::Hive && driver!=DatabaseKind::SparkSql) || isCqlFamily(driver) || driver == DatabaseKind::IoTDb || driver == DatabaseKind::Databend || driver==DatabaseKind::CnosDb || driver==DatabaseKind::Tdengine) {
        if(kind=="database" || kind=="schema")
            return {opened?A::CloseDatabase:A::OpenDatabase,A::NewQuery,A::Refresh,A::CopyName};
        if(kind=="table" || kind=="view" || kind=="iotdbDevice")return {A::Preview,A::Definition,A::NewQuery,A::Refresh,A::CopyName};
        if(QStringList{"tables","views","columns","tdStables","tdChildren","hivePartitions","iotdbDevices","iotdbMeasurements"}.contains(kind))return {A::Refresh,A::CopyName};
        return {A::CopyName};
    }
    if (driver==DatabaseKind::Access) {
        if (kind=="tables") return {A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,A::AlterTable,
            A::RenameTable,A::DropTable,A::DeleteRows,A::CopyTable,A::ImportTable,A::ExportTable,A::DumpTable,
            A::Dictionary,A::MaintainTable,A::GenerateTableData,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="view") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::CopyName};
        if (kind=="accessSavedQuery") return {A::Definition,A::ObjectProperties,A::CopyName};
        if (QStringList{"views","columns","primaryKeys","foreignKeys","indexes","checks"}.contains(kind)) return {A::Refresh,A::CopyName};
        if (QStringList{"column","foreignKey","primaryKey","index","check"}.contains(kind)) return {A::ObjectProperties,A::CopyName};
    }
    if(driver==DatabaseKind::Ignite3) {
        if (kind=="schema") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewSchema,
            A::DropNamespace,A::DropCascade,A::NewQuery,A::DatabaseConsole,A::NewTable,
            A::SearchDatabase,A::DumpDatabaseSql,A::Refresh,A::CopyName};
        if (kind=="tables") return {A::NewTable,A::Refresh,A::CopyName};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,
            A::AlterTable,A::DropTable,A::DeleteRows,A::CopyTable,A::ImportTable,A::ExportTable,A::DumpTable,A::GenerateTableData,
            A::Dictionary,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="view") return {A::Preview,A::ObjectProperties,A::NewQuery,A::Refresh,A::CopyName};
        if (QStringList{"views","columns","primaryKeys","indexes"}.contains(kind)) return {A::Refresh,A::CopyName};
        if (QStringList{"column","primaryKey","index"}.contains(kind)) return {A::ObjectProperties,A::CopyName};
        return {A::CopyName};
    }
    if(driver==DatabaseKind::Ignite2) {
        if (kind=="schema") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewQuery,
            A::DatabaseConsole,A::NewTable,A::SearchDatabase,A::DumpDatabaseSql,A::Refresh,A::CopyName};
        if (kind=="tables") return {A::NewTable,A::Refresh,A::CopyName};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,
            A::AlterTable,A::DropTable,A::DeleteRows,A::CopyTable,A::ImportTable,A::ExportTable,A::DumpTable,A::GenerateTableData,
            A::MaintainTable,A::Dictionary,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="views") return {A::NewSource,A::Refresh,A::CopyName};
        if (kind=="view") return {A::Preview,A::Definition,A::EditSource,A::ObjectProperties,A::DropSource,A::NewQuery,A::Refresh,A::CopyName};
        if (QStringList{"columns","primaryKeys","indexes"}.contains(kind)) return {A::Refresh,A::CopyName};
        if (QStringList{"column","primaryKey","index"}.contains(kind)) return {A::ObjectProperties,A::CopyName};
        return {A::CopyName};
    }
    if (driver==DatabaseKind::Materialize) {
        if (kind=="database") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewDatabase,A::NewSchema,
            A::DropNamespace,A::DropCascade,A::DumpDatabaseSql,A::NewQuery,A::DatabaseConsole,A::RunDatabaseSqlFile,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="schema") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewSchema,
            A::DropNamespace,A::DropCascade,A::NewQuery,A::DatabaseConsole,A::RunDatabaseSqlFile,A::SearchDatabase,A::NewTable,
            A::NewSourceList,A::DumpDatabaseSql,A::ClearAllTables,A::DropAllTables,A::Refresh,A::CopyName};
        if (kind=="tables") return {A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh,A::CopyName};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,A::AlterTable,
            A::RenameTable,A::DropTable,A::DropCascade,A::DeleteRows,A::CopyTable,A::ImportTable,A::ExportTable,
            A::DumpTable,A::GenerateTableData,A::Dictionary,A::TablePermissions,A::MaintainTable,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="column" || kind=="builtin") return {A::ObjectProperties,A::CopyName};
        if (kind=="index") return {A::Definition,A::ObjectProperties,A::RenameObject,A::DropSource,A::CopyName};
        if (kind=="columns" || kind=="indexes" || kind=="builtins") return {A::Refresh,A::CopyName};
        if (kind=="streamSources" || kind=="streamSinks") return {A::NewSource,A::Refresh,A::CopyName};
        if (kind=="streamSource") return {A::Preview,A::Definition,A::ObjectProperties,A::DropSource,A::DropCascade,A::Refresh,A::CopyName};
        if (kind=="streamSink") return {A::Definition,A::ObjectProperties,A::DropSource,A::Refresh,A::CopyName};
    }
    if (driver==DatabaseKind::RisingWave) {
        if (kind=="database") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewSchema,
            A::DropNamespace,A::NewQuery,A::DatabaseConsole,A::RunDatabaseSqlFile,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="schema") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewSchema,
            A::DropNamespace,A::DropCascade,A::NewQuery,A::DatabaseConsole,A::RunDatabaseSqlFile,A::SearchDatabase,
            A::NewTable,A::NewSourceList,A::DumpDatabaseSql,A::ClearAllTables,A::DropAllTables,A::Refresh,A::CopyName};
        if (kind=="tables") return {A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh,A::CopyName};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,A::AlterTable,
            A::RenameTable,A::DropTable,A::DropCascade,A::DeleteRows,A::CopyTable,A::ImportTable,A::ExportTable,
            A::DumpTable,A::GenerateTableData,A::Dictionary,A::TablePermissions,A::MaintainTable,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="columns" || kind=="indexes" || kind=="primaryKeys") return {A::Refresh,A::CopyName};
        if (kind=="column" || kind=="index" || kind=="primaryKey") return {A::ObjectProperties,A::CopyName};
        if (kind=="streamSource") return {A::Definition,A::EditSource,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="streamSink") return {A::Definition,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="streamSources" || kind=="streamSinks") return {A::NewSource,A::Refresh,A::CopyName};
    }
    if (isStreamingSql(driver) && kind.startsWith("stream"))
        return {A::Preview,A::NewQuery,A::Refresh,A::CopyName};
    if (driver == DatabaseKind::TimescaleDb && kind.startsWith("timescale"))
        return {A::Preview,A::NewQuery,A::Refresh,A::CopyName};
    if (kind == "nativeWireInfo") return {A::Preview,A::CopyName};
    if (driver==DatabaseKind::Kylin) {
        if (kind=="database" || kind=="schema") return {opened ? A::CloseDatabase : A::OpenDatabase,
            A::NamespaceProperties,A::NewQuery,A::DatabaseConsole,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="table" || kind=="view") return {A::Preview,A::NewQuery,A::Definition,A::ObjectProperties,
            A::GenerateSql,A::ExportTable,A::Dictionary,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="column" || QStringList{"kylinUser","kylinGroup","kylinAccess","kylinLogicalView","kylinInternalTable"}.contains(kind))
            return {A::ObjectProperties,A::CopyName};
        return {A::Refresh,A::CopyName};
    }
    if (driver==DatabaseKind::SapHana) {
        if (kind=="schema") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewSchema,
            A::DropNamespace,A::DropCascade,A::NewQuery,A::DatabaseConsole,A::RunDatabaseSqlFile,A::NewTable,A::NewSourceList,
            A::SearchDatabase,A::DumpDatabaseSql,A::Refresh,A::CopyName};
        if (kind=="tables") return {A::NewTable,A::Refresh};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,A::AlterTable,
            A::RenameTable,A::DropTable,A::DropCascade,A::DeleteRows,A::TruncateTable,A::CopyTable,A::ImportTable,
            A::ExportTable,A::DumpTable,A::GenerateTableData,A::Dictionary,A::TablePermissions,A::TableModel,
            A::MaintainTable,A::Refresh,A::CopyName};
        if (kind=="views") return {A::NewSource,A::Refresh};
        if (kind=="view") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::EditSource,A::DropSource,A::Refresh};
        if (kind=="columns" || kind=="indexes" || kind=="foreignKeys" || kind=="checks")
            return {A::NewTableChild,A::Refresh};
        if (kind=="column" || kind=="index" || kind=="primaryKey" || kind=="foreignKey" || kind=="check")
            return {A::ObjectProperties,A::EditTableChild,A::DeleteTableChild,A::Refresh,A::CopyName};
    }
    if (driver==DatabaseKind::Informix || driver==DatabaseKind::GBase8s) {
        if (kind=="schema" || kind=="database") return {A::NewQuery,A::ServerAccounts,A::Refresh,A::CopyName};
        if (kind=="table") return {A::Preview,A::AlterTable,A::ObjectProperties,A::DeleteRows,
            A::ImportTable,A::ExportTable,A::Refresh,A::CopyName};
        if (kind=="column") return {A::ObjectProperties,A::CopyName};
    }
    if (driver==DatabaseKind::SunDb || driver==DatabaseKind::Oscar || driver==DatabaseKind::XuguDb || driver==DatabaseKind::Redshift) {
        if (kind=="schema") return {A::NewQuery,A::ServerAccounts,A::Refresh,A::CopyName};
        if (kind=="table") {
            QVector<A> actions{A::Preview,A::ObjectProperties,A::NewQuery,A::ExportTable,A::Refresh,A::CopyName};
            actions << A::AlterTable << A::DeleteRows << A::ImportTable;
            return actions;
        }
        if (kind=="views") return {A::NewSource,A::Refresh};
        if (kind=="view") {
            QVector<A> actions{A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::Refresh,A::CopyName};
            actions << A::EditSource << A::DropSource;
            if (driver==DatabaseKind::XuguDb) actions << A::CompileObject;
            return actions;
        }
        if (kind=="column") return {A::ObjectProperties,A::CopyName};
    }
    if (isManualJdbc(driver) && !usesSchemaOnlyJdbc(driver) && driver!=DatabaseKind::MogDb && driver!=DatabaseKind::Snowflake && driver!=DatabaseKind::DatabricksSql && driver!=DatabaseKind::Impala && !usesTranswarpWarehouse(driver)) {
        if (kind == "database" || kind == "schema") return {A::NewQuery,A::Refresh,A::CopyName};
        if (kind == "table" || kind == "view") return {A::Preview,A::Refresh,A::CopyName};
        if (kind == "tables" || kind == "views" || kind == "columns") return {A::Refresh,A::CopyName};
        return {A::CopyName};
    }
    if (driver==DatabaseKind::Pulsar) {
        if (kind=="pulsarTopic") return {A::Preview,A::PulsarCommands,A::Refresh,A::CopyName};
        if (kind=="pulsarPartition") return {A::Preview,A::PulsarCommands,A::CopyName};
        if (kind=="pulsarTenant" || kind=="pulsarTopics" || kind=="pulsarTenants" ||
            kind=="pulsarSubscriptions" || kind=="pulsarPartitions") return {A::Preview,A::Refresh,A::CopyName};
        if (kind=="pulsarNamespace") return {A::Refresh,A::CopyName};
        if (kind=="pulsarSubscription") return {A::Preview,A::CopyName};
    }
    if (driver==DatabaseKind::Artemis && (kind=="artemisQueue" || kind=="artemisAddress"))
        return {A::Preview,A::ArtemisCommands,A::CopyName};
    if (driver==DatabaseKind::Sqs && kind=="sqsQueue") return {A::Preview,A::SqsCommands,A::CopyName};
    if (driver==DatabaseKind::ServiceBus) {
        if (kind=="serviceBusQueue" || kind=="serviceBusSubscription")
            return {A::Preview,A::ServiceBusCommands,A::CopyName};
        if (kind=="serviceBusTopic") return {A::Preview,A::ServiceBusCommands,A::Refresh,A::CopyName};
    }
    if (driver==DatabaseKind::PubSub && (kind=="pubSubTopic" || kind=="pubSubSubscription"))
        return {A::Preview,A::PubSubCommands,A::CopyName};
    if (isHttpMessageBrowser(driver)) {
        if (kind == "messageGroup" || kind == "serviceBusTopic") return {A::Preview,A::Refresh,A::CopyName};
        if (kind == "messageResource" || kind == "serviceBusSubscription") return {A::Preview,A::CopyName};
    }
    if (driver == DatabaseKind::Nats) {
        if (kind=="natsStreams") return {A::Preview,A::Refresh,A::CopyName};
        if (kind=="natsStream") return {A::Preview,A::NatsCommands,A::Refresh,A::CopyName};
        if (kind=="natsConsumer" || kind=="natsInfo") return {A::Preview,A::CopyName};
    }
    if (driver==DatabaseKind::DynamoDb) {
        if (kind=="dynamoTables") return {A::Preview,A::DynamoManageTable,A::Refresh};
        if (kind=="dynamoTable") return {A::Preview,A::Definition,A::DynamoManageTable,A::CopyName};
    }
    if (supportsHttpDocumentEditor(driver,kind))
        return {A::Preview,A::ManageHttpDocuments,A::CopyName};
    if (driver==DatabaseKind::CouchDb && kind=="couchdbDatabases") return {A::Preview,A::Refresh};
    if (driver==DatabaseKind::HBase && kind=="hbaseTables") return {A::Preview,A::Refresh};
    if (driver==DatabaseKind::HBase && kind=="hbaseTable") return {A::Preview,A::Definition,A::CopyName};
    if (driver == DatabaseKind::CosmosDb && kind.startsWith("cosmos"))
        return kind == "cosmosContainer" ? QVector<A>{A::Preview,A::CopyName} : QVector<A>{A::Preview,A::Refresh,A::CopyName};
    if (driver == DatabaseKind::RavenDb && kind.startsWith("raven"))
        return kind == "ravenCollection" ? QVector<A>{A::Preview,A::CopyName} : QVector<A>{A::Preview,A::Refresh,A::CopyName};
    if (driver == DatabaseKind::Firestore) {
        if (kind == "firestoreCollections") return {A::Preview,A::Refresh,A::CopyName};
        if (kind == "firestoreCollection") return {A::Preview,A::CopyName};
    }
    if (driver == DatabaseKind::Couchbase && kind.startsWith("couchbase")) {
        if (kind == "couchbaseCollection") return {A::Preview,A::CopyName};
        return {A::Preview,A::Refresh,A::CopyName};
    }
    if (supportsSearchIndexManagement(driver)) {
        if (kind == "searchIndex") {
            return {A::Preview,A::Definition,A::ManageSearchIndex,A::Refresh,A::CopyName};
        }
        if (kind == "searchAlias") return {A::Preview,A::Definition,A::CopyName};
        if (kind == "searchIndexes") {
            return {A::Preview,A::ManageSearchIndex,A::Refresh};
        }
        if (kind == "searchAliases") return {A::Preview,A::Refresh};
    }
    if (supportsVectorService(driver)) {
        if (kind == "vectorDatabases" || kind == "vectorCollections" || kind == "vectorIndexes" ||
            kind == "vectorPartitions" || kind == "vectorAliases" || kind == "vectorTenants" || kind == "vectorPropertyIndexes")
            return {A::Preview,A::VectorCommands,A::Refresh,A::CopyName};
        if (kind == "vectorDatabase")
            return {A::Preview,A::Definition,A::VectorCommands,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind == "vectorCollection" || kind == "vectorPartition" || kind == "vectorIndex" ||
            kind == "vectorAlias" || kind == "vectorTenant" || kind == "vectorPropertyIndex")
            return {A::Preview,A::Definition,A::VectorCommands,A::Refresh,A::CopyName};
        if (kind == "vectorFields") return {A::Preview,A::VectorCommands,A::Refresh};
        if (kind == "vectorField") return {A::Definition,A::VectorCommands,A::CopyName};
    }
    if (driver==DatabaseKind::Nacos) {
        if (kind=="nacosNamespaces" || kind=="nacosNamespace")
            return {A::Preview,A::NacosCommands,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="nacosConfig") return {A::Preview,A::NacosCommands,A::CopyName};
    }
    if (driver==DatabaseKind::Consul) {
        if (kind=="consulKeys" || kind=="consulPrefix")
            return {A::Preview,A::EtcdKeyCommands,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="consulKey") return {A::Preview,A::EtcdKeyCommands,A::CopyName};
        if (kind=="consulAcl")
            return {A::Preview,A::Refresh};
        if (kind=="consulTokens" || kind=="consulRoles" || kind=="consulPolicies")
            return {A::Preview,A::ConsulAclCommands,A::Refresh};
        if (kind=="consulToken" || kind=="consulRole" || kind=="consulPolicy")
            return {A::Preview,A::ConsulAclCommands,A::CopyName};
    }
    if (driver==DatabaseKind::Mqtt) {
        if (kind=="mqttTopics") return {A::Preview,A::MqttCommands,A::Refresh,A::CopyName};
        if (kind=="mqttTopic" || kind=="httpServiceInfo") return {A::Preview,A::MqttCommands,A::CopyName};
    }
    if (driver==DatabaseKind::Salesforce) {
        if (kind=="salesforceObjects") return {A::Preview,A::Refresh};
        if (kind=="salesforceObject") return {A::Preview,A::Refresh,A::CopyName};
        if (kind=="salesforceField") return {A::Preview,A::CopyName};
    }
    if (isHttpMetadataService(driver))
        return kind == "httpServiceInfo" ? QVector<A>{A::Preview,A::CopyName} : QVector<A>{A::CopyName};
    if(driver==DatabaseKind::NebulaGraph) {
        if(kind=="nebulaSpace") return {A::NewQuery,A::Definition,A::DesignGraphObject,A::Refresh,A::CopyName};
        if(kind=="nebulaTag" || kind=="nebulaEdge") return {A::Preview,A::Definition,A::NewQuery,A::DesignGraphObject,A::Refresh,A::CopyName};
        if(kind=="nebulaTags" || kind=="nebulaEdges") return {A::DesignGraphObject,A::Refresh,A::CopyName};
        return {A::CopyName};
    }
    if(driver==DatabaseKind::Neo4j) {
        if(kind=="database") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,
            A::NewQuery,A::DumpDatabaseSql,A::DropNamespace,A::DropCascade,A::Refresh,A::CopyName};
        if(kind=="neoLabel" || kind=="neoType") return {A::Preview,A::NewQuery,A::DesignGraphObject,A::Refresh,A::CopyName};
        if(kind=="neoLabels" || kind=="neoTypes" || kind=="neoIndexes" || kind=="neoConstraints")
            return {A::DesignGraphObject,A::Refresh,A::CopyName};
        if(kind=="neoIndex" || kind=="neoConstraint") return {A::Definition,A::DesignGraphObject,A::Refresh,A::CopyName};
        return {A::CopyName};
    }
    if(driver==DatabaseKind::ZooKeeper) {
        if(kind=="zooNode") return {A::Preview,A::ZooKeeperCommands,A::SearchDatabase,A::NewQuery,A::Refresh,A::CopyName};
        if(kind=="zooStatus") return {A::Preview,A::CopyName};
        return {A::CopyName};
    }
    if (driver==DatabaseKind::RocketMq) {
        if (kind=="rocketQueue") return {A::Preview,A::RocketMqCommands,A::CopyName};
        if (kind=="rocketTopic") return {A::Preview,A::RocketMqCommands,A::Refresh,A::CopyName};
        if (QStringList{"rocketTopics","rocketGroups","rocketOffsets"}.contains(kind))
            return {A::Preview,A::Refresh,A::CopyName};
        if (QStringList{"rocketBrokers","rocketQueues","rocketGroup"}.contains(kind))
            return {A::Preview,A::CopyName};
        return {A::CopyName};
    }
    if (driver==DatabaseKind::Kafka) {
        if (kind=="kafkaTopic") return {A::Preview,A::KafkaCommands,A::Refresh,A::CopyName};
        if (kind=="kafkaPartition") return {A::Preview,A::KafkaCommands,A::CopyName};
        if (kind=="kafkaTopics" || kind=="kafkaGroups") return {A::Preview,A::Refresh,A::CopyName};
        if (kind=="kafkaBrokers" || kind=="kafkaGroup") return {A::Preview,A::CopyName};
        return {A::CopyName};
    }
    if(isEtcd(driver)) {
        if (kind=="etcdKeys" || kind=="etcdDirectory")
            return {A::Preview,A::EtcdKeyCommands,A::SearchDatabase,A::Refresh,A::CopyName};
        if (kind=="etcdKey" || kind=="etcdStatus") return {A::Preview,A::EtcdKeyCommands,A::CopyName};
        return {};
    }
    if(driver==DatabaseKind::RabbitMq) {
        if(QStringList{"rabbitVhosts","rabbitVhost","rabbitQueues","rabbitExchanges"}.contains(kind))
            return {A::Preview,A::Refresh,A::CopyName};
        if(kind=="rabbitQueue" || kind=="rabbitExchange") return {A::Preview,A::RabbitMqCommands,A::CopyName};
        if(QStringList{"rabbitOverview","rabbitBindings","rabbitConsumers"}.contains(kind))
            return {A::Preview,A::CopyName};
        return {};
    }
    if(isRedisFamily(driver)) {
        if(kind=="redisDatabase")return {A::BrowseRedisKeys,A::NewQuery,A::SearchDatabase,
            A::NamespaceProperties,A::DumpDatabaseSql,A::CopyName};
        if(kind=="redisQuery")return {A::NewQuery,A::CopyName};
        if(kind=="redisKeys")return {A::BrowseRedisKeys,A::NewQuery,A::Refresh};
        if(kind=="redisKey")return {A::Preview,A::CopyName};
        return {};
    }
    if(isMongoFamily(driver)) {
        if(kind=="database") return {opened?A::CloseDatabase:A::OpenDatabase,A::NewQuery,
                                    A::MongoCreateCollection,A::NamespaceProperties,A::DropNamespace,
                                    A::SearchDatabase,A::DumpDatabaseSql,A::Separator,A::Refresh,A::CopyName};
        if(kind=="mongoCollection") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::Separator,
            A::MongoInsertDocument,A::MongoCreateIndex,A::MongoDropCollection,A::Separator,A::Refresh,A::CopyName};
        if(kind=="index") return {A::Definition,A::ObjectProperties,A::MongoEditIndex,A::MongoDropIndex,A::Separator,A::CopyName};
        return {A::CopyName};
    }
    if((usesExtendedCatalog(driver) && !isDistributedPostgres(driver)) || driver==DatabaseKind::OpenGauss) {
        const bool tableDesigner = hasExtendedTableDesigner(driver);
        if(kind=="database" || kind=="schema") {
            QVector<A> actions{opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewQuery,A::Separator};
            if(tableDesigner && (kind=="schema" || driver==DatabaseKind::Firebird || driver==DatabaseKind::ClickHouse)) actions << A::NewTable;
            if(driver==DatabaseKind::ClickHouse || driver==DatabaseKind::DuckDb) actions << A::DatabaseConsole << A::NewSourceList;
            if(kind=="database" && supportsNamespace(driver,NamespaceKind::Database)) actions << A::NewDatabase;
            if(supportsNamespace(driver,NamespaceKind::Schema)) actions << A::NewSchema;
            if(supportsNamespaceDrop(driver,kind=="database"?NamespaceKind::Database:NamespaceKind::Schema)) actions << A::DropNamespace;
            if(supportsObjectCascade(driver,kind)) actions<<A::DropCascade;
            if(supportsDatabaseSqlDump(driver,kind=="schema")) actions << A::DumpDatabaseSql;
            return actions << A::SearchDatabase << A::Refresh << A::CopyName;
        }
        if(kind=="table" || kind=="view") {
            QVector<A> actions{A::Preview,A::Definition,A::NewQuery};
            if(kind=="table" && tableDesigner)
                actions << A::AlterTable;
            if (driver==DatabaseKind::ClickHouse && kind=="table")
                actions << A::GenerateSql << A::RenameTable << A::DropTable << A::TruncateTable
                    << A::CopyTable << A::ImportTable << A::ExportTable << A::DumpTable << A::Dictionary
                    << A::MaintainTable << A::TablePermissions << A::GenerateTableData << A::TableModel;
            if ((driver==DatabaseKind::ClickHouse || driver==DatabaseKind::DuckDb) && kind=="view") {
                actions << A::EditSource << A::RenameObject << A::DropSource;
                if (supportsObjectCascade(driver,kind)) actions << A::DropCascade;
            }
            if (driver==DatabaseKind::DuckDb && kind=="table")
                actions << A::GenerateSql << A::RenameTable << A::DeleteRows << A::CopyTable
                    << A::DumpTable << A::GenerateTableData << A::MaintainTable << A::TableModel;
            if (kind == "table" && (driver == DatabaseKind::DuckDb || driver == DatabaseKind::Firebird))
                actions << A::ImportTable << A::ExportTable << A::Dictionary;
            if (kind=="table" && driver==DatabaseKind::Firebird)
                actions << A::DeleteRows << A::DumpTable;
            if(supportsObjectCascade(driver,kind) && kind=="table") actions << A::DropTable << A::DropCascade;
            return details(actions << A::Separator << A::Refresh << A::CopyName);
        }
        if(kind=="tables" && tableDesigner)
            return {A::NewTable,A::Separator,A::Refresh,A::CopyName};
        if (driver==DatabaseKind::Firebird && kind=="primaryKeys")
            return {A::NewTableChild,A::Refresh,A::CopyName};
        if (driver==DatabaseKind::ClickHouse) {
            if (kind=="columns" || kind=="checks") return {A::NewTableChild,A::Refresh,A::CopyName};
            if (kind=="column" || kind=="check") return details({A::EditTableChild,A::DeleteTableChild,A::Refresh,A::CopyName});
            if (kind=="primaryKey") return details({A::Definition,A::CopyName});
        }
        if (tableDesigner && kind=="indexes")
            return {A::NewTableChild,A::Separator,A::Refresh,A::CopyName};
        if (tableDesigner && kind=="index")
            return details({A::EditTableChild,A::DeleteTableChild,A::Definition,A::Separator,A::Refresh,A::CopyName});
        if ((driver==DatabaseKind::OpenGauss || driver==DatabaseKind::Firebird || driver==DatabaseKind::DuckDb || isDistributedPostgres(driver)) && QStringList{"columns","foreignKeys","checks"}.contains(kind))
            return {A::NewTableChild,A::Separator,A::Refresh,A::CopyName};
        if ((driver==DatabaseKind::OpenGauss || driver==DatabaseKind::Firebird || driver==DatabaseKind::DuckDb || isDistributedPostgres(driver)) && QStringList{"column","foreignKey","check","primaryKey"}.contains(kind))
            return details({A::EditTableChild,A::DeleteTableChild,A::Separator,A::Refresh,A::CopyName});
        if(isRoutineObject(kind) && driver==DatabaseKind::OpenGauss)
            return {A::Definition,A::DebugSource,A::NewQuery,A::CopyName};
        if(QStringList{"index","constraint","function","procedure","sequence"}.contains(kind))
            return {A::Definition,A::NewQuery,A::CopyName};
        if(QStringList{"tables","views","columns","indexes","constraints","functions","procedures","sequences"}.contains(kind))
            return {A::Refresh,A::CopyName};
        return {A::CopyName};
    }
    if (driver==DatabaseKind::BigQuery) {
        if (kind=="schema") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewSchema,
            A::DropNamespace,A::DropCascade,A::NewQuery,A::DatabaseConsole,A::RunDatabaseSqlFile,A::SearchDatabase,A::NewTable,
            A::NewSourceList,A::DumpDatabaseSql,A::Refresh,A::CopyName};
        if (kind=="tables") return {A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,
            A::AlterTable,A::RenameTable,A::DropTable,A::DeleteRows,A::TruncateTable,A::CopyTable,A::ImportTable,
            A::ExportTable,A::DumpTable,A::Dictionary,A::MaintainTable,A::GenerateTableData,A::TablePermissions,
            A::TableModel,A::Refresh,A::CopyName};
        if (kind=="views" || kind=="materializedViews") return {A::NewSource,A::Refresh};
        if (kind=="view" || kind=="materializedView") {
            QVector<A> actions{A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::EditSource,A::DropSource};
            if (kind=="materializedView") actions<<A::RefreshMaterializedView<<A::EditSource;
            return actions<<A::Refresh<<A::CopyName;
        }
        if (kind=="columns" || kind=="foreignKeys" || kind=="indexes") return {A::NewTableChild,A::Refresh};
        if (kind=="column" || kind=="foreignKey" || kind=="primaryKey" || kind=="index")
            return {A::ObjectProperties,A::EditTableChild,A::DeleteTableChild,A::Refresh,A::CopyName};
        return {A::Refresh,A::CopyName};
    }
    if (isSpanner(driver)) {
        if (kind=="schema") return {opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewSchema,
            A::DropNamespace,A::NewQuery,A::DatabaseConsole,A::RunDatabaseSqlFile,A::NewTable,A::NewSourceList,
            A::SearchDatabase,A::DumpDatabaseSql,A::Refresh,A::CopyName};
        if (kind=="table") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,A::AlterTable,
            A::RenameTable,A::DropTable,A::DeleteRows,A::CopyTable,A::ImportTable,A::ExportTable,A::DumpTable,A::Dictionary,A::TablePermissions,A::TableModel,A::GenerateTableData,A::MaintainTable,A::Refresh,A::CopyName};
        if (kind=="view") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::EditSource,A::DropSource,A::Refresh};
        if (kind=="tables") return {A::NewTable,A::Refresh};
        if (kind=="views") return {A::NewSource,A::Refresh};
        if (kind=="columns" || kind=="indexes" || kind=="foreignKeys" || kind=="checks")
            return {A::NewTableChild,A::Refresh};
        if (kind=="column" || kind=="index" || kind=="foreignKey" || kind=="check")
            return {A::ObjectProperties,A::EditTableChild,A::DeleteTableChild,A::Refresh,A::CopyName};
        if (kind=="primaryKey") return {A::ObjectProperties,A::CopyName};
        return {A::Refresh,A::CopyName};
    }
    if (isInterSystems(driver)) {
        if (kind=="database") {
            QVector<A> actions{opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,
                A::NewDatabase,A::DropNamespace,A::NewQuery,A::DatabaseConsole,A::RunDatabaseSqlFile,A::SearchDatabase,
                A::DumpDatabaseSql};
            if (driver==DatabaseKind::Iris) actions<<A::NewSchema;
            return actions<<A::Refresh<<A::CopyName;
        }
        if (kind=="schema") {
            QVector<A> actions{opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewQuery,
                A::DatabaseConsole,A::RunDatabaseSqlFile,A::NewTable,A::NewSourceList,A::SearchDatabase,A::DumpDatabaseSql};
            if (driver==DatabaseKind::Iris)
                actions<<A::NewSchema<<A::DropNamespace<<A::DropCascade;
            return actions<<A::Refresh<<A::CopyName;
        }
        if (kind=="tables") return {A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh,A::CopyName};
        if (kind=="table")
            return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::GenerateSql,
                A::AlterTable,A::RenameTable,A::DropTable,A::DropCascade,A::DeleteRows,A::TruncateTable,
                A::CopyTable,A::ImportTable,A::ExportTable,A::DumpTable,A::Dictionary,A::MaintainTable,
                A::TablePermissions,A::GenerateTableData,A::TableModel,A::Refresh,A::CopyName};
        if (kind=="views") return {A::NewSource,A::Refresh,A::CopyName};
        if (kind=="view") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::EditSource,A::DropSource,A::DropCascade,A::Refresh,A::CopyName};
        if (QStringList{"columns","indexes","foreignKeys","primaryKeys"}.contains(kind))
            return {A::NewTableChild,A::Refresh,A::CopyName};
        if (QStringList{"column","index","foreignKey","primaryKey"}.contains(kind))
            return {A::ObjectProperties,A::EditTableChild,A::DeleteTableChild,A::Refresh,A::CopyName};
        return {A::Refresh,A::CopyName};
    }
    if (isSpanner(driver)) {
        if (kind == "schema") return {A::NewQuery,A::Separator,A::Refresh,A::CopyName};
        if (kind == "table" || kind == "view") return {A::Preview,A::NewQuery,A::Separator,A::Refresh,A::CopyName};
        if (QStringList{"tables","views","columns","functions","procedures"}.contains(kind))
            return {A::Refresh,A::CopyName};
        return {A::CopyName};
    }
    if (usesJdbcCatalog(driver) && !hasGaussDatabaseNode(driver) && !usesPostgresDatabaseCatalogJdbc(driver)) {
        if (kind == "schema") {
            QVector<A> actions{opened ? A::CloseDatabase : A::OpenDatabase};
            if (supportsRestrictedSchemaDdl(driver)) {
                actions << A::NamespaceProperties << A::NewSchema << A::DropNamespace;
                if (supportsObjectCascade(driver, kind)) actions << A::DropCascade;
                actions << A::Separator;
            }
            actions << A::NewQuery << A::NewTable;
            if (driver == DatabaseKind::Db2 || isH2Family(driver) || driver==DatabaseKind::HsqlDb || driver==DatabaseKind::Derby) actions << A::DatabaseConsole;
            if (supportsDatabaseSqlDump(driver, true)) actions << A::DumpDatabaseSql;
            return actions << A::SearchDatabase << A::Separator << A::Refresh << A::CopyName;
        }
        if ((driver==DatabaseKind::HsqlDb || driver==DatabaseKind::Derby) && kind=="triggers") return {A::NewSource,A::Refresh,A::CopyName};
        if ((driver==DatabaseKind::HsqlDb || driver==DatabaseKind::Derby) && kind=="trigger") return {A::EditSource,A::Definition,A::ObjectProperties,A::DropSource,A::Refresh,A::CopyName};
        if ((isH2Family(driver) || driver==DatabaseKind::HsqlDb || driver==DatabaseKind::Derby) && kind=="views") return {A::NewSource,A::Refresh,A::CopyName};
        if (driver==DatabaseKind::Derby && kind=="view")
            return {A::Preview,A::NewQuery,A::EditSource,A::Definition,A::ObjectProperties,A::DropSource,A::Refresh,A::CopyName};
        if (driver==DatabaseKind::Derby && kind=="table")
            return details({A::Preview,A::NewQuery,A::Definition,A::GenerateSql,A::AlterTable,A::RenameTable,
                A::DropTable,A::DeleteRows,A::TruncateTable,A::CopyTable,A::ImportTable,A::ExportTable,
                A::DumpTable,A::Dictionary,A::MaintainTable,A::GenerateTableData,A::TablePermissions,A::TableModel,A::Refresh,A::CopyName});
        if ((isH2Family(driver) || driver==DatabaseKind::HsqlDb) && kind=="view") {
            QVector<A> actions{A::Preview,A::NewQuery,A::EditSource,A::Definition,A::ObjectProperties,A::DropSource,
                A::DropCascade,A::RenameObject,A::Refresh,A::CopyName};
            if (supportsObjectCompile(driver,kind)) actions<<A::CompileObject;
            return actions;
        }
        if ((isH2Family(driver) || driver==DatabaseKind::HsqlDb) && kind=="table")
            return details({A::Preview,A::NewQuery,A::Definition,A::GenerateSql,A::AlterTable,A::RenameTable,
                A::DropTable,A::DropCascade,A::DeleteRows,A::TruncateTable,A::CopyTable,A::ImportTable,A::ExportTable,
                A::DumpTable,A::Dictionary,A::MaintainTable,A::GenerateTableData,A::TablePermissions,A::TableModel,A::Refresh,A::CopyName});
        if (driver==DatabaseKind::Db2 && kind=="table")
            return details({A::Preview,A::FastOpen,A::Definition,A::GenerateSql,A::Separator,A::AlterTable,A::NewTable,
                A::DropTable,A::DeleteRows,A::TruncateTable,A::CopyTable,A::Separator,A::ImportTable,A::ExportTable,
                A::DumpTable,A::GenerateTableData,A::TablePermissions,A::MaintainTable,A::Dictionary,A::TableModel,
                A::Separator,A::Refresh,A::CopyName});
        if(kind=="table")return details({A::Preview,A::AlterTable,A::Separator,A::Refresh,A::CopyName});
        if(kind=="view")return {A::Preview,A::Separator,A::Refresh,A::CopyName};
        if(kind=="tables")return {A::NewTable,A::Separator,A::Refresh,A::CopyName};
        const bool jdbcTableChild = hasJdbcTableObjects(driver) &&
            QStringList{"columns","column","indexes","index","primaryKey","foreignKeys","foreignKey","checks","check"}.contains(kind);
        const bool standardJdbcSource=(driver==DatabaseKind::HsqlDb || driver==DatabaseKind::Derby) &&
            (isRoutineObject(kind) || QStringList{"triggers","trigger","functions","procedures"}.contains(kind));
        if (!jdbcTableChild && !standardJdbcSource) {
            if(QStringList{"views","columns","functions","procedures"}.contains(kind))return {A::Refresh,A::CopyName};
            return {A::CopyName};
        }
    }
    if(kind=="database" || kind=="schema") {
        QVector<A> a={opened?A::CloseDatabase:A::OpenDatabase,A::Separator};
        const auto target=kind=="database"?NamespaceKind::Database:NamespaceKind::Schema;
        if((kind=="database" && supportsDatabaseEdit(driver) && driver!=DatabaseKind::DatabricksSql) ||
           (kind=="schema" && driver==DatabaseKind::DatabricksSql)) a<<A::EditDatabase;
        if(kind=="database" && supportsDatabaseTablespaceMove(driver))a<<A::SetDatabaseTablespace;
        if(supportsNamespace(driver,NamespaceKind::Database))a<<A::NewDatabase;
        if(supportsNamespace(driver,NamespaceKind::Schema))a<<A::NewSchema;
        if(supportsNamespaceDrop(driver,target) && (kind!="database" || (driver!=DatabaseKind::SQLServer && (!usesTypedPgwireValues(driver) || driver==DatabaseKind::HighGo || driver==DatabaseKind::Doltgres || driver==DatabaseKind::CustomPostgres || usesGaussWireCatalog(driver) || usesPostgresCoordinator(driver)))))
            a<<A::DropNamespace;
        if(supportsObjectCascade(driver,kind))a<<A::DropCascade;
        a<<A::NamespaceProperties;
        if(a.last()!=A::Separator)a<<A::Separator;
        a<<A::NewQuery;
        // PostgreSQL / SQL Server tables belong to a schema, not directly to a database.
        if(kind=="schema" || driver==DatabaseKind::SQLite || driver==DatabaseKind::Impala || quesail::isMySqlFamily(driver)) {
            a<<A::NewTable;
            if(supportsSourceDesign(driver,"view"))a<<A::NewSourceList;
        }
        a<<A::Separator<<A::DatabaseConsole;
        if(supportsDatabaseSqlDump(driver,kind=="schema"))a<<A::DumpDatabaseSql;
        return a<<A::DatabaseDictionary<<A::TableModel<<A::SearchDatabase<<A::Separator<<A::Refresh<<A::CopyName;
    }
    if(kind=="tables" || kind=="tableGroup"){QVector<A> a={A::NewTable,A::Separator,A::ImportTable,A::ExportTable,A::GenerateTableData,A::Dictionary,A::TableModel,A::Separator,A::ManageTableGroup};if(kind=="tableGroup")a<<A::RenameTableGroup<<A::DeleteTableGroup;return a<<A::PasteTable<<A::Refresh;}
    if(kind=="table") {
        QVector<A> actions{A::Preview,A::FastOpen,A::TableViews,A::Separator,A::AlterTable,A::NewTable,A::DropTable};
        if(supportsObjectCascade(driver,kind))actions<<A::DropCascade;
        actions<<A::DeleteRows<<A::TruncateTable<<A::CopyTable<<A::Separator<<A::TablePermissions
               <<A::ImportTable<<A::ExportTable<<A::GenerateTableData<<A::Dictionary<<A::DumpTable
               <<A::GenerateSql<<A::MaintainTable<<A::TableModel<<A::TableBI<<A::Separator<<A::ManageTableGroup
               <<A::CopyTableReference<<A::PasteTable<<A::ShareTable<<A::RenameTable<<A::Refresh<<A::Definition<<A::CopyName;
        return details(actions);
    }
    if(QStringList{"columns","indexes","foreignKeys","checks","triggers"}.contains(kind))return {A::NewTableChild,A::Separator,A::Refresh,A::CopyName};
    if(kind=="constraints" && driver==DatabaseKind::CockroachDb)return {A::Refresh,A::CopyName};
    if(kind=="primaryKey")return details({A::EditTableChild,A::DeleteTableChild,A::Separator,A::Refresh,A::CopyName});
    if(QStringList{"column","index","foreignKey","check","trigger"}.contains(kind)){
        QVector<A> a={A::EditTableChild,A::NewTableChild,A::DeleteTableChild};
        if(kind=="trigger" && (driver==DatabaseKind::PostgreSQL || driver==DatabaseKind::Oracle || driver==DatabaseKind::SQLServer))a<<A::Separator<<A::EnableTableChild<<A::DisableTableChild;
        if ((kind == "foreignKey" || kind == "check") &&
            (usesSchemaOnlyJdbc(driver) || usesOracleSql(driver) || driver == DatabaseKind::SQLServer))
            a << A::Separator << A::EnableTableChild << A::DisableTableChild;
        if(supportsObjectCompile(driver,kind))a<<A::CompileObject;
        return details(a<<A::Separator<<A::Refresh<<A::CopyName);
    }
    if(isSourceRelation(kind) || isRoutineObject(kind)) {
        QVector<A> actions;
        if(isSourceRelation(kind))actions<<A::Preview<<A::NewQuery;
        if(kind=="view")actions<<A::GenerateSql;
        if(supportsSourceDesign(driver,kind)) {
            if(kind!="materializedView")actions<<A::EditSource;
            if(isRoutineObject(kind))actions<<A::CallSource<<A::DebugSource;
            if(supportsObjectCompile(driver,kind))actions<<A::CompileObject;
            actions<<A::NewSource<<A::DropSource;
            if(supportsObjectCascade(driver,kind))actions<<A::DropCascade;
            actions<<A::Separator;
        }
        actions<<A::Definition;
        return details(actions<<A::Refresh<<A::CopyName);
    }
    if(kind=="views" || kind=="functions" || kind=="procedures") {
        auto object=kind;
        object.chop(1);
        if(supportsSourceDesign(driver,object))return {A::NewSource,A::Separator,A::Refresh,A::CopyName};
    }
    if(kind=="views" || kind=="columns" || kind=="indexes" || kind=="functions" || kind=="procedures" || kind=="parameters" || kind=="variables") return {A::Refresh,A::CopyName};
    if(kind=="note" || kind.isEmpty()) return {};
    return {A::CopyName};
}
inline QVector<NodeAction> nodeActions(const QString& kind,bool opened=false,DatabaseKind driver=DatabaseKind::Unknown) {
    using A=NodeAction;
    auto actions=baseNodeActions(kind,opened,driver);
    const bool sourceScope=kind=="schema" || (kind=="database" &&
        (isMySqlFamily(driver) || routineSqlKind(driver)==DatabaseKind::MySQL || driver==DatabaseKind::SQLite || driver==DatabaseKind::Firebird)) ||
        (kind=="connection" && (driver==DatabaseKind::ClickHouse || driver==DatabaseKind::Firebird));
    if(sourceScope && !actions.contains(A::NewSourceList) &&
       (supportsSourceDesign(driver,"function") || supportsSourceDesign(driver,"procedure") || supportsSourceDesign(driver,"trigger"))) {
        const auto refresh=actions.indexOf(A::Refresh);
        actions.insert(refresh<0?actions.size():refresh,A::NewSourceList);
    }
    if ((kind == "connection" || kind == "database" || kind == "schema") && supportsSqlFileTasks(driver)) {
        auto after = actions.indexOf(A::DatabaseConsole);
        if (after < 0) after = actions.indexOf(A::NewQuery);
        actions.insert(after >= 0 ? after + 1 : actions.size(), A::RunDatabaseSqlFile);
    }
    if(supportsSourceDesign(driver,"view") && !actions.contains(A::NewSourceList) &&
       (kind=="schema" || (kind=="database" && (driver==DatabaseKind::SQLite || isMySqlFamily(viewSqlKind(driver)) || isAnalyticalMySql(viewSqlKind(driver)) || driver==DatabaseKind::ClickHouse || driver==DatabaseKind::Databend)))) {
        const auto after=actions.indexOf(A::NewQuery);
        actions.insert(after<0?actions.size():after+1,A::NewSourceList);
    }
    if (!supportsBulkTables(driver,kind)) return actions;
    const bool single=kind=="table" || kind=="mongoCollection" || kind=="cassandraTable";
    actions.removeAll(A::TruncateTable);
    if (single && actions.contains(A::DeleteRows)) return actions;
    const auto refresh=actions.indexOf(A::Refresh);
    auto index=refresh<0 ? int(actions.size()) : int(refresh);
    if (index && actions[index-1]!=A::Separator) actions.insert(index++, A::Separator);
    actions.insert(index++,A::ClearAllTables);
    if (!single && !isRedisFamily(driver)) actions.insert(index++,A::DropAllTables);
    if (index<actions.size() && actions[index]!=A::Separator) actions.insert(index,A::Separator);
    return actions;
}

inline QVector<NodeAction> scopedNodeActions(const CatalogNode& n,bool opened,DatabaseKind driver){
    using A=NodeAction;
    if (isGenericJdbc(driver) && genericJdbcPostgresObject(n)) {
        const bool writable=n.tableProperties.value("jdbcPostgresWritable").toBool();
        if (n.kind=="functions" || n.kind=="procedures" || n.kind=="triggers")
            return writable ? QVector<A>{A::NewSource,A::Separator,A::Refresh,A::CopyName}
                            : QVector<A>{A::Refresh,A::CopyName};
        if (n.kind=="trigger")
            return writable ? QVector<A>{A::EditSource,A::TriggerFunction,A::DropSource,A::Separator,A::Refresh,A::CopyName}
                            : QVector<A>{A::EditSource,A::TriggerFunction,A::Refresh,A::CopyName};
        auto actions=QVector<A>{A::EditSource,A::ObjectProperties,A::NewQuery,A::Refresh,A::CopyName};
        if (writable) {
            actions.insert(1,A::CallSource);
            actions.insert(2,A::DebugSource);
            actions.insert(3,A::DropSource);
            actions.insert(4,A::Separator);
        }
        return actions;
    }
    if (isGenericJdbc(driver) && n.kind=="schema" && n.tableProperties.value("jdbcPostgresAccounts").toBool()) {
        auto actions=nodeActions(n.kind,opened,driver);
        actions.prepend(A::ServerAccounts);
        return actions;
    }
    if (isGenericJdbc(driver) && (isSourceRelation(n.kind) || n.kind=="views" || n.kind=="materializedViews")) {
        auto actions=nodeActions(n.kind,opened,driver);
        if (genericJdbcViewDialect(n)!=DatabaseKind::Unknown) {
            if (n.kind=="views" || n.kind=="materializedViews") actions.prepend(NodeAction::NewSource);
            else {
                const auto at=actions.indexOf(NodeAction::Refresh);
                actions.insert(at,NodeAction::EditSource);
                actions.insert(at+1,NodeAction::DropSource);
            }
        }
        return actions;
    }
    if (isGenericJdbc(driver) && n.kind=="table") {
        auto actions=nodeActions(n.kind,opened,driver);
        if (genericJdbcTableDesignDialect(n)!=DatabaseKind::Unknown)
            actions.insert(actions.indexOf(NodeAction::NewQuery),NodeAction::AlterTable);
        if (n.tableProperties.value("genericJdbcCanWrite").toBool() && !isSystemCatalogNode(driver,n)) {
            actions.insert(actions.indexOf(NodeAction::ExportTable),NodeAction::ImportTable);
            actions.insert(actions.indexOf(NodeAction::MaintainTable),NodeAction::DeleteRows);
        }
        return actions;
    }
    if (driver==DatabaseKind::Salesforce && n.kind=="salesforceObject" &&
        n.tableProperties.value("queryable").toBool())
        return {NodeAction::Preview,NodeAction::SalesforceQuery,NodeAction::Refresh,NodeAction::CopyName};
    if ((driver==DatabaseKind::SunDb || driver==DatabaseKind::Oscar || driver==DatabaseKind::XuguDb || driver==DatabaseKind::Redshift) && isSystemCatalogNode(driver,n)) {
        auto actions=nodeActions(n.kind,opened,driver);
    if (driver==DatabaseKind::PrestoSql && n.kind=="builtin" && !n.tableProperties.value("invocationSql").toString().isEmpty())
        actions.prepend(NodeAction::CallSource);
        for (const auto action:{NodeAction::AlterTable,NodeAction::DeleteRows,NodeAction::ImportTable,
                NodeAction::NewSource,NodeAction::EditSource,NodeAction::DropSource,NodeAction::CompileObject,
                NodeAction::EditMaterializedViewSettings,NodeAction::RefreshMaterializedView,NodeAction::DebugSource})
            actions.removeAll(action);
        return actions;
    }
    if (driver==DatabaseKind::KwDb) {
        using A=NodeAction;
        const auto& kind=n.kind;
        const bool system=isSystemCatalogNode(driver,n);
        const bool series=n.tableProperties.value("kwdbEngine")=="TIME SERIES";
        if (kind=="database" || kind=="schema") {
            QVector<A> actions{opened?A::CloseDatabase:A::OpenDatabase,A::NewQuery,A::DatabaseConsole,
                A::RunDatabaseSqlFile,A::SearchDatabase,A::NamespaceProperties,A::Refresh,A::CopyName};
            if (!system) actions<<A::NewTable<<A::ClearAllTables<<A::DropAllTables;
            return actions;
        }
        if (kind=="tables") return system?QVector<A>{A::Refresh}:QVector<A>{A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="table") {
            QVector<A> actions{A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::ExportTable,A::Refresh,A::CopyName};
            if (!system) actions<<A::AlterTable<<A::RenameTable<<A::DropTable<<A::DeleteRows<<A::ImportTable<<A::DumpTable<<
                A::GenerateSql<<A::MaintainTable<<A::Dictionary<<A::CopyTable<<A::TablePermissions<<A::GenerateTableData<<A::TableModel;
            return actions;
        }
        if (kind=="views" || kind=="materializedViews" || kind=="functions" || kind=="procedures" || kind=="triggers") {
            if (system || (kind=="triggers" && n.object.isEmpty())) return {A::Refresh};
            return {A::NewSource,A::Refresh};
        }
        if (kind=="view" || kind=="materializedView") {
            QVector<A> actions{A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::Refresh,A::CopyName};
            if (!system) {
                actions<<A::DropSource<<A::RenameObject;
                if (kind=="materializedView") actions<<A::RefreshMaterializedView;
                else if (!series) actions<<A::EditSource;
            }
            return actions;
        }
        if (kind=="function" || kind=="procedure")
            return system?QVector<A>{A::Definition,A::CopyName}:QVector<A>{A::Definition,A::EditSource,A::DropSource,A::CallSource,A::Refresh,A::CopyName};
        if (kind=="trigger")
            return system?QVector<A>{A::Definition,A::CopyName}:QVector<A>{A::Definition,A::EditSource,A::RenameObject,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="columns" || kind=="indexes" || kind=="foreignKeys" || kind=="checks")
            return system || series?QVector<A>{A::Refresh}:QVector<A>{A::NewTableChild,A::Refresh};
        if (kind=="column" || kind=="index" || kind=="foreignKey" || kind=="check")
            return system || series?QVector<A>{A::ObjectProperties,A::CopyName}:
                QVector<A>{A::ObjectProperties,A::EditTableChild,A::DeleteTableChild,A::CopyName};
    }
    if (driver==DatabaseKind::CnosDb) {
        using A=NodeAction;
        const auto& kind=n.kind;
        const bool system=isSystemCatalogNode(driver,n);
        if (kind=="database") {
            QVector<A> actions{opened?A::CloseDatabase:A::OpenDatabase,A::NewQuery,A::DatabaseConsole,A::RunDatabaseSqlFile,
                A::SearchDatabase,A::Refresh,A::CopyName,A::NamespaceProperties};
            if (!system) actions<<A::NewDatabase<<A::DropCascade<<A::NewTable<<A::DumpDatabaseSql<<A::ClearAllTables<<A::DropAllTables;
            return actions;
        }
        if (kind=="tables") return system?QVector<A>{A::Refresh}:QVector<A>{A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="table") {
            QVector<A> actions{A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::ExportTable,A::Refresh,A::CopyName};
            if (!system && n.detail=="TSKV") actions<<A::AlterTable<<A::ImportTable<<A::DumpTable<<A::DropTable
                <<A::DeleteRows<<A::GenerateSql<<A::MaintainTable<<A::Dictionary<<A::CopyTable<<A::ServerAccounts<<A::GenerateTableData;
            return actions;
        }
        if (kind=="cnosStreams") return {A::Refresh,A::CopyName};
        if (kind=="cnosStream") return {A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::Refresh,A::CopyName};
        if (kind=="columns") return {A::Refresh,A::CopyName};
        if (kind=="column") return {A::ObjectProperties,A::CopyName};
    }
    if (driver==DatabaseKind::IoTDb) {
        using A=NodeAction;
        const auto& kind=n.kind;
        const bool table=n.tableProperties.value("iotdbTable").toBool();
        const bool system=isSystemCatalogNode(driver,n);
        if (kind=="database") {
            QVector<A> actions{opened?A::CloseDatabase:A::OpenDatabase,A::NewQuery,A::NamespaceProperties,A::SearchDatabase,A::Refresh,A::CopyName};
            if (!system) actions<<A::NewDatabase<<A::DropCascade<<A::DumpDatabaseSql;
            if (!system && table) actions<<A::NewTable<<A::ClearAllTables<<A::DropAllTables;
            return actions;
        }
        if (kind=="tables") return system?QVector<A>{A::Refresh}:QVector<A>{A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="table" || kind=="iotdbDevice") {
            QVector<A> actions{A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::ExportTable,A::Refresh,A::CopyName};
            if (!system) actions<<A::ImportTable<<A::DumpTable<<A::DeleteRows<<A::Dictionary<<A::MaintainTable<<A::GenerateTableData<<A::GenerateSql<<A::ServerAccounts;
            if (!system && table) actions<<A::AlterTable<<A::RenameTable<<A::DropTable<<A::CopyTable;
            return actions;
        }
        if (kind=="view") return {A::Preview,A::GenerateSql,A::Definition,A::EditSource,A::DropSource,
            A::RenameObject,A::ObjectProperties,A::Refresh,A::CopyName};
        if (kind=="function") return {A::Definition,A::CallSource,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="trigger") {
            const bool active=n.tableProperties.value("iotdbTriggerState").toString().compare("ACTIVE",Qt::CaseInsensitive)==0;
            return {A::Definition,A::EditSource,active?A::DisableTrigger:A::EnableTrigger,A::DropSource,A::Refresh,A::CopyName};
        }
        if (kind=="functions" || kind=="triggers") return {A::NewSource,A::Refresh};
        if (kind=="iotdbDevices" || kind=="iotdbTableDevices") return {A::Preview,A::Refresh,A::CopyName};
        if (kind=="iotdbMeasurements" || kind=="columns") return {A::Refresh,A::CopyName};
        if (kind=="column") return {A::ObjectProperties,A::CopyName};
    }
    if (driver==DatabaseKind::Tdengine) {
        using A=NodeAction;
        const auto& kind=n.kind;
        if (kind=="database") {
            QVector<A> actions{opened?A::CloseDatabase:A::OpenDatabase,A::NamespaceProperties,A::NewQuery,
                A::DatabaseConsole,A::RunDatabaseSqlFile,A::SearchDatabase,A::Refresh,A::CopyName};
            if (!isSystemCatalogNode(driver,n)) actions<<A::NewDatabase<<A::DropCascade<<A::DumpDatabaseSql
                <<A::NewTable<<A::NewSourceList<<A::ClearAllTables<<A::DropAllTables;
            return actions;
        }
        if (kind=="tables") return {A::NewTable,A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="tdStables") return {A::NewTable,A::Refresh};
        if (kind=="tdChildren") return {A::ClearAllTables,A::DropAllTables,A::Refresh};
        if (kind=="tdStreams") return {A::Refresh,A::CopyName};
        if (kind=="tdRsmas") return {A::NewSource,A::Refresh,A::CopyName};
        if (kind=="tdRsma") return {A::Definition,A::EditSource,A::DropSource,A::Refresh,A::CopyName};
        if (kind=="tdStream") return {A::Preview,A::Definition,A::CopyName};
        if (kind=="table") {
            const auto type=n.tableProperties.value("tdengineTableKind").toString();
            QVector<A> actions{A::Preview,A::Definition,A::ObjectProperties,A::NewQuery,A::ExportTable,A::Refresh,A::CopyName};
            if (isSystemCatalogNode(driver,n)) return actions;
            if (type=="NORMAL_TABLE" || type=="SUPER_TABLE" || type=="CHILD_TABLE") actions<<A::AlterTable;
            if (type=="NORMAL_TABLE" || type=="CHILD_TABLE")
                actions<<A::ImportTable<<A::GenerateTableData<<A::CopyTable;
            if (type=="SUPER_TABLE") actions<<A::CopyTable;
            if (type=="NORMAL_TABLE" || type=="CHILD_TABLE" || type=="SUPER_TABLE")
                actions<<A::GenerateSql<<A::DropTable<<A::DeleteRows<<A::DumpTable<<A::Dictionary
                       <<A::MaintainTable<<A::TablePermissions<<A::TableModel;
            return actions;
        }
        if (kind=="columns") return {A::Refresh,A::CopyName};
        if (kind=="column") return {A::ObjectProperties,A::CopyName};
        if (kind=="indexes") return {A::NewTableChild,A::Refresh};
        if (kind=="index") return n.tableProperties.value("tdengineSystemIndex").toBool() ?
            QVector<A>{A::ObjectProperties,A::CopyName} : QVector<A>{A::ObjectProperties,A::DeleteTableChild,A::CopyName};
    }
    if (driver==DatabaseKind::Kyuubi && n.kind!="connection") {
        if (n.tableProperties.value("kyuubiSparkCatalog").toBool())
            return scopedNodeActions(n,opened,DatabaseKind::SparkSql);
        return baseNodeActions(n.kind,opened,driver);
    }
    auto actions=nodeActions(n.kind,opened,driver);
    if (driver==DatabaseKind::Teradata && isRoutineObject(n.kind) &&
        n.tableProperties.value("teradataRoutineMetadataOnly").toBool())
        return {NodeAction::ObjectProperties,NodeAction::Separator,NodeAction::Refresh,NodeAction::CopyName};
    if (driver==DatabaseKind::Derby && n.kind=="schema" && n.schema=="APP") actions.removeAll(NodeAction::DropNamespace);
    if ((driver==DatabaseKind::Ignite3 || driver==DatabaseKind::Ignite2) && isSystemCatalogNode(driver,n)) {
        actions.removeAll(NodeAction::DumpDatabaseSql);
        actions.removeAll(NodeAction::DumpTable);
        actions.removeAll(NodeAction::CopyTable);
        actions.removeAll(NodeAction::NewTable);
        actions.removeAll(NodeAction::ClearAllTables);
        actions.removeAll(NodeAction::DropAllTables);
        actions.removeAll(NodeAction::NewSource);
        actions.removeAll(NodeAction::EditSource);
        actions.removeAll(NodeAction::DropSource);
    }
    const bool oceanBaseDatabase = driver == DatabaseKind::OceanBase && n.kind == "database";
    if (!oceanBaseDatabase && (n.kind == "database" || n.kind == "schema") &&
        isSystemCatalogNode(driver, n)) {
        actions.removeAll(NodeAction::DropNamespace);
        actions.removeAll(NodeAction::DropCascade);
    }
    if (driver==DatabaseKind::Access && n.kind=="table" && !accessLocalTable(n)) {
        for (auto action : {NodeAction::AlterTable,NodeAction::RenameTable,NodeAction::DropTable,
                NodeAction::DeleteRows,NodeAction::CopyTable,NodeAction::ImportTable,NodeAction::DumpTable,
                NodeAction::GenerateTableData,NodeAction::TableModel}) actions.removeAll(action);
    }
    if (driver==DatabaseKind::ManticoreSearch && n.kind=="table" && !manticoreLocalRt(n)) {
        for (auto action : {NodeAction::AlterTable,NodeAction::RenameTable,NodeAction::DeleteRows,NodeAction::TruncateTable,
                NodeAction::CopyTable,NodeAction::ImportTable,NodeAction::GenerateTableData}) actions.removeAll(action);
        if (n.object.startsWith("system.")) actions.removeAll(NodeAction::DropTable);
    }
    if (driver == DatabaseKind::Db2) {
        using A = NodeAction;
        const bool available = supportsDb2Mqt(driver, n);
        if (isSystemCatalogNode(driver, n)) {
            actions.removeAll(A::DumpDatabaseSql);
            if (n.kind == "schema") actions.removeAll(A::DropNamespace);
        }
        if (n.kind == "schema" && !supportsDb2SchemaCascade(n.schema)) actions.removeAll(A::DropCascade);
        if (n.kind == "materializedViews") {
            actions = {A::Refresh, A::CopyName};
            if (available) actions.prepend(A::NewDb2Mqt);
        } else if (n.kind == "materializedView") {
            actions = {A::Preview, A::NewQuery, A::ObjectProperties, A::Definition, A::Refresh, A::CopyName};
            if (available && !n.key.isEmpty()) {
                actions.insert(2, A::EditDb2Mqt);
                actions.insert(3, A::DropDb2Mqt);
                const auto maintenance = n.tableProperties.value("db2Maintenance").toString();
                const auto mode = n.tableProperties.value("db2Refresh").toString();
                if (maintenance == "system" && (mode == "I" || mode == "D")) actions.insert(3, A::RefreshDb2Mqt);
            }
        } else if (available && n.kind == "schema") {
            const auto next = actions.indexOf(A::NewTable);
            actions.insert(next < 0 ? actions.size() : next + 1, A::NewDb2Mqt);
        }
        if ((n.kind == "table" || n.kind == "index") && supportsObjectRename(driver, n)) {
            const auto index = actions.indexOf(A::Refresh);
            actions.insert(index < 0 ? actions.size() : index, A::RenameObject);
        }
    }
    if (supportsSqlServerIndexedViewTarget(driver, n)) {
        using A = NodeAction;
        if (n.kind != "view") {
            const auto source = actions.indexOf(A::NewSource);
            actions.insert(source < 0 ? actions.size() : source + 1, A::NewSqlServerIndexedView);
        } else if (n.tableProperties.value("sqlServerSchemaBound").toBool() &&
                   !n.tableProperties.value("sqlServerIndexed").toBool()) {
            actions.insert(actions.indexOf(A::EditSource) + 1, A::BuildSqlServerIndexedView);
        }
    }
    if (supportsInnoDbTablespaceTransport(driver, n)) {
        const auto edit = actions.indexOf(NodeAction::AlterTable);
        actions.insert(edit < 0 ? actions.size() : edit + 1, NodeAction::InnoDbTablespaceTransport);
    }
    if (supportsDb2TableMove(driver, n)) {
        const auto edit = actions.indexOf(NodeAction::AlterTable);
        actions.insert(edit < 0 ? actions.size() : edit + 1, NodeAction::MoveDb2Table);
    }
    if (driver==DatabaseKind::Doltgres && n.kind=="database" &&
        (n.database.compare("postgres",Qt::CaseInsensitive)==0 || n.database.contains('/')))
        actions.removeAll(NodeAction::DropNamespace);
    if (n.kind == "database" && (n.database == "template0" || n.database == "template1"))
        actions.removeAll(NodeAction::SetDatabaseTablespace);
    if (isCqlFamily(driver)) {
        using CqlAction = CqlTableAction;
        if (!supportsCqlTableAction(driver, n, CqlAction::Create))
            actions.removeAll(NodeAction::NewCqlTable);
        if (!supportsCqlTableAction(driver, n, CqlAction::EditOptions)) {
            actions.removeAll(NodeAction::EditCqlTableOptions);
            actions.removeAll(NodeAction::AddCqlColumn);
            actions.removeAll(NodeAction::DropCqlColumn);
            actions.removeAll(NodeAction::RenameCqlKeyColumn);
        }
        const bool system = isSystemKeyspace(n.schema);
        if (system) {
            actions.removeAll(NodeAction::ImportTable);
            actions.removeAll(NodeAction::ExportTable);
            actions.removeAll(NodeAction::DumpTable);
            actions.removeAll(NodeAction::CopyTable);
            actions.removeAll(NodeAction::GenerateTableData);
            actions.removeAll(NodeAction::TruncateTable);
            actions.removeAll(NodeAction::TablePermissions);
            actions.removeAll(NodeAction::Dictionary);
            actions.removeAll(NodeAction::DumpDatabaseSql);
            actions.removeAll(NodeAction::NewCqlIndex);
            actions.removeAll(NodeAction::DropCqlIndex);
            actions.removeAll(NodeAction::NewCqlView);
        }
        if (driver == DatabaseKind::ScyllaDb && n.kind == "table" && !system)
            actions.insert(actions.indexOf(NodeAction::Refresh), NodeAction::MaintainTable);
        const bool cdcLog = n.tableProperties.value("scyllaCdcLog").toBool();
        if (cdcLog) {
            for (const auto action : {NodeAction::ImportTable, NodeAction::DumpTable, NodeAction::CopyTable,
                 NodeAction::GenerateTableData, NodeAction::TruncateTable, NodeAction::TablePermissions,
                 NodeAction::NewCqlIndex, NodeAction::DropCqlIndex, NodeAction::GenerateSql})
                actions.removeAll(action);
        }
        if ((n.kind == "table" || n.kind == "view") &&
            (system || cdcLog || n.key.isEmpty() || n.tableProperties.value("indexStorageView").toBool())) {
            actions.removeAll(NodeAction::DropSource);
            actions.removeAll(NodeAction::EditCqlView);
            actions.removeAll(NodeAction::NewCqlView);
        }
    }
    if (isMongoFamily(driver)) {
        const bool system=isSystemMongoDatabase(n.database) || n.object.startsWith("system.");
        if (system) {
            actions.removeAll(NodeAction::DropNamespace);
            actions.removeAll(NodeAction::DumpDatabaseSql);
            actions.removeAll(NodeAction::MongoCreateCollection);
            actions.removeAll(NodeAction::MongoInsertDocument);
            actions.removeAll(NodeAction::MongoCreateIndex);
            actions.removeAll(NodeAction::MongoDropCollection);
        }
        if (system || n.name=="_id_" || n.tableProperties.value("mongoPrimaryIndex").toBool()) {
            actions.removeAll(NodeAction::MongoEditIndex);
            actions.removeAll(NodeAction::MongoDropIndex);
        }
    }
    if (driver==DatabaseKind::DatabricksSql) {
        if (n.kind=="indexes") actions.removeAll(NodeAction::NewTableChild);
        if (n.database=="hive_metastore") actions.removeAll(NodeAction::EditDatabase);
        if (n.kind=="database" && n.database=="hive_metastore") {
            actions.removeAll(NodeAction::DropNamespace);
            actions.removeAll(NodeAction::DropCascade);
        }
        if (n.database=="hive_metastore" && n.kind=="functions") actions.removeAll(NodeAction::NewSource);
        if (n.tableProperties.value("hiveRoutine").toBool()) {
            actions.removeAll(NodeAction::EditSource);
            actions.removeAll(NodeAction::NewSource);
        }
    }
    if (driver==DatabaseKind::Snowflake) {
        const bool hybrid=n.tableProperties.value("snowflakeHybrid").toBool();
        if (n.kind=="indexes" && !hybrid) actions.removeAll(NodeAction::NewTableChild);
        if (n.kind=="checks" && hybrid) actions.removeAll(NodeAction::NewTableChild);
        if ((n.kind=="primaryKey" && hybrid) ||
            n.tableProperties.contains("snowflakeProtectedReason")) {
            for (auto action:{NodeAction::EditTableChild,NodeAction::DeleteTableChild,NodeAction::NewTableChild})
                actions.removeAll(action);
        }
    }
    if (driver==DatabaseKind::Neo4j && n.kind=="database" &&
        (n.database=="system" || (n.tableProperties.contains("neoType") &&
                                 n.tableProperties.value("neoType").toString()!="standard"))) {
        actions.removeAll(NodeAction::DropNamespace);
        actions.removeAll(NodeAction::DropCascade);
        actions.removeAll(NodeAction::DumpDatabaseSql);
    }
    if (isSpanner(driver) && n.kind=="schema" && (n.schema.isEmpty() ||
        (driver==DatabaseKind::SpannerPostgres && n.schema=="public")))
        actions.removeAll(NodeAction::DropNamespace);
    if (driver==DatabaseKind::BigQuery && n.kind=="table" && !n.detail.isEmpty() && n.detail!="TABLE")
        return {NodeAction::Preview,NodeAction::Definition,NodeAction::ObjectProperties,NodeAction::NewQuery,
                NodeAction::ExportTable,NodeAction::Refresh,NodeAction::CopyName};
    if (driver==DatabaseKind::Impala) {
        if (n.kind=="database" && n.database.compare("default",Qt::CaseInsensitive)==0) {
            actions.removeAll(NodeAction::DropNamespace);
            actions.removeAll(NodeAction::DropCascade);
        }
        if (n.kind=="indexes" || n.kind=="primaryKey") {
            actions.removeAll(NodeAction::NewTableChild);
            actions.removeAll(NodeAction::EditTableChild);
            actions.removeAll(NodeAction::DeleteTableChild);
        }
        if (n.kind=="impalaPartitions") return {NodeAction::Refresh,NodeAction::CopyName};
        if (n.kind=="impalaPartition") return {NodeAction::Preview,NodeAction::CopyName};
    }
    if (driver==DatabaseKind::SparkSql) {
        if (n.kind=="database") {
            actions.removeAll(NodeAction::NewTable);
            actions.removeAll(NodeAction::DumpDatabaseSql);
        }
        if (n.kind=="schema" && n.database=="spark_catalog" && n.schema.compare("default",Qt::CaseInsensitive)==0) {
            actions.removeAll(NodeAction::DropNamespace);
            actions.removeAll(NodeAction::DropCascade);
        }
        if (n.kind=="hivePartitions") return {NodeAction::Refresh,NodeAction::CopyName};
        if (n.kind=="hivePartition") return {NodeAction::Preview,NodeAction::CopyName};
    }
    if (driver==DatabaseKind::Hive || usesTranswarpWarehouse(driver)) {
        if (n.kind=="schema" && n.schema.compare("default",Qt::CaseInsensitive)==0) {
            actions.removeAll(NodeAction::DropNamespace);
            actions.removeAll(NodeAction::DropCascade);
        }
        if (n.kind=="hivePartitions") return {NodeAction::Refresh,NodeAction::CopyName};
        if (n.kind=="hivePartition") return {NodeAction::Preview,NodeAction::CopyName};
        if (driver==DatabaseKind::ArgoDb && n.kind=="primaryKey" && n.tableProperties.value("argoRowKey").toBool()) {
            actions.removeAll(NodeAction::EditTableChild);
            actions.removeAll(NodeAction::DeleteTableChild);
        }
    }
    if (n.kind == "schema" && protectedSchema(driver, n.schema)) {
        actions.removeAll(NodeAction::EditDatabase);
        actions.removeAll(NodeAction::DropNamespace);
        actions.removeAll(NodeAction::DropCascade);
    }
    if((usesTranswarpWarehouse(driver) || (driver==DatabaseKind::Oscar && n.kind=="procedure")) && n.tableProperties.value("routineOverloads").toInt()>1)actions.removeAll(NodeAction::DropSource);
    if(driver==DatabaseKind::Oscar && n.tableProperties.value("routineOverloads").toInt()>1)actions.removeAll(NodeAction::CompileObject);
    if (driver == DatabaseKind::ClickHouse && isSystemCatalogNode(driver, n))
        actions.removeAll(NodeAction::DumpDatabaseSql);
    if(driver==DatabaseKind::ClickHouse && n.kind=="view" && !n.detail.isEmpty() && n.detail!="View")for(auto a:{NodeAction::EditSource,NodeAction::NewSource,NodeAction::DropSource})actions.removeAll(a);
    if (driver == DatabaseKind::ClickHouse && n.kind == "materializedView") {
        if (!hasClickHouseMaterializedViewIdentity(n)) {
            for (auto a : {NodeAction::EditSource, NodeAction::DropSource, NodeAction::RefreshMaterializedView}) actions.removeAll(a);
        } else if (!n.tableProperties["scheduledRefresh"].toBool()) {
            actions.removeAll(NodeAction::RefreshMaterializedView);
        }
    }
    if (isPackageMember(n)) {
        for (auto action : {NodeAction::NewSource, NodeAction::DropSource, NodeAction::DropCascade, NodeAction::DebugSource})
            actions.removeAll(action);
        if (driver == DatabaseKind::MogDb) actions.removeAll(NodeAction::CompileObject);
    }
    if (n.kind=="database" && (((driver==DatabaseKind::GaussDb || driver==DatabaseKind::Vastbase ||
        usesPostgresCoordinator(driver)) && n.database=="postgres") ||
        (driver==DatabaseKind::HighGo && n.database.compare("highgo",Qt::CaseInsensitive)==0)))
        actions.removeAll(NodeAction::DropNamespace);
    if (!supportsObjectRename(driver, n)) actions.removeAll(NodeAction::RenameObject);
    if ((usesOracleSql(driver) || usesSchemaOnlyJdbc(driver) || usesNativePostgres(driver) || usesPostgresJdbcBindings(driver)) && n.kind == "index" && !isSystemCatalogNode(driver, n)) {
        ConnectionProfile profile;
        profile.driver = driver;
        if (tablespaceActions(profile, n).contains(TablespaceAction::MoveIndex)) {
            const auto refresh = actions.indexOf(NodeAction::Refresh);
            actions.insert(refresh < 0 ? actions.size() : refresh, NodeAction::ManageTablespace);
        }
    }
    return actions;
}
inline QVector<NodeAction> nodeActions(const CatalogNode& n,bool opened=false,DatabaseKind driver=DatabaseKind::Unknown) {
    auto actions=scopedNodeActions(n,opened,driver);
    using A=NodeAction;
    if (!actions.contains(A::GenerateSql) &&
        (supportsCatalogDdl(driver,n,CatalogDdl::Create) || supportsCatalogDdl(driver,n,CatalogDdl::Drop))) {
        const auto refresh=actions.indexOf(A::Refresh);
        actions.insert(refresh<0 ? actions.size() : refresh,A::GenerateSql);
    }
    return actions;
}
}
