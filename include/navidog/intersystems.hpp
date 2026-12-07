#pragma once
#include "navidog/namespace_design.hpp"
#include "navidog/metadata_cache.hpp"
#include "navidog/source_design.hpp"
#include "navidog/table_design.hpp"
#include "navidog/table_actions.hpp"

namespace navidog {
bool interSystemsSystemSchema(const QString&);
bool interSystemsSupportsSchemaDdl(const QString& serverVersion);
QString interSystemsNamespaceSql(DatabaseKind, NamespaceKind, const QString&, bool drop, bool cascade = false);
CatalogResult loadInterSystemsNamespaces(const ConnectionProfile&, const Cancellation&);
CatalogResult loadInterSystemsSchemas(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString interSystemsRelationName(const CatalogNode&, DatabaseKind);
QString interSystemsPageSql(const QStringList& projection, const QString& from, const QStringList& order,
                           qint64 offset, int count, const QString& rowIdAlias = {});
bool interSystemsScalar(const TableColumn&);
MetadataSnapshot collectInterSystemsSearch(Database&, const ConnectionProfile&, const QString& schema,
                                          bool code, bool indexes, bool includeSystem, const Cancellation&);
TableDefinition readInterSystemsTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
QStringList interSystemsTableChanges(const ConnectionProfile&, const TableDefinition&, const TableDefinition&);
QString interSystemsTableGrantSql(const ConnectionProfile&, const TableTask&);
QString interSystemsNativeDdl(Database&, const QString& schema, const QString& relation, const Cancellation&);
QString interSystemsCatalogDdl(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString exportInterSystemsStructure(const ConnectionProfile&, const CatalogNode&, const QString& path, const TaskContext&);
QString interSystemsTableDdl(const ConnectionProfile&, const TableDefinition&, const CatalogNode& destination);
SourceDefinition readInterSystemsView(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
}
