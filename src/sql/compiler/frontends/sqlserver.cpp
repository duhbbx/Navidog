#include "frontends.hpp"
#include "../sqlserver_keywords.hpp"
#include "../sqlserver_type_methods.hpp"
#include "../sqlserver_session.hpp"
#include "../sql_literal.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <set>
namespace quesail::sql::compiler {
const SqlServerSetSpelling *sqlServerSetSpelling(SqlServerSetOption option) {
  const auto found = std::find_if(sqlServerSetSpellings.begin(), sqlServerSetSpellings.end(),
                                  [&](const auto &entry) { return entry.option == option; });
  return found == sqlServerSetSpellings.end() ? nullptr : &*found;
}
const SqlServerSetSpelling *sqlServerSetSpelling(std::string_view word, bool statistics) {
  const auto upper = asciiUpper(word);
  const auto found = std::find_if(sqlServerSetSpellings.begin(), sqlServerSetSpellings.end(),
                                  [&](const auto &entry) { return !entry.babelfish && entry.statistics == statistics && entry.name == upper; });
  return found == sqlServerSetSpellings.end() ? nullptr : &*found;
}
std::optional<bool> sqlServerSessionChange(const SqlServerSet &setting, SqlServerSetOption requested) {
  const bool bundled = requested == SqlServerSetOption::QuotedIdentifier || requested == SqlServerSetOption::AnsiNulls;
  for (const auto option : setting.options)
    if (option == requested || (bundled && option == SqlServerSetOption::AnsiDefaults))
      return setting.enabled;
  return {};
}
bool SQLServerParser::sessionStatementAhead() const {
  if (!at("SET")) return false;
  const auto &option = tokens_.at(cursor_ + 1);
  return at("STATISTICS", 1) ||
      (option.kind == TokenKind::Word && sqlServerSetSpelling(option.value, false));
}
Statement SQLServerParser::sessionStatement() {
  expect("SET");
  const bool statistics = eat("STATISTICS");
  auto setting = std::make_shared<SqlServerSet>();
  do {
    if (setting->options.size() >= context_.options.limits.columnsPerQuery)
      fail("SET option count exceeds the list limit", DiagnosticCode::ResourceLimit);
    const auto *spelling = current().kind == TokenKind::Word
        ? sqlServerSetSpelling(current().value, statistics) : nullptr;
    if (!spelling)
      fail(statistics ? "expected IO, PROFILE, TIME or XML for SET STATISTICS"
                      : "expected a SQL Server SET option");
    take();
    setting->options.push_back(spelling->option);
  } while (eat(","));
  setting->enabled = eat("ON");
  if (!setting->enabled) expect("OFF");
  Statement statement;
  statement.kind = StatementKind::SqlServerSet;
  statement.sqlServerSet = std::move(setting);
  return statement;
}
ExprId Parser::sqlServerStringAgg(QualifiedName name, std::size_t begin) {
  const auto feature = [&](SqlFeature required) {
    return featureStatus(context_.dialect, context_.options, required) == FeatureStatus::Available;
  };
  if (!feature(SqlFeature::SqlServerStringAgg))
    fail("STRING_AGG requires SQL Server 2017 or later", DiagnosticCode::UnsupportedVersion);
  if (at("DISTINCT") || at("ALL"))
    fail("SQL Server STRING_AGG has no DISTINCT or ALL argument quantifier");
  const auto value = expression();
  requireScalar(value);
  expect(",");
  const auto separator = expression();
  requireScalar(separator);
  expect(")");
  std::vector<ExprId> operands{value, separator};
  std::shared_ptr<AggregateInputOrder> order;
  if (eat("WITHIN")) {
    if (!feature(SqlFeature::SqlServerStringAggOrder))
      fail("STRING_AGG WITHIN GROUP requires database compatibility level 110 or later",
           DiagnosticCode::UnsupportedVersion);
    expect("GROUP");
    expect("(");
    expect("ORDER");
    expect("BY");
    order = std::make_shared<AggregateInputOrder>();
    order->placement = AggregateOrderPlacement::WithinGroup;
    order->arguments = 2;
    do {
      if (order->ordering.size() >= context_.options.limits.columnsPerQuery)
        fail("STRING_AGG sort key limit exceeded", DiagnosticCode::ResourceLimit);
      auto key = orderItem();
      const auto &sort = context_.ast.expression(key.expression);
      if (sort.kind == ExprKind::Number || sort.kind == ExprKind::String || sort.kind == ExprKind::Null) {
        context_.report(DiagnosticCode::InvalidQueryShape, sort.range,
                        "STRING_AGG WITHIN GROUP requires a nonconstant ORDER BY expression");
        throw ParseFailure{};
      }
      operands.push_back(key.expression);
      order->ordering.push_back({key.descending, {}, key.explicitAscending});
    } while (eat(","));
    expect(")");
  }
  if (at("OVER") || at("FILTER")) fail("SQL Server STRING_AGG does not accept OVER or FILTER");
  Expr call{ExprKind::Call, {begin, previous().range.end}, {}, std::move(name), std::move(operands)};
  call.aggregateInputOrder = std::move(order);
  return node(std::move(call));
}
std::vector<SqlServerDynamicParameter> Parser::sqlServerDynamicParameterDeclarations() {
  std::vector<SqlServerDynamicParameter> output;
  std::set<std::string> names;
  if (current().kind == TokenKind::End) return output;
  do {
    if (output.size() >= context_.options.limits.columnsPerQuery)
      fail("dynamic SQL parameter count exceeds the column limit", DiagnosticCode::ResourceLimit);
    if (current().kind != TokenKind::Parameter || current().value.size() < 2 ||
        current().value.front() != '@')
      fail("sp_executesql parameter declaration requires a local name");
    SqlServerDynamicParameter parameter;
    auto name = take();
    parameter.origin = name.range;
    parameter.name = std::move(name.value);
    const auto key = context_.names.sqlServerScalarCaseSensitive == false ? asciiUpper(parameter.name) : parameter.name;
    if (!names.insert(key).second)
      fail("sp_executesql parameter is declared more than once", DiagnosticCode::RoutineArgumentName);
    const auto syntax = typeSpec();
    auto specification = lowerTypeSpec(context_, syntax);
    auto type = resolveDeclaredType(specification, Dialect::SQLServer, TypeUse::Signature);
    if (!type.error.empty()) fail(std::move(type.error), DiagnosticCode::InvalidQueryShape);
    parameter.type = std::make_shared<const SqlType>(std::move(type.type));
    parameter.typeName = context_.source.slice(syntax.origin);
    parameter.typeParts = std::move(specification.name);
    parameter.hasDefault = eat("=");
    if (parameter.hasDefault) {
      const bool negative = eat("-");
      const auto kind = current().kind;
      if (kind != TokenKind::Number && (negative ||
          (kind != TokenKind::String && kind != TokenKind::Word &&
           kind != TokenKind::Identifier && kind != TokenKind::BinaryLiteral)))
        fail("sp_executesql parameter defaults require a literal value");
      take();
    }
    parameter.output = eat("OUTPUT") || eat("OUT");
    if (!parameter.output) parameter.readOnly = eat("READONLY");
    if (parameter.readOnly && (parameter.type->family != TypeFamily::Unknown || parameter.hasDefault ||
                               parameter.typeParts.size() > 2 || !specification.arguments.empty() ||
                               !specification.modifiers.empty())) {
      context_.report(DiagnosticCode::InvalidQueryShape, previous().range, parameter.hasDefault
          ? "a table-valued parameter cannot declare a literal default"
          : "READONLY requires a table-valued parameter");
      throw ParseFailure{};
    }
    output.push_back(std::move(parameter));
  } while (eat(","));
  if (current().kind != TokenKind::End)
    fail("trailing tokens in sp_executesql parameter declarations");
  return output;
}
std::vector<SqlServerResultDefinition> Parser::sqlServerResultDefinitions() {
  expect("(");
  std::vector<SqlServerResultDefinition> definitions;
  const auto report = [&](SourceRange where, const std::string &message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, where, message});
  };
  do {
    if (definitions.size() >= context_.options.limits.statements)
      fail("EXECUTE result set count exceeds the statement limit", DiagnosticCode::ResourceLimit);
    syntaxNode();
    SqlServerResultDefinition definition;
    definition.origin.begin = current().range.begin;
    if (completionNameAhead())
      nameCompletionProbe_->sqlServerExecKeywords = {"(", "AS OBJECT", "AS TYPE", "AS FOR XML"};
    if (eat("(")) {
      std::vector<SqlServerResultColumn> columns;
      do {
        if (columns.size() >= context_.options.limits.columnsPerQuery)
          fail("EXECUTE result column count exceeds the column limit", DiagnosticCode::ResourceLimit);
        syntaxNode();
        SqlServerResultColumn column;
        const auto name = namePart();
        column.origin.begin = name.range.begin;
        column.name = context_.ast.identifier(name.identifier);
        if (completionNameAhead()) nameCompletionProbe_->sqlServerExecResultType = true;
        column.type = lowerTypeSpec(context_, typeSpec());
        const auto resolved = resolveDeclaredType(column.type, Dialect::SQLServer);
        if (!resolved.error.empty()) report(column.type.origin, resolved.error);
        if (completionNameAhead())
          nameCompletionProbe_->sqlServerExecKeywords = {"COLLATE", "NULL", "NOT NULL"};
        if (eat("COLLATE")) {
          const auto collation = collationName().front();
          column.collation = context_.ast.identifier(collation.identifier);
          const auto category = valueCategory(resolved.type);
          if (resolved.error.empty() && category != ValueType::String && category != ValueType::Unknown)
            report(collation.range, "COLLATE requires a character result column type");
          if (completionNameAhead()) nameCompletionProbe_->sqlServerExecKeywords = {"NULL", "NOT NULL"};
        }
        if (eat("NOT")) {
          if (completionNameAhead()) nameCompletionProbe_->sqlServerExecKeywords = {"NULL"};
          expect("NULL");
          column.nullable = false;
        } else if (eat("NULL")) {
          column.nullable = true;
        }
        column.origin.end = previous().range.end;
        columns.push_back(std::move(column));
      } while (eat(","));
      expect(")");
      definition.shape = std::move(columns);
    } else {
      expect("AS");
      if (completionNameAhead()) nameCompletionProbe_->sqlServerExecKeywords = {"OBJECT", "TYPE", "FOR XML"};
      if (eat("FOR")) {
        if (completionNameAhead()) nameCompletionProbe_->sqlServerExecKeywords = {"XML"};
        expect("XML");
        definition.shape = SqlServerResultXml{};
      } else {
        SqlServerResultReference reference;
        const bool tableType = eat("TYPE");
        if (tableType) reference.kind = SqlServerResultReference::Kind::TableType;
        else expect("OBJECT");
        noteReferencedName(tableType ? NameCompletionKind::TypeObject : NameCompletionKind::Relation);
        reference.origin.begin = current().range.begin;
        reference.name.push_back(context_.ast.identifier(namePart().identifier));
        while (eat(".")) {
          if (!tableType && reference.name.size() == 1 && at(".")) {
            take();
            reference.name.emplace_back();
          }
          if (reference.name.size() >= (tableType ? 2u : 4u))
            fail(tableType ? "AS TYPE accepts at most one schema qualifier"
                           : "too many qualifiers for an AS OBJECT reference");
          reference.name.push_back(context_.ast.identifier(namePart(true).identifier));
        }
        reference.origin.end = previous().range.end;
        if (!tableType && (reference.name.size() > 3 ||
                           (!reference.name.back().empty() && reference.name.back().front() == '#')))
          report(reference.origin, "AS OBJECT requires a persistent object on the local SQL Server");
        definition.shape = std::move(reference);
      }
    }
    definition.origin.end = previous().range.end;
    definitions.push_back(std::move(definition));
  } while (eat(","));
  expect(")");
  return definitions;
}
void Parser::sqlServerDynamicCallHeader(Statement &statement) {
  auto &system = *statement.sqlServerExecute->spExecuteSql;
  const auto &module = statement.routine;
  // The two system arguments are consumed in source order. Named binding
  // applies to the parameters of the inner batch, starting at slot three.
  const auto argument = [&](std::size_t index) -> ExprId {
    if (index >= statement.arguments.size()) return 0;
    auto id = statement.arguments[index];
    const auto &value = context_.ast.expression(id);
    if (value.kind == ExprKind::NamedArgument) id = value.operands.front();
    const auto &input = context_.ast.expression(id);
    return input.kind == ExprKind::OutputArgument ? input.operands.front() : id;
  };
  system.statement = argument(0);
  system.declarations = argument(1);
  system.parametersKnown = !system.declarations;
  if (system.declarations) {
    const auto &declarations = context_.ast.expression(system.declarations);
    if (declarations.kind == ExprKind::String) {
      Compilation formal(Dialect::SQLServer, declarations.value, context_.options,
                         "<sp_executesql parameter declarations>");
      formal.names.sqlServerScalarCaseSensitive = context_.names.sqlServerScalarCaseSensitive;
      const auto map = SqlLiteralMap::create(Dialect::SQLServer, context_.options,
          context_.source.text(), declarations.range, declarations.value.size(), [&] { checkStop(context_); });
      const auto sourceRange = [&](SourceRange range) {
        return map ? map->sourceRange(range).value_or(declarations.range) : declarations.range;
      };
      lex(formal);
      if (formal.diagnostics.empty()) {
        try {
          system.parameters = createParser(formal)->sqlServerDynamicParameterDeclarations();
          for (auto &parameter : system.parameters) parameter.origin = sourceRange(parameter.origin);
          system.parametersKnown = true;
        } catch (const ParseFailure &) {
          // The diagnostic below maps the inner declaration offset to the call.
        }
      }
      if (!formal.diagnostics.empty() &&
          analysisDiagnostics_.size() < context_.options.limits.diagnostics) {
        const auto &issue = formal.diagnostics.front();
        analysisDiagnostics_.push_back({issue.code, sourceRange(issue.range), issue.message});
      }
    }
  }
  if (nameCompletionProbe_ && system.statement) {
    const auto &command = context_.ast.expression(system.statement);
    if (command.kind == ExprKind::String && nameCompletionProbe_->offset == command.range.begin) {
      nameCompletionProbe_->sqlServerDynamicLiteral = true;
      if (module.size() == 3)
        nameCompletionProbe_->sqlServerDynamicDatabase = context_.ast.identifier(module.front().identifier);
      if (system.parametersKnown) nameCompletionProbe_->sqlServerDynamicParameters = system.parameters;
    }
  }
}
Statement Parser::sqlServerExecuteStatement() {
  take(); // EXEC or EXECUTE.
  Statement statement;
  statement.kind = StatementKind::Call;
  auto &execute = statement.sqlServerExecute.emplace();
  const auto local = [](const Token &token) {
    return token.kind == TokenKind::Parameter && token.value.size() > 1 && token.value.front() == '@';
  };
  if (local(current()) && at("=", 1)) {
    execute.returnStatus = primary();
    expect("=");
  }
  if (eat("(")) {
    if (execute.returnStatus) fail("dynamic EXECUTE cannot assign a module return status");
    auto &dynamic = execute.dynamic.emplace();
    do {
      if (dynamic.command.size() >= context_.options.limits.columnsPerQuery)
        fail("dynamic EXECUTE command fragment limit exceeded", DiagnosticCode::ResourceLimit);
      if (!local(current()) && current().kind != TokenKind::String)
        fail("dynamic EXECUTE requires a character string literal or local variable");
      dynamic.command.push_back(primary());
    } while (eat("+"));
  } else if (local(current())) {
    execute.moduleVariable = primary();
  } else {
    noteReferencedName(NameCompletionKind::Procedure);
    statement.routine.push_back(namePart());
    while (eat(".")) {
      if (statement.routine.size() >= 4)
        fail("SQL Server module names have at most four components");
      if (at("."))
        statement.routine.push_back({context_.ast.intern(""), false, current().range});
      else
        statement.routine.push_back(namePart(true));
    }
    for (std::size_t i = 0; i < statement.routine.size(); ++i) {
      const auto &part = statement.routine[i];
      if (context_.ast.identifier(part.identifier).empty() &&
          (i + 2 != statement.routine.size() || statement.routine.size() < 3))
        fail("only a middle schema name can be omitted in EXECUTE");
    }
  }

  const auto &module = statement.routine;
  const auto modulePart = [&](std::size_t index) {
    return asciiUpper(context_.ast.identifier(module.at(index).identifier));
  };
  const bool masterAlias = module.size() == 3 && modulePart(0) == "MASTER" &&
      (modulePart(1).empty() || modulePart(1) == "DBO");
  if (!module.empty() && module.size() <= 3 && modulePart(module.size() - 1) == "SP_EXECUTESQL" &&
      (module.size() == 1 || modulePart(module.size() - 2) == "SYS" || masterAlias))
    execute.spExecuteSql.emplace();

  const bool arguments = execute.dynamic ? eat(",")
      : !at(";") && !at("WITH") && current().kind != TokenKind::End;
  if (arguments) {
    std::unordered_set<std::string> named;
    do {
      if (statement.arguments.size() >= context_.options.limits.columnsPerQuery)
        fail("EXECUTE argument limit exceeded", DiagnosticCode::ResourceLimit);
      syntaxNode();
      const auto argBegin = current().range.begin;
      std::optional<NamePart> parameter;
      const bool association = local(current()) && at("=", 1);
      const auto noteArgument = [&](std::optional<std::string> valueParameter = {}) {
        if (!completionNameAhead() || statement.routine.empty()) return;
        CallArgumentSite site{{}, statement.arguments.size(), named, true, association};
        site.sqlServerValueParameter = std::move(valueParameter);
        for (const auto &part : statement.routine)
          site.routine.push_back(context_.ast.identifier(part.identifier));
        if (execute.spExecuteSql && execute.spExecuteSql->parametersKnown && site.index >= 2) {
          site.sqlServerDynamicFormals = execute.spExecuteSql->parameters;
          site.precedingNames.clear();
          for (std::size_t i = 2; i < statement.arguments.size(); ++i) {
            const auto &supplied = context_.ast.expression(statement.arguments[i]);
            if (supplied.kind == ExprKind::NamedArgument)
              site.precedingNames.emplace(context_.ast.identifier(supplied.name.front().identifier));
          }
        }
        nameCompletionProbe_->callArgument = std::move(site);
      };
      noteArgument();
      if (association) {
        const auto token = take();
        const auto name = token.value.substr(1);
        parameter = NamePart{context_.ast.intern(name), false, token.range};
        expect("=");
        noteArgument(name);
        named.insert(name);
      } else if (!named.empty()) {
        fail("a positional argument cannot follow a named argument");
      }
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
        nameCompletionProbe_->sqlServerExecValue = true;

      ExprId value;
      const bool variable = local(current());
      if (eat("DEFAULT")) {
        value = node({ExprKind::Default, previous().range, {}, {}, {}});
      } else if (eat("-")) {
        const auto sign = previous().range.begin;
        if (current().kind != TokenKind::Number) fail("expected numeric literal after minus");
        auto number = take();
        value = node({ExprKind::Number, {sign, number.range.end}, "-" + number.value, {}, {}});
      } else if (variable || current().kind == TokenKind::Variable || current().kind == TokenKind::String ||
                 current().kind == TokenKind::Number || current().kind == TokenKind::BinaryLiteral || at("NULL")) {
        value = primary();
      } else if (current().kind == TokenKind::Symbol && !current().value.empty() && current().value.front() == '$') {
        fail("SQL Server currency literals require a dedicated type model", DiagnosticCode::UnsupportedSyntax);
      } else {
        fail("EXECUTE arguments require a literal, variable or DEFAULT");
      }
      if (eat("OUT") || eat("OUTPUT")) {
        if (!variable) fail("EXECUTE OUTPUT requires a local variable");
        const auto begin = context_.ast.expression(value).range.begin;
        value = node({ExprKind::OutputArgument, {begin, previous().range.end}, {}, {}, {value}});
      }
      if (parameter)
        value = node({ExprKind::NamedArgument, {argBegin, previous().range.end}, "=", {*parameter}, {value}});
      statement.arguments.push_back(value);
      if (execute.spExecuteSql && statement.arguments.size() == 2) sqlServerDynamicCallHeader(statement);
    } while (eat(","));
  }
  const auto noteLocalCommand = [&] {
    if (!nameCompletionProbe_ || !execute.dynamic || execute.dynamic->linkedServer ||
        execute.dynamic->principalKind != SqlServerExecutionPrincipal::None ||
        execute.dynamic->command.size() != 1 || !statement.arguments.empty()) return;
    const auto &command = context_.ast.expression(execute.dynamic->command.front());
    nameCompletionProbe_->sqlServerDynamicLiteral =
        command.kind == ExprKind::String && nameCompletionProbe_->offset == command.range.begin;
  };
  if (execute.dynamic) {
    auto &dynamic = *execute.dynamic;
    if (current().kind == TokenKind::End) noteLocalCommand();
    expect(")");
    if (eat("AS")) {
      if (eat("USER")) dynamic.principalKind = SqlServerExecutionPrincipal::User;
      else {
        expect("LOGIN");
        dynamic.principalKind = SqlServerExecutionPrincipal::Login;
      }
      expect("=");
      if (current().kind != TokenKind::String)
        fail("EXECUTE AS requires a principal string literal");
      dynamic.principal = primary();
    }
    if (eat("AT")) {
      const auto server = namePart();
      dynamic.linkedServer = context_.ast.identifier(server.identifier);
    }
  }
  if (eat("WITH")) {
    do {
      if (completionNameAhead()) {
        if (!execute.recompile) nameCompletionProbe_->sqlServerExecKeywords.push_back("RECOMPILE");
        if (context_.options.sqlServerAtLeast(11) && execute.resultSets == SqlServerResultSets::Default)
          nameCompletionProbe_->sqlServerExecKeywords.push_back("RESULT SETS");
      }
      if (eat("RECOMPILE")) {
        if (execute.recompile) fail("duplicate EXECUTE RECOMPILE option");
        execute.recompile = true;
      } else {
        if (!context_.options.sqlServerAtLeast(11))
          fail("EXECUTE RESULT SETS requires SQL Server 2012 or later", DiagnosticCode::UnsupportedVersion);
        const auto resultBegin = current().range.begin;
        expect("RESULT");
        if (completionNameAhead()) nameCompletionProbe_->sqlServerExecKeywords = {"SETS"};
        expect("SETS");
        if (completionNameAhead()) nameCompletionProbe_->sqlServerExecKeywords = {"NONE", "UNDEFINED", "("};
        if (execute.resultSets != SqlServerResultSets::Default)
          fail("duplicate EXECUTE RESULT SETS option");
        if (eat("NONE")) execute.resultSets = SqlServerResultSets::None;
        else if (eat("UNDEFINED")) execute.resultSets = SqlServerResultSets::Undefined;
        else {
          execute.resultSets = SqlServerResultSets::Defined;
          execute.resultDefinitions =
              std::make_shared<const std::vector<SqlServerResultDefinition>>(sqlServerResultDefinitions());
        }
        execute.resultSetsOrigin = {resultBegin, previous().range.end};
      }
    } while (eat(","));
  }
  if (at(";") || current().kind == TokenKind::End) {
    noteLocalCommand();
    if (execute.spExecuteSql && statement.arguments.size() < 2) sqlServerDynamicCallHeader(statement);
  }
  return statement;
}
std::string_view sqlServerOutputName(SqlServerOutputMode mode) {
  switch (mode) {
  case SqlServerOutputMode::Browse: return "BROWSE";
  case SqlServerOutputMode::JsonAuto: return "JSON AUTO";
  case SqlServerOutputMode::JsonPath: return "JSON PATH";
  case SqlServerOutputMode::XmlRaw: return "XML RAW";
  case SqlServerOutputMode::XmlAuto: return "XML AUTO";
  case SqlServerOutputMode::XmlExplicit: return "XML EXPLICIT";
  case SqlServerOutputMode::XmlPath: return "XML PATH";
  }
  return {};
}
SqlType sqlServerSerializedType(const SqlServerOutput &output) {
  SqlType type;
  if (output.typedXml)
    type.opaqueName = {"xml"};
  else {
    type.family = TypeFamily::VarCharacter;
    type.nationalCharacter = true;
    type.lengthUnit = LengthUnit::Utf16CodeUnits;
    type.flavor = "max";
  }
  return type;
}
std::string_view sqlServerRowFunctionName(SqlServerRowFunction kind) {
  switch (kind) {
  case SqlServerRowFunction::OpenJson: return "OPENJSON";
  case SqlServerRowFunction::StringSplit: return "STRING_SPLIT";
  case SqlServerRowFunction::GenerateSeries: return "GENERATE_SERIES";
  case SqlServerRowFunction::ContainsTable: return "CONTAINSTABLE";
  case SqlServerRowFunction::FreeTextTable: return "FREETEXTTABLE";
  case SqlServerRowFunction::XmlNodes: return "nodes";
  case SqlServerRowFunction::UserDefined: return {};
  }
  return {};
}
bool Parser::sqlServerTableFunctionAhead() const {
  if (context_.dialect != Dialect::SQLServer) return false;
  if (current().kind == TokenKind::Parameter && at(".", 1) &&
      (at("(", 3) || (nameCompletionProbe_ && cursor_ + 2 < tokens_.size() &&
       tokens_[cursor_ + 2].range.begin == nameCompletionProbe_->offset))) return true;
  if ((at("CONTAINSTABLE") || at("FREETEXTTABLE")) && at("(", 1)) return true;
  if (!nameToken()) return false;
  auto end = std::size_t{1};
  while (at(".", end) && end < 9) end += 2;
  const bool legacyLock = sqlServerLegacyHintAhead(end) && at(")", end + 2);
  const bool methodProbe = end > 1 && nameCompletionProbe_ && cursor_ + end - 1 < tokens_.size() &&
      previous().kind == TokenKind::Word && asciiUpper(previous().value) == "APPLY" &&
      tokens_[cursor_ + end - 1].range.begin == nameCompletionProbe_->offset;
  return (at("(", end) && !legacyLock) || methodProbe;
}
TableSource Parser::sqlServerTableFunctionSource() {
  const auto start = current().range.begin;
  TableSource source;
  auto function = std::make_shared<SqlServerTableFunctionSyntax>();
  bool recoveringXmlMethod = false;
  if (current().kind == TokenKind::Parameter) {
    const auto variable = take();
    const auto spelling = context_.source.slice(variable.range);
    if (spelling.empty() || spelling.front() != '@')
      fail("an XML table method requires a SQL Server variable");
    expect(".");
    auto method = namePart(true);
    if (nameCompletionProbe_ && method.range.begin == nameCompletionProbe_->offset) {
      nameCompletionProbe_->sqlServerXmlRowMethod = true;
      nameCompletionProbe_->sqlServerMethodReceiver = variable.range;
      method.identifier = context_.ast.intern("nodes");
      recoveringXmlMethod = !at("(");
    } else if (context_.ast.identifier(method.identifier) != "nodes") {
      fail("expected case-sensitive XML table method nodes");
    }
    source.name = {method};
    function->kind = SqlServerRowFunction::XmlNodes;
    function->xmlReceiver = node({ExprKind::Parameter, variable.range, variable.value, {}, {}});
  } else if (at("CONTAINSTABLE") || at("FREETEXTTABLE")) {
    const auto token = take();
    source.name = {{context_.ast.intern(token.value), false, token.range}};
    function->kind = asciiUpper(token.value) == "CONTAINSTABLE" ? SqlServerRowFunction::ContainsTable
                                                                : SqlServerRowFunction::FreeTextTable;
  } else {
    const bool apply = previous().kind == TokenKind::Word && asciiUpper(previous().value) == "APPLY";
    source.name = referencedName(NameCompletionKind::RowFunction);
    if (source.name.size() > 3)
      fail("remote table-valued functions are unavailable in SQL Server", DiagnosticCode::UnsupportedSyntax);
    if (apply && nameCompletionProbe_ && source.name.size() > 1 &&
        source.name.back().range.begin == nameCompletionProbe_->offset) {
      nameCompletionProbe_->sqlServerXmlRowMethod = true;
      nameCompletionProbe_->sqlServerMethodReceiver =
          SourceRange{start, source.name[source.name.size() - 2].range.end};
      source.name.back().identifier = context_.ast.intern("nodes");
      recoveringXmlMethod = !at("(");
    }
  }
  if (source.name.size() == 1 && !source.name.front().quoted) {
    const auto spelling = asciiUpper(std::string(context_.ast.identifier(source.name.front().identifier)));
    for (const auto kind : {SqlServerRowFunction::OpenJson, SqlServerRowFunction::StringSplit, SqlServerRowFunction::GenerateSeries})
      if (spelling == sqlServerRowFunctionName(kind)) function->kind = kind;
  }
  if (function->kind == SqlServerRowFunction::GenerateSeries &&
      featureStatus(context_.dialect, context_.options, SqlFeature::SqlServerGenerateSeries) != FeatureStatus::Available) {
    context_.report(DiagnosticCode::UnsupportedVersion, source.name.front().range,
                    "GENERATE_SERIES requires SQL Server 2022 and database compatibility level 160");
    throw ParseFailure{};
  }
  if (!recoveringXmlMethod) expect("(");
  if (recoveringXmlMethod) {
    // The completion copy has a synthetic XQuery literal in place of an
    // unwritten argument list. The original document remains untouched.
    const auto end = previous().range.end;
    function->arguments.push_back(node({ExprKind::String, {end, end}, "/", {}, {}}));
  } else if (sqlServerRankedFullText(function->kind)) {
    sqlServerFullTextTableArguments(*function);
    expect(")");
  } else if (!eat(")")) {
    do {
      syntaxNode();
      if (at("DISTINCT") || at("ALL"))
        fail("table-valued function arguments cannot use aggregate set quantifiers");
      ExprId argument;
      if (function->kind == SqlServerRowFunction::UserDefined && eat("DEFAULT"))
        argument = node({ExprKind::Default, previous().range, {}, {}, {}});
      else {
        argument = expression();
        requireScalar(argument);
      }
      function->arguments.push_back(argument);
    } while (eat(","));
    expect(")");
  }
  if (function->kind == SqlServerRowFunction::OpenJson && eat("WITH")) {
    expect("(");
    do {
      syntaxNode();
      if (function->columns.size() >= context_.options.limits.columnsPerQuery)
        fail("OPENJSON output column limit exceeded", DiagnosticCode::ResourceLimit);
      SqlServerTableFunctionSyntax::Column column;
      column.origin.begin = current().range.begin;
      column.name = namePart();
      column.type = typeSpec();
      if (current().kind == TokenKind::String) column.path = primary();
      if (eat("AS")) {
        expect("JSON");
        column.asJson = true;
      }
      column.origin.end = previous().range.end;
      function->columns.push_back(std::move(column));
    } while (eat(","));
    expect(")");
  }
  source.alias = alias(true);
  if (source.alias && at("(")) {
    if (function->kind != SqlServerRowFunction::UserDefined && function->kind != SqlServerRowFunction::XmlNodes)
      fail("built-in SQL Server table functions do not accept output column alias lists");
    take();
    do {
      syntaxNode();
      if (source.columnAliases.size() >= context_.options.limits.columnsPerQuery)
        fail("table function output alias limit exceeded", DiagnosticCode::ResourceLimit);
      source.columnAliases.push_back(namePart());
    } while (eat(","));
    expect(")");
  }
  source.sqlServerFunction = std::move(function);
  pivotClause(source);
  unpivotClause(source);
  source.range = {start, previous().range.end};
  return source;
}
bool SQLServerParser::nameToken() const {
  if (current().kind==TokenKind::Word && sqlServerReservedWord(asciiUpper(current().value))) return false;
  return Parser::nameToken();
}
bool SQLServerParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.empty() || asciiUpper(context_.ast.identifier(type.name.back().identifier)) != "XML" ||
      (type.name.size() > 1 && (type.name.size() != 2 ||
          asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "SYS"))) return false;
  expect("(");
  auto syntax = std::make_shared<BasicSqlServerXmlType<QualifiedName>>();
  if (completionNameAhead() && !at("DOCUMENT") && !at("CONTENT"))
    nameCompletionProbe_->keywords = {"CONTENT", "DOCUMENT"};
  if (eat("DOCUMENT")) syntax->mode = SqlServerXmlMode::Document;
  else if (eat("CONTENT")) syntax->mode = SqlServerXmlMode::Content;
  syntax->collection = qualifiedName();
  if (syntax->collection.size() > 2)
    fail("an XML schema collection accepts at most one schema qualifier");
  expect(")");
  type.sqlServerXml = std::move(syntax);
  return true;
}
ExprId SQLServerParser::postfix(ExprId base) {
  const auto &initial = context_.ast.expression(base);
  if (nameCompletionProbe_ && (initial.kind == ExprKind::Name || initial.kind == ExprKind::Call) &&
      initial.name.size() > 1 && initial.name.back().range.begin == nameCompletionProbe_->offset) {
    auto candidate = initial;
    const auto &column = candidate.name[candidate.name.size() - 2];
    nameCompletionProbe_->sqlServerMethodReceiver = SourceRange{initial.range.begin, column.range.end};
    candidate.kind = ExprKind::Call;
    candidate.name.back().identifier = context_.ast.intern("GetLevel");
    return node(std::move(candidate));
  }
  for (;;) {
    const auto &input = context_.ast.expression(base);
    const auto begin = input.range.begin;
    const auto receiverRange = input.range;
    const bool methodProbe = nameCompletionProbe_ && cursor_ + 1 < tokens_.size() &&
        tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset;
    bool scoped = false;
    std::optional<SqlServerMethodOwner> typeOwner;
    QualifiedName name;
    if (at("::") && input.kind == ExprKind::Name) {
      std::vector<std::string> owner;
      for (const auto &part : input.name) owner.push_back(context_.ast.identifier(part.identifier));
      typeOwner = sqlServerMethodOwner(owner);
      if (!typeOwner || std::none_of(sqlServerTypeMethods.begin(), sqlServerTypeMethods.end(),
              [&](const auto &method) { return method.owner == *typeOwner && method.staticMethod; })) return base;
      name = input.name;
      scoped = true;
    } else if (!(at(".") && (at("(", 2) || methodProbe) &&
                 (input.kind == ExprKind::Parameter || input.kind == ExprKind::SqlServerTypeMethod ||
                  (previous().kind == TokenKind::Symbol && previous().value == ")" &&
                   previous().range.end >= input.range.end)))) {
      return base;
    }
    take();
    std::vector<ExprId> arguments;
    if (!scoped) arguments.push_back(base);
    if (methodProbe) {
      if (scoped) nameCompletionProbe_->sqlServerStaticMethod = typeOwner;
      else nameCompletionProbe_->sqlServerMethodReceiver = receiverRange;
      if (!at("(", 1)) {
        const auto marker = take();
        name.push_back({context_.ast.intern(scoped ? "GetRoot" : "GetLevel"), false, marker.range});
        return node({ExprKind::SqlServerTypeMethod, {begin, marker.range.end}, scoped ? "::" : ".",
                     std::move(name), std::move(arguments)});
      }
    }
    name.push_back(namePart(true));
    expect("(");
    if (!eat(")")) {
      do {
        if (arguments.size() >= context_.options.limits.columnsPerQuery)
          fail("type method argument limit exceeded", DiagnosticCode::ResourceLimit);
        arguments.push_back(expression());
      } while (eat(","));
      expect(")");
    }
    base = node({ExprKind::SqlServerTypeMethod, {begin, previous().range.end}, scoped ? "::" : ".",
                 std::move(name), std::move(arguments)});
  }
}
bool SQLServerParser::functionNameToken() const {
  if (current().kind==TokenKind::Word && (at("COALESCE") || at("NULLIF") || at("LEFT") ||
      at("RIGHT") || at("CONTAINS") || at("FREETEXT") || at("CONVERT") || at("TRY_CONVERT"))) return true;
  return Parser::functionNameToken();
}
bool SQLServerParser::contextualIdentifier(std::string_view word) const {
  // RETURNING is an unreserved JSON clause identifier in T-SQL, unlike the
  // PostgreSQL/Oracle DML keyword in the common lexer vocabulary.
  const auto spelling=asciiUpper(std::string(word));
  // TRUE/FALSE are ordinary identifiers in this T-SQL profile, not SQL scalar
  // boolean literals. This also admits them as projection alias names.
  return spelling=="RETURNING" || spelling=="TRUE" || spelling=="FALSE" ||
         spelling=="VALUE" || spelling=="TYPE";
}
Parser::DdlGrammar SQLServerParser::ddlGrammar() const {
  DdlGrammar g;
  g.sqlserver = true;
  return g;
}
Parser::DmlGrammar SQLServerParser::dmlGrammar() const {
  DmlGrammar g;
  g.updateFrom = true;
  g.output = true;
  g.qualifiedAssignment = true;
  g.naturalUsing = false;
  return g;
}
void SQLServerParser::selectPrefix(SelectStatement &s) {
  if (!eat("TOP"))
    return;
  bool parenthesized = eat("(");
  if (!parenthesized && current().kind != TokenKind::Number)
    fail("nonconstant TOP requires parentheses");
  // A bare TOP consumes one constant. In TOP 1 +1, +1 is the projection,
  // whereas TOP (1+1) owns the complete parenthesized count expression.
  s.limit.count = parenthesized ? topExpression() : primary();
  if (parenthesized)
    expect(")");
  if (at("PERCENT")) {
    validateTopPercent();
    take();
    s.limit.unit = RowLimitUnit::Percent;
  }
  if (eat("WITH")) {
    expect("TIES");
    s.limit.withTies = true;
  }
  s.limit.syntax = LimitSyntax::Top;
}
void SQLServerParser::validateTopPercent() const {
  fail("TOP PERCENT requires percentage-based row limiting", DiagnosticCode::UnsupportedSyntax);
}
ExprId SQLServerParser::limitValue() {
  if (at("ROW") || at("ROWS") || at("ONLY") || at("OFFSET") || at("FETCH") || at(")"))
    fail("expected a SQL Server row-count/offset expression");
  const auto root=expression(51);
  std::vector<ExprId> work{root};
  while (!work.empty()) {
    checkStop(context_);
    const auto &value=context_.ast.expression(work.back());
    work.pop_back();
    const bool scalar=value.kind==ExprKind::Number || value.kind==ExprKind::Parameter;
    const bool sign=value.kind==ExprKind::Unary && (value.value=="+" || value.value=="-");
    const bool arithmetic=value.kind==ExprKind::Binary &&
        (value.value=="+" || value.value=="-" || value.value=="*" || value.value=="/" || value.value=="%");
    if (!scalar && !sign && !arithmetic)
      fail("SQL Server pagination currently covers numeric literals/arithmetic and parameters; other expression scope requires further validation",
           DiagnosticCode::UnsupportedSyntax);
    work.insert(work.end(),value.operands.begin(),value.operands.end());
  }
  return root;
}
void SQLServerParser::pagination(SelectStatement &s) {
  if (s.limit.syntax == LimitSyntax::Top && (at("OFFSET") || at("FETCH")))
    // ScriptDOM recognizes both clauses; SQL Server rejects their combination
    // during analysis (10741). The single-bound owning model cannot retain both.
    fail("combined TOP and OFFSET/FETCH requires separate bounds and is rejected by SQL Server analysis",
         DiagnosticCode::UnsupportedSyntax);
  offsetFetch(s, true);
  if (s.limit.syntax==LimitSyntax::Fetch) {
    std::vector<ExprId> work;
    if (s.limit.count) work.push_back(s.limit.count);
    if (s.limit.offset) work.push_back(s.limit.offset);
    while (!work.empty()) {
      checkStop(context_);
      const auto &value=context_.ast.expression(work.back());
      work.pop_back();
      if (value.kind==ExprKind::Number && value.value.find_first_not_of("0123456789")!=std::string::npos)
        fail("SQL Server OFFSET/FETCH decimal and floating-point coercion requires further validation",DiagnosticCode::UnsupportedSyntax);
      work.insert(work.end(),value.operands.begin(),value.operands.end());
    }
  }
}
void SQLServerParser::queryTail(SelectStatement &s) {
  Parser::queryTail(s);
  if (!at("FOR") || (!at("JSON", 1) && !at("XML", 1) && !at("BROWSE", 1))) return;
  if (s.sqlServerOutput) fail("a query can contain only one FOR output clause");
  using Mode = SqlServerOutputMode;
  auto &output = s.sqlServerOutput.emplace();
  output.origin.begin = take().range.begin;
  const auto optionalName = [&]() -> ExprId {
    if (!eat("(")) return 0;
    if (current().kind != TokenKind::String) fail("expected a string literal for the FOR output name");
    const auto id = primary();
    expect(")");
    return id;
  };
  if (eat("BROWSE")) {
    output.mode = Mode::Browse;
  } else if (eat("JSON")) {
    if (eat("AUTO")) output.mode = Mode::JsonAuto;
    else { expect("PATH"); output.mode = Mode::JsonPath; }
    while (eat(",")) {
      if (eat("ROOT")) {
        if (output.root || output.withoutArrayWrapper)
          fail("FOR JSON ROOT cannot repeat or be combined with WITHOUT_ARRAY_WRAPPER");
        output.root = true;
        output.rootName = optionalName();
      } else if (eat("WITHOUT_ARRAY_WRAPPER")) {
        if (output.withoutArrayWrapper || output.root)
          fail("FOR JSON WITHOUT_ARRAY_WRAPPER cannot repeat or be combined with ROOT");
        output.withoutArrayWrapper = true;
      } else if (eat("INCLUDE_NULL_VALUES")) {
        if (output.includeNullValues) fail("FOR JSON INCLUDE_NULL_VALUES cannot repeat");
        output.includeNullValues = true;
      } else fail("expected ROOT, INCLUDE_NULL_VALUES, or WITHOUT_ARRAY_WRAPPER");
    }
  } else {
    expect("XML");
    if (eat("RAW")) { output.mode = Mode::XmlRaw; output.rowName = optionalName(); }
    else if (eat("AUTO")) output.mode = Mode::XmlAuto;
    else if (eat("EXPLICIT")) output.mode = Mode::XmlExplicit;
    else { expect("PATH"); output.mode = Mode::XmlPath; output.rowName = optionalName(); }
    while (eat(",")) {
      if (eat("ROOT")) {
        if (output.root) fail("FOR XML ROOT cannot repeat");
        output.root = true;
        output.rootName = optionalName();
      } else if (eat("BINARY")) {
        if (output.binaryBase64) fail("FOR XML BINARY BASE64 cannot repeat");
        expect("BASE64");
        output.binaryBase64 = true;
      } else if (eat("TYPE")) {
        if (output.typedXml) fail("FOR XML TYPE cannot repeat");
        output.typedXml = true;
      } else if (eat("ELEMENTS")) {
        if (output.elements != XmlElementPolicy::None) fail("FOR XML ELEMENTS cannot repeat");
        if (eat("XSINIL")) output.elements = XmlElementPolicy::XsiNil;
        else if (eat("ABSENT")) output.elements = XmlElementPolicy::Absent;
        else output.elements = XmlElementPolicy::Default;
      } else if (eat("XMLDATA")) {
        if (output.xmlData) fail("FOR XML XMLDATA cannot repeat");
        output.xmlData = true;
      } else if (eat("XMLSCHEMA")) {
        if (output.xmlSchema) fail("FOR XML XMLSCHEMA cannot repeat");
        output.xmlSchema = true;
        output.schemaNamespace = optionalName();
      } else fail("expected a FOR XML output directive");
    }
  }
  if (at("ROOT") || at("INCLUDE_NULL_VALUES") || at("WITHOUT_ARRAY_WRAPPER") ||
      at("BINARY") || at("TYPE") || at("ELEMENTS") || at("XMLDATA") || at("XMLSCHEMA"))
    fail("separate FOR output directives with commas");
  if (at("FOR"))
    fail("FOR output must follow the final SELECT, ordering, and pagination");
  output.origin.end = previous().range.end;
}
std::pair<std::string, int> SQLServerParser::binaryOperator() const {
  if (at("%"))
    return {"%", 90};
  return Parser::binaryOperator();
}
int SQLServerParser::precedence(std::string_view op) const {
  if (op == "BETWEEN" || op == "IN" || op == "LIKE")
    // T-SQL search_condition combines whole predicates with NOT/AND/OR.
    // Giving LIKE the OR binding power would consume AND inside its pattern
    // operand and turn NOT column LIKE pattern into (NOT column) LIKE pattern.
    return 50;
  if (op == "IS")
    return 50;
  if (op == "UNARY")
    return 81;
  return Parser::precedence(op);
}
} // namespace quesail::sql::compiler
