#pragma once
#include "source_design.hpp"
namespace navidog {
CatalogResult loadDatabendRoutines(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
SourceDefinition readDatabendRoutine(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QString databendRoutineTemplate(const CatalogNode&);
QString databendRoutineDropSql(const CatalogNode&);
QString databendRoutineCallSql(const SourceDefinition&);
QString rewriteDatabendRoutine(const QString&, const CatalogNode&);
SourceDesignResult applyDatabendRoutine(const ConnectionProfile&, const SourceDefinition&, const CatalogNode&,
                                       const QString&, bool, const Cancellation&);
}
