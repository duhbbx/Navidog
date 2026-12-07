#include "db2i.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "parser.hpp"

#include <algorithm>

namespace quesail::sql::compiler {
namespace {

bool groupsRows(const ModelStatement &query) {
  if (!query.groupBy.empty() || !query.groupingSets.empty() || query.having) return true;
  return std::any_of(query.expressions.begin(), query.expressions.end(), [](const auto &expression) {
    return !expression.window && callKind(expression, Dialect::Db2) == RoutineKind::Aggregate;
  });
}

bool recordNumberSource(Compilation &c, const ModelTable &relation) {
  const ModelTable *source = &relation;
  std::size_t depth = 0;
  while (source->query) {
    checkStop(c);
    if (++depth > c.options.limits.nesting) return false;
    const auto &query = c.model.at(source->query - 1);
    if (query.kind != StatementKind::Select || !query.from || query.tables.empty() ||
        query.valuesQuery || query.setOperation || query.distinct || groupsRows(query))
      return false;
    source = &query.tables.front();
  }
  return !source->pseudo && !source->name.empty() && !source->sourceFunctionColumnAliases;
}

} // namespace

void validateDb2iRecordNumbers(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    bool hasRecordNumber = false;
    for (ExprId id = 1; id < query.expressions.size(); ++id) {
      if ((id & 255u) == 0) checkStop(c);
      const auto &value = query.expressions.at(id);
      if (value.kind != ExprKind::Db2iRelativeRecordNumber) continue;
      hasRecordNumber = true;
      if (!value.rowBinding) continue;
      const auto &binding = *value.rowBinding;
      const auto &owner = c.model.at(binding.scope - 1);
      if (!recordNumberSource(c, owner.tables.at(binding.table)))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "Db2 for i RRN requires a base record source without grouping, DISTINCT or set operations");
    }
    if (!hasRecordNumber || !groupsRows(query)) continue;

    std::vector<bool> visited(query.expressions.size());
    std::vector<ExprId> pending;
    for (const auto &projection : query.projections) pending.push_back(projection.expression);
    while (!pending.empty()) {
      checkStop(c);
      const auto id = pending.back();
      pending.pop_back();
      if (visited[id]) continue;
      visited[id] = true;
      const auto &value = query.expressions.at(id);
      if (value.kind == ExprKind::Db2iRelativeRecordNumber)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "Db2 for i RRN cannot occur in the SELECT list of a grouped query");
      pending.insert(pending.end(), value.operands.begin(), value.operands.end());
    }
  }
}

} // namespace quesail::sql::compiler
