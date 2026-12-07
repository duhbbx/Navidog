#include "parser.hpp"

namespace quesail::sql::compiler {
std::optional<SqliteJsonWalkKind> sqliteJsonWalkKind(std::string_view name) {
  const auto upper = asciiUpper(name);
  if (upper == "JSON_EACH") return SqliteJsonWalkKind::Each;
  if (upper == "JSON_TREE") return SqliteJsonWalkKind::Tree;
  if (upper == "JSONB_EACH") return SqliteJsonWalkKind::BinaryEach;
  if (upper == "JSONB_TREE") return SqliteJsonWalkKind::BinaryTree;
  return {};
}
std::string_view sqliteJsonWalkName(SqliteJsonWalkKind kind) {
  switch (kind) {
  case SqliteJsonWalkKind::Each: return "json_each";
  case SqliteJsonWalkKind::Tree: return "json_tree";
  case SqliteJsonWalkKind::BinaryEach: return "jsonb_each";
  case SqliteJsonWalkKind::BinaryTree: return "jsonb_tree";
  }
  return {};
}
bool sqliteJsonWalkAvailable(const LanguageOptions &options, SqliteJsonWalkKind kind) {
  const bool binary = kind == SqliteJsonWalkKind::BinaryEach || kind == SqliteJsonWalkKind::BinaryTree;
  const auto available = binary ? options.sqliteBinaryJsonWalk : options.sqliteTextJsonWalk;
  if (available) return *available;
  const int version = binary ? 3051000 : 3009000;
  return !options.sqliteVersionNumber || *options.sqliteVersionNumber >= version;
}
std::optional<SqliteJsonWalkKind> sqliteJsonWalkRelation(const std::vector<std::string> &name) {
  return name.empty() || name.size() > 2 ? std::optional<SqliteJsonWalkKind>{} : sqliteJsonWalkKind(name.back());
}
bool Parser::sqliteJsonWalkAhead() const {
  if (context_.dialect != Dialect::SQLite) return false;
  const std::size_t part = at(".", 1) ? 2 : 0;
  if (!at("(", part + 1)) return false;
  const auto &token = tokens_.at(cursor_ + part);
  return (token.kind == TokenKind::Word || token.kind == TokenKind::Identifier) &&
         sqliteJsonWalkKind(token.value).has_value();
}
TableSource Parser::sqliteJsonWalkSource() {
  TableSource table;
  table.range.begin = current().range.begin;
  table.name = referencedName(NameCompletionKind::RowFunction);
  auto &source = table.sqliteJsonWalk.emplace();
  source.kind = *sqliteJsonWalkKind(context_.ast.identifier(table.name.back().identifier));
  source.origin.begin = table.range.begin;
  if (!sqliteJsonWalkAvailable(context_.options, source.kind))
    fail("this JSON row source is unavailable in this SQLite build or version", DiagnosticCode::UnsupportedVersion);
  expect("(");
  if (!eat(")")) {
    do {
      if (source.arguments.size() == 2)
        fail("SQLite JSON row sources accept at most two arguments", DiagnosticCode::RoutineArgumentCount);
      if (source.arguments.size() == 1 && completionNameAhead()) {
        nameCompletionProbe_->sqliteJsonRoot = true;
        nameCompletionProbe_->expression = true;
      }
      const auto id = expression();
      requireScalar(id);
      source.arguments.push_back(id);
    } while (eat(","));
    expect(")");
  }
  source.origin.end = previous().range.end;
  table.alias = alias(true);
  if (table.alias && at("(")) fail("SQLite JSON row sources do not accept column alias lists");
  table.range.end = previous().range.end;
  return table;
}

TableDefinition sqliteJsonWalkOutput(std::string name) {
  TableDefinition table;
  table.name = std::move(name);
  const auto add = [&](const char *field, ValueType category, bool hidden = false) {
    auto type = categoryType(category);
    if (category == ValueType::Integer) {
      type.bits = 64;
      type.unsignedInteger = false;
    }
    table.columns.push_back({field, category, std::make_shared<const SqlType>(std::move(type)), false, hidden});
  };
  add("key", ValueType::Unknown);
  add("value", ValueType::Unknown);
  add("type", ValueType::String);
  add("atom", ValueType::Unknown);
  add("id", ValueType::Integer);
  add("parent", ValueType::Integer);
  add("fullkey", ValueType::String);
  add("path", ValueType::String);
  add("json", ValueType::Unknown, true);
  add("root", ValueType::String, true);
  add("rowid", ValueType::Integer, true);
  return table;
}
void validateSqliteJsonWalks(Compilation &c) {
  for (const auto &query : c.model.queries)
    for (const auto &table : query.tables) {
      checkStop(c);
      if (!table.sqliteJsonWalk || table.sqliteJsonWalk->arguments.size() != 2) continue;
      const auto &arguments = table.sqliteJsonWalk->arguments;
      const auto &document = query.expressions.at(arguments[0]);
      const auto &path = query.expressions.at(arguments[1]);
      if (path.kind != ExprKind::String ||
          (document.kind != ExprKind::String && document.kind != ExprKind::Number &&
           document.kind != ExprKind::BinaryLiteral))
        continue; // NULL input short-circuits SQLite's path evaluation.
      const auto &root = path.value;
      if (root.empty() || root.front() != '$') {
        c.report(DiagnosticCode::InvalidQueryShape, path.origin, "SQLite JSON root paths must start with $");
      } else if (root.size() > 1 && root[1] != '[' &&
                 (root[1] != '.' || root.size() == 2 || root[2] == '.' || root[2] == '[')) {
        c.report(DiagnosticCode::InvalidQueryShape, path.origin, "invalid first step in SQLite JSON root path");
      }
    }
}
} // namespace quesail::sql::compiler
