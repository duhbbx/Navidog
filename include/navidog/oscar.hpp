#pragma once

#include "navidog/source_design.hpp"

namespace navidog {
QString oscarCurrentSchema(Database&, const Cancellation&);
QString oscarTableIdentity(Database&, const CatalogNode&, const Cancellation&);
bool oscarMaterializedCatalogAvailable(Database&, const Cancellation&);
CatalogResult loadOscarMaterializedViews(Database&, const CatalogNode&, const Cancellation&);
SourceDefinition readOscarView(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString oscarMaterializedViewRefreshSql(const ConnectionProfile&, const CatalogNode&);
SourceDesignResult replaceOscarMaterializedView(Database&, const ConnectionProfile&,
    const SourceDefinition&, const CatalogNode&, const QString&, const Cancellation&);
}
