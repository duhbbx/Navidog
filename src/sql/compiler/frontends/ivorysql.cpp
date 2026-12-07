#include "frontends.hpp"

namespace quesail::sql::compiler {
Statement IvorySqlParser::sessionStatement() {
  auto statement = PostgreSQLParser::sessionStatement();
  if (!statement.postgresRuntimeSetting) return statement;
  const auto &original = *statement.postgresRuntimeSetting;
  const auto &parameter = original.parameter;
  const bool compatibilityMode = original.form == PgSettingForm::Parameter &&
      ((parameter.size() == 2 && parameter[0] == "ivorysql" && parameter[1] == "compatible_mode") ||
       (parameter.size() == 1 && parameter[0] == "ivorysql.compatible_mode"));
  if (!compatibilityMode || original.action == PgSettingAction::Show) return statement;
  auto setting = std::make_shared<PgRuntimeSetting>(original);
  auto &mode = setting->ivoryCompatibility.emplace();
  if (original.action != PgSettingAction::Reset) {
    if (original.values.size() == 1) {
      const auto &value = original.values.front();
      if (value.kind != PgSettingValueKind::Default) {
        const auto name = asciiUpper(value.value);
        if (value.kind == PgSettingValueKind::Text && name == "ORACLE")
          mode.value = IvorySqlMode::Oracle;
        else if (value.kind == PgSettingValueKind::Text && name == "PG")
          mode.value = IvorySqlMode::PostgreSQL;
        else mode.valid = false;
      }
    } else mode.valid = false;
    if (!mode.valid && analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, original.parameterOrigin,
                                      "IvorySQL compatibility mode requires oracle, pg or DEFAULT"});
  }
  statement.postgresRuntimeSetting = std::move(setting);
  return statement;
}
} // namespace quesail::sql::compiler
