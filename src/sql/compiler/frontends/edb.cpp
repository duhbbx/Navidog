#include "frontends.hpp"

namespace navidog::sql::compiler {

Statement EdbAdvancedServerParser::sessionStatement() {
  auto statement = PostgreSQLParser::sessionStatement();
  const auto &original = statement.postgresRuntimeSetting;
  if (!original || original->parameter.size() != 1 || original->action == PgSettingAction::Show)
    return statement;
  const auto &name = original->parameter.front();
  using Setting = EdbCompatibilitySetting;
  auto selected = name == "edb_redwood_date" ? std::optional{Setting::Date}
      : name == "edb_redwood_strings" ? std::optional{Setting::Strings}
      : name == "edb_redwood_greatest_least" ? std::optional{Setting::GreatestLeast}
      : std::nullopt;
  if (!selected) return statement;
  std::optional<bool> value;
  bool valid = original->action == PgSettingAction::Reset;
  if (original->values.size() == 1) {
    const auto &written = original->values.front();
    const auto choice = asciiUpper(written.value);
    if (written.kind == PgSettingValueKind::Default) valid = true;
    else if (written.kind == PgSettingValueKind::Text || written.kind == PgSettingValueKind::Number) {
      if (choice == "TRUE" || choice == "ON" || choice == "YES" || choice == "1") value = true;
      else if (choice == "FALSE" || choice == "OFF" || choice == "NO" || choice == "0") value = false;
      valid = value.has_value();
    }
  }
  if (!valid) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, original->parameterOrigin,
          "EDB compatibility setting requires a Boolean or DEFAULT: " + name});
    return statement;
  }
  auto setting = std::make_shared<PgRuntimeSetting>(*original);
  setting->edbAssignment = PgRuntimeSetting::EdbAssignment{*selected, value};
  statement.postgresRuntimeSetting = std::move(setting);
  return statement;
}

ExprId EdbAdvancedServerParser::specializedValue() {
  if (at("SQL") && at("%", 1) &&
      (at("FOUND", 2) || at("NOTFOUND", 2) || at("ROWCOUNT", 2) || at("ISOPEN", 2))) {
    const auto begin = take().range.begin;
    take();
    context_.report(DiagnosticCode::InvalidQueryShape, {begin, take().range.end},
                    "implicit cursor attributes are available only in EDB SPL");
    throw ParseFailure{};
  }
  if (at("SYSDATE") && !at("(", 1) && !at(".", 1)) {
    const auto token = take();
    Expr call;
    call.kind = ExprKind::Call;
    call.range = token.range;
    call.name.push_back({context_.ast.intern("sysdate"), false, token.range});
    return node(std::move(call));
  }
  return 0;
}

bool EdbAdvancedServerParser::bareProjectionAliasToken() const {
  return !at("FINAL") && PostgreSQLParser::bareProjectionAliasToken();
}

std::pair<std::string, int> EdbAdvancedServerParser::binaryOperator() const {
  if (at("**") || at("^")) return {current().value, 100};
  return PostgreSQLParser::binaryOperator();
}

void EdbAdvancedServerParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || type.name.front().quoted ||
      asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "LONG") return;
  if (eat("RAW") || eat("VARCHAR")) {
    type.modifiers.push_back(asciiUpper(previous().value));
    type.origin.end = previous().range.end;
  }
}
} // namespace navidog::sql::compiler
