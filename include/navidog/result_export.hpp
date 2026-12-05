#pragma once
#include "background_tasks.hpp"
namespace navidog {
struct TableDefinition;
struct SqlServerTableInsert {
    QueryResult result;
    bool identityInsert = false;
};
SqlServerTableInsert projectSqlServerTableInsert(const QueryResult&, const TableDefinition&);
enum class ResultExportFormat { Csv, Json, Sql };
QByteArray exportResult(const QueryResult&,ResultExportFormat,DatabaseKind,const QString& tableName={});
QByteArray exportInsertRows(const QueryResult&, DatabaseKind, const QString& schema, const QString& tableName,
                            const Cancellation&);
TaskResult exportResultFile(const QString& path, const QueryResult&, ResultExportFormat,
                            DatabaseKind, const QString& tableName, const TaskContext&,
                            const QString& schema = {}, bool identityInsert = false);
}
