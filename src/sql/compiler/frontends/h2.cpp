#include "frontends.hpp"
#include <algorithm>
#include <charconv>
#include <locale>
#include <sstream>

namespace navidog::sql::compiler {
Statement Parser::h2Explain() {
  expect("EXPLAIN");
  const auto offer = [&](std::initializer_list<std::string_view> words) {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    for (const auto word : words) nameCompletionProbe_->keywords.emplace_back(word);
  };
  offer({"PLAN FOR", "ANALYZE"});
  auto mode = H2ExplainMode::Plain;
  if (eat("ANALYZE")) {
    mode = H2ExplainMode::Analyze;
  } else if (eat("PLAN")) {
    offer({"FOR"});
    expect("FOR");
    mode = H2ExplainMode::PlanFor;
  }
  offer({"SELECT", "WITH", "TABLE", "VALUES", "INSERT", "UPDATE", "DELETE", "MERGE INTO"});
  if (!queryAhead() && !at("INSERT") && !at("UPDATE") && !at("DELETE") && !at("MERGE"))
    fail("expected a query or data modification after H2 EXPLAIN");
  auto child = statement();
  Statement result;
  result.kind = StatementKind::Explain;
  result.h2Explain = mode;
  result.source = storeQuery(std::move(child));
  return result;
}

const char *h2RowFunctionName(H2RowFunctionKind kind) {
  switch (kind) {
  case H2RowFunctionKind::SystemRange: return "SYSTEM_RANGE";
  case H2RowFunctionKind::GenerateSeries: return "GENERATE_SERIES";
  case H2RowFunctionKind::Unnest: return "UNNEST";
  case H2RowFunctionKind::Table: return "TABLE";
  case H2RowFunctionKind::TableDistinct: return "TABLE_DISTINCT";
  }
  return "";
}

std::optional<H2RowFunctionKind> Parser::h2RowFunctionAhead() const {
  const std::size_t prefix = at(".", 1) ? 2 : 0;
  if (!at("(", prefix + 1)) return {};
  const auto &token = tokens_[cursor_ + prefix];
  if (token.kind != TokenKind::Word && token.kind != TokenKind::Identifier) return {};
  const auto name = token.kind == TokenKind::Word ? asciiUpper(token.value) : token.value;
  if (name == "SYSTEM_RANGE") return H2RowFunctionKind::SystemRange;
  if (name == "GENERATE_SERIES") return H2RowFunctionKind::GenerateSeries;
  if (!prefix && name == "UNNEST") return H2RowFunctionKind::Unnest;
  if (!prefix && token.kind == TokenKind::Word) {
    if (name == "TABLE") return H2RowFunctionKind::Table;
    if (name == "TABLE_DISTINCT") return H2RowFunctionKind::TableDistinct;
  }
  return {};
}

TableSource Parser::h2RowFunctionSource(JoinKind join, H2RowFunctionKind kind) {
  using Function = H2RowFunctionKind;
  syntaxNode();
  TableSource source;
  source.join = join;
  source.range.begin = current().range.begin;
  auto &function = source.h2RowFunction.emplace();
  function.kind = kind;
  function.origin.begin = source.range.begin;
  if (at(".", 1)) {
    const auto schema = namePart();
    function.rangeSchema = canonicalIdentifier(context_.dialect,
        context_.ast.identifier(schema.identifier), schema.quoted);
    expect(".");
  }
  const auto spelling = take();
  const auto* name = kind == Function::GenerateSeries ? "SYSTEM_RANGE" : h2RowFunctionName(kind);
  source.name.push_back({context_.ast.intern(name), false, spelling.range});
  expect("(");
  if (h2TypedTable(kind)) {
    do {
      if (function.columns.size() >= context_.options.limits.columnsPerQuery)
        fail("H2 typed table column budget exceeded", DiagnosticCode::ResourceLimit);
      if (completionNameAhead()) nameCompletionProbe_->h2TypedTableName = true;
      const auto column = namePart();
      if (completionNameAhead()) nameCompletionProbe_->typeName = true;
      auto type = std::make_shared<const BasicTypeSpec<QualifiedName>>(typeSpec());
      if (completionNameAhead()) {
        nameCompletionProbe_->keywords = {"=", "ARRAY"};
        nameCompletionProbe_->keywordPunctuation = true;
      }
      expect("=");
      if (completionNameAhead()) nameCompletionProbe_->h2TypedTableValue = true;
      function.arguments.push_back(expression());
      function.columns.push_back({column, std::move(type), column.range});
    } while (eat(","));
    expect(")");
    if (at("WITH") && at("ORDINALITY", 1))
      fail("H2 TABLE and TABLE_DISTINCT do not accept WITH ORDINALITY");
  } else if (kind == Function::Unnest) {
    do {
      if (function.arguments.size() >= context_.options.limits.columnsPerQuery)
        fail("H2 UNNEST argument budget exceeded", DiagnosticCode::ResourceLimit);
      function.arguments.push_back(expression());
    } while (eat(","));
    expect(")");
    const auto offer = [&](std::string_view keyword) {
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
        nameCompletionProbe_->keywords.emplace_back(keyword);
    };
    offer("WITH ORDINALITY");
    if (eat("WITH")) {
      offer("ORDINALITY");
      expect("ORDINALITY");
      function.withOrdinality = true;
    }
  } else {
    function.arguments.push_back(expression());
    expect(",");
    function.arguments.push_back(expression());
    if (eat(",")) function.arguments.push_back(expression());
    expect(")");
    for (const auto argument : function.arguments) requireScalar(argument);
  }
  function.origin.end = previous().range.end;
  source.alias = alias(true);
  if (source.alias && at("(")) columnList(source.columnAliases);
  source.range.end = previous().range.end;
  return source;
}

Statement Parser::h2CallTable() {
  const auto call = take();
  const auto kind = h2RowFunctionAhead();
  if (!kind || !h2TypedTable(*kind)) fail("expected H2 TABLE or TABLE_DISTINCT");
  auto source = h2RowFunctionSource(JoinKind::First, *kind);
  if (source.alias) fail("a CALL table expression does not accept a relation alias");
  Statement result;
  result.kind = StatementKind::Select;
  result.h2TableCall = true;
  Projection projection;
  projection.expression = node({ExprKind::Star, call.range, "", {}, {}});
  result.projections.push_back(std::move(projection));
  const auto origin = source.range;
  result.tables.push_back(std::move(source));
  Relation root;
  root.table = 0;
  root.range = origin;
  result.from = relation(result, std::move(root));
  return result;
}

namespace {
bool h2LiteralList(const ModelExpression &expression) {
  return !expression.query &&
         (expression.kind == ExprKind::ArrayConstructor || expression.kind == ExprKind::Row);
}
std::string_view trimAscii(std::string_view value) {
  while (!value.empty() && static_cast<unsigned char>(value.front()) <= 32) value.remove_prefix(1);
  while (!value.empty() && static_cast<unsigned char>(value.back()) <= 32) value.remove_suffix(1);
  return value;
}
std::size_t h2StringUnits(std::string_view value) {
  std::size_t size = 0;
  for (const unsigned char byte : value) {
    if ((byte & 0xc0) == 0x80) continue;
    size += byte < 0xf0 ? 1 : 2;
  }
  return size;
}
const char *h2TypedCellError(const ModelExpression &cell, const ModelStatement &q, const SqlType &type) {
  if (cell.kind == ExprKind::String) {
    if ((type.family == TypeFamily::Character || type.family == TypeFamily::VarCharacter) && type.length) {
      std::string_view value = cell.value;
      if (type.family == TypeFamily::Character)
        while (!value.empty() && value.back() == ' ') value.remove_suffix(1);
      if (h2StringUnits(value) > *type.length) return "string literal exceeds the declared character length";
    }
    if (type.family == TypeFamily::Boolean) {
      const auto text = asciiUpper(trimAscii(cell.value));
      const bool letters = std::all_of(text.begin(), text.end(), [](char ch) { return ch >= 'A' && ch <= 'Z'; });
      if (letters && text != "TRUE" && text != "FALSE" && text != "T" && text != "F" &&
          text != "YES" && text != "NO" && text != "Y" && text != "N")
        return "string literal cannot be converted to BOOLEAN";
    }
  }
  if (type.family != TypeFamily::Integer || !type.bits) return nullptr;
  if (cell.kind == ExprKind::TypedLiteral && cell.castType && cell.castType->name.size() == 1 &&
      asciiUpper(cell.castType->name.front()) == "JSON")
    return "JSON literal cannot be converted to INTEGER";

  const auto *literal = &cell;
  bool negative = false;
  if (cell.kind == ExprKind::Unary && cell.operands.size() == 1 &&
      (cell.value == "+" || cell.value == "-")) {
    literal = &q.expressions.at(cell.operands.front());
    if (literal->kind != ExprKind::Number) return nullptr;
    negative = cell.value == "-";
  }
  const bool string = literal->kind == ExprKind::String;
  if (!string && literal->kind != ExprKind::Number) return nullptr;
  auto text = string ? trimAscii(literal->value) : std::string_view(literal->value);
  if (!text.empty() && (text.front() == '-' || text.front() == '+')) {
    negative = text.front() == '-';
    text.remove_prefix(1);
  }
  if (text.empty() || text.find_first_not_of("0123456789") != std::string_view::npos) {
    if (string && std::all_of(text.begin(), text.end(), [](unsigned char ch) { return ch < 128; }))
      return "string literal cannot be converted to an integer";
    return nullptr;
  }
  std::uint64_t magnitude = 0;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), magnitude);
  const auto limit = std::uint64_t{1} << (*type.bits - 1);
  if (parsed.ec == std::errc::result_out_of_range || magnitude > limit || (!negative && magnitude == limit))
    return "integer literal exceeds the declared range";
  return nullptr;
}
} // namespace

