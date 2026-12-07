#pragma once

#include "source_design.hpp"

namespace quesail {
enum class JdbcRoutineArgumentMode { Value, Null, Default };
struct JdbcRoutineArgument {
    JdbcRoutineArgumentMode mode = JdbcRoutineArgumentMode::Null;
    QString text;
};
struct JdbcRoutineCall {
    QString sql;
    QVector<JdbcCallParameter> parameters;
};
bool jdbcRoutineInput(const CatalogNode&);
QString jdbcDebugCallSql(DatabaseKind, const SourceDefinition&, const QHash<int,QString>&);
JdbcRoutineCall jdbcRoutineCall(DatabaseKind, const SourceDefinition&, const QHash<int,JdbcRoutineArgument>&);
QueryResult executeJdbcRoutine(const ConnectionProfile&, const SourceDefinition&,
                                 const QHash<int,JdbcRoutineArgument>&, const Cancellation&,
                                 bool trace = false, const QString& trialSql = {});
QueryResult executeTrinoRoutineTrial(Database&, const SourceDefinition&, const JdbcRoutineCall&, const Cancellation&);
QueryResult executeSunDbRoutineTrace(Database&, const JdbcRoutineCall&, const Cancellation&);
QVector<CatalogNode> readSqlServerRoutineParameters(Database&, const CatalogNode&, const Cancellation&);
QString sqlServerRoutineCallSql(const SourceDefinition&, const QHash<int,JdbcRoutineArgument>&);
QueryResult executeSqlServerRoutine(const ConnectionProfile&, const SourceDefinition&,
                                    const QHash<int,JdbcRoutineArgument>&, const Cancellation&);
bool supportsNativeMySqlRoutineCall(DatabaseKind);
QString mysqlRoutineCallSql(DatabaseKind, const SourceDefinition&, const QHash<int,JdbcRoutineArgument>&);
QueryResult executeMySqlRoutine(const ConnectionProfile&, const SourceDefinition&,
                               const QHash<int,JdbcRoutineArgument>&, const Cancellation&);
}
