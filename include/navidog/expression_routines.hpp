#pragma once
#include "source_design.hpp"
namespace navidog {
bool usesExpressionRoutines(DatabaseKind);
CatalogResult loadExpressionRoutines(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDefinition readExpressionRoutine(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString expressionRoutineTemplate(const ConnectionProfile&,const CatalogNode&);
QString expressionRoutineDropSql(const ConnectionProfile&,const CatalogNode&);
QString rewriteExpressionRoutine(const QString&,const ConnectionProfile&,const CatalogNode&);
SourceDesignResult applyExpressionRoutine(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,
                                         const QString&,bool,const Cancellation&);
}
