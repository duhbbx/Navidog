#include "frontends.hpp"

namespace navidog::sql::compiler {

ExprId BabelfishParser::topExpression() {
  if (at("SELECT") || at("WITH"))
    fail("Babelfish TOP does not support subqueries", DiagnosticCode::UnsupportedSyntax);
  const auto root = expression(51);
  std::vector<ExprId> work{root};
  while (!work.empty()) {
    checkStop(context_);
    const auto &value = context_.ast.expression(work.back());
    work.pop_back();
    if (value.query) {
      context_.report(DiagnosticCode::UnsupportedSyntax, value.range, "Babelfish TOP does not support subqueries");
      throw ParseFailure{};
    }
    work.insert(work.end(), value.operands.begin(), value.operands.end());
  }
  return root;
}

void BabelfishParser::validateTopPercent() const {
  const auto &version = context_.options.nativeProductVersion;
  if (version && !version->couldMeet(version->major <= 4 ? 4 : 5, version->major <= 4 ? 8 : 4))
    fail("TOP PERCENT requires Babelfish 4.8 or 5.4 and later in their release series",
         DiagnosticCode::UnsupportedVersion);
}

bool BabelfishParser::sessionStatementAhead() const {
  return (at("SET") && (at("BABELFISH_SHOWPLAN_ALL", 1) || at("BABELFISH_STATISTICS", 1))) ||
      SQLServerParser::sessionStatementAhead();
}

Statement BabelfishParser::sessionStatement() {
  const bool estimated = at("BABELFISH_SHOWPLAN_ALL", 1);
  if (!estimated && !at("BABELFISH_STATISTICS", 1)) return SQLServerParser::sessionStatement();
  const auto &version = context_.options.nativeProductVersion;
  if (version && !version->couldMeet(2, 1))
    fail("Babelfish plan settings require release 2.1 or later", DiagnosticCode::UnsupportedVersion);
  expect("SET");
  take();
  if (!estimated) expect("PROFILE");
  auto setting = std::make_shared<SqlServerSet>();
  setting->options.push_back(estimated ? SqlServerSetOption::BabelfishShowplanAll
                                       : SqlServerSetOption::BabelfishStatisticsProfile);
  setting->enabled = eat("ON");
  if (!setting->enabled) expect("OFF");
  Statement statement;
  statement.kind = StatementKind::SqlServerSet;
  statement.sqlServerSet = std::move(setting);
  return statement;
}

void BabelfishParser::queryTail(SelectStatement &query) {
  SQLServerParser::queryTail(query);
  if (query.limit.withTies)
    fail("Babelfish TOP does not support WITH TIES", DiagnosticCode::UnsupportedSyntax);
  if (query.sqlServerOutput && (query.sqlServerOutput->mode == SqlServerOutputMode::Browse ||
                                query.sqlServerOutput->mode == SqlServerOutputMode::XmlExplicit)) {
    context_.report(DiagnosticCode::UnsupportedSyntax, query.sqlServerOutput->origin,
                    "Babelfish does not support this FOR output mode");
    throw ParseFailure{};
  }
}

void BabelfishParser::pagination(SelectStatement &query) {
  if (at("OFFSET") || at("FETCH")) {
    const auto &version = context_.options.nativeProductVersion;
    if (version && (!version->couldMeet(3, 5) || (version->major == 4 && !version->couldMeet(4, 1))))
      fail("OFFSET/FETCH is unavailable in this Babelfish release", DiagnosticCode::UnsupportedVersion);
  }
  SQLServerParser::pagination(query);
}

void BabelfishParser::dmlTop(Statement &statement) {
  Parser::dmlTop(statement);
  if (statement.limit.syntax == LimitSyntax::Top && at("PERCENT"))
    fail("Babelfish TOP PERCENT is supported only in SELECT", DiagnosticCode::UnsupportedSyntax);
}

void BabelfishParser::validateDialectStatement(const Statement &statement) {
  const auto reject = [&](const char *message) {
    context_.report(DiagnosticCode::UnsupportedSyntax, statement.range, message);
    throw ParseFailure{};
  };
  if (statement.kind == StatementKind::Merge) reject("Babelfish does not support MERGE");
}

} // namespace navidog::sql::compiler
