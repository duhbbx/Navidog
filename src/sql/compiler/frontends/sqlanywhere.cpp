#include "frontends.hpp"
#include "quesail/sql/compiler/script_context.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>

namespace quesail::sql::compiler {
namespace {
constexpr auto maximumLimit = std::numeric_limits<std::int64_t>::max();
constexpr auto minimumLimit = std::numeric_limits<std::int64_t>::min();

bool limitKeywordIn(std::string_view options) {
  while (!options.empty()) {
    const auto comma = options.find(',');
    auto keyword = options.substr(0, comma);
    const auto first = keyword.find_first_not_of(" \r\n\t");
    if (first != std::string_view::npos) {
      const auto last = keyword.find_last_not_of(" \r\n\t");
      if (asciiUpper(keyword.substr(first, last - first + 1)) == "LIMIT") return true;
    }
    if (comma == std::string_view::npos) break;
    options.remove_prefix(comma + 1);
  }
  return false;
}

std::optional<std::int64_t> parseInteger(std::string_view text) {
  std::int64_t value = 0;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return {};
  return value;
}

std::optional<std::int64_t> evaluateArithmetic(std::string_view op, std::int64_t a, std::int64_t b) {
  if (op == "+") {
    if ((b > 0 && a > maximumLimit - b) || (b < 0 && a < minimumLimit - b)) return {};
    return a + b;
  }
  if (op == "-") {
    if ((b > 0 && a < minimumLimit + b) || (b < 0 && a > maximumLimit + b)) return {};
    return a - b;
  }
  if (a > 0) {
    if ((b > 0 && a > maximumLimit / b) || (b < 0 && b < minimumLimit / a)) return {};
  } else if (a < 0) {
    if ((b > 0 && a < minimumLimit / b) || (b < 0 && a < maximumLimit / b)) return {};
  }
  return a * b;
}

void checkPagination(Compilation &c, const ModelStatement &query, const ScriptContext &catalog) {
  const auto count = query.limit;
  const auto start = query.sqlAnywhereStartAt;
  const auto offset = start ? ExprId{} : query.offset;
  if (!count && !start && !offset) return;
  const auto &expressions = query.expressions;
  const auto report = [&](ExprId id, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, expressions.at(id).origin, std::move(message));
  };
  std::vector<bool> visited(expressions.size());
  std::vector<ExprId> pending{count, start, offset};
  while (!pending.empty()) {
    checkStop(c);
    const auto id = pending.back();
    pending.pop_back();
    if (!id || visited.at(id)) continue;
    visited[id] = true;
    const auto &value = expressions[id];
    if (value.kind == ExprKind::Unary) continue; // The child is an unsigned literal token.
    pending.insert(pending.end(), value.operands.begin(), value.operands.end());
  }
  std::vector<std::optional<std::int64_t>> constants(expressions.size());
  for (ExprId id = 1; id < expressions.size(); ++id) {
    if ((id & 255u) == 0) checkStop(c);
    if (!visited[id]) continue;
    const auto &value = expressions[id];
    if (value.kind == ExprKind::Variable) {
      if (!value.localSymbol && catalog.sqlAnywhereVariableWasDropped(query.context, value.name))
        report(id, "SQL Anywhere pagination references a variable dropped earlier in this script");
      else if (value.type != ValueType::Integer && value.type != ValueType::Unknown)
        report(id, "SQL Anywhere pagination requires an integer variable");
      continue;
    }
    if (value.kind == ExprKind::Parameter) continue;
    if (value.kind == ExprKind::Number) {
      constants[id] = parseInteger(value.value);
    } else if (value.kind == ExprKind::Unary) {
      const auto &magnitude = expressions.at(value.operands.front()).value;
      constants[id] = value.value == "-" ? parseInteger("-" + magnitude) : parseInteger(magnitude);
    } else {
      const auto &left = constants.at(value.operands.front());
      const auto &right = constants.at(value.operands.back());
      if (!left || !right) continue;
      constants[id] = evaluateArithmetic(value.value, *left, *right);
    }
    if (!constants[id]) report(id, "SQL Anywhere row limit exceeds the signed 64-bit range");
  }
  if (constants[count] && *constants[count] < 0) report(count, "SQL Anywhere row count cannot be negative");
  if (constants[start] && *constants[start] < 1) report(start, "SQL Anywhere START AT uses positions starting at one");
  if (constants[offset] && *constants[offset] < 0) report(offset, "SQL Anywhere OFFSET cannot be negative");
  const auto writtenOffset = start ? constants[start] : offset ? constants[offset] : std::optional<std::int64_t>{0};
  if (constants[count] && writtenOffset && *writtenOffset >= (start ? 1 : 0) && *constants[count] >= 0 &&
      *constants[count] >= maximumLimit - (*writtenOffset - (start ? 1 : 0)))
    report(count, "SQL Anywhere row count and offset exceed the supported combined range");
}
} // namespace

