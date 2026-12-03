#include "conversion_internal.hpp"
#include "navidog/sql/compiler/operator_catalog.hpp"

#include <algorithm>

namespace navidog::sql::compiler {
namespace {
bool portableInteger(const SqlType &type) {
  return type.family == TypeFamily::Integer && type.unsignedInteger == false &&
      (type.bits == 16 || type.bits == 32 || type.bits == 64) &&
      type.flavor.empty() && !type.arrayDimensions && type.opaqueName.empty();
}
}

std::optional<Diagnostic> rewritePostgresDistinctSelection(const ModelProgram &program, ModelStatement &query,
                                                            Dialect target, const LanguageOptions &language) {
  const auto error = [&](std::string message, DiagnosticCode code = DiagnosticCode::UnsupportedSyntax) {
    return Diagnostic{code, query.origin, std::move(message)};
  };
  if (program.sourceDialect != Dialect::PostgreSQL || program.sourceExtension != SqlExtension::None ||
      (target != Dialect::Oracle && target != Dialect::SQLServer && target != Dialect::MySQL))
    return error("DISTINCT ON requires a verified target ranking rewrite");
  if (target == Dialect::MySQL && !language.mySqlAtLeast(8, 0))
    return error("DISTINCT ON conversion requires ROW_NUMBER in MySQL 8.0 or later", DiagnosticCode::UnsupportedVersion);
  if (query.kind != StatementKind::Select ||
      std::find(program.roots.begin(), program.roots.end(), query.id) == program.roots.end() ||
      !query.from || query.tables.size() != 1 || query.relations.size() != 1 ||
      query.setOperation || query.valuesQuery || query.selectInto || query.tableQuery != TableQuerySyntax::None ||
      !query.ctes.empty() || !query.groupBy.empty() || !query.groupingSets.empty() || query.having ||
      !query.rowLocks.empty() || !query.namedWindows.empty())
    return error("DISTINCT ON conversion requires a single top-level SELECT over one base table");
  const auto &source = query.tables.front();
  const auto &table = source.definition;
  if (source.query || source.pseudo || source.sampling || !source.columnAliases.empty() ||
      !table || table->kind != ObjectKind::Table || !table->complete || !table->arityKnown ||
      !table->noDescendantsKnown || !table->rowSecurityDisabledKnown)
    return error("DISTINCT ON conversion requires base-table column and key metadata without inheritance or row security");
  if (query.orderBy.empty() || query.projections.empty() || query.orderBy.size() > 128 ||
      query.projections.size() > 128 || query.distinctOn.size() > query.orderBy.size())
    return error("DISTINCT ON conversion requires an explicit ordering starting with all of its partition keys");
  if (!postgresCatalogOperatorsFirst(query.context))
    return error("DISTINCT ON ranking requires the PostgreSQL built-in comparison operators");

  const auto resolved = [&](ExprId id) -> ExprId {
    const auto &value = query.expressions.at(id);
    return value.outputColumn ? query.projections.at(*value.outputColumn).expression : id;
  };
  const auto field = [&](ExprId id) -> std::optional<std::size_t> {
    const auto &value = query.expressions.at(id);
    if (value.kind != ExprKind::Name || value.name.empty() || !value.binding ||
        value.binding->scope != query.id || value.binding->table != 0 ||
        value.binding->column >= table->columns.size() ||
        table->columns[value.binding->column].postgresGenerated == PostgresGeneratedStorage::Virtual ||
        !portableInteger(program.types.get(value.sqlType))) return {};
    return value.binding->column;
  };
  for (const auto &projection : query.projections)
    if (!field(projection.expression))
      return error("DISTINCT ON conversion currently preserves explicitly selected signed integer columns");

  auto rewrite = std::make_shared<DistinctSelectionRewrite>();
  std::set<std::size_t> partition;
  for (const auto id : query.distinctOn) {
    const auto key = resolved(id);
    const auto column = field(key);
    if (!column) return error("DISTINCT ON partition keys require bound signed integer columns");
    if (partition.insert(*column).second) rewrite->partitionKeys.push_back(key);
  }
  auto prefix = partition;
  std::set<std::size_t> ordered;
  for (const auto &item : query.orderBy) {
    const auto key = resolved(item.expression);
    const auto column = field(key);
    if (!column) return error("DISTINCT ON ordering requires bound signed integer columns");
    if (!prefix.empty() && !partition.count(*column))
      return error("DISTINCT ON partition keys must precede the other ordering terms");
    prefix.erase(*column);
    ordered.insert(*column);
    rewrite->orderKeys.push_back(key);
  }
  if (!prefix.empty()) return error("DISTINCT ON ordering must include every partition key");

  const auto determinesRow = [&](const std::vector<std::string> &key) {
    return !key.empty() && std::all_of(key.begin(), key.end(), [&](const auto &column) {
      return std::any_of(ordered.begin(), ordered.end(), [&](auto position) {
        return table->columns[position].name == column;
      });
    });
  };
  const bool uniqueOrder = (table->primaryKeyKnown && determinesRow(table->primaryKey)) ||
      std::any_of(table->strictUniqueKeys.begin(), table->strictUniqueKeys.end(), determinesRow);
  const bool equalOutputsOnTies = std::all_of(query.projections.begin(), query.projections.end(),
      [&](const auto &projection) { return ordered.count(*field(projection.expression)); });
  if (!uniqueOrder && !equalOutputsOnTies)
    return error("DISTINCT ON ordering does not resolve ties between different output rows");

  if (query.where) {
    const auto term = [&](ExprId id) {
      return field(id).has_value() || exactSignedIntegerLiteral(query, id).has_value();
    };
    std::vector<ExprId> pending{query.where};
    std::size_t visits = 0;
    while (!pending.empty()) {
      if (language.shouldStop && language.shouldStop())
        return error("DISTINCT ON conversion cancelled", DiagnosticCode::Stopped);
      if (++visits > 256)
        return error("DISTINCT ON filter exceeds the local rewrite budget", DiagnosticCode::ResourceLimit);
      const auto id = pending.back();
      pending.pop_back();
      const auto &test = query.expressions.at(id);
      if (test.kind == ExprKind::IsNull && test.operands.size() == 1 && field(test.operands.front()))
        continue;
      if (test.kind == ExprKind::Binary && test.operands.size() == 2) {
        if (test.value == "AND" || test.value == "OR") {
          pending.insert(pending.end(), test.operands.begin(), test.operands.end());
          continue;
        }
        if ((test.value == "=" || test.value == "<>" || test.value == "!=" || test.value == "<" ||
             test.value == ">" || test.value == "<=" || test.value == ">=") &&
            term(test.operands.front()) && term(test.operands.back()))
          continue;
      }
      return error("DISTINCT ON conversion requires a filter using simple integer comparisons and NULL tests");
    }
  }
  query.distinctSelection = std::move(rewrite);
  return {};
}

} // namespace navidog::sql::compiler
