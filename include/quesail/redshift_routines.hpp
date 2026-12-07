#pragma once
#include "source_design.hpp"
namespace quesail {
struct JdbcRoutineCall;
CatalogResult loadRedshiftRoutines(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDefinition readRedshiftRoutine(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString redshiftRoutineTemplate(const ConnectionProfile&,const CatalogNode&);
QString redshiftRoutineDropSql(const ConnectionProfile&,const CatalogNode&);
QString rewriteRedshiftRoutine(const QString&,const ConnectionProfile&,const CatalogNode&);
QString redshiftRoutineChangeSql(const QString&,const ConnectionProfile&,const CatalogNode&,bool);
void validateRedshiftRoutine(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
QueryResult executeRedshiftRoutineTrace(Database&, const SourceDefinition&, const JdbcRoutineCall&,
                                       const Cancellation&);
SourceDesignResult applyRedshiftRoutine(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,const QString&,bool,const Cancellation&);
}
