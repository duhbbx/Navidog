#pragma once
#include "source_design.hpp"
namespace quesail {
bool usesStandardRoutines(DatabaseKind);
CatalogResult loadStandardRoutines(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDefinition readStandardRoutine(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString standardRoutineTemplate(const ConnectionProfile&,const CatalogNode&);
QString standardRoutineDropSql(const ConnectionProfile&,const CatalogNode&);
QString standardRoutineCallSql(const ConnectionProfile&,const SourceDefinition&);
QString rewriteStandardRoutine(const QString&,const ConnectionProfile&,const CatalogNode&);
QString standardRoutineChangeSql(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,const QString&,bool);
SourceDesignResult applyStandardRoutine(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,const QString&,bool,const Cancellation&);
}
