#pragma once

#include "jdbc_routine_call.hpp"

namespace navidog {
void readPostgresRoutineCall(Database&, const ConnectionProfile&, SourceDefinition&, const Cancellation&,
                             bool genericJdbc = false);
QString postgresRoutineCallSql(const SourceDefinition&, const QHash<int,JdbcRoutineArgument>& = {});
QueryResult executePostgresRoutine(const ConnectionProfile&, const SourceDefinition&,
                                   const QHash<int,JdbcRoutineArgument>&, const Cancellation&, bool trace = false);
QString postgresRoutineValidationPreview(const ConnectionProfile&, const CatalogNode&);
void validatePostgresRoutine(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
}
