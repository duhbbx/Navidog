#pragma once

#include "navidog/object_management.hpp"

namespace navidog {
enum class TablespaceFamily { Unsupported, PostgreSql, Oracle, MySql, Dameng };
enum class TablespaceAction {
    Create, Rename, SetOwner, SetComment, Drop, Online, Offline, ReadOnly, ReadWrite,
    AddFile, Encrypt, Decrypt
};
struct TablespaceRequest {
    TablespaceAction action = TablespaceAction::Create;
    QString name, location, owner, comment;
    int sizeMiB = 64;
    bool temporary = false, bigfile = false, relative = false;
};

TablespaceFamily tablespaceFamily(DatabaseKind);
QVector<TablespaceAction> tablespaceActions(const ConnectionProfile&, const CatalogNode&);
QString tablespaceActionName(TablespaceAction);
QString tablespaceSql(const ConnectionProfile&, const CatalogNode&, const TablespaceRequest&);
CatalogResult loadTablespaces(Database&, const ConnectionProfile&, const Cancellation&);
CatalogObjectDetails readTablespaceDetails(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
CatalogObjectChangeResult applyTablespace(const ConnectionProfile&, const CatalogNode&, const TablespaceRequest&,
                                          const Cancellation&);
}
