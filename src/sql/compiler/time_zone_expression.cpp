#include "navidog/sql/compiler/dialect_features.hpp"
#include "parser.hpp"

namespace navidog::sql::compiler {
std::optional<ExprId> Parser::timeZoneSuffix(ExprId input, std::size_t begin, int minimum) {
  // T-SQL shares the additive operator level. PostgreSQL and Oracle place
  // datetime conversion above arithmetic and require parentheses for compound inputs.
  const int binding = context_.dialect == Dialect::SQLServer ? 80 : 104;
  if (minimum > binding) return {};
  const auto named = featureStatus(context_.dialect, context_.options, SqlFeature::AtTimeZone);
  const auto local = featureStatus(context_.dialect, context_.options, SqlFeature::AtLocalTimeZone);
  const bool completingForm = nameCompletionProbe_ && cursor_ + 1 < tokens_.size() &&
      tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset;
  if (!at("TIME", 1) && !at("LOCAL", 1) && !completingForm) return {};
  if (completingForm && named != FeatureStatus::Available && local != FeatureStatus::Available &&
      !at("TIME", 1) && !at("LOCAL", 1)) return {};
  const auto inputEnd = previous().range.end;
  take();
  if (completingForm) {
    if (named == FeatureStatus::Available) nameCompletionProbe_->keywords = {"TIME ZONE"};
    if (local == FeatureStatus::Available) nameCompletionProbe_->keywords.emplace_back("LOCAL");
  }
  const bool useLocal = at("LOCAL");
  const auto status = useLocal ? local : named;
  if (status == FeatureStatus::Unavailable)
    fail("this time zone expression is unavailable in the local dialect profile", DiagnosticCode::UnsupportedSyntax);
  if (status == FeatureStatus::RequiresNewerVersion)
    fail(useLocal ? "AT LOCAL requires PostgreSQL 17 or later" : "AT TIME ZONE requires SQL Server 2016 or later",
         DiagnosticCode::UnsupportedVersion);
  if (context_.dialect == Dialect::Oracle) {
    const auto &value = context_.ast.expression(input);
    if (value.kind == ExprKind::Subquery)
      fail("Oracle datetime conversion cannot take a scalar subquery directly", DiagnosticCode::InvalidQueryShape);
    // Parentheses are not represented as nodes. Check the last left token
    // before consuming any of the time zone words.
    if (value.kind == ExprKind::AtTimeZone && inputEnd == value.range.end)
      fail("parenthesize the inner Oracle datetime conversion", DiagnosticCode::InvalidQueryShape);
  }
  if (useLocal) {
    expect("LOCAL");
    return node({ExprKind::AtTimeZone, {begin, previous().range.end}, "AT LOCAL", {}, {input}});
  }
  expect("TIME");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"ZONE"};
  expect("ZONE");
  const auto zone = expression(binding + 1);
  return node({ExprKind::AtTimeZone, {begin, previous().range.end}, "AT TIME ZONE", {}, {input, zone}});
}
} // namespace navidog::sql::compiler