bool sqlAnywhereLimitInKeywordList(std::string_view list) { return limitKeywordIn(list); }

std::string decodeSqlAnywhereQuoted(std::string_view raw, bool identifier, bool sapIq) {
  const auto hex = [](char digit) -> int {
    if (digit >= '0' && digit <= '9') return digit - '0';
    if (digit >= 'a' && digit <= 'f') return digit - 'a' + 10;
    if (digit >= 'A' && digit <= 'F') return digit - 'A' + 10;
    return -1;
  };
  const auto quote = raw.front();
  raw.remove_prefix(1);
  raw.remove_suffix(1);
  std::string decoded;
  decoded.reserve(raw.size());
  for (std::size_t i = 0; i < raw.size(); ++i) {
    const auto ch = raw[i];
    if (i + 1 < raw.size() && (ch == quote || (sapIq && identifier && ch == '\'')) && raw[i + 1] == ch) {
      decoded += ch;
      ++i;
      continue;
    }
    if (!identifier && ch == '\\' && i + 1 < raw.size()) {
      const auto next = raw[i + 1];
      if (next == '\\' || next == 'n') {
        decoded += next == 'n' ? '\n' : '\\';
        ++i;
        continue;
      }
      if ((next == 'x' || next == 'X') && i + 3 < raw.size()) {
        const auto upper = hex(raw[i + 2]), lower = hex(raw[i + 3]);
        if (upper >= 0 && lower >= 0) {
          decoded += static_cast<char>(upper * 16 + lower);
          i += 3;
          continue;
        }
      }
    }
    decoded += ch;
  }
  return decoded;
}

SqlAnywhereParser::SqlAnywhereParser(Compilation &context)
    : Parser(context), quotedIdentifier_(context.options.sqlAnywhereQuotedIdentifier),
      limitReserved_(context.options.sqlAnywhereLimitKeyword),
      limitExcluded_(context.options.sqlAnywhereLimitNonKeyword) {}

Parser::DmlGrammar SqlAnywhereParser::dmlGrammar() const {
  auto grammar = DmlGrammar{};
  grammar.updateFrom = grammar.qualifiedAssignment = true;
  grammar.deleteFromOptional = grammar.deleteSecondFrom = true;
  return grammar;
}

bool SqlAnywhereParser::nameToken() const {
  if (at("LIMIT")) return !limitReserved_ || limitExcluded_;
  if (at("TOP") || at("FIRST")) return false;
  const auto &token = current();
  if ((token.kind == TokenKind::Word || token.kind == TokenKind::Identifier) && token.value.size() > 128)
    return false;
  if (token.kind == TokenKind::Identifier &&
      std::any_of(token.value.begin(), token.value.end(), [](unsigned char ch) {
        return ch < 32 || ch == 127 || ch == '"' || ch == '\\' || ch == '[' || ch == ']' || ch == 96;
      }))
    return false;
  return Parser::nameToken();
}

bool SqlAnywhereParser::customAliasBoundary() const {
  if (at("FOR") || at("OPTION")) return true;
  if (!at("LIMIT") || cursor_ + 1 >= tokens_.size()) return false;
  const auto kind = tokens_[cursor_ + 1].kind;
  return (limitReserved_ && !limitExcluded_) || kind == TokenKind::Number ||
         kind == TokenKind::Parameter || at("(", 1);
}

