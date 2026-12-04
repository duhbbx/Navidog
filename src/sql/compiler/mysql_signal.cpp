#include "mysql_signal.hpp"
#include "conversion_internal.hpp"
#include "parser.hpp"
#include <algorithm>
#include <charconv>
#include <set>

namespace navidog::sql::compiler {
Statement Parser::mysqlSignalStatement() {
  Statement statement;
  statement.kind = StatementKind::MySqlSignal;
  auto signal = std::make_shared<MySqlSignalSpec>();
  signal->origin.begin = current().range.begin;
  signal->resignal = eat("RESIGNAL");
  if (!signal->resignal) expect("SIGNAL");
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = {"SQLSTATE"};
    if (signal->resignal) nameCompletionProbe_->keywords.emplace_back("SET");
  }
  if (eat("SQLSTATE")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"VALUE", "'45000'", "'01000'", "'02000'"};
    eat("VALUE");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"'45000'", "'01000'", "'02000'"};
    if (current().kind != TokenKind::String) fail("MySQL SIGNAL expects a quoted SQLSTATE");
    const auto token = take();
    signal->sqlState = token.value;
    signal->stateOrigin = token.range;
  } else if (!signal->resignal || (!at("SET") && !at(";") && current().kind != TokenKind::End)) {
    if (at("SET") || !nameToken()) fail("expected a SQLSTATE or a declared condition name");
    const auto condition = namePart();
    signal->conditionName = context_.ast.identifier(condition.identifier);
    signal->stateOrigin = condition.range;
  }
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"SET"};
  if (eat("SET")) {
    std::set<MySqlDiagnosticField> used;
    do {
      syntaxNode();
      if (completionNameAhead()) {
        auto &choices = nameCompletionProbe_->keywords;
        choices.clear();
        for (const auto &field : mysqlDiagnosticFields)
          if (field.use == MySqlDiagnosticUse::SignalAndCondition && !used.count(field.id))
            choices.emplace_back(field.spelling);
      }
      const auto field = std::find_if(std::begin(mysqlDiagnosticFields), std::end(mysqlDiagnosticFields),
          [&](const auto &candidate) {
            return candidate.use == MySqlDiagnosticUse::SignalAndCondition && at(candidate.spelling);
          });
      if (field == std::end(mysqlDiagnosticFields)) fail("unknown MySQL SIGNAL condition information field");
      const auto fieldToken = take();
      used.insert(field->id);
      expect("=");
      if (at("(") || at("+") || at("-"))
        fail("MySQL SIGNAL condition information requires a literal or variable");
      const auto value = primary();
      const auto &expr = context_.ast.expression(value);
      if (expr.kind != ExprKind::String && expr.kind != ExprKind::BinaryLiteral && expr.kind != ExprKind::Number &&
          expr.kind != ExprKind::Boolean && expr.kind != ExprKind::Null && expr.kind != ExprKind::Variable)
        fail("MySQL standalone SIGNAL condition information requires a literal or session variable");
      if (!at(",") && !at(";") && current().kind != TokenKind::End)
        fail("MySQL SIGNAL condition information cannot contain an expression");
      signal->assignments.push_back({field->id, {fieldToken.range.begin, expr.range.end}});
      statement.arguments.push_back(value);
    } while (eat(","));
  }
  signal->origin.end = previous().range.end;
  statement.mysqlSignal = std::move(signal);
  return statement;
}

void validateMySqlSignal(Compilation &c, const ModelStatement &statement) {
  const auto &signal = *statement.mysqlSignal;
  if (signal.resignal) {
    c.report(DiagnosticCode::InvalidQueryShape, signal.origin, "MySQL RESIGNAL requires an active condition handler");
  } else if (signal.conditionName) {
    c.report(DiagnosticCode::InvalidQueryShape, signal.stateOrigin,
             "a named MySQL SIGNAL condition must be declared in a stored program: " + *signal.conditionName);
  } else if (!validMySqlSignalState(signal.sqlState)) {
    c.report(DiagnosticCode::InvalidQueryShape, signal.stateOrigin,
             "MySQL SQLSTATE must contain five uppercase letters or digits and cannot start with 00");
  }
  std::set<MySqlDiagnosticField> seen;
  for (std::size_t i = 0; i < signal.assignments.size(); ++i) {
    checkStop(c);
    const auto &assignment = signal.assignments[i];
    const auto &value = statement.expressions.at(statement.arguments.at(i));
    if (!seen.insert(assignment.field).second)
      c.report(DiagnosticCode::InvalidQueryShape, assignment.origin, "duplicate MySQL SIGNAL condition information field");
    if (value.kind == ExprKind::Null)
      c.report(DiagnosticCode::InvalidQueryShape, value.origin, "MySQL SIGNAL condition information cannot be NULL");
    if (assignment.field != MySqlDiagnosticField::ErrorNumber ||
        (value.kind != ExprKind::Number && value.kind != ExprKind::String) || value.value.empty() ||
        value.value.find_first_not_of("0123456789") != std::string::npos)
      continue;
    std::uint32_t errorCode = 0;
    const auto end = value.value.data() + value.value.size();
    const auto parsed = std::from_chars(value.value.data(), end, errorCode);
    if (parsed.ec != std::errc{} || parsed.ptr != end || errorCode == 0 || errorCode > 65535)
      c.report(DiagnosticCode::InvalidQueryShape, value.origin, "MySQL SIGNAL MYSQL_ERRNO must be between 1 and 65535");
  }
}
} // namespace navidog::sql::compiler
