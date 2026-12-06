#pragma once
#include "navidog/source_design.hpp"

namespace navidog {
bool usesOlapRoutines(DatabaseKind);
CatalogResult loadOlapRoutines(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDefinition readOlapRoutine(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString olapRoutineTemplate(const ConnectionProfile&,const CatalogNode&);
QString olapRoutineDrop(const ConnectionProfile&,const CatalogNode&);
QString rewriteOlapRoutine(const QString&,const ConnectionProfile&,const CatalogNode&);
QString olapRoutineCall(const SourceDefinition&);
SourceDesignResult applyOlapRoutine(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,const QString&,bool,const Cancellation&);
}
