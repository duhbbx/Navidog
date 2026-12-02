#include "../parser.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"

namespace navidog::sql::compiler {

ExprId Parser::sqlServerJsonConstructor(QualifiedName name, std::size_t begin, SqlServerJsonSyntax function) {
  const bool object = function.object;
  const bool aggregate = function.feature == SqlFeature::SqlServerJsonAggregate;
  if (featureStatus(context_.dialect, context_.options, function.feature) != FeatureStatus::Available)
    fail(aggregate ? "SQL Server JSON aggregates require SQL Server 2025 or later"
                   : "JSON constructors require SQL Server 2022 or later", DiagnosticCode::UnsupportedVersion);
  const bool returning = featureStatus(context_.dialect, context_.options,
                                       SqlFeature::SqlServerJsonReturning) == FeatureStatus::Available;
  JsonConstructorSpec syntax;
  syntax.aggregate = aggregate;
  std::vector<ExprId> args;
  const auto note = [&](std::initializer_list<const char *> choices) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->sqlServerJsonKeywords = true;
    nameCompletionProbe_->keywords.assign(choices.begin(), choices.end());
  };
  const auto policyAhead = [&] { return (at("NULL") || at("ABSENT")) && at("ON", 1); };
  if (aggregate || (!at(")") && !policyAhead() && !(at("RETURNING") && at("JSON", 1)))) {
    do {
      if (at("DISTINCT") || at("ALL")) fail("SQL Server JSON expressions do not accept function quantifiers");
      if (at(":")) fail("JSON object key is missing");
      args.push_back(expression());
      if (object) {
        note({":"});
        expect(":");
        args.push_back(expression());
      }
      if (args.size() > context_.options.limits.columnsPerQuery)
        fail("SQL Server JSON argument limit exceeded", DiagnosticCode::ResourceLimit);
    } while (!aggregate && eat(","));
  }
  if (aggregate && !object) {
    note({"ORDER BY", "NULL ON NULL", "ABSENT ON NULL", "RETURNING JSON"});
    if (eat("ORDER")) {
      note({"BY"});
      expect("BY");
      auto ordering = std::make_shared<std::vector<WindowOrdering>>();
      do {
        if (ordering->size() == context_.options.limits.columnsPerQuery)
          fail("SQL Server JSON array ordering key limit exceeded", DiagnosticCode::ResourceLimit);
        args.push_back(expression());
        const bool descending = eat("DESC");
        const bool ascending = !descending && eat("ASC");
        ordering->push_back({descending, {}, ascending});
      } while (eat(","));
      syntax.ordering = std::move(ordering);
    }
  }
  if (syntax.ordering && !syntax.ordering->back().descending && !syntax.ordering->back().explicitAscending)
    note({"ASC", "DESC", "NULL ON NULL", "ABSENT ON NULL", "RETURNING JSON"});
  else if (aggregate && !object && !syntax.ordering)
    note({"ORDER BY", "NULL ON NULL", "ABSENT ON NULL", "RETURNING JSON"});
  else if (returning)
    note({"NULL ON NULL", "ABSENT ON NULL", "RETURNING JSON"});
  else
    note({"NULL ON NULL", "ABSENT ON NULL"});
  if (policyAhead() || ((at("ABSENT") || at("NULL")) && !args.empty())) {
    syntax.nullPolicy = eat("NULL") ? JsonNullPolicy::NullOnNull : JsonNullPolicy::AbsentOnNull;
    if (syntax.nullPolicy == JsonNullPolicy::AbsentOnNull) expect("ABSENT");
    note({"ON NULL"});
    expect("ON");
    note({"NULL"});
    expect("NULL");
    if (returning) note({"RETURNING JSON"});
  }
  if (eat("RETURNING")) {
    if (!returning)
      fail("RETURNING JSON requires SQL Server 2025 or later", DiagnosticCode::UnsupportedVersion);
    note({"JSON"});
    expect("JSON");
    syntax.returningJson = true;
  }
  expect(")");
  if (aggregate && at("OVER"))
    fail("SQL Server's documented JSON aggregates are grouping aggregates; OVER is unavailable here");
  if (syntax.returningJson && args.empty() && syntax.nullPolicy==JsonNullPolicy::Default)
    fail("empty JSON constructor with bare RETURNING differs between the pinned source grammar and native parser; use an explicit null policy",DiagnosticCode::UnsupportedSyntax);
  for (const auto arg : args) {
    if (context_.ast.expression(arg).kind == ExprKind::Star)
      fail("SQL Server JSON expressions require scalar values rather than wildcards");
    requireScalar(arg);
  }
  Expr call{ExprKind::Call, {begin, previous().range.end}, "", std::move(name), std::move(args)};
  call.jsonConstructor = std::move(syntax);
  return node(std::move(call));
}

} // namespace navidog::sql::compiler
