#include "frontends.hpp"

namespace quesail::sql::compiler {

std::pair<std::string, int> MariaDbOracleParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 80}; // MariaDB Oracle mode shares the additive precedence.
  return MariaDBParser::binaryOperator();
}

ExprId MariaDbOracleParser::specializedValue() {
  if (at("SYSDATE") && !at("(", 1) && !at(".", 1)) {
    const auto token = take();
    return node({ExprKind::Call, token.range, "KEYWORD",
                 {{context_.ast.intern("SYSDATE"), false, token.range}}, {}});
  }
  return MariaDBParser::specializedValue();
}

void MariaDbOracleParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || type.name.front().quoted ||
      asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "NUMBER") return;
  for (const auto &argument : type.arguments)
    if (argument.kind != TokenKind::Number || argument.value.find_first_not_of("0123456789") != std::string::npos) {
      context_.report(DiagnosticCode::ExpectedToken, type.origin,
                      "MariaDB NUMBER precision and scale require unsigned integers");
      throw ParseFailure{};
    }
}

void MariaDbOracleParser::afterSelectFrom(SelectStatement &statement) {
  for (const auto &table : statement.tables) {
    if (table.name.size() != 1 || table.name.front().quoted ||
        asciiUpper(context_.ast.identifier(table.name.front().identifier)) != "DUAL") continue;
    const auto origin = table.name.front().range;
    if (statement.tables.size() != 1 || table.range.end != origin.end) {
      context_.report(DiagnosticCode::ExpectedToken, origin,
                      "DUAL must be the sole FROM item and does not take an alias in MariaDB Oracle mode");
      throw ParseFailure{};
    }
    statement.mariaDbDual = origin;
    statement.tables.clear();
    statement.relations.clear();
    statement.from = 0;
    return;
  }
}

} // namespace quesail::sql::compiler
