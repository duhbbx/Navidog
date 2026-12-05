#pragma once

#include "navidog/object_management.hpp"

namespace navidog {
enum class TablespaceFamily { Unsupported, PostgreSql, Oracle, MySql, Dameng, Db2 };
enum class Db2TablespaceType { Regular, Large, UserTemporary };
enum class TablespaceAction {
    Create, Rename, SetOwner, SetComment, Drop, Online, Offline, ReadOnly, ReadWrite,
    AddFile, Encrypt, Decrypt, DropWithContents, ConfigureFileGrowth, SetDatabaseDefault
};
struct TablespaceRequest {
    TablespaceAction action = TablespaceAction::Create;
    QString name, location, owner, comment;
    int sizeMiB = 64;
    bool temporary = false, bigfile = false, relative = false;
    Db2TablespaceType db2Type = Db2TablespaceType::Regular;
    QString fileIdentity, expectedDefault, expectedDatabase;
    bool autoExtend = false;
    int growthStepKiB = 1024, growthLimitMiB = 128;
};

constexpr bool supportsDatabaseTablespaceMove(DatabaseKind kind) {
    return kind == DatabaseKind::PostgreSQL || kind == DatabaseKind::TimescaleDb;
}
ConnectionProfile databaseTablespaceAdmin(ConnectionProfile, const CatalogNode&);
CatalogObjectDetails readDatabaseTablespaceSettings(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TablespaceFamily tablespaceFamily(DatabaseKind);
QVector<TablespaceAction> tablespaceActions(const ConnectionProfile&, const CatalogNode&);
QString tablespaceActionName(TablespaceAction);
QString tablespaceSql(const ConnectionProfile&, const CatalogNode&, const TablespaceRequest&);
CatalogResult loadTablespaces(Database&, const ConnectionProfile&, const Cancellation&);
CatalogObjectDetails readTablespaceDetails(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
CatalogObjectChangeResult applyTablespace(const ConnectionProfile&, const CatalogNode&, const TablespaceRequest&,
                                          const Cancellation&);
}
