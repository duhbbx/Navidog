#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"
#include "table_design.hpp"

namespace quesail {
struct MetadataSnapshot;
QString snowflakeLiteral(QString);
QString snowflakeQualifiedName(const ConnectionProfile&, const CatalogNode&);
QString snowflakeDefinitionSql(const ConnectionProfile&, const CatalogNode&);
CatalogResult loadSnowflakeCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
CatalogNode readSnowflakeObject(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readSnowflakeTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
bool snowflakeWritableTable(const CatalogNode&);
MetadataSnapshot collectSnowflakeMetadata(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool);
QString exportSnowflakeNamespace(const ConnectionProfile&, const CatalogNode&, const QString&, const TaskContext&);
}
