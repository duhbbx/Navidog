#pragma once

#include "background_tasks.hpp"
#include "table_design.hpp"

namespace navidog {
struct MetadataSnapshot;
struct SourceDefinition;
QString databricksLiteral(QString);
QString databricksQualifiedName(const ConnectionProfile&, const CatalogNode&);
QString databricksDefinitionSql(const ConnectionProfile&, const CatalogNode&);
CatalogResult loadDatabricksCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
CatalogNode readDatabricksObject(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readDatabricksTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
MetadataSnapshot collectDatabricksMetadata(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool definitions);
SourceDefinition readDatabricksSource(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString databricksCallSql(const ConnectionProfile&, const SourceDefinition&);
bool databricksManagedTable(const CatalogNode&);
QString exportDatabricksNamespace(const ConnectionProfile&, const CatalogNode&, const QString&, const TaskContext&);
}
