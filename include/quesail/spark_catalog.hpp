#pragma once

#include "background_tasks.hpp"
#include "table_design.hpp"

namespace quesail {
struct MetadataSnapshot;
struct SourceDefinition;

ConnectionProfile scopeSparkCatalog(ConnectionProfile, const QString& catalog);
QString sparkNamespaceSql(const ConnectionProfile&, const CatalogNode&);
QString sparkQualifiedName(const ConnectionProfile&, const CatalogNode&);
CatalogResult loadSparkCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readSparkTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
SourceDefinition readSparkSource(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString sparkDefinitionText(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
MetadataSnapshot collectSparkMetadata(Database&, const ConnectionProfile&, const QString& catalog, const QString& schema,
                                      const Cancellation&, bool definitions);
QString exportSparkSchema(const ConnectionProfile&, const CatalogNode&, const QString&, const TaskContext&);
}
