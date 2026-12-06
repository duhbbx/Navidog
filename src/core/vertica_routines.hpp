#pragma once

#include "navidog/source_design.hpp"

namespace navidog {
CatalogResult loadVerticaRoutines(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDefinition readVerticaRoutine(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString verticaRoutineTemplate(const CatalogNode&);
QString verticaRoutineDropSql(const CatalogNode&);
QString verticaRoutineCallSql(const SourceDefinition&);
QString rewriteVerticaRoutine(const QString&,const CatalogNode&);
SourceDesignResult applyVerticaRoutine(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,
                                      const QString&,bool,const Cancellation&);
}