void validateH2TypedTables(Compilation &c) {
  for (const auto &q : c.model.queries)
    for (const auto &table : q.tables) {
      if (!table.h2RowFunction || !h2TypedTable(table.h2RowFunction->kind)) continue;
      const auto &function = *table.h2RowFunction;
      for (std::size_t i = 0; i < function.columns.size(); ++i) {
        checkStop(c);
        const auto &column = function.columns[i];
        const auto &declaration = *column.type;
        const auto resolved = resolveDeclaredType(declaration, Dialect::H2, TypeUse::Declaration);
        if (!resolved.error.empty()) continue;
        const auto &value = q.expressions.at(function.arguments.at(i));
        std::vector<std::pair<ExprId, int>> work;
        const auto append = [&](const auto &items, int dimensions) {
          for (const auto id : items) work.emplace_back(id, dimensions);
        };
        const auto dimensions = resolved.type.arrayDimensions;
        if (h2LiteralList(value)) append(value.operands, dimensions);
        else work.emplace_back(function.arguments[i], dimensions);
        while (!work.empty()) {
          checkStop(c);
          const auto [id, remaining] = work.back();
          work.pop_back();
          const auto &cell = q.expressions.at(id);
          if (remaining > 0) {
            if (cell.kind != ExprKind::ArrayConstructor || cell.query) continue;
            const auto index = std::size_t(remaining - 1);
            if (index < declaration.h2ArrayCardinalities.size() && declaration.h2ArrayCardinalities[index] &&
                cell.operands.size() > *declaration.h2ArrayCardinalities[index]) {
              c.report(DiagnosticCode::InvalidQueryShape, cell.origin,
                       column.name + ": array literal exceeds the declared cardinality");
              continue;
            }
            append(cell.operands, remaining - 1);
          } else if (const auto error = h2TypedCellError(cell, q, resolved.type)) {
            c.report(DiagnosticCode::InvalidQueryShape, cell.origin, column.name + ": " + error);
          }
        }
      }
    }
}

