#pragma once
#include "object_management.hpp"

namespace navidog {
struct CqlIndexRequest {
    QString name, column;
    bool drop = false;
    bool storageAttached = false;
};

CatalogResult loadCqlIndexes(Database&, const CatalogNode&, const Cancellation&);
CatalogObjectDetails readCqlIndexDetails(Database&, const CatalogNode&, const Cancellation&);
QString cqlIndexSql(const ConnectionProfile&, const CatalogNode&, const CqlIndexRequest&);
CatalogObjectChangeResult applyCqlIndex(const ConnectionProfile&, const CatalogNode&, const CqlIndexRequest&, const Cancellation&);
}
