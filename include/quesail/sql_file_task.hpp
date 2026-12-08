#pragma once

#include "background_tasks.hpp"
#include "script_document.hpp"

namespace quesail {

inline constexpr int maxSqlTaskFileBytes = 16 * 1024 * 1024;
inline constexpr int maxSqlTaskFiles = 32;
inline constexpr int defaultSqlFileStatements = 100000;
inline constexpr int maxSqlFileStatements = 1000000;

struct SqlFileTask {
    QStringList files;
    QString schema;
    std::optional<ScriptEncoding> encoding;
    bool transaction = false;
    bool continueOnError = false;
    bool disableForeignKeys = false;
    std::function<QString(const QString&)> expandReferences;
    int statementLimit = defaultSqlFileStatements;
};

inline bool supportsSqlFileTasks(DatabaseKind kind) {
    return kind != DatabaseKind::Unknown && kind != DatabaseKind::Ssh && !isCommandDatabase(kind) && !isCqlFamily(kind) && !usesRemoteSqliteDialect(kind);
}
bool supportsSqlFileTransaction(const ConnectionProfile&);
bool supportsSqlFileForeignKeys(const ConnectionProfile&);
TaskResult executeSqlFileTask(const ConnectionProfile&, const SqlFileTask&, const TaskContext&);

}
