#include "parser.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
#include <algorithm>

namespace navidog::sql::compiler {
namespace {
enum class ParameterKind { Text, Schema, TimeZone, Isolation, Boolean, UnsignedInteger, Length, NumericCharacters };
struct Parameter {
  std::string_view name;
  ParameterKind kind;
};
constexpr Parameter parameters[] = {
    {"CURRENT_SCHEMA", ParameterKind::Schema}, {"TIME_ZONE", ParameterKind::TimeZone},
    {"ISOLATION_LEVEL", ParameterKind::Isolation}, {"ERROR_ON_OVERLAP_TIME", ParameterKind::Boolean},
    {"GROUP_BY_POSITION_ENABLED", ParameterKind::Boolean},
    {"DDL_LOCK_TIMEOUT", ParameterKind::UnsignedInteger}, {"NLS_LENGTH_SEMANTICS", ParameterKind::Length},
    {"NLS_NUMERIC_CHARACTERS", ParameterKind::NumericCharacters}, {"NLS_DATE_FORMAT", ParameterKind::Text},
    {"NLS_DATE_LANGUAGE", ParameterKind::Text}, {"NLS_TIMESTAMP_FORMAT", ParameterKind::Text},
    {"NLS_TIMESTAMP_TZ_FORMAT", ParameterKind::Text}, {"NLS_LANGUAGE", ParameterKind::Text},
    {"NLS_TERRITORY", ParameterKind::Text}, {"NLS_ISO_CURRENCY", ParameterKind::Text},
    {"NLS_CURRENCY", ParameterKind::Text}, {"NLS_CALENDAR", ParameterKind::Text},
    {"NLS_COMP", ParameterKind::Text}, {"NLS_SORT", ParameterKind::Text}};
const Parameter *parameter(std::string_view name) {
  const auto found = std::find_if(std::begin(parameters), std::end(parameters),
      [&](const auto &item) { return item.name == name; });
  return found == std::end(parameters) ? nullptr : found;
}
}

std::optional<std::string> validateOracleSessionSetting(const OracleSessionSetting &setting) {
  using Value = OracleSessionValueKind;
  const auto *parameterType = parameter(setting.parameter);
  if (!parameterType) return "unsupported Oracle ALTER SESSION parameter";
  const auto value = asciiUpper(setting.value);
  const auto keyword = [&](std::initializer_list<std::string_view> values) {
    return setting.kind == Value::Keyword && std::find(values.begin(), values.end(), value) != values.end();
  };
  switch (parameterType->kind) {
  case ParameterKind::Schema:
    if (setting.kind == Value::Identifier && !setting.value.empty()) return {};
    return "CURRENT_SCHEMA requires a schema identifier";
  case ParameterKind::TimeZone:
    if ((setting.kind == Value::String && !setting.value.empty()) || keyword({"LOCAL", "DBTIMEZONE"})) return {};
    return "TIME_ZONE requires a quoted region or offset, LOCAL or DBTIMEZONE";
  case ParameterKind::Isolation:
    if (keyword({"SERIALIZABLE", "READ COMMITTED"})) return {};
    return "ISOLATION_LEVEL accepts SERIALIZABLE or READ COMMITTED";
  case ParameterKind::Boolean:
    if (keyword({"TRUE", "FALSE"})) return {};
    return setting.parameter + " accepts TRUE or FALSE";
  case ParameterKind::UnsignedInteger:
    if ((setting.kind == Value::Number || setting.kind == Value::String) && !setting.value.empty() &&
        setting.value.find_first_not_of("0123456789") == std::string::npos) return {};
    return "DDL_LOCK_TIMEOUT requires a nonnegative integer";
  case ParameterKind::Length:
    if ((setting.kind == Value::Keyword || setting.kind == Value::String) && (value == "BYTE" || value == "CHAR")) return {};
    return "NLS_LENGTH_SEMANTICS accepts BYTE or CHAR";
  case ParameterKind::NumericCharacters:
    if (setting.kind == Value::String && setting.value.find_first_of("0123456789+-<>") == std::string::npos) {
      // Oracle checks byte length in the database character set.
      if (std::any_of(setting.value.begin(), setting.value.end(), [](unsigned char ch) { return ch >= 128; })) return {};
      if (setting.value.size() == 2 && setting.value[0] != setting.value[1]) return {};
    }
    return "NLS_NUMERIC_CHARACTERS requires two distinct separators and excludes digits, +, -, < and >";
  case ParameterKind::Text:
    if (setting.kind == Value::String && !setting.value.empty()) return {};
    if (setting.kind == Value::Keyword && !setting.value.empty() &&
        setting.value.find_first_not_of("0123456789ABCDEFGHIJKLMNOPQRSTUVWXYZ_$#") == std::string::npos) return {};
    return "Oracle NLS parameter requires a nonempty text value";
  }
  return "unknown Oracle ALTER SESSION value type";
}

Statement Parser::oracleSessionStatement() {
  Statement statement;
  statement.kind = StatementKind::OracleSession;
  expect("ALTER");
  expect("SESSION");
  const auto note = [&](std::initializer_list<const char *> words) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->oracleSessionKeywords = true;
    nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  note({"SET"});
  if (!eat("SET")) fail("only ALTER SESSION SET has a local model", DiagnosticCode::UnsupportedSyntax);
  auto settings = std::make_shared<std::vector<OracleSessionSetting>>();
  const bool groupingPositions =
      featureStatus(context_.dialect, context_.options, SqlFeature::OracleGroupingPositions) == FeatureStatus::Available;
  do {
    if (completionNameAhead()) {
      note({});
      for (const auto &item : parameters)
        if (groupingPositions || item.name != "GROUP_BY_POSITION_ENABLED")
          nameCompletionProbe_->keywords.emplace_back(item.name);
    }
    syntaxNode();
    if (settings->size() >= context_.options.limits.columnsPerQuery)
      fail("Oracle session parameter limit exceeded", DiagnosticCode::ResourceLimit);
    const auto option = current();
    if (option.kind != TokenKind::Word) fail("expected an Oracle session parameter");
    const auto optionName = asciiUpper(option.value);
    if (optionName == "GROUP_BY_POSITION_ENABLED" && !groupingPositions)
      fail("GROUP_BY_POSITION_ENABLED requires Oracle 26ai", DiagnosticCode::UnsupportedVersion);
    const auto *spec = parameter(optionName);
    if (!spec) fail("Oracle session parameter has no local model", DiagnosticCode::UnsupportedSyntax);
    take();
    note({"="});
    expect("=");
    OracleSessionSetting setting;
    setting.parameter = optionName;
    setting.origin.begin = option.range.begin;
    setting.valueOrigin.begin = current().range.begin;
    if (spec->kind == ParameterKind::Schema) {
      if (completionNameAhead()) nameCompletionProbe_->oracleSessionSchema = true;
      const auto name = namePart();
      setting.kind = OracleSessionValueKind::Identifier;
      setting.value = canonicalIdentifier(context_.dialect, context_.ast.identifier(name.identifier), name.quoted);
    } else {
      if (spec->kind == ParameterKind::TimeZone) note({"LOCAL", "DBTIMEZONE"});
      else if (spec->kind == ParameterKind::Boolean) note({"TRUE", "FALSE"});
      else if (spec->kind == ParameterKind::Length) note({"BYTE", "CHAR"});
      else if (spec->kind == ParameterKind::Isolation) note({"READ COMMITTED", "SERIALIZABLE"});
      const auto value = current();
      switch (value.kind) {
      case TokenKind::String: setting.kind = OracleSessionValueKind::String; setting.value = take().value; break;
      case TokenKind::Number: setting.kind = OracleSessionValueKind::Number; setting.value = take().value; break;
      case TokenKind::Word:
        setting.kind = OracleSessionValueKind::Keyword;
        setting.value = asciiUpper(take().value);
        if (spec->kind == ParameterKind::Isolation && setting.value == "READ") {
          note({"COMMITTED"});
          expect("COMMITTED");
          setting.value = "READ COMMITTED";
        }
        break;
      default: fail("Oracle session parameter requires a literal or a supported setting keyword");
      }
    }
    setting.valueOrigin.end = setting.origin.end = previous().range.end;
    settings->push_back(std::move(setting));
  } while (current().kind == TokenKind::Word && !at("END"));
  if (at(",")) fail("Oracle session parameter assignments are separated by whitespace");
  statement.oracleSession = std::move(settings);
  return statement;
}
} // namespace navidog::sql::compiler