void SqlAnywhereParser::beforeStatementParsed() {
  if (quotedIdentifier_ == context_.options.sqlAnywhereQuotedIdentifier) return;
  auto original = std::lower_bound(context_.tokens.begin(), context_.tokens.end(), current().range.begin,
      [](const Token &token, std::size_t start) { return token.range.begin < start; });
  for (std::size_t i = cursor_; i < tokens_.size() && !at(";", i - cursor_); ++i) {
    if ((i & 255u) == 0) checkStop(context_);
    auto &token = tokens_[i];
    if (token.kind != TokenKind::Identifier && token.kind != TokenKind::String) continue;
    const auto raw = context_.source.slice(token.range);
    if (raw.empty() || raw.front() != '"') continue;
    token.kind = quotedIdentifier_ ? TokenKind::Identifier : TokenKind::String;
    token.value = decodeSqlAnywhereQuoted(raw, quotedIdentifier_, context_.options.extension == SqlExtension::SapIq);
    while (original != context_.tokens.end() && original->range.begin < token.range.begin) ++original;
    if (original != context_.tokens.end() && original->range.begin == token.range.begin) *original = token;
  }
}

std::optional<Statement> SqlAnywhereParser::dialectStatement() {
  if (at("DECLARE") && at("LOCAL", 1) && at("TEMPORARY", 2) && at("TABLE", 3)) {
    expect("DECLARE");
    Statement statement;
    statement.kind = StatementKind::Create;
    auto &ddl = statement.ddl.emplace();
    createDdl(statement, ddl);
    ddl.sqlAnywhereTemporaryTable->scope = SqlAnywhereTemporaryScope::DeclaredLocal;
    return statement;
  }
  if (at("CREATE") && (at("VARIABLE", 1) || (at("DATABASE", 1) && at("VARIABLE", 2)) ||
      (at("OR", 1) && at("REPLACE", 2) && (at("VARIABLE", 3) || (at("DATABASE", 3) && at("VARIABLE", 4))))))
    return createVariable();
  if (at("DROP") && (at("VARIABLE", 1) || (at("DATABASE", 1) && at("VARIABLE", 2))))
    return variable(SqlAnywhereVariableAction::Drop);
  if (!at("SET")) return {};
  if (at("OPTION", 1) || (at("TEMPORARY", 1) && at("OPTION", 2)) || at("QUOTED_IDENTIFIER", 1)) {
    const auto begin = take().range.begin;
    const bool temporary = eat("TEMPORARY");
    return sessionOption(begin, temporary, eat("OPTION"));
  }
  if (at("=", 2) || (at(".", 2) && at("=", 4))) return variable(SqlAnywhereVariableAction::Assign);
  return {};
}

Statement SqlAnywhereParser::sessionOption(std::size_t begin, bool temporary, bool option) {
  Statement statement;
  statement.kind = StatementKind::SqlAnywhereSetOption;
  auto &setting = statement.sqlAnywhereSetting.emplace();
  setting.origin.begin = begin;
  setting.temporary = temporary || !option;
  if (option && at("PUBLIC") && at(".", 1)) {
    take();
    expect(".");
    setting.publicScope = true;
  }
  if (eat("QUOTED_IDENTIFIER")) setting.kind = SqlAnywhereOptionKind::QuotedIdentifier;
  else if (option && eat("RESERVED_KEYWORDS")) setting.kind = SqlAnywhereOptionKind::ReservedKeywords;
  else if (option && eat("NON_KEYWORDS")) setting.kind = SqlAnywhereOptionKind::NonKeywords;
  else fail("SQL Anywhere option is unavailable in this frontend", DiagnosticCode::UnsupportedSyntax);

  if (setting.kind == SqlAnywhereOptionKind::ReservedKeywords && !setting.publicScope) {
    if (context_.options.extension == SqlExtension::SapIq && !setting.temporary) setting.publicScope = true;
    else fail("reserved_keywords is a PUBLIC option");
  }
  if (option) expect("=");
  if ((setting.kind == SqlAnywhereOptionKind::QuotedIdentifier) && !option) {
    if (!at("ON") && !at("OFF")) fail("SQL Anywhere QUOTED_IDENTIFIER expects ON or OFF");
    setting.value = asciiUpper(take().value);
  } else if (!at(";") && current().kind != TokenKind::End) {
    if (current().kind != TokenKind::String) fail("SQL Anywhere SET OPTION requires a string value");
    setting.value = take().value;
    if (setting.kind == SqlAnywhereOptionKind::QuotedIdentifier) {
      const auto value = asciiUpper(*setting.value);
      if (value != "ON" && value != "OFF") fail("SQL Anywhere QUOTED_IDENTIFIER expects ON or OFF");
    }
  }
  setting.origin.end = previous().range.end;
  return statement;
}

