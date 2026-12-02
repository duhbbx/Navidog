#include "parser.hpp"
#include "navidog/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <array>
#include <map>

namespace navidog::sql::compiler {
namespace {
using Storage = PostgresGeneratedStorage;
using ColumnSpec = BasicColumnSpec<std::string, std::vector<std::string>>;
using GeneratedColumns = std::map<std::string_view, Storage>;

bool refersTo(const std::vector<std::string> &parts, const std::vector<std::string> &relation) {
  return !parts.empty() && parts.size() <= relation.size() + 1 &&
      std::equal(parts.rbegin() + 1, parts.rend(), relation.rbegin());
}

template<class Visitor>
void visitExpression(Compilation &c, const ModelStatement &q, ExprId root, Visitor visit) {
  if (!root) return;
  std::vector<ExprId> work{root};
  while (!work.empty()) {
    checkStop(c);
    const auto &expression = q.expressions.at(work.back());
    work.pop_back();
    visit(expression);
    work.insert(work.end(), expression.operands.begin(), expression.operands.end());
  }
}

bool foreignType(const std::vector<std::string> &name) {
  return name.size() > 1 && name[name.size() - 2] != "pg_catalog";
}

Storage boundStorage(const ModelStatement &query, const ModelExpression &expression) {
  if (!expression.binding || expression.binding->scope != query.id) return Storage::None;
  const auto &binding = *expression.binding;
  const auto &table = query.tables.at(binding.table);
  if (!table.definition || binding.column >= table.definition->columns.size()) return Storage::None;
  return table.definition->columns[binding.column].postgresGenerated;
}

void validateColumn(Compilation &c, const ModelStatement &q, const ColumnSpec &column,
                    const GeneratedColumns &generated) {
  if (!column.generated) return;
  const auto &ddl = *q.ddl;
  if (!column.stored && foreignType(column.type.name))
    c.report(DiagnosticCode::InvalidQueryShape, column.type.origin,
             "PostgreSQL virtual generated columns require a built-in data type");
  visitExpression(c, q, column.generated, [&](const ModelExpression &expression) {
    const auto error = [&](std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin, std::move(message));
    };
    if (expression.kind == ExprKind::Name) {
      const auto system = postgresGenerationSystemColumn(ddl, expression);
      if (!system.empty() && system != "tableoid")
        error("only tableoid can be used as a PostgreSQL system column in a generation expression");
      if (boundStorage(q, expression) != Storage::None ||
          (refersTo(expression.name, ddl.name) && generated.count(expression.name.back())))
        error("PostgreSQL generation expressions cannot reference a generated column");
    }
    if (expression.kind == ExprKind::Parameter || expression.kind == ExprKind::Variable ||
        expression.kind == ExprKind::Default || expression.localSymbol)
      error("PostgreSQL generation expressions cannot use parameters, variables or DEFAULT");
    if (expression.kind == ExprKind::Call) {
      const auto volatility = callVolatility(expression, Dialect::PostgreSQL);
      if (volatility == FunctionVolatility::Stable || volatility == FunctionVolatility::Volatile)
        error("PostgreSQL generation expressions require IMMUTABLE functions");
      else if (!column.stored && ((!expression.routineSchema.empty() && expression.routineSchema != "pg_catalog") ||
                                  foreignType(expression.name)))
        error("PostgreSQL virtual generated columns require built-in functions");
    }
    if (!column.stored && expression.castType && foreignType(expression.castType->name))
      error("PostgreSQL virtual generated columns cannot cast to a user-defined data type");
  });
}

void validateConstraints(Compilation &c, const ModelStatement &q) {
  const auto &ddl = *q.ddl;
  GeneratedColumns generated;
  for (const auto &table : q.tables) {
    if (!table.definition || table.name != ddl.name) continue;
    for (const auto &column : table.definition->columns)
      if (column.postgresGenerated != Storage::None)
        generated.emplace(column.name, column.postgresGenerated);
  }
  const auto remember = [&](const ColumnSpec &column) {
    if (column.generated)
      generated.insert_or_assign(column.name, column.stored ? Storage::Stored : Storage::Virtual);
  };
  for (const auto &column : ddl.definitions) remember(column);
  for (const auto &action : ddl.actions)
    if (action.column) remember(*action.column);
  const auto check = [&](const auto &constraint) {
    if (constraint.kind == ConstraintKind::Check) return;
    const auto isVirtual = [&](const auto &name) {
      const auto field = generated.find(name);
      return field != generated.end() && field->second == Storage::Virtual;
    };
    if (std::any_of(constraint.columns.begin(), constraint.columns.end(), isVirtual))
      c.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
               "PostgreSQL virtual generated columns cannot be used in primary, unique or foreign keys");
  };
  const auto column = [&](const ColumnSpec &spec) {
    validateColumn(c, q, spec, generated);
    for (const auto &constraint : spec.constraints) check(constraint);
  };
  for (const auto &spec : ddl.definitions) column(spec);
  for (const auto &constraint : ddl.constraints) check(constraint);
  for (const auto &action : ddl.actions) {
    if (action.column) column(*action.column);
    if (action.constraint) check(*action.constraint);
  }
}

void validateIndex(Compilation &c, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  const auto check = [&](const ModelExpression &expression) {
    if (expression.kind == ExprKind::Name && boundStorage(query, expression) == Storage::Virtual)
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
               "PostgreSQL indexes cannot reference virtual generated columns");
  };
  for (const auto &key : ddl.keys) visitExpression(c, query, key.expression, check);
  visitExpression(c, query, ddl.predicate, check);
  for (const auto &table : query.tables) {
    if (!table.definition || table.name != ddl.indexedTable) continue;
    for (const auto &column : table.definition->columns)
      if (column.postgresGenerated == Storage::Virtual &&
          std::find(ddl.includeColumns.begin(), ddl.includeColumns.end(), column.name) != ddl.includeColumns.end())
        c.report(DiagnosticCode::InvalidQueryShape, query.origin,
                 "PostgreSQL indexes cannot include a virtual generated column: " + column.name);
  }
}
} // namespace

std::string_view postgresGenerationSystemColumn(const ModelDdl &ddl, const ModelExpression &expression) {
  if (expression.kind != ExprKind::Name || !refersTo(expression.name, ddl.name)) return {};
  constexpr std::array<std::string_view, 6> names{"tableoid", "ctid", "xmin", "xmax", "cmin", "cmax"};
  const auto found = std::find(names.begin(), names.end(), expression.name.back());
  return found == names.end() ? std::string_view{} : *found;
}

void validatePostgresGeneratedColumns(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl) continue;
    const auto &ddl = *query.ddl;
    if (ddl.object == ObjectKind::Table && (query.kind == StatementKind::Create || query.kind == StatementKind::Alter))
      validateConstraints(c, query);
    if (ddl.object == ObjectKind::Index && query.kind == StatementKind::Create)
      validateIndex(c, query);
  }
}
} // namespace navidog::sql::compiler
