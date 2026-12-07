#include "sqlserver_local_scalar.hpp"
#include "parser.hpp"
#include <algorithm>
#include <array>

namespace quesail::sql::compiler {
namespace {
constexpr std::array scalarOperators{
    std::pair{SqlServerScalarOperator::Assign, "="},
    std::pair{SqlServerScalarOperator::Add, "+="},
    std::pair{SqlServerScalarOperator::Subtract, "-="},
    std::pair{SqlServerScalarOperator::Multiply, "*="},
    std::pair{SqlServerScalarOperator::Divide, "/="},
    std::pair{SqlServerScalarOperator::Modulo, "%="},
    std::pair{SqlServerScalarOperator::BitAnd, "&="},
    std::pair{SqlServerScalarOperator::BitXor, "^="},
    std::pair{SqlServerScalarOperator::BitOr, "|="},
};
}
bool sqlServerSystemRegister(std::string_view name) {
  if (name.substr(0, 2) != "@@") return false;
  // The leading @@ is legal on local identifiers too. These spellings are reserved.
  static constexpr std::string_view registers[] = {
      "@@CONNECTIONS", "@@CPU_BUSY", "@@CURSOR_ROWS", "@@DATEFIRST", "@@DBTS", "@@ERROR", "@@FETCH_STATUS",
      "@@IDENTITY", "@@IDLE", "@@IO_BUSY", "@@LANGID", "@@LANGUAGE", "@@LOCK_TIMEOUT", "@@MAX_CONNECTIONS",
      "@@MAX_PRECISION", "@@MICROSOFTVERSION", "@@NESTLEVEL", "@@OPTIONS", "@@PACKET_ERRORS", "@@PACK_RECEIVED",
      "@@PACK_SENT", "@@PROCID", "@@REMSERVER", "@@ROWCOUNT", "@@SERVERNAME", "@@SERVICENAME", "@@SPID",
      "@@TEXTSIZE", "@@TIMETICKS", "@@TOTAL_ERRORS", "@@TOTAL_READ", "@@TOTAL_WRITE", "@@TRANCOUNT", "@@VERSION"};
  return std::binary_search(std::begin(registers), std::end(registers), asciiUpper(name));
}
std::string_view sqlServerScalarOperatorName(SqlServerScalarOperator kind) {
  if (kind == SqlServerScalarOperator::XmlModify) return "modify";
  const auto option = std::find_if(scalarOperators.begin(), scalarOperators.end(),
                                  [&](const auto &entry) { return entry.first == kind; });
  return option == scalarOperators.end() ? std::string_view{} : option->second;
}
std::optional<SqlServerScalarOperator> sqlServerScalarOperator(std::string_view spelling) {
  const auto option = std::find_if(scalarOperators.begin(), scalarOperators.end(),
                                  [&](const auto &entry) { return entry.second == spelling; });
  return option == scalarOperators.end() ? std::nullopt : std::optional<SqlServerScalarOperator>{option->first};
}
bool sqlServerScalarNameEquals(const NameResolutionContext &names, std::string_view left, std::string_view right) {
  return left == right || (names.sqlServerScalarCaseSensitive == false && asciiUpper(left) == asciiUpper(right));
}
std::optional<std::size_t> sqlServerScalarIndex(const NameResolutionContext &names, std::string_view name) {
  if (!names.sqlServerScalars) return {};
  const auto &variables = *names.sqlServerScalars;
  const auto found = std::find_if(variables.begin(), variables.end(), [&](const auto &variable) {
    return sqlServerScalarNameEquals(names, variable.variable.name, name);
  });
  if (found == variables.end()) return {};
  return static_cast<std::size_t>(found - variables.begin());
}
bool Parser::sqlServerScalarStatementAhead() const {
  return sqlServerLocalVariableAhead(1) && (at("DECLARE") || at("SET"));
}
std::optional<SqlServerScalarOperator> Parser::sqlServerScalarOperatorAhead(std::size_t offset) const {
  if (offset >= tokens_.size() - cursor_ || tokens_[cursor_ + offset].kind != TokenKind::Symbol) return {};
  return sqlServerScalarOperator(tokens_[cursor_ + offset].value);
}
SqlServerScalarName Parser::sqlServerScalarName() {
  if (!sqlServerLocalVariableAhead()) fail("expected a local SQL Server scalar variable");
  auto token = take();
  return {std::move(token.value), token.range};
}
std::shared_ptr<const SqlServerScalarAssignment> Parser::sqlServerScalarAssignment() {
  auto name = sqlServerScalarName();
  const auto operation = sqlServerScalarOperatorAhead(0);
  if (!operation) fail("expected an assignment operator after the SQL Server variable");
  take();
  return std::make_shared<const SqlServerScalarAssignment>(SqlServerScalarAssignment{std::move(name), *operation});
}
bool Parser::sqlServerXmlModifyAhead() const {
  if (context_.dialect != Dialect::SQLServer || !at(".", 1) || cursor_ + 2 >= tokens_.size()) return false;
  const auto &method = tokens_[cursor_ + 2];
  if (nameCompletionProbe_ && method.range.begin == nameCompletionProbe_->offset) return true;
  return at("(", 3) && (method.kind == TokenKind::Word || method.kind == TokenKind::Identifier) &&
         asciiUpper(method.value) == "MODIFY";
}
ExprId Parser::sqlServerXmlModifyArgument(std::optional<SourceRange> receiver) {
  expect(".");
  const auto &method = current();
  const bool probe = nameCompletionProbe_ && method.range.begin == nameCompletionProbe_->offset;
  if (probe) {
    nameCompletionProbe_->sqlServerXmlWriteMethod = true;
    nameCompletionProbe_->sqlServerMethodReceiver = receiver;
    if (!at("(", 1) || at(")", 2)) {
      const auto range = take().range;
      if (eat("(")) expect(")");
      return node({ExprKind::String, range, "delete /r", {}, {}});
    }
  }
  if (!probe && (method.value != "modify" || (method.kind != TokenKind::Word && method.kind != TokenKind::Identifier)))
    fail("expected the case-sensitive SQL Server XML mutator modify", DiagnosticCode::UnknownRoutine);
  context_.identifierRanges.push_back(take().range);
  expect("(");
  if (at(")")) fail("XML modify requires one argument", DiagnosticCode::RoutineArgumentCount);
  const auto argument = expression();
  if (at(",")) fail("XML modify requires one argument", DiagnosticCode::RoutineArgumentCount);
  if (context_.ast.expression(argument).kind != ExprKind::String) {
    context_.report(DiagnosticCode::InvalidQueryShape, context_.ast.expression(argument).range,
                    "the XML modify argument must be an XML DML string literal");
    throw ParseFailure{};
  }
  expect(")");
  return argument;
}
Statement Parser::sqlServerScalarStatement() {
  Statement statement;
  const auto value = [&] {
    const auto expressionId = expression();
    requireScalar(expressionId);
    return expressionId;
  };
  if (eat("DECLARE")) {
    statement.kind = StatementKind::SqlServerDeclareScalar;
    auto declarations = std::make_shared<std::vector<SqlServerScalarDeclaration>>();
    do {
      if (declarations->size() >= context_.options.limits.columnsPerQuery)
        fail("SQL Server scalar declarations exceed the list limit", DiagnosticCode::ResourceLimit);
      auto name = sqlServerScalarName();
      eat("AS");
      if (at("TABLE") || at("CURSOR"))
        fail("table and cursor variables require their own DECLARE statement");
      auto type = typeSpec();
      declarations->push_back({std::move(name), std::move(type)});
      statement.arguments.push_back(eat("=") ? value() : 0);
    } while (eat(","));
    statement.sqlServerScalarDeclarations = std::move(declarations);
  } else {
    expect("SET");
    statement.kind = StatementKind::SqlServerAssignScalar;
    if (at(".", 1)) {
      auto variable = sqlServerScalarName();
      statement.sqlServerScalarAssignment = std::make_shared<const SqlServerScalarAssignment>(
          SqlServerScalarAssignment{std::move(variable), SqlServerScalarOperator::XmlModify});
      statement.arguments.push_back(sqlServerXmlModifyArgument());
    } else {
      statement.sqlServerScalarAssignment = sqlServerScalarAssignment();
      statement.arguments.push_back(value());
    }
  }
  return statement;
}
} // namespace quesail::sql::compiler
