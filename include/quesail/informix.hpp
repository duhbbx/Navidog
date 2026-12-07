#pragma once

#include "quesail/catalog.hpp"
#include "quesail/table_design.hpp"
#include "quesail/source_design.hpp"

namespace quesail {
constexpr bool usesInformixObjectCatalog(DatabaseKind kind) {
    return kind == DatabaseKind::Informix || kind == DatabaseKind::GBase8s;
}

enum class InformixSqlMode { Native, Configured, Oracle };
bool gbase8sOracleMode(const ConnectionProfile&);
ConnectionProfile informixObjectProfile(ConnectionProfile, const CatalogNode&,
                                        InformixSqlMode = InformixSqlMode::Native);
QString informixDatabase(Database&, const Cancellation&);
bool informixLoggedDatabase(Database&, const QString&, const Cancellation&);
QString informixTableIdentity(Database&, const CatalogNode&, const Cancellation&, DatabaseKind);
bool informixScalarColumn(const TableColumn&);
QString informixPageClause(qint64 offset, int limit);
TableDefinition readInformixTable(Database&, const CatalogNode&, const Cancellation&, DatabaseKind);
QString gbase8sMaterializedMarker();
bool gbase8sOracleTrigger(const QString&);
QString gbase8sOracleTriggerSql(const ConnectionProfile&, const CatalogNode&, const QString&, bool replace);
QString informixSourceTemplate(const ConnectionProfile&, const CatalogNode&);
SourceDefinition readInformixSource(Database&, const CatalogNode&, const Cancellation&);
SourceDesignResult applyInformixSource(const ConnectionProfile&, const SourceDefinition&, const CatalogNode&,
                                      const QString&, bool, const Cancellation&);
CatalogResult loadInformixObjects(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
}
