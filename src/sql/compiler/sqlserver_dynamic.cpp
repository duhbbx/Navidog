#include "sqlserver_dynamic.hpp"

#include "parser.hpp"
#include <algorithm>
#include <unordered_map>

namespace navidog::sql::compiler {
namespace {
const SqlType *declaredType(const ModelStatement &call, const ModelExpression &expression) {
  if (expression.sqlServerScalar && call.context.sqlServerScalars)
    return call.context.sqlServerScalars->at(*expression.sqlServerScalar).type.get();
  if (expression.localSymbol)
    for (const auto &symbol : call.context.localSymbols())
      if (symbol.symbol == expression.localSymbol) return symbol.sqlType.get();
  return nullptr;
}

bool canSupplyUnicodeSql(const ModelStatement &call, const ModelExpression &expression) {
  if (expression.kind == ExprKind::String) return expression.unicodeString;
  if (expression.kind != ExprKind::Parameter && expression.kind != ExprKind::Variable) return false;
  const auto *type = declaredType(call, expression);
  if (!type || type->family == TypeFamily::Unknown) return true;
  return (type->family == TypeFamily::String || type->family == TypeFamily::Character ||
          type->family == TypeFamily::VarCharacter) && type->nationalCharacter != false;
}
}

void bindSqlServerDynamicParameters(Compilation &compiled, ModelStatement &call) {
  auto &system = *call.sqlServerExecute->spExecuteSql;
  if (!system.statement) {
    compiled.report(DiagnosticCode::RoutineArgumentCount, call.origin, "sp_executesql requires a statement");
    return;
  }
  const auto checkUnicode = [&](ExprId id, const char *name) {
    if (!id) return true;
    const auto &expression = call.expressions.at(id);
    if (canSupplyUnicodeSql(call, expression)) return true;
    compiled.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                    std::string("sp_executesql ") + name + " requires a Unicode string or variable");
    return false;
  };
  const bool validStatement = checkUnicode(system.statement, "@stmt");
  const bool validDeclarations = checkUnicode(system.declarations, "@params");
  if (!validStatement || !validDeclarations || !system.parametersKnown) return;

  const auto firstActual = std::min<std::size_t>(2, call.arguments.size());
  if (call.arguments.size() - firstActual > system.parameters.size()) {
    const auto &extra = call.expressions.at(call.arguments[firstActual + system.parameters.size()]);
    compiled.report(DiagnosticCode::RoutineArgumentCount, extra.origin,
                    "sp_executesql received more values than the parameter list declares");
    return;
  }

  const auto caseSensitive = call.context.sqlServerScalarCaseSensitive;
  const auto key = [&](std::string_view name) {
    return caseSensitive == false ? asciiUpper(name) : std::string(name);
  };
  std::unordered_map<std::string, std::size_t> exact, folded;
  for (std::size_t i = 0; i < system.parameters.size(); ++i) {
    checkStop(compiled);
    const auto &name = system.parameters[i].name;
    exact.emplace(key(name), i);
    if (!caseSensitive.has_value()) {
      const auto [entry, inserted] = folded.emplace(asciiUpper(name), i);
      if (!inserted) entry->second = system.parameters.size();
    }
  }
  std::vector<bool> supplied(system.parameters.size());
  std::vector<SqlServerDynamicBinding> bindings;
  bindings.reserve(call.arguments.size() - firstActual);
  for (std::size_t i = firstActual; i < call.arguments.size(); ++i) {
    checkStop(compiled);
    auto parameter = i - firstActual;
    auto id = call.arguments[i];
    const auto &argument = call.expressions.at(id);
    if (argument.kind == ExprKind::NamedArgument) {
      const auto name = "@" + argument.name.front();
      if (const auto found = exact.find(key(name)); found != exact.end()) {
        parameter = found->second;
      } else if (const auto sameCaseFolded = folded.find(asciiUpper(name)); sameCaseFolded != folded.end()) {
        parameter = sameCaseFolded->second;
        if (parameter == system.parameters.size()) return; // The instance collation is unknown.
      } else {
        compiled.report(DiagnosticCode::RoutineArgumentName, argument.origin,
                        "unknown sp_executesql parameter " + name);
        return;
      }
      id = argument.operands.front();
    }
    const auto &formal = system.parameters[parameter];
    if (supplied[parameter]) {
      compiled.report(DiagnosticCode::RoutineArgumentName, argument.origin,
                      "sp_executesql parameter " + formal.name + " is supplied more than once");
      return;
    }
    const auto &value = call.expressions.at(id);
    const bool output = value.kind == ExprKind::OutputArgument;
    if (output && !formal.output) {
      compiled.report(DiagnosticCode::InvalidQueryShape, value.origin,
                      "sp_executesql parameter " + formal.name + " was not declared OUTPUT");
      return;
    }
    if (formal.readOnly && value.kind != ExprKind::Default) {
      const auto *type = declaredType(call, value);
      if (value.kind != ExprKind::Parameter || (type && type->family != TypeFamily::Unknown)) {
        compiled.report(DiagnosticCode::InvalidQueryShape, value.origin,
                        "sp_executesql parameter " + formal.name + " requires a table variable");
        return;
      }
    }
    if (value.kind == ExprKind::Default && !formal.hasDefault && !formal.readOnly) {
      compiled.report(DiagnosticCode::RoutineArgumentCount, value.origin,
                      "sp_executesql parameter " + formal.name + " has no default");
      return;
    }
    if (output) id = value.operands.front();
    supplied[parameter] = true;
    bindings.push_back({parameter, id, output});
  }
  for (std::size_t i = 0; i < system.parameters.size(); ++i) {
    checkStop(compiled);
    const auto &parameter = system.parameters[i];
    if (!supplied[i] && !parameter.hasDefault && !parameter.readOnly) {
      compiled.report(DiagnosticCode::RoutineArgumentCount, parameter.origin,
                      "sp_executesql requires a value for " + parameter.name);
      return;
    }
  }
  system.bindings = std::move(bindings);
}
} // namespace navidog::sql::compiler