void SqlAnywhereParser::afterStatementParsed(const Statement &statement) {
  if (!statement.sqlAnywhereSetting) return;
  const auto &setting = *statement.sqlAnywhereSetting;
  switch (setting.kind) {
    case SqlAnywhereOptionKind::QuotedIdentifier:
      quotedIdentifier_ = setting.value ? asciiUpper(*setting.value) == "ON"
                                        : context_.options.sqlAnywhereQuotedIdentifier;
      break;
    case SqlAnywhereOptionKind::ReservedKeywords:
      limitReserved_ = setting.value && limitKeywordIn(*setting.value);
      break;
    case SqlAnywhereOptionKind::NonKeywords:
      limitExcluded_ = setting.value && limitKeywordIn(*setting.value);
      break;
  }
}

Statement SqlAnywhereParser::createVariable() {
  expect("CREATE");
  Statement statement;
  statement.kind = StatementKind::SqlAnywhereVariable;
  auto &definition = statement.sqlAnywhereVariable.emplace();
  definition.action = SqlAnywhereVariableAction::Create;
  definition.origin.begin = previous().range.begin;
  if (eat("OR")) {
    expect("REPLACE");
    definition.replace = true;
  }
  definition.database = eat("DATABASE");
  expect("VARIABLE");
  if (definition.database && eat("IF")) {
    expect("NOT");
    expect("EXISTS");
    definition.existenceGuard = true;
  }
  definition.name = qualifiedName();
  if (definition.name.size() > (definition.database ? 2u : 1u))
    fail("SQL Anywhere variable name has too many components");
  if (definition.replace && (definition.existenceGuard || definition.name.size() > 1))
    fail("SQL Anywhere OR REPLACE disallows an explicit owner or IF NOT EXISTS");
  definition.nameOrigin = {definition.name.front().range.begin, definition.name.back().range.end};
  definition.type = std::make_shared<const BasicTypeSpec<QualifiedName>>(typeSpec());
  if (eat("=") || eat("DEFAULT")) {
    const auto value = expression();
    requireScalar(value);
    statement.arguments.push_back(value);
  }
  definition.origin.end = previous().range.end;
  return statement;
}

Statement SqlAnywhereParser::variable(SqlAnywhereVariableAction action) {
  Statement statement;
  statement.kind = StatementKind::SqlAnywhereVariable;
  auto &variable = statement.sqlAnywhereVariable.emplace();
  variable.action = action;
  variable.origin.begin = current().range.begin;
  if (action == SqlAnywhereVariableAction::Drop) {
    expect("DROP");
    variable.database = eat("DATABASE");
    expect("VARIABLE");
    if (eat("IF")) {
      expect("EXISTS");
      variable.existenceGuard = true;
    }
  } else {
    expect("SET");
  }
  variable.name = qualifiedName();
  if (variable.name.size() > (variable.database || action == SqlAnywhereVariableAction::Assign ? 2u : 1u))
    fail("SQL Anywhere variable name has too many components");
  variable.nameOrigin = {variable.name.front().range.begin, variable.name.back().range.end};
  if (action == SqlAnywhereVariableAction::Assign) {
    expect("=");
    const auto value = expression();
    requireScalar(value);
    statement.arguments.push_back(value);
  }
  variable.origin.end = previous().range.end;
  return statement;
}

ExprId SqlAnywhereParser::specializedValue() {
  if (current().kind != TokenKind::BinaryLiteral) return 0;
  auto bytes = std::string_view(current().value).substr(2);
  if (bytes.find_first_not_of("0123456789abcdefABCDEF") != std::string_view::npos)
    fail("invalid SQL Anywhere hexadecimal literal");
  auto value = asciiUpper(bytes);
  if (value.size() % 2) value.insert(value.begin(), '0');
  const auto token = take();
  return node({ExprKind::BinaryLiteral, token.range, std::move(value), {}, {}});
}