Parser::DmlGrammar H2Parser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.leadingWith = false;
  return grammar;
}

Parser::DdlGrammar H2Parser::ddlGrammar() const {
  DdlGrammar grammar;
  grammar.h2 = true;
  return grammar;
}

bool H2Parser::nameToken() const {
  return !at("MINUS") && !at("QUALIFY") && !at("TOP") && Parser::nameToken();
}

ExprId H2Parser::postfix(ExprId base) {
  std::size_t depth = 0;
  while (eat("[")) {
    if (++depth >= context_.options.limits.nesting)
      fail("H2 subscript nesting limit exceeded", DiagnosticCode::ResourceLimit);
    const auto begin = context_.ast.expression(base).range.begin;
    const auto index = expression();
    expect("]");
    base = node({ExprKind::Subscript, {begin, previous().range.end},
                 std::string(1, static_cast<char>(SubscriptKind::Index)), {}, {base, index}});
  }
  return base;
}

void H2Parser::selectPrefix(SelectStatement &statement) {
  distinctOnClause(statement);
  if (!eat("TOP")) return;
  statement.limit.count = limitValue();
  statement.limit.syntax = LimitSyntax::Top;
}

void H2Parser::pagination(SelectStatement &statement) {
  if (!at("LIMIT") && !at("OFFSET") && !at("FETCH")) return;
  if (statement.limit.syntax == LimitSyntax::Top)
    fail("TOP cannot be combined with another row limit");
  if (at("LIMIT")) {
    if (at("ALL", 1)) fail("H2 LIMIT requires a row count expression");
    limitOffset(statement, true, false);
    return;
  }
  if (eat("OFFSET")) {
    statement.limit.offset = limitValue();
    statement.limit.syntax = LimitSyntax::Fetch;
    if (!eat("ROW")) eat("ROWS");
  }
  offsetFetch(statement, false);
}

