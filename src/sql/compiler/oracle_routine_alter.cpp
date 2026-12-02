#include "parser.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <array>
#include <set>

namespace navidog::sql::compiler {
namespace {
constexpr std::array compilerParameters{"PLSQL_OPTIMIZE_LEVEL", "PLSQL_CODE_TYPE", "PLSQL_DEBUG",
    "PLSQL_WARNINGS", "PLSQL_CCFLAGS", "PLSCOPE_SETTINGS", "NLS_LENGTH_SEMANTICS"};
bool compilerParameter(std::string_view name) {
  return std::find(compilerParameters.begin(), compilerParameters.end(), name) != compilerParameters.end();
}
}
std::string_view oracleRoutineObjectName(OracleRoutineObject object) {
  switch (object) {
    case OracleRoutineObject::Function: return "FUNCTION";
    case OracleRoutineObject::Procedure: return "PROCEDURE";
    case OracleRoutineObject::Package: return "PACKAGE";
  }
  return {};
}
std::string_view oraclePackageCompilePartName(OraclePackageCompilePart part) {
  switch (part) {
    case OraclePackageCompilePart::Default: return {};
    case OraclePackageCompilePart::Package: return "PACKAGE";
    case OraclePackageCompilePart::Specification: return "SPECIFICATION";
    case OraclePackageCompilePart::Body: return "BODY";
  }
  return {};
}
std::optional<std::string> validateOracleCompilerSetting(const OracleSessionSetting &setting) {
  using Kind = OracleSessionValueKind;
  const auto &parameter = setting.parameter;
  const auto &value = setting.value;
  if (parameter == "PLSQL_OPTIMIZE_LEVEL") {
    const auto first = value.find_first_not_of('0');
    if (setting.kind == Kind::Number && !value.empty() &&
        (first == std::string::npos || (first + 1 == value.size() && value[first] >= '1' && value[first] <= '3')))
      return {};
    return "PLSQL_OPTIMIZE_LEVEL requires an integer from 0 through 3";
  }
  if (parameter == "PLSQL_CODE_TYPE") {
    if (setting.kind == Kind::Keyword && (value == "INTERPRETED" || value == "NATIVE")) return {};
    return "PLSQL_CODE_TYPE requires INTERPRETED or NATIVE";
  }
  if (parameter == "PLSQL_DEBUG") {
    if (setting.kind == Kind::Keyword && (value == "TRUE" || value == "FALSE")) return {};
    return "PLSQL_DEBUG requires TRUE or FALSE";
  }
  if (parameter == "NLS_LENGTH_SEMANTICS") {
    if (setting.kind == Kind::Keyword && (value == "BYTE" || value == "CHAR")) return {};
    return "NLS_LENGTH_SEMANTICS requires BYTE or CHAR";
  }
  if (compilerParameter(parameter)) {
    if (setting.kind == Kind::String) return {};
    return parameter + " requires a quoted setting string";
  }
  return "unsupported Oracle PL/SQL compiler parameter: " + parameter;
}
Statement Parser::oracleRoutineAlter() {
  if (context_.options.extension != SqlExtension::None)
    fail("Oracle routine compilation requires a native Oracle connection profile", DiagnosticCode::UnsupportedSyntax);
  Statement statement;
  statement.kind = StatementKind::Alter;
  auto &alter = statement.oracleRoutineAlter.emplace();
  expect("ALTER");
  if (eat("FUNCTION")) alter.object = OracleRoutineObject::Function;
  else if (eat("PROCEDURE")) alter.object = OracleRoutineObject::Procedure;
  else {
    expect("PACKAGE");
    alter.object = OracleRoutineObject::Package;
  }
  const auto offer = [&](std::vector<std::string> choices) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = std::move(choices);
  };
  const bool guard = featureStatus(context_.dialect, context_.options, SqlFeature::OracleExistenceGuard) == FeatureStatus::Available;
  if (guard) offer({"IF EXISTS"});
  if (eat("IF")) {
    if (!guard) fail("guarded routine ALTER requires Oracle 19.28 or 23+", DiagnosticCode::UnsupportedVersion);
    offer({"EXISTS"});
    expect("EXISTS");
    alter.ifExists = true;
  }
  const bool package = alter.object == OracleRoutineObject::Package;
  const auto nameKind = package ? NameCompletionKind::Package :
      alter.object == OracleRoutineObject::Procedure ? NameCompletionKind::ProcedureObject : NameCompletionKind::FunctionObject;
  alter.name = referencedName(nameKind);
  alter.nameOrigin = {alter.name.front().range.begin, alter.name.back().range.end};
  if (alter.name.size() > 2) fail("standalone Oracle objects accept at most one schema qualifier");
  offer({"COMPILE", "EDITIONABLE", "NONEDITIONABLE"});
  if (!eat("COMPILE")) {
    alter.editionable = eat("EDITIONABLE");
    if (!*alter.editionable) expect("NONEDITIONABLE");
    return statement;
  }
  alter.compile = true;
  std::set<std::string> seen;
  const auto compileChoices = [&](bool debug, bool part) {
    if (!completionNameAhead()) return;
    auto &choices = nameCompletionProbe_->keywords;
    choices.clear();
    if (debug) choices.emplace_back("DEBUG");
    if (part) choices.insert(choices.end(), {"PACKAGE", "SPECIFICATION", "BODY"});
    for (const auto *parameter : compilerParameters)
      if (!seen.count(parameter)) choices.emplace_back(parameter);
    choices.emplace_back("REUSE SETTINGS");
  };
  compileChoices(true, package);
  alter.debug = eat("DEBUG");
  if (alter.debug) compileChoices(false, package);
  if (package) {
    if (eat("PACKAGE")) alter.part = OraclePackageCompilePart::Package;
    else if (eat("SPECIFICATION")) alter.part = OraclePackageCompilePart::Specification;
    else if (eat("BODY")) alter.part = OraclePackageCompilePart::Body;
    if (alter.part != OraclePackageCompilePart::Default) compileChoices(false, false);
  }
  while (current().kind == TokenKind::Word && compilerParameter(asciiUpper(current().value))) {
    syntaxNode();
    const auto key = take();
    OracleSessionSetting setting;
    setting.parameter = asciiUpper(key.value);
    if (!seen.insert(setting.parameter).second) {
      context_.report(DiagnosticCode::InvalidQueryShape, key.range, "duplicate PL/SQL compiler parameter");
      throw ParseFailure{};
    }
    expect("=");
    if (setting.parameter == "PLSQL_OPTIMIZE_LEVEL") offer({"0", "1", "2", "3"});
    else if (setting.parameter == "PLSQL_CODE_TYPE") offer({"INTERPRETED", "NATIVE"});
    else if (setting.parameter == "PLSQL_DEBUG") offer({"TRUE", "FALSE"});
    else if (setting.parameter == "NLS_LENGTH_SEMANTICS") offer({"BYTE", "CHAR"});
    const auto value = current();
    switch (value.kind) {
      case TokenKind::String: setting.kind = OracleSessionValueKind::String; break;
      case TokenKind::Number: setting.kind = OracleSessionValueKind::Number; break;
      case TokenKind::Word: setting.kind = OracleSessionValueKind::Keyword; break;
      default: fail("expected a PL/SQL compiler setting value");
    }
    setting.value = setting.kind == OracleSessionValueKind::Keyword ? asciiUpper(value.value) : value.value;
    setting.origin = {key.range.begin, value.range.end};
    setting.valueOrigin = value.range;
    if (const auto issue = validateOracleCompilerSetting(setting)) {
      context_.report(DiagnosticCode::InvalidQueryShape, setting.valueOrigin, *issue);
      throw ParseFailure{};
    }
    take();
    alter.settings.push_back(std::move(setting));
    compileChoices(false, false);
  }
  if (eat("REUSE")) {
    offer({"SETTINGS"});
    expect("SETTINGS");
    alter.reuseSettings = true;
  }
  return statement;
}
} // namespace navidog::sql::compiler
