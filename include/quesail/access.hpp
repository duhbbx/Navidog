#pragma once

#include "metadata_cache.hpp"
#include "table_design.hpp"

namespace quesail {

bool accessSystemName(const QString&);
QString accessIdentifier(const QString&);
QString accessTableName(const CatalogNode&);
bool accessLocalTable(const CatalogNode&);
bool accessReadOnlyStatement(const QString&);
bool accessWritableColumn(const TableColumn&);
CatalogResult loadAccessCatalog(Database&, const CatalogNode&, const Cancellation&);
TableDefinition readAccessTable(Database&, const CatalogNode&, const Cancellation&, bool details);
MetadataSnapshot collectAccessMetadata(Database&, const ConnectionProfile&, const Cancellation&, bool fields, bool definitions, bool indexes=false);
QStringList accessTableDdl(const TableDefinition&);
QStringList accessTableChanges(const TableDefinition&, const TableDefinition&);
QString accessSavedQuery(Database&, const CatalogNode&, const Cancellation&);
QString accessValueSql(const QVariant&, const QString& type);

}