ExprId H2Parser::limitValue() {
  const auto value = expression();
  requireScalar(value);
  return value;
}

void H2Parser::lockingRead(SelectStatement &statement) {
  const auto suggest = [&](std::initializer_list<const char *> keywords) {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    auto &site = *nameCompletionProbe_;
    site.keywords.insert(site.keywords.end(), keywords.begin(), keywords.end());
    site.keywordPunctuation = true;
  };
  if (!eat("FOR")) return;
  const auto start = previous().range.begin;
  suggest({"UPDATE"});
  expect("UPDATE");
  RowLockSyntax lock;
  if (eat("OF")) {
    do {
      syntaxNode();
      auto name = qualifiedName();
      if (name.size() > 2) fail("H2 FOR UPDATE OF allows at most one qualifier");
      lock.targets.push_back(std::move(name));
    } while (eat(","));
  }
  suggest({"NOWAIT", "WAIT", "SKIP LOCKED"});
  if (eat("NOWAIT")) {
    lock.wait = RowLockWait::NoWait;
  } else if (eat("SKIP")) {
    suggest({"LOCKED"});
    expect("LOCKED");
    lock.wait = RowLockWait::SkipLocked;
  } else if (eat("WAIT")) {
    if (current().kind != TokenKind::Number)
      fail("H2 WAIT requires a nonnegative numeric literal");
    std::istringstream value(current().value);
    value.imbue(std::locale::classic());
    long double seconds = 0;
    if (!(value >> seconds) || !value.eof() || seconds < 0 || seconds > 2147483.647L)
      fail("H2 WAIT must be between 0 and 2147483.647 seconds");
    lock.waitSeconds = take().value;
  }
  lock.origin = {start, previous().range.end};
  statement.rowLocks.push_back(std::move(lock));
}

std::pair<std::string, int> H2Parser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 70};
  if (at("%")) return {"%", 90};
  if (at("ILIKE")) return {"ILIKE", precedence("ILIKE")};
  return Parser::binaryOperator();
}
} // namespace navidog::sql::compiler
