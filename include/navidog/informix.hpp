#pragma once

#include "navidog/catalog.hpp"
#include "navidog/table_design.hpp"
#include "navidog/source_design.hpp"

namespace navidog {
constexpr bool usesInformixObjectCatalog(DatabaseKind kind) {
    return kind == DatabaseKind::Informix;
}

ConnectionProfile informixObjectProfile(ConnectionProfile, const CatalogNode&);
QString informixDatabase(Database&, const Cancellation&);
bool informixLoggedDatabase(Database&, const QString&, const Cancellation&);
QString informixTableIdentity(Database&, const CatalogNode&, const Cancellation&);
bool informixScalarColumn(const TableColumn&);
QString informixPageClause(qint64 offset, int limit);
TableDefinition readInformixTable(Database&, const CatalogNode&, const Cancellation&);
QString informixSourceTemplate(const ConnectionProfile&, const CatalogNode&);
SourceDefinition readInformixSource(Database&, const CatalogNode&, const Cancellation&);
SourceDesignResult applyInformixSource(const ConnectionProfile&, const SourceDefinition&, const CatalogNode&,
                                      const QString&, bool, const Cancellation&);
CatalogResult loadInformixObjects(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
}