ExprId SqlAnywhereParser::paginationValue(std::size_t nesting) {
  if (depth_ + nesting >= context_.options.limits.nesting)
    fail("SQL Anywhere pagination expression exceeds the nesting limit", DiagnosticCode::ResourceLimit);
  if (eat("(")) {
    const auto value = paginationArithmetic(0, nesting + 1);
    if (!eat(")"))
      fail("SQL Anywhere row limit requires a simple integer expression", DiagnosticCode::InvalidQueryShape);
    return value;
  }
  if (current().kind == TokenKind::Parameter) return primary();
  if (current().kind == TokenKind::Number || at("+") || at("-")) return sequenceIntegerLiteral(true);
  auto name = qualifiedName();
  if (name.size() > 2) fail("SQL Anywhere pagination accepts only an optionally owner-qualified variable");
  const auto range = SourceRange{name.front().range.begin, name.back().range.end};
  return node({ExprKind::Variable, range, {}, std::move(name), {}});
}

ExprId SqlAnywhereParser::paginationArithmetic(int precedence, std::size_t nesting) {
  const auto begin = current().range.begin;
  auto left = paginationValue(nesting);
  while (true) {
    const auto next = at("+") || at("-") ? 1 : at("*") ? 2 : 0;
    if (!next || next < precedence) return left;
    auto operation = take();
    const auto right = paginationArithmetic(next + 1, nesting + 1);
    left = node({ExprKind::Binary, {begin, previous().range.end}, std::move(operation.value), {}, {left, right}});
  }
}

void SqlAnywhereParser::selectPrefix(SelectStatement &query) {
  if (eat("FIRST")) {
    query.limit.syntax = LimitSyntax::SqlAnywhereFirst;
    query.limit.count = node({ExprKind::Number, previous().range, "1", {}, {}});
  } else if (eat("TOP")) {
    query.limit.syntax = LimitSyntax::SqlAnywhereTop;
    if (!eat("ALL")) query.limit.count = paginationValue();
    if (eat("START")) {
      expect("AT");
      query.sqlAnywhereStartAt = paginationValue();
      const auto range = context_.ast.expression(query.sqlAnywhereStartAt).range;
      const auto one = node({ExprKind::Number, {range.end, range.end}, "1", {}, {}});
      query.limit.offset = node({ExprKind::Binary, range, "-", {}, {query.sqlAnywhereStartAt, one}});
    }
  }
}

void SqlAnywhereParser::cursorMode(Statement &statement) {
  if (!eat("FOR")) return;
  auto &cursor = statement.sqlAnywhereCursor.emplace();
  cursor.origin.begin = previous().range.begin;
  if (eat("READ")) {
    expect("ONLY");
    cursor.mode = SqlAnywhereCursorMode::ReadOnly;
  } else {
    expect("UPDATE");
    cursor.mode = SqlAnywhereCursorMode::Update;
    if (eat("BY")) {
      if (eat("LOCK")) cursor.mode = SqlAnywhereCursorMode::Lock;
      else if (eat("VALUES")) cursor.mode = SqlAnywhereCursorMode::Values;
      else if (eat("TIMESTAMP")) cursor.mode = SqlAnywhereCursorMode::Timestamp;
      else fail("SQL Anywhere FOR UPDATE BY expects LOCK, VALUES or TIMESTAMP");
    } else if (eat("OF")) {
      cursor.mode = SqlAnywhereCursorMode::Columns;
      if (eat("(")) {
        do {
          if (cursor.columns.size() >= context_.options.limits.columnsPerQuery)
            fail("SQL Anywhere cursor column count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
          cursor.columns.push_back(namePart());
        } while (eat(","));
        expect(")");
      }
    }
  }
  cursor.origin.end = previous().range.end;
}

void SqlAnywhereParser::queryTail(SelectStatement &query) {
  cursorMode(query);
  if (!at("LIMIT")) return;
  if (!limitReserved_ || limitExcluded_)
    fail("SQL Anywhere LIMIT is disabled in reserved_keywords for this session", DiagnosticCode::UnsupportedSyntax);
  if (query.limit.syntax != LimitSyntax::None) fail("SQL Anywhere allows only one row limit per query block");
  expect("LIMIT");
  query.limit.syntax = LimitSyntax::LimitOffset;
  query.limit.count = paginationValue();
  if (eat(",")) {
    query.limit.syntax = LimitSyntax::CommaLimit;
    query.limit.offset = query.limit.count;
    query.limit.count = paginationValue();
  } else if (eat("OFFSET")) {
    query.limit.offset = paginationValue();
  }
}

void SqlAnywhereParser::dmlTop(Statement &statement) {
  if (statement.kind == StatementKind::Update || statement.kind == StatementKind::Delete)
    selectPrefix(statement);
}

void SqlAnywhereParser::writeStatementTail(Statement &statement) {
  if (statement.kind == StatementKind::Update || statement.kind == StatementKind::Delete) orderBy(statement);
}

bool SqlAnywhereParser::allowsCreateOrReplace(ObjectKind object) const {
  return object == ObjectKind::Table || object == ObjectKind::View;
}

void SqlAnywhereParser::tableStorePrefix(DdlSyntax &ddl) {
  if (ddl.globalTemporary) {
    ddl.sqlAnywhereTemporaryTable = SqlAnywhereTemporaryTable{
        SqlAnywhereTemporaryScope::Global, {}, false, previous().range};
  } else if (eat("LOCAL")) {
    const auto begin = previous().range.begin;
    expect("TEMPORARY");
    ddl.temporary = true;
    ddl.sqlAnywhereTemporaryTable = SqlAnywhereTemporaryTable{
        SqlAnywhereTemporaryScope::Local, {}, false, {begin, previous().range.end}};
  }
}

bool SqlAnywhereParser::createDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  const auto &last = ddl.name.back();
  const auto name = context_.ast.identifier(last.identifier);
  if (!ddl.temporary && !last.quoted && !name.empty() && name.front() == '#') {
    ddl.temporary = true;
    ddl.sqlAnywhereTemporaryTable = SqlAnywhereTemporaryTable{SqlAnywhereTemporaryScope::HashLocal, {}, false, last.range};
  }
  if (!eat("LIKE")) return false;
  ddl.likeTable = referencedName(NameCompletionKind::Table);
  tableOptions(ddl);
  return true;
}

