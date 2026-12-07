#include "dolt_catalog.hpp"

#include <stdexcept>

namespace quesail {
namespace {

void requireComplete(const QueryResult& result, const Cancellation& cancel) {
    if (result.cancelled || cancel->load())
        throw std::runtime_error("操作已停止");
    if (!result.error.isEmpty())
        throw std::runtime_error(result.error.toStdString());
    if (result.truncated || result.cellTruncated)
        throw std::runtime_error("Dolt 分支信息不完整，请刷新连接。");
}

} // namespace

QString doltWorkingBranch(Database& db, const QString& expectedDatabase, const Cancellation& cancel) {
    const auto result = db.execute("SELECT DATABASE(), ACTIVE_BRANCH()", {2,8192,4096}, cancel);
    requireComplete(result, cancel);
    if (result.rows.size() != 1) return {};
    const auto& row = result.rows.front();
    const auto current = row.value(0).toString();
    const auto branch = row.value(1).toString();
    const auto repository = current.section('/',0,0);
    if (repository.isEmpty() || branch.isEmpty() ||
        (current.contains('/') && current.section('/',1) != branch))
        return {};
    if (!expectedDatabase.isEmpty() &&
        (repository.compare(expectedDatabase.section('/',0,0),Qt::CaseInsensitive) != 0 ||
         (expectedDatabase.contains('/') && expectedDatabase.section('/',1) != branch)))
        return {};
    return repository + '/' + branch;
}

void prepareDoltWrite(Database& db, const QString& expectedDatabase, const Cancellation& cancel) {
    if (expectedDatabase.isEmpty() || doltWorkingBranch(db,expectedDatabase,cancel).isEmpty())
        throw std::runtime_error("请先选择可写的 Dolt 分支。标签和历史提交仅供查看。");
    requireComplete(db.execute("SET SESSION autocommit=1", {}, cancel), cancel);
    // SQL COMMIT should update this working set without creating a Dolt commit.
    requireComplete(db.execute("SET SESSION dolt_transaction_commit=0", {}, cancel), cancel);
    requireComplete(db.execute("SET SESSION dolt_force_transaction_commit=0", {}, cancel), cancel);
    requireComplete(db.execute("SET SESSION dolt_allow_commit_conflicts=0", {}, cancel), cancel);
    requireComplete(db.execute("SET SESSION foreign_key_checks=1", {}, cancel), cancel);
}

QString doltgresWorkingBranch(Database& db, const QString& expected, const Cancellation& cancel) {
    const auto result = db.execute("SELECT pg_catalog.current_database(), active_branch()", {2,8192,4096}, cancel);
    requireComplete(result,cancel);
    if (result.rows.size()!=1 || result.rows.front().size()!=2) return {};
    const auto current=result.rows.front().value(0).toString();
    const auto branch=result.rows.front().value(1).toString();
    const auto repository=current.section('/',0,0);
    if (repository.isEmpty() || branch.isEmpty() ||
        (current.contains('/') && current.section('/',1)!=branch) ||
        (!expected.isEmpty() && (expected.section('/',0,0)!=repository ||
                                 (expected.contains('/') && expected.section('/',1)!=branch))))
        return {};
    return repository+'/'+branch;
}

void prepareDoltgresWrite(Database& db, const QString& expected, const Cancellation& cancel) {
    if (expected.isEmpty() || doltgresWorkingBranch(db,expected,cancel).isEmpty())
        throw std::runtime_error("请选择可写的 DoltgreSQL 分支。标签和历史提交不能写入。");
    requireComplete(db.execute("SET dolt_transaction_commit TO 0", {}, cancel),cancel);
    requireComplete(db.execute("SET dolt_force_transaction_commit TO 0", {}, cancel),cancel);
    requireComplete(db.execute("SET dolt_allow_commit_conflicts TO 0", {}, cancel),cancel);
}

} // namespace quesail
