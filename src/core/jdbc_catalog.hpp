#pragma once

#include "navidog/catalog.hpp"
#include "navidog/metadata_cache.hpp"
#include "navidog/table_design.hpp"

namespace navidog {
QString requireMogDbDatabase(Database&, const QString& expected, const Cancellation&);
void mogDbTransaction(Database&, TransactionAction, const Cancellation&);
CatalogResult loadJdbcCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
MetadataSnapshot collectJdbcMetadata(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool);
MetadataSnapshot collectTrinoMetadata(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool);
QueryResult readTrinoMaterializedViews(Database&, const QString& catalog, const QString& schema,
                                       QueryLimits, const Cancellation&);
TableDefinition readJdbcTable(Database&, const CatalogNode&, const Cancellation&);
}
