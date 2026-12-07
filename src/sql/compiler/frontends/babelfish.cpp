#include "frontends.hpp"
#include <algorithm>
#include <array>
#include <utility>

namespace quesail::sql::compiler {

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

bool BabelfishParser::rowversionType(const QualifiedName &name) const {
  if (name.empty() || name.size() > 2) return false;
  if (name.size() == 2 && asciiUpper(context_.ast.identifier(name.front().identifier)) != "SYS") return false;
  const auto base = asciiUpper(context_.ast.identifier(name.back().identifier));
  return base == "ROWVERSION" || base == "TIMESTAMP";
}

void BabelfishParser::reportSettingError(SourceRange where, std::string message) {
  if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
    analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, where, std::move(message)});
}

void BabelfishParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  if (!rowversionType(type.name)) return;
  if (context_.options.babelfishRowversion == BabelfishRowversionMode::Strict)
    reportSettingError(type.origin, "Babelfish ROWVERSION and TIMESTAMP require escape_hatch_rowversion set to ignore");
  else if (!type.arguments.empty() || !type.modifiers.empty() || type.arrayDimensions)
    reportSettingError(type.origin, "Babelfish ROWVERSION and TIMESTAMP do not accept type modifiers");
}

void BabelfishParser::finishDialectStatement(Statement &statement) {
  if (statement.ddl && statement.ddl->object == ObjectKind::Table) {
    bool seenRowversion = false;
    const auto validate = [&](const BasicColumnSpec<NamePart, QualifiedName> &column) {
      if (!rowversionType(column.type.name)) return;
      if (column.defaultValue)
        reportSettingError(context_.ast.expression(column.defaultValue).range, "a Babelfish ROWVERSION column cannot declare a default");
      if (std::exchange(seenRowversion, true))
        reportSettingError(column.type.origin, "a Babelfish table can contain only one ROWVERSION or TIMESTAMP column");
    };
    for (const auto &column : statement.ddl->definitions) validate(column);
    for (const auto &action : statement.ddl->actions)
      if (action.column) validate(*action.column);
  }
  if (!statement.sqlServerExecute || statement.routine.empty() || statement.routine.size() > 2 ||
      statement.arguments.size() < 2 || statement.arguments.size() > 3) return;
  const auto spelling = [&](const NamePart &name) { return asciiUpper(context_.ast.identifier(name.identifier)); };
  if (spelling(statement.routine.back()) != "SP_BABELFISH_CONFIGURE" ||
      (statement.routine.size() == 2 && spelling(statement.routine.front()) != "SYS")) return;
  constexpr std::array<std::string_view, 3> formals{"OPTION_NAME", "OPTION_VALUE", "OPTION_SCOPE"};
  std::array<const Expr *, formals.size()> arguments{};
  for (std::size_t i = 0; i < statement.arguments.size(); ++i) {
    const auto &argument = context_.ast.expression(statement.arguments[i]);
    if (argument.kind != ExprKind::NamedArgument) {
      if (arguments[i]) return;
      arguments[i] = &argument;
      continue;
    }
    const auto key = spelling(argument.name.front());
    const auto formal = std::find(formals.begin(), formals.end(), key);
    if (formal == formals.end()) return;
    auto &slot = arguments[static_cast<std::size_t>(formal - formals.begin())];
    if (slot) return;
    slot = &context_.ast.expression(argument.operands.front());
  }
  if (!arguments[0] || !arguments[1] || arguments[0]->kind != ExprKind::String) return;
  const auto option = asciiUpper(arguments[0]->value);
  if (option != "ESCAPE_HATCH_ROWVERSION" && option != "BABELFISHPG_TSQL.ESCAPE_HATCH_ROWVERSION" && option != "%") return;
  const auto &value = *arguments[1];
  if (value.kind == ExprKind::Null || value.kind == ExprKind::Default) return;
  bool serverScope = false;
  if (const auto *scope = arguments[2]) {
    if (scope->kind == ExprKind::String) {
      if (asciiUpper(scope->value) != "SERVER") {
        reportSettingError(scope->range, "Babelfish configuration scope must be SERVER or omitted");
        return;
      }
      serverScope = true;
    } else if (scope->kind != ExprKind::Null && scope->kind != ExprKind::Default) {
      // The effective setting depends on the runtime scope argument.
      return;
    }
  }
  auto mode = BabelfishRowversionMode::Unknown;
  if (value.kind == ExprKind::String) {
    const auto setting = asciiUpper(value.value);
    if (setting == "IGNORE") mode = BabelfishRowversionMode::Ignore;
    else if (setting == "STRICT" || setting == "DEFAULT") mode = BabelfishRowversionMode::Strict;
    else {
      reportSettingError(value.range, "Babelfish escape_hatch_rowversion expects strict, ignore or default");
      return;
    }
  }
  statement.sqlServerExecute->babelfishRowversion = BabelfishRowversionSetting{mode, serverScope, value.range};
}

void BabelfishParser::validateDialectStatement(const Statement &statement) {
  const auto reject = [&](const char *message) {
    context_.report(DiagnosticCode::UnsupportedSyntax, statement.range, message);
    throw ParseFailure{};
  };
  if (statement.kind == StatementKind::Merge) reject("Babelfish does not support MERGE");
}

} // namespace quesail::sql::compiler
