#pragma once
#include "catalog.hpp"

namespace navidog {
// SQL compatibility is local to view operations; the connection keeps its
// original driver, transport and credentials.
DatabaseKind viewSqlKind(DatabaseKind);
bool supportsViewDesign(DatabaseKind);
QString viewQualifiedName(const ConnectionProfile&, const CatalogNode&);
// Doris / StarRocks use ALTER and preserve CREATE-only header options.
QString viewAlterStatement(const ConnectionProfile&, const QString& definition, const QString& baseline);
bool supportsMaterializedViewRefresh(DatabaseKind);
bool hasClickHouseMaterializedViewIdentity(const CatalogNode&);
QString readClickHouseMaterializedViewIdentity(Database&, const ConnectionProfile&,
                                              const CatalogNode&, const Cancellation&);
QString clickHouseMaterializedViewAlterSql(const ConnectionProfile&, const CatalogNode&,
                                          const QString& definition, const QString& baseline);
QString materializedViewRefreshSql(const ConnectionProfile&, const CatalogNode&);
}
