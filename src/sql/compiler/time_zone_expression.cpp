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
  if (status == FeatureStatus::RequiresNewerVersion) {
    if (context_.dialect == Dialect::H2)
      fail("AT TIME ZONE and AT LOCAL require H2 1.4.200 or later", DiagnosticCode::UnsupportedVersion);
    if (context_.dialect == Dialect::Firebird)
      fail("AT TIME ZONE and AT LOCAL require Firebird 4 or later", DiagnosticCode::UnsupportedVersion);
    fail(useLocal ? "AT LOCAL requires PostgreSQL 17 or later" : "AT TIME ZONE requires SQL Server 2016 or later",
         DiagnosticCode::UnsupportedVersion);
  }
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
  // H2 reads a full expression on the right. Parentheses can terminate that
  // expression before a following predicate, arithmetic operator or AT.
  const auto zone = expression(context_.dialect == Dialect::H2 ? 0 : binding + 1);
  return node({ExprKind::AtTimeZone, {begin, previous().range.end}, "AT TIME ZONE", {}, {input, zone}});
}
ExprId Parser::mySqlUtcCast(ExprId input, std::size_t begin) {
  const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::MySqlUtcCast);
  if (status == FeatureStatus::Unavailable)
    fail("CAST with AT TIME ZONE is unavailable in this MySQL-family dialect profile", DiagnosticCode::UnsupportedSyntax);
  if (status == FeatureStatus::RequiresNewerVersion)
    fail("CAST with AT TIME ZONE requires MySQL 8.0.22 or later", DiagnosticCode::UnsupportedVersion);
  expect("AT");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"TIME ZONE"};
  if (at("LOCAL")) fail("MySQL CAST does not implement AT LOCAL", DiagnosticCode::UnsupportedSyntax);
  expect("TIME");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"ZONE"};
  expect("ZONE");
  const bool interval = eat("INTERVAL");
  if (completionNameAhead())
    nameCompletionProbe_->keywords = interval ? std::vector<std::string>{"'+00:00'"} :
                                              std::vector<std::string>{"'+00:00'", "'UTC'", "INTERVAL"};
  const auto &zoneToken = current();
  if (zoneToken.kind != TokenKind::String || (zoneToken.value != "+00:00" && (interval || zoneToken.value != "UTC")))
    fail("MySQL UTC CAST expects '+00:00', INTERVAL '+00:00' or 'UTC'");
  auto token = take();
  const auto zone = node({ExprKind::String, token.range, std::move(token.value), {}, {}});
  expect("AS");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"DATETIME"};
  if (!at("DATETIME")) fail("MySQL UTC CAST requires DATETIME[(precision)]");
  auto type = typeSpec();
  if (type.name.size() != 1 || type.arrayDimensions || !type.modifiers.empty())
    fail("MySQL UTC CAST requires unmodified DATETIME[(precision)]");
  expect(")");
  Expr result{ExprKind::AtTimeZone, {begin, previous().range.end},
              interval ? "AT TIME ZONE INTERVAL" : "AT TIME ZONE", {}, {input, zone}};
  result.castType = std::make_shared<const BasicTypeSpec<QualifiedName>>(std::move(type));
  return node(std::move(result));
}
} // namespace navidog::sql::compiler
