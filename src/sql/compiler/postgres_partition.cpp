#include "postgres_partition.hpp"
#include "parser.hpp"
#include "navidog/sql/compiler/operator_catalog.hpp"
#include <algorithm>

namespace navidog::sql::compiler {
std::string_view pgPartitionStrategyName(PgPartitionStrategy strategy) {
  switch (strategy) {
  case PgPartitionStrategy::Range: return "RANGE";
  case PgPartitionStrategy::List: return "LIST";
  case PgPartitionStrategy::Hash: return "HASH";
  }
  return {};
}

void Parser::postgresPartitionSpec(DdlSyntax &ddl) {
  auto partition = std::make_shared<BasicPgPartitionSpec<NamePart, QualifiedName>>();
  partition->origin.begin = current().range.begin;
  const auto suggest = [&](std::initializer_list<const char *> keywords) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
  };
  if (!context_.options.postgresAtLeast(10))
    fail("declarative partitioning requires PostgreSQL 10 or later", DiagnosticCode::UnsupportedVersion);
  expect("PARTITION");
  suggest({"BY"});
  expect("BY");
  if (context_.options.postgresAtLeast(11)) suggest({"RANGE", "LIST", "HASH"});
  else suggest({"RANGE", "LIST"});
  if (eat("RANGE")) partition->strategy = PgPartitionStrategy::Range;
  else if (eat("LIST")) partition->strategy = PgPartitionStrategy::List;
  else if (at("HASH")) {
    if (!context_.options.postgresAtLeast(11))
      fail("hash partitioning requires PostgreSQL 11 or later", DiagnosticCode::UnsupportedVersion);
    take();
    partition->strategy = PgPartitionStrategy::Hash;
  } else fail("expected RANGE, LIST or HASH for PostgreSQL PARTITION BY");
  expect("(");
  do {
    syntaxNode();
    if (partition->keys.size() >= std::min<std::size_t>(32, context_.options.limits.columnsPerQuery))
      fail("PostgreSQL partition key count exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
    auto &key = partition->keys.emplace_back();
    key.origin.begin = current().range.begin;
    if (completionNameAhead()) {
      auto &columns = nameCompletionProbe_->postgresPartitionColumns.emplace();
      for (const auto &definition : ddl.definitions) {
        const auto spelling = context_.ast.identifier(definition.name.identifier);
        columns.push_back(canonicalIdentifier(context_.dialect, spelling, definition.name.quoted));
      }
    }
    if (eat("(")) {
      key.expression = expression();
      requireScalar(key.expression);
      expect(")");
    } else {
      std::size_t parts = 1;
      while (parts < 8 && at(".", parts)) parts += 2;
      if (at("(", parts)) {
        key.expression = expression(0, true, true);
        requireScalar(key.expression);
        const auto &value = context_.ast.expression(key.expression);
        if (value.kind != ExprKind::Call && value.kind != ExprKind::Extract &&
            value.kind != ExprKind::Cast)
          fail("a PostgreSQL partition key expression needs parentheses");
      } else key.column = namePart();
    }
    if (eat("COLLATE")) key.collation = collationName();
    if (!at(",") && !at(")")) key.operatorClass = qualifiedName();
    key.origin.end = previous().range.end;
  } while (eat(","));
  expect(")");
  partition->origin.end = previous().range.end;
  ddl.postgresPartition = std::move(partition);
}
void validatePgPartition(Compilation &compilation, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  const auto &partition = *ddl.postgresPartition;
  if (partition.strategy == PgPartitionStrategy::List && partition.keys.size() != 1)
    compilation.report(DiagnosticCode::InvalidQueryShape, partition.origin,
                       "PostgreSQL LIST partitioning requires exactly one key");
  std::vector<std::string_view> keyColumns;
  std::vector<bool> visited(query.expressions.size());
  const auto hasColumn = [&](std::string_view name) {
    return std::any_of(ddl.definitions.begin(), ddl.definitions.end(), [&](const auto &column) {
      return column.name == name;
    });
  };
  for (const auto &key : partition.keys) {
    checkStop(compilation);
    if (key.column) {
      if (!hasColumn(*key.column))
        compilation.report(DiagnosticCode::UnknownColumn, key.origin, "partition key column is not declared: " + *key.column);
      keyColumns.push_back(*key.column);
      continue;
    }
    const auto &root = query.expressions.at(key.expression);
    if (root.kind == ExprKind::Name && root.binding && !root.name.empty()) keyColumns.push_back(root.name.back());
    if (root.kind == ExprKind::Number || root.kind == ExprKind::String ||
        root.kind == ExprKind::Boolean || root.kind == ExprKind::Null)
      compilation.report(DiagnosticCode::InvalidQueryShape, key.origin, "a partition key cannot be constant");
    std::vector<ExprId> work{key.expression};
    while (!work.empty()) {
      checkStop(compilation);
      const auto id = work.back();
      work.pop_back();
      if (visited[id]) continue;
      visited[id] = true;
      const auto &value = query.expressions.at(id);
      const auto kind = callKind(value, Dialect::PostgreSQL);
      const auto volatility = value.kind == ExprKind::Call ? callVolatility(value, Dialect::PostgreSQL) :
          FunctionVolatility::Unknown;
      if (value.query || value.kind == ExprKind::Window || value.kind == ExprKind::Parameter ||
          kind == RoutineKind::Aggregate || kind == RoutineKind::Window || kind == RoutineKind::TableFunction ||
          volatility == FunctionVolatility::Volatile || volatility == FunctionVolatility::Stable) {
        compilation.report(DiagnosticCode::InvalidQueryShape, value.origin,
                           "partition keys require immutable scalar expressions over table columns");
        break;
      }
      work.insert(work.end(), value.operands.begin(), value.operands.end());
    }
  }
  const auto validateUnique = [&](const auto &constraint, std::string_view inlineColumn) {
    if (constraint.kind != ConstraintKind::PrimaryKey && constraint.kind != ConstraintKind::Unique) return;
    if (keyColumns.size() != partition.keys.size()) {
      compilation.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                         "a unique or primary key cannot use an expression-based PostgreSQL partition key");
      return;
    }
    const auto includes = [&](std::string_view key) {
      if (constraint.columns.empty()) return key == inlineColumn;
      return std::any_of(constraint.columns.begin(), constraint.columns.end(),
                         [&](const auto &column) { return column == key; });
    };
    if (!std::all_of(keyColumns.begin(), keyColumns.end(), includes))
      compilation.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                         "a unique or primary key must include every PostgreSQL partition key column");
  };
  for (const auto &constraint : ddl.constraints) validateUnique(constraint, {});
  for (const auto &column : ddl.definitions)
    for (const auto &constraint : column.constraints) validateUnique(constraint, column.name);
}

} // namespace navidog::sql::compiler
