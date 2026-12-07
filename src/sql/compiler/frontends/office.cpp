#include "frontends.hpp"

#include <array>
#include <charconv>

namespace quesail::sql::compiler {
namespace {
bool possibleAccessDateTime(std::string_view value) {
  const auto begin = value.find_first_not_of(" \t");
  if (begin == std::string_view::npos || value.find_first_of("\r\n") != std::string_view::npos) return false;
  value.remove_prefix(begin);
  const auto date = value.substr(0, value.find_first_of(" T\t"));
  const auto first = date.find_first_of("/-");
  if (first == std::string_view::npos)
    return value.find(':') != std::string_view::npos ||
           (value.find_first_of("0123456789") != std::string_view::npos &&
            value.find_first_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string_view::npos);

  const char separator = date[first];
  const auto second = date.find(separator, first + 1);
  if (second == std::string_view::npos)
    return value.find_first_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string_view::npos;
  const std::array<std::string_view, 3> parts{date.substr(0, first), date.substr(first + 1, second - first - 1),
                                              date.substr(second + 1)};
  std::array<unsigned, 3> values{};
  for (std::size_t i = 0; i < parts.size(); ++i) {
    const auto part = parts[i];
    const auto parsed = std::from_chars(part.data(), part.data() + part.size(), values[i]);
    if (parsed.ec != std::errc{} || parsed.ptr != part.data() + part.size()) {
      // Month names and other regional formats are interpreted by the driver.
      return date.find_first_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ") != std::string_view::npos;
    }
  }
  const bool yearFirst = parts.front().size() == 4;
  const std::size_t yearIndex = yearFirst ? 0 : 2;
  const unsigned year = values[yearIndex];
  if (year > 9999) return false;
  constexpr std::array<unsigned, 12> days{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = parts[yearIndex].size() < 4 || (year % 4 == 0 && (year % 100 != 0 || year % 400 == 0));
  const auto possible = [&](unsigned month, unsigned day) {
    return month && month <= 12 && day && day <= days[month - 1] + (month == 2 && leap ? 1u : 0u);
  };
  // ISO syntax fixes the order. Regional slash dates can be month-first or day-first.
  return yearFirst ? possible(values[1], values[2]) :
      possible(values[0], values[1]) || possible(values[1], values[0]);
}
} // namespace

Parser::DmlGrammar AccessParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  grammar.multiValues = false;
  grammar.leadingWith = false;
  grammar.naturalUsing = false;
  return grammar;
}

void AccessParser::selectBeforeQuantifier(SelectStatement &query) {
  query.accessDistinctRow = eat("DISTINCTROW");
  if (query.accessDistinctRow && (at("ALL") || at("DISTINCT")))
    fail("Access DISTINCTROW requires its own SELECT predicate");
}

void AccessParser::selectPrefix(SelectStatement &query) {
  if (!eat("TOP")) return;
  if (query.accessDistinctRow) fail("Access DISTINCTROW cannot be combined with TOP");
  if (current().kind != TokenKind::Number || current().value.find_first_not_of("0123456789") != std::string::npos)
    fail("Access TOP requires an unsigned integer");
  const auto count = take();
  query.limit.count = node({ExprKind::Number, count.range, count.value, {}, {}});
  query.limit.syntax = LimitSyntax::Top;
  if (eat("PERCENT")) query.limit.unit = RowLimitUnit::Percent;
}

void AccessParser::queryTail(SelectStatement &query) {
  if (query.limit.syntax == LimitSyntax::Top && !query.orderBy.empty()) query.limit.withTies = true;
}

ExprId AccessParser::specializedValue() {
  if (current().kind != TokenKind::AccessDateTime) return 0;
  if (!possibleAccessDateTime(current().value))
    fail("invalid Access date or time literal", DiagnosticCode::InvalidQueryShape);
  const auto literal = take();
  Expr value{ExprKind::TypedLiteral, literal.range, literal.value, {}, {}};
  auto type = std::make_shared<BasicTypeSpec<QualifiedName>>();
  type->name.push_back({context_.ast.intern("DATETIME"), false, literal.range});
  type->origin = literal.range;
  value.castType = std::move(type);
  return node(std::move(value));
}

std::pair<std::string, int> AccessParser::binaryOperator() const {
  if (at("&")) return {"&", 65};
  return Parser::binaryOperator();
}

bool InterSystemsParser::nameToken() const {
  return !at("%NOLOCK") && Parser::nameToken();
}

void InterSystemsParser::selectBeforeQuantifier(SelectStatement &query) {
  if (eat("%NOLOCK")) query.irisNoLock = previous().range;
}

void InterSystemsParser::selectPrefix(SelectStatement &query) {
  if (query.distinct && eat("BY")) {
    const auto begin = previous().range.begin;
    expect("(");
    do {
      if (query.distinctOn.size() >= context_.options.limits.columnsPerQuery)
        fail("InterSystems DISTINCT BY key exceeds the column limit", DiagnosticCode::ResourceLimit);
      const auto key = expression();
      requireScalar(key);
      query.distinctOn.push_back(key);
    } while (eat(","));
    expect(")");
    query.irisDistinctBy = SourceRange{begin, previous().range.end};
  }
  if (!eat("TOP")) return;
  query.limit.syntax = LimitSyntax::Top;
  if (!eat("ALL")) query.limit.count = limitValue();
}

void InterSystemsParser::pagination(SelectStatement &query) {
  if (context_.dialect == Dialect::Cache) return;
  if (query.limit.syntax == LimitSyntax::Top && (at("LIMIT") || at("OFFSET") || at("FETCH")))
    fail("InterSystems IRIS TOP cannot be combined with another row limit", DiagnosticCode::InvalidQueryShape);
  if (at("LIMIT")) {
    limitOffset(query, false, false);
    return;
  }
  if (eat("OFFSET")) {
    query.limit.offset = limitValue();
    query.limit.syntax = LimitSyntax::Fetch;
    if (!eat("ROW")) eat("ROWS");
  }
  if (at("FETCH") && !(at("FIRST", 1) || at("NEXT", 1))) {
    take();
    query.limit.count = limitValue();
    query.limit.syntax = LimitSyntax::Fetch;
    return;
  }
  offsetFetch(query, false);
  if (query.limit.withTies)
    fail("InterSystems IRIS FETCH requires ONLY", DiagnosticCode::InvalidQueryShape);
}

std::pair<std::string, int> InterSystemsParser::binaryOperator() const {
  if (at("%STARTSWITH")) return {"%STARTSWITH", precedence("LIKE")};
  if (at("[")) return {"[", precedence("LIKE")};
  return Parser::binaryOperator();
}
} // namespace quesail::sql::compiler
