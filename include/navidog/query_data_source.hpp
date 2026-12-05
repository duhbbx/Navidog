#pragma once
#include "database.hpp"

namespace navidog {
struct CatalogNode;
// Resolve a simple SELECT against the same session that ran it.
std::optional<QueryDataSource> queryDataSource(Database&, const ConnectionProfile&, const QString&,
                                               const Cancellation&, const QueryResult* snapshot = nullptr);
bool supportsCachedQueryEditing(DatabaseKind);
QString queryEditTableIdentity(Database&, const CatalogNode&, const Cancellation&,
                                 DatabaseKind = DatabaseKind::Oracle);
}
