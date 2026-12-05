#pragma once

#include <cstddef>
#include <memory>
#include <vector>

namespace navidog::sql::compiler {
class CatalogSnapshot;
struct Compilation;
struct ModelStatement;
struct NameResolutionContext;
struct SqlServerDynamicParameter;
struct SqlServerBatchAnalysis;

void bindSqlServerDynamicParameters(Compilation &, ModelStatement &, const CatalogSnapshot *);
void bindSqlServerDynamicLocals(NameResolutionContext &, const std::vector<SqlServerDynamicParameter> &,
                                const CatalogSnapshot *);
std::shared_ptr<const SqlServerBatchAnalysis> analyzeSqlServerDynamicBatch(
    const Compilation &, const ModelStatement &, const CatalogSnapshot *, std::size_t &remainingBytes);
}
