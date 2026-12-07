#include "parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

namespace quesail::sql::compiler {

ExprId Parser::sqlTrim(std::size_t begin) {
  const auto profile = context_.model.sourceProfile();
  const bool postgresList = hasFeatureGrammar(profile, SqlFeature::PostgresTrimList);
  const bool sqlServer = profile.dialect == Dialect::SQLServer;
  const bool supportsDirection = !sqlServer || featureStatus(profile.dialect, context_.options,
      SqlFeature::SqlServerTrimDirection) == FeatureStatus::Available;
  if (featureStatus(profile.dialect, context_.options, SqlFeature::StandardTrim) == FeatureStatus::RequiresNewerVersion)
    fail("TRIM requires SQL Server 2017 or later", DiagnosticCode::UnsupportedVersion);
  if (supportsDirection && completionNameAhead()) nameCompletionProbe_->trimDirection = true;
  const bool explicitDirection = at("BOTH") || at("LEADING") || at("TRAILING");
  if (explicitDirection && !supportsDirection)
    fail("TRIM direction requires SQL Server 2022 and compatibility level 160",
         DiagnosticCode::UnsupportedVersion);
  const std::string direction = explicitDirection ? asciiUpper(take().value) : "BOTH";
  const auto operand = [&] {
    const auto start = current().range.begin;
    const auto value = expression();
    if (nameCompletionProbe_ && nameCompletionProbe_->expression &&
        nameCompletionProbe_->kind == NameCompletionKind::None &&
        start <= nameCompletionProbe_->offset && nameCompletionProbe_->offset < previous().range.end)
      nameCompletionProbe_->trimOperand = true;
    return value;
  };
  ExprId input = 0, characters = 0;
  if (!at("FROM")) input = operand();
  if (completionNameAhead()) nameCompletionProbe_->trimFrom = true;
  if (eat("FROM")) {
    if (!input && sqlServer) fail("SQL Server TRIM requires trim characters before FROM");
    if (!input && !explicitDirection && !postgresList) fail("TRIM needs a direction or a trim string before FROM");
    characters = input;
    input = operand();
    if (!characters && postgresList && eat(",")) characters = operand();
  } else if (explicitDirection && !postgresList) {
    expect("FROM");
  } else if (postgresList && eat(",")) {
    characters = operand();
  }
  expect(")");
  requireScalar(input);
  std::vector<ExprId> operands{input};
  if (characters) {
    requireScalar(characters);
    operands.push_back(characters);
  }
  return node({ExprKind::SqlTrim, {begin, previous().range.end}, direction, {}, std::move(operands)});
}

} // namespace quesail::sql::compiler
