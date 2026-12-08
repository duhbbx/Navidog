#include "quesail/bigquery.hpp"
#include "quesail/sql_file_task.hpp"

#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/query_context.hpp"

#include <QFileInfo>

#include <algorithm>

namespace quesail {
namespace {
constexpr QueryLimits resultLimits{1, 64 * 1024, 4096};

void check(const QueryResult& result) {
    if (!result.error.isEmpty()) throw std::runtime_error(result.error.toStdString());
    if (result.cancelled) throw std::runtime_error("数据库操作已取消");
}

void checkStatement(std::string_view statement, sql::Dialect dialect, bool transaction) {
    const auto tokens = sql::lex(statement, dialect).tokens;
    const auto first = std::find_if(tokens.cbegin(), tokens.cend(), [](const auto& token) {
        return token.kind != sql::TokenKind::Comment;
    });
    if (first == tokens.cend()) return;
    const auto word = [&](auto token) {
        return QByteArray(statement.data() + token->begin, int(token->end - token->begin)).toUpper();
    };
    const auto command = word(first);
    if (command == "\\" || command == "SOURCE" || command == "@" || command == ":")
        throw std::runtime_error("文件含有客户端指令，请使用对应数据库的命令行客户端");
    if (dialect == sql::Dialect::PostgreSQL && command == "COPY" &&
        std::any_of(first + 1, tokens.cend(), [&](const auto& token) {
            const auto name = word(&token);
            return token.kind == sql::TokenKind::Word && (name == "STDIN" || name == "STDOUT");
        }))
        throw std::runtime_error("COPY STDIN / STDOUT 需要 PostgreSQL 客户端。纯 SQL 转储可使用 INSERT 导出");
    if (transaction && (command == "BEGIN" || command == "START" || command == "COMMIT" ||
                        command == "END" || command == "ROLLBACK" || command == "ABORT" ||
                        command == "SAVEPOINT" || command == "RELEASE"))
        throw std::runtime_error("文件自带事务语句，请关闭「使用事务」后执行");
}
}

bool supportsSqlFileTransaction(const ConnectionProfile& profile) {
    const auto driver = profile.driver;
    return !profile.http.enabled && (driver == DatabaseKind::SQLite || driver == DatabaseKind::DuckDb ||
        isMySqlFamily(driver) || usesNativePostgres(driver) || driver == DatabaseKind::SQLServer);
}

bool supportsSqlFileForeignKeys(const ConnectionProfile& profile) {
    return !profile.readOnly && !profile.http.enabled &&
        (profile.driver == DatabaseKind::SQLite || isMySqlFamily(profile.driver));
}

TaskResult executeSqlFileTask(const ConnectionProfile& profile, const SqlFileTask& request, const TaskContext& task) {
    TaskResult result;
    if (!supportsSqlFileTasks(profile.driver) || request.files.isEmpty() || request.files.size() > maxSqlTaskFiles)
        throw std::runtime_error("执行目标无效，或选择的 SQL 文件数量超出上限");
    if (request.transaction && (!supportsSqlFileTransaction(profile) || request.continueOnError))
        throw std::runtime_error("当前目标或执行选项不支持使用事务");
    if (request.disableForeignKeys && !supportsSqlFileForeignKeys(profile))
        throw std::runtime_error("当前目标不支持临时关闭外键检查");

    QVector<qint64> sizes;
    qint64 total = 0, completed = 0;
    for (const auto& path : request.files) {
        const auto size = std::clamp<qint64>(QFileInfo(path).size(), 0, maxSqlTaskFileBytes);
        sizes << size;
        total += size;
    }
    const auto report = [&](qint64 bytes, const QString& phase) {
        if (task.report) task.report({bytes, total, TaskUnit::Bytes, phase});
    };

    QStringList errors;
    int succeeded = 0, attempted = 0, failures = 0;
    const auto fail = [&](const QString& file, const QString& error, int line = 0) {
        ++failures;
        if (errors.size() < 10)
            errors << (file + (line ? QString(" 第 %1 行").arg(line) : QString{}) + "\n" + error.left(500));
    };
    std::unique_ptr<Database> db;
    bool inTransaction = false;
    const auto dialect = connectionScriptDialect(profile);
    const sql::ScriptLimits fileLimits{maxSqlTaskFileBytes,
        std::size_t(std::clamp(request.statementLimit, 1, maxSqlFileStatements))};
    for (int current = 0; current < request.files.size() && !task.cancel->load(); ++current) {
        const auto path = request.files.at(current);
        const auto name = QFileInfo(path).fileName();
        try {
            report(completed, "读取 " + name);
            const auto document = readScriptDocument(path, maxSqlTaskFileBytes, request.encoding);
            const auto bytes = (request.expandReferences ? request.expandReferences(document.text) : document.text).toUtf8();
            const std::string_view source(bytes.constData(), std::size_t(bytes.size()));
            auto statements = sql::splitStatements(source, dialect, fileLimits);
            if (profile.driver==DatabaseKind::BigQuery && bigQueryTransactionScript(QString::fromUtf8(bytes)))
                statements={{0,std::size_t(bytes.size()),true}};
            for (const auto& statement : statements) {
                if (task.cancel->load()) break;
                checkStatement(sql::statementSource(source, statement, dialect),
                               sql::statementLexicalDialect(dialect, statement), request.transaction);
            }
            if (task.cancel->load()) break;
            if (!db) {
                report(completed, "连接数据库");
                auto session = connectDatabase(profile);
                if (task.cancel->load()) break;
                applyQuerySchema(*session, profile, request.schema, task.cancel);
                if (request.disableForeignKeys)
                    check(session->execute(profile.driver == DatabaseKind::SQLite ? "PRAGMA foreign_keys = OFF"
                        : "SET SESSION FOREIGN_KEY_CHECKS = 0", resultLimits, task.cancel));
                session->setAutoCommit(!request.transaction);
                if (request.transaction) {
                    check(session->transaction(TransactionAction::Begin, task.cancel));
                    inTransaction = true;
                }
                db = std::move(session);
            }
            int line = 1;
            std::size_t previous = 0;
            for (const auto& span : statements) {
                if (task.cancel->load()) break;
                const auto sourceSql = sql::statementSource(source, span, dialect);
                line += int(std::count(source.data() + previous, source.data() + span.begin, '\n'));
                previous = span.begin;
                const auto leading = sourceSql.find_first_not_of(" \t\r\n");
                const auto statementLine = line + int(std::count(sourceSql.begin(), sourceSql.begin() + qMin(leading, sourceSql.size()), '\n'));
                report(completed + sizes.at(current) * qint64(span.begin) / qint64(source.size()), "执行 " + name);
                ++attempted;
                try {
                    const auto statement = QString::fromUtf8(sourceSql.data(), int(sourceSql.size()));
                    const auto outcome = span.compound ? db->executeDefinition(statement, resultLimits, task.cancel)
                                                      : db->execute(statement, resultLimits, task.cancel);
                    if (outcome.cancelled || task.cancel->load()) { result.cancelled = true; break; }
                    check(outcome);
                    ++succeeded;
                } catch (const std::exception& error) {
                    if (task.cancel->load()) break;
                    fail(name, QString::fromUtf8(error.what()), statementLine);
                    if (!request.continueOnError || !db->healthy()) break;
                }
            }
        } catch (const std::exception& error) {
            if (!task.cancel->load()) fail(name, QString::fromUtf8(error.what()));
        }
        if (result.cancelled || (failures && (!request.continueOnError || (db && !db->healthy())))) break;
        completed += sizes.at(current);
        report(completed, "已处理 " + name);
    }
    result.cancelled |= task.cancel->load();
    QString transactionStatus;
    if (inTransaction) {
        const bool rollback = result.cancelled || failures;
        try {
            check(db->transaction(rollback ? TransactionAction::Rollback : TransactionAction::Commit,
                                  rollback ? cancellation() : task.cancel));
            transactionStatus = rollback ? "\n已回滚当前事务" : "\n事务已提交";
        } catch (const std::exception& error) {
            fail("事务结束失败", QString::fromUtf8(error.what()));
        }
    }
    if (failures > errors.size()) errors << QString("另有 %1 项错误").arg(failures - errors.size());
    result.error = errors.join("\n\n");
    result.detail = QString("执行 %1 条，成功 %2 条，错误 %3 项").arg(attempted).arg(succeeded).arg(failures) + transactionStatus;
    result.payload = attempted > 0;
    return result;
}
}