bool SqlAnywhereParser::customTableOption(DdlSyntax &ddl) {
  const bool commit = at("ON") && at("COMMIT", 1);
  const bool nonTransactional = at("NOT") && at("TRANSACTIONAL", 1);
  const bool shared = at("SHARE") && at("BY", 1);
  if (!commit && !nonTransactional && !shared) return false;
  if (!ddl.sqlAnywhereTemporaryTable) fail("SQL Anywhere temporary table options require a temporary table");
  auto &temporary = *ddl.sqlAnywhereTemporaryTable;
  if (shared) {
    expect("SHARE");
    expect("BY");
    expect("ALL");
    if (temporary.shared) fail("duplicate SQL Anywhere SHARE BY ALL");
    temporary.shared = true;
  } else {
    if (temporary.writtenCommit || temporary.shared) fail("duplicate or misplaced SQL Anywhere temporary table commit policy");
    if (nonTransactional) {
      expect("NOT");
      expect("TRANSACTIONAL");
      temporary.writtenCommit = SqlAnywhereCommitRows::NonTransactional;
    } else {
      expect("ON");
      expect("COMMIT");
      if (eat("DELETE")) temporary.writtenCommit = SqlAnywhereCommitRows::Delete;
      else {
        expect("PRESERVE");
        temporary.writtenCommit = SqlAnywhereCommitRows::Preserve;
      }
      expect("ROWS");
      ddl.onCommit = temporary.writtenCommit == SqlAnywhereCommitRows::Delete ? "DELETE ROWS" : "PRESERVE ROWS";
    }
  }
  temporary.origin.end = previous().range.end;
  return true;
}

void SqlAnywhereParser::createTableQueryTail(DdlSyntax &ddl) {
  if (eat("WITH")) {
    if (ddl.temporary) fail("SQL Anywhere WITH DATA applies to persistent tables");
    ddl.withNoData = eat("NO");
    expect("DATA");
  }
  tableOptions(ddl);
}

