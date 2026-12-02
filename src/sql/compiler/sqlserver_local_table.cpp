#include "parser.hpp"

namespace navidog::sql::compiler {
std::shared_ptr<const TableDefinition> sqlServerLocalTable(const NameResolutionContext &context,
                                                         std::string_view name) {
  if (!context.sqlServerTables) return {};
  const auto key = asciiUpper(name);
  for (const auto &table : *context.sqlServerTables)
    if (asciiUpper(table.definition->name) == key) return table.definition;
  return {};
}
std::optional<Diagnostic> declareSqlServerLocalTable(NameResolutionContext &context,
                                                      const ModelStatement &statement) {
  if (statement.kind != StatementKind::DeclareTableVariable || !statement.ddl ||
      statement.ddl->name.size() != 1 || statement.ddl->definitions.empty()) return {};
  const auto &ddl = *statement.ddl;
  const auto &name = ddl.name.front();
  if (sqlServerLocalTable(context, name))
    return Diagnostic{DiagnosticCode::DuplicateAlias, statement.origin,
                      "table variable is already declared in this batch: " + name};
  const auto count = context.sqlServerTables ? context.sqlServerTables->size() : 0;
  if (count >= 256)
    return Diagnostic{DiagnosticCode::ResourceLimit, statement.origin, "table variable count exceeded"};
  auto table = std::make_shared<TableDefinition>();
  table->name = name;
  table->complete = table->arityKnown = table->primaryKeyKnown = true;
  for (const auto &column : ddl.definitions) {
    table->columns.push_back(declaredColumn(column, Dialect::SQLServer));
    for (const auto &constraint : column.constraints)
      if (constraint.kind == ConstraintKind::PrimaryKey) table->primaryKey.push_back(column.name);
  }
  for (const auto &constraint : ddl.constraints)
    if (constraint.kind == ConstraintKind::PrimaryKey) table->primaryKey = constraint.columns;
  auto tables = context.sqlServerTables
      ? std::make_shared<NameResolutionContext::LocalTables>(*context.sqlServerTables)
      : std::make_shared<NameResolutionContext::LocalTables>();
  tables->push_back({std::move(table), statement.origin});
  context.sqlServerTables = std::move(tables);
  return {};
}
bool Parser::sqlServerTableVariableAhead(std::size_t offset) const {
  if (context_.dialect != Dialect::SQLServer || offset >= tokens_.size() - cursor_) return false;
  const auto &token = tokens_[cursor_ + offset];
  return token.kind == TokenKind::Parameter && token.value.size() > 1 &&
         token.value[0] == '@' && token.value[1] != '@';
}
bool Parser::sqlServerTableDeclarationAhead() const {
  return at("DECLARE") && sqlServerTableVariableAhead(1) &&
         (at("TABLE", 2) || (at("AS", 2) && at("TABLE", 3)));
}
bool Parser::sqlServerTableVariableName(TableSource &source, NameCompletionKind kind) {
  if (!sqlServerTableVariableAhead()) return false;
  if (kind != NameCompletionKind::None && nameCompletionProbe_ &&
      current().range.begin == nameCompletionProbe_->offset) {
    nameCompletionProbe_->sqlServerTableVariable = true;
    nameCompletionProbe_->kind = kind;
  }
  const auto token = take();
  source.name.push_back({context_.ast.intern(token.value), false, token.range});
  source.sqlServerTableVariable = true;
  return true;
}
Statement Parser::sqlServerTableDeclaration() {
  Statement result;
  result.kind = StatementKind::DeclareTableVariable;
  auto &table = result.ddl.emplace();
  expect("DECLARE");
  TableSource variable;
  if (!sqlServerTableVariableName(variable, NameCompletionKind::None))
    fail("expected a local table variable");
  table.name = std::move(variable.name);
  eat("AS");
  expect("TABLE");
  expect("(");
  const auto constraint = [&](const auto &value) {
    if (value.kind == ConstraintKind::ForeignKey)
      fail("table variables cannot declare foreign keys", DiagnosticCode::InvalidQueryShape);
  };
  do {
    if (table.constraints.size() + table.definitions.size() >= context_.options.limits.columnsPerQuery)
      fail("local table definition budget exceeded", DiagnosticCode::ResourceLimit);
    if (constraintStart()) {
      auto item = constraintSpec();
      constraint(item);
      table.constraints.push_back(std::move(item));
    } else {
      auto item = columnSpec();
      for (const auto &spec : item.constraints) constraint(spec);
      table.definitions.push_back(std::move(item));
    }
  } while (eat(","));
  expect(")");
  if (table.definitions.empty())
    fail("a table variable requires a column definition");
  return result;
}
} // namespace navidog::sql::compiler
