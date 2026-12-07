#pragma once

#include "background_tasks.hpp"
#include "table_design.hpp"

namespace quesail {
struct MetadataSnapshot;
struct SourceDefinition;
QString hiveSqlLiteral(QString);
SourceDefinition readHiveSource(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString hiveDefinitionText(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readHiveTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
CatalogResult loadHiveObjectCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
MetadataSnapshot collectHiveMetadata(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool definitions);
QString exportHiveSchema(const ConnectionProfile&, const CatalogNode&, const QString&, const TaskContext&);
}