bool SqlAnywhereParser::customColumnGeneration(BasicColumnSpec<NamePart, QualifiedName> &column) {
  const auto begin = current().range.begin;
  const bool compute = at("COMPUTE");
  const bool identity = at("IDENTITY");
  const bool global = at("DEFAULT") && at("GLOBAL", 1) && at("AUTOINCREMENT", 2);
  const bool automatic = at("DEFAULT") && at("AUTOINCREMENT", 1);
  if (!compute && !identity && !global && !automatic) return false;
  if (column.generated || column.identity != IdentityKind::None || column.defaultValue)
    fail("SQL Anywhere column already has a default or generated value");
  if (compute) {
    expect("COMPUTE");
    expect("(");
    column.generated = expression();
    requireScalar(column.generated);
    expect(")");
    column.stored = true;
    return true;
  }
  auto &numbering = column.sqlAnywhereNumbering.emplace();
  if (identity) {
    expect("IDENTITY");
    column.identity = IdentityKind::Identity;
    numbering.mode = SqlAnywhereNumberingMode::Identity;
  } else {
    expect("DEFAULT");
    if (global) expect("GLOBAL");
    expect("AUTOINCREMENT");
    column.identity = IdentityKind::AutoIncrement;
    numbering.mode = global ? SqlAnywhereNumberingMode::GlobalAutoIncrement : SqlAnywhereNumberingMode::AutoIncrement;
    if (global && eat("(")) {
      numbering.partitionSize = ddlUnsignedInteger();
      expect(")");
    }
  }
  numbering.origin = {begin, previous().range.end};
  return true;
}

void SqlAnywhereParser::validateDialectStatement(const Statement &statement) {
  if (!statement.ddl || statement.kind != StatementKind::Create) return;
  const auto &ddl = *statement.ddl;
  if (ddl.temporary && !ddl.sqlAnywhereTemporaryTable)
    fail("SQL Anywhere temporary table syntax requires GLOBAL or LOCAL");
  if (!ddl.sqlAnywhereTemporaryTable) return;
  const auto &temporary = *ddl.sqlAnywhereTemporaryTable;
  if (temporary.local() && (ddl.name.size() != 1 || ddl.orReplace))
    fail("SQL Anywhere local temporary tables cannot declare an owner or use OR REPLACE");
  if (temporary.shared && (temporary.local() || temporary.commitRows() == SqlAnywhereCommitRows::Delete))
    fail("SQL Anywhere SHARE BY ALL requires a global temporary table with PRESERVE ROWS or NOT TRANSACTIONAL",
         DiagnosticCode::InvalidQueryShape);
}

void validateSqlAnywhere(Compilation &c, QueryId root, const ScriptContext &catalog) {
  for (std::size_t i = root - 1; i < c.model.queries.size(); ++i) {
    checkStop(c);
    const auto &query = c.model.at(i);
    checkPagination(c, query, catalog);
    if (!query.ddl) continue;
    const bool localTemporary = query.ddl->sqlAnywhereTemporaryTable && query.ddl->sqlAnywhereTemporaryTable->local();
    const auto checkConstraint = [&](const auto &constraint) {
      if (localTemporary && constraint.kind == ConstraintKind::ForeignKey)
        c.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                 "SQL Anywhere local temporary tables do not support foreign keys");
    };
    const auto checkNumbering = [&](const auto &column) {
      if (!column.sqlAnywhereNumbering) return;
      const auto &numbering = *column.sqlAnywhereNumbering;
      const auto type = resolveDeclaredType(column.type, c.model.sourceProfile(), TypeUse::Declaration);
      if (type.type.family != TypeFamily::Unknown && type.type.family != TypeFamily::Integer &&
          type.type.family != TypeFamily::Decimal)
        c.report(DiagnosticCode::InvalidQueryShape, numbering.origin,
                 "SQL Anywhere automatic numbering requires an integer or exact numeric column");
      if (numbering.partitionSize == 0)
        c.report(DiagnosticCode::InvalidQueryShape, numbering.origin,
                 "SQL Anywhere GLOBAL AUTOINCREMENT partition size must be positive");
      if (column.defaultValue)
        c.report(DiagnosticCode::InvalidQueryShape, numbering.origin,
                 "SQL Anywhere automatic numbering cannot be combined with another DEFAULT");
    };
    for (const auto &constraint : query.ddl->constraints) checkConstraint(constraint);
    for (const auto &column : query.ddl->definitions) {
      checkNumbering(column);
      for (const auto &constraint : column.constraints) checkConstraint(constraint);
    }
    for (const auto &action : query.ddl->actions)
      if (action.column) checkNumbering(*action.column);
  }
}
} // namespace quesail::sql::compiler
