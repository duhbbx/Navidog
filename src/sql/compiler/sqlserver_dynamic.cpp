#include "sqlserver_dynamic.hpp"

#include "parser.hpp"
#include "sql_literal.hpp"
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

std::shared_ptr<const SqlServerBatchAnalysis> analyzeSqlServerDynamicBatch(
    const Compilation &outer, const ModelStatement &call, const CatalogSnapshot *catalog,
    std::size_t &remainingBytes) {
  const auto &execute = *call.sqlServerExecute;
  const auto &system = execute.spExecuteSql;
  ExprId command = system ? system->statement : 0;
  if (const auto &dynamic = execute.dynamic) {
    if (!dynamic->linkedServer && dynamic->principalKind == SqlServerExecutionPrincipal::None &&
        dynamic->command.size() == 1 && call.arguments.empty())
      command = dynamic->command.front();
  }
  if (!command) return {};
  const auto &literal = call.expressions.at(command);
  if (literal.kind != ExprKind::String || literal.value.size() > 64 * 1024 ||
      literal.value.size() > remainingBytes ||
      (outer.options.shouldStop && outer.options.shouldStop()))
    return {};
  remainingBytes -= literal.value.size();

  auto names = call.context;
  names.clearLocalSymbols();
  names.environment = SemanticEnvironment::Sql;
  names.sqlServerScalars.reset();
  names.sqlServerTables.reset();
  names.sqlServerScalarsComplete = names.sqlServerTablesComplete = !system || system->parametersKnown;
  if (system && call.routine.size() == 3 && names.database != call.routine.front()) {
    names.database = call.routine.front();
    names.schema.clear();
    names.routines.clear();
  }
  if (system && system->parametersKnown) {
    auto scalars = std::make_shared<std::vector<SqlServerLocalScalar>>();
    auto tables = std::make_shared<NameResolutionContext::LocalTables>();
    for (const auto &parameter : system->parameters) {
      if (outer.options.shouldStop && outer.options.shouldStop()) return {};
      if (parameter.readOnly) {
        auto table = std::make_shared<TableDefinition>();
        table->name = parameter.name;
        table->complete = table->arityKnown = false;
        tables->push_back({std::move(table), {}});
      } else {
        scalars->push_back({{parameter.name, {}}, parameter.type});
      }
    }
    names.sqlServerScalars = std::move(scalars);
    names.sqlServerTables = std::move(tables);
  }

  auto language = outer.options;
  language.sqlServerResultAnalysis = SqlServerResultAnalysis::Batch;
  language.checkEmbeddedSql = false;
  language.describeSelectArity = language.describeQueryOutput = false;
  language.limits.sourceBytes = std::min<std::size_t>(language.limits.sourceBytes, 64 * 1024);
  language.limits.nodes = std::min<std::size_t>(language.limits.nodes, 12000);
  language.limits.diagnostics = std::min<std::size_t>(language.limits.diagnostics, 8);
  language.limits.statements = std::min<std::size_t>(language.limits.statements, 32);
  const auto inner = compile(Dialect::SQLServer, literal.value, language, catalog, std::move(names),
                             "<SQL Server dynamic batch>");
  if (outer.options.shouldStop && outer.options.shouldStop()) return {};

  auto batch = std::make_shared<SqlServerBatchAnalysis>();
  if ((!system || system->parametersKnown) && inner->sqlServerBatch)
    *batch = *inner->sqlServerBatch;

  const auto add = [&](SourceRange range, std::string message) {
    if (batch->advisories.size() < language.limits.diagnostics)
      batch->advisories.push_back({DiagnosticCode::DynamicSqlRuntime, range, std::move(message)});
  };
  if (!inner->diagnostics.empty()) {
    const auto first = std::find_if(inner->tokens.begin(), inner->tokens.end(), [](const Token &token) {
      return token.kind != TokenKind::Comment;
    });
    const bool describeSyntax = first != inner->tokens.end() && isCheckedSqlLiteralHead(*first);
    const auto map = SqlLiteralMap::create(Dialect::SQLServer, outer.options, outer.source.text(),
                                           literal.origin, literal.value.size());
    if (map) {
      for (const auto &issue : inner->diagnostics) {
        const auto code = issue.code;
        const bool syntax = code == DiagnosticCode::ExpectedToken || code == DiagnosticCode::LexicalError ||
                            code == DiagnosticCode::InvalidEncoding;
        const bool semantic = code == DiagnosticCode::UnknownColumn || code == DiagnosticCode::UnknownTable ||
            code == DiagnosticCode::AmbiguousColumn || code == DiagnosticCode::InvalidQueryShape ||
            code == DiagnosticCode::DuplicateAlias || code == DiagnosticCode::RoutineArgumentCount ||
            code == DiagnosticCode::RoutineArgumentName;
        if ((syntax && describeSyntax) || (semantic && inner->syntaxValid))
          if (const auto range = map->sourceRange(issue.range)) add(*range, issue.message);
      }
    }
  }
  if (execute.resultSets == SqlServerResultSets::None && !batch->resultSets.empty())
    add(execute.resultSetsOrigin, "the dynamic batch returns a result set despite WITH RESULT SETS NONE");
  if (execute.resultDefinitions) {
    const auto &expected = *execute.resultDefinitions;
    const auto count = batch->resultSets.size();
    if (batch->resultCountKnown && count != expected.size())
      add(execute.resultSetsOrigin, "the dynamic batch result set count does not match WITH RESULT SETS");
    for (std::size_t i = 0; i < std::min(expected.size(), count); ++i) {
      const auto *columns = std::get_if<std::vector<SqlServerResultColumn>>(&expected[i].shape);
      const auto &actual = *batch->resultSets[i];
      if (columns && actual.arityKnown && actual.columns.size() != columns->size())
        add(expected[i].origin, "the dynamic result set column count does not match this definition");
    }
  }
  return batch;
}

} // namespace navidog::sql::compiler
