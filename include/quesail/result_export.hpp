#pragma once
#include "background_tasks.hpp"
namespace quesail {
struct TableDefinition;
struct TableInsertProjection {
    QueryResult result;
    bool identityInsert = false;
};
TableInsertProjection projectTableInsert(const QueryResult&, const TableDefinition&, DatabaseKind);
enum class ResultExportFormat { Csv, Json, Sql };
DatabaseKind cachedSqlDialect(DatabaseKind connectionKind, const QueryResult&);
QByteArray exportResult(const QueryResult&,ResultExportFormat,DatabaseKind,const QString& tableName={});
QByteArray exportInsertRows(const QueryResult&, DatabaseKind, const QString& schema, const QString& tableName,
                            const Cancellation&, bool postgresIdentity = false, const QString& database = {});
TaskResult exportResultFile(const QString& path, const QueryResult&, ResultExportFormat,
                            DatabaseKind, const QString& tableName, const TaskContext&,
                            const QString& schema = {}, bool identityInsert = false, const QString& database = {});
}
