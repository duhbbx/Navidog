#pragma once

#include <cstddef>
#include <memory>

namespace navidog::sql::compiler {
class CatalogSnapshot;
struct Compilation;
struct ModelStatement;
struct SqlServerBatchAnalysis;

void bindSqlServerDynamicParameters(Compilation &, ModelStatement &);
std::shared_ptr<const SqlServerBatchAnalysis> analyzeSqlServerDynamicBatch(
    const Compilation &, const ModelStatement &, const CatalogSnapshot *, std::size_t &remainingBytes);
}
