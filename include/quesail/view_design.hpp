#pragma once
#include "catalog.hpp"
#include <optional>

namespace quesail {
// SQL compatibility is local to view operations; the connection keeps its
// original driver, transport and credentials.
DatabaseKind viewSqlKind(DatabaseKind);
bool supportsViewDesign(DatabaseKind);
QString viewQualifiedName(const ConnectionProfile&, const CatalogNode&);
// Doris / StarRocks use ALTER and preserve CREATE-only header options.
QString viewAlterStatement(const ConnectionProfile&, const QString& definition, const QString& baseline);
bool supportsMaterializedViewRefresh(DatabaseKind);
bool greatSqlMaterializedViewsAvailable(Database&, const Cancellation&);
bool mysqlHeatWaveAvailable(Database&, const Cancellation&);
bool oceanBaseMySqlMaterializedViewsAvailable(Database&, const Cancellation&);
bool polarDbMySqlMaterializedViewsAvailable(Database&, const Cancellation&);
QueryResult readPolarDbXRelations(Database&, const QString& database, const Cancellation&);
QString readPolarDbXMaterializedViewDefinition(Database&, const ConnectionProfile&, const CatalogNode&,
                                              const Cancellation&);
bool isMySqlMaterializedViewDefinition(const QString&);
std::optional<bool> mysqlViewMaterialization(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
bool hasClickHouseMaterializedViewIdentity(const CatalogNode&);
QString readClickHouseViewIdentity(Database&, const ConnectionProfile&,
                                              const CatalogNode&, const Cancellation&);
QString clickHouseMaterializedViewAlterSql(const ConnectionProfile&, const CatalogNode&,
                                          const QString& definition, const QString& baseline);
QString materializedViewRefreshSql(const ConnectionProfile&, const CatalogNode&);
}
