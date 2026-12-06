#include "frontends.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <limits>

namespace navidog::sql::compiler {
namespace {
// Bound the work per numeric constant. The lexical form and decimal sum are
// independent of the user's locale and floating-point rounding mode.
constexpr std::size_t maxFractionDigits = 384;
using FractionDigits = std::array<unsigned, maxFractionDigits>;

bool addFraction(FractionDigits &sum, std::string_view literal) {
  if (literal.size() > maxFractionDigits) return false;
  const auto exponentAt = literal.find_first_of("eE");
  auto exponent = 0;
  if (exponentAt != std::string_view::npos) {
    auto value = literal.substr(exponentAt + 1);
    literal = literal.substr(0, exponentAt);
    if (!value.empty() && value.front() == '+') value.remove_prefix(1);
    const auto result = std::from_chars(value.data(), value.data() + value.size(), exponent);
    if (result.ec != std::errc{} || result.ptr != value.data() + value.size() ||
        exponent < -static_cast<int>(maxFractionDigits) || exponent > static_cast<int>(maxFractionDigits))
      return false;
  }
  const auto point = literal.find('.');
  const auto units = static_cast<int>(point == std::string_view::npos ? literal.size() : point) + exponent;
  bool nonzero = false;
  int position = 1 - units;
  for (const char digit : literal) {
    if (digit == '.') continue;
    if (digit < '0' || digit > '9') return false;
    if (digit != '0') {
      if (position < 0 || position >= static_cast<int>(sum.size())) return false;
      sum[static_cast<std::size_t>(position)] += digit - '0';
      nonzero = true;
    }
    ++position;
  }
  if (!nonzero) return false;
  for (auto i = sum.size() - 1; i > 0; --i) {
    sum[i - 1] += sum[i] / 10u;
    sum[i] %= 10u;
  }
  return sum.front() < 1 ||
      (sum.front() == 1 && std::all_of(sum.begin() + 1, sum.end(), [](auto digit) { return digit == 0; }));
}

bool sampleId(const ModelExpression &expression) {
  return expression.kind == ExprKind::Call && expression.value == "KEYWORD" &&
         expression.name.size() == 1 && asciiUpper(expression.name.front()) == "SAMPLEID";
}
}

void TeradataParser::sampleKeywords(std::initializer_list<const char *> words) {
  if (completionNameAhead())
    nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), words.begin(), words.end());
}

bool TeradataParser::customAliasBoundary() const {
  return at("SAMPLE");
}

ExprId TeradataParser::specializedValue() {
  if (!at("SAMPLEID") || at(".", 1)) return 0;
  const auto spelling = take();
  if (at("(")) fail("Teradata SAMPLEID is a keyword expression without parentheses");
  return node({ExprKind::Call, spelling.range, "KEYWORD",
               {{context_.ast.intern("SAMPLEID"), false, spelling.range}}, {}});
}

void TeradataParser::sampleAmounts(TeradataSample::Group &group) {
  const auto failAmount = [&](const Token &token, std::string message) {
    context_.report(DiagnosticCode::InvalidQueryShape, token.range, std::move(message));
    throw ParseFailure{};
  };
  FractionDigits subtotal{};
  do {
    syntaxNode();
    if (group.amounts.size() == 16)
      fail("Teradata allows at most 16 samples in each stratum", DiagnosticCode::InvalidQueryShape);
    if (current().kind != TokenKind::Number)
      fail("Teradata SAMPLE requires an unsigned integer count or fraction literal");
    auto token = take();
    const auto fraction = token.value.find_first_of(".eE") != std::string::npos;
    const auto kind = fraction ? TeradataSampleAmountKind::Fraction : TeradataSampleAmountKind::Count;
    if (!group.amounts.empty() && kind != group.kind)
      failAmount(token, "Teradata cannot mix count and fraction samples in the same stratum");
    group.kind = kind;
    if (fraction) {
      if (!addFraction(subtotal, token.value))
        failAmount(token, "Teradata SAMPLE fractions must be positive and their sum cannot exceed 1");
    } else {
      std::int64_t count = 0;
      const auto result = std::from_chars(token.value.data(), token.value.data() + token.value.size(), count);
      if (result.ec != std::errc{} || result.ptr != token.value.data() + token.value.size() || count <= 0)
        failAmount(token, "Teradata SAMPLE count must be a positive integer in the BIGINT range");
    }
    group.amounts.push_back({std::move(token.value), token.range});
  } while (eat(","));
  group.origin.end = previous().range.end;
}

void TeradataParser::selectAfterBody(SelectStatement &query) {
  if (!query.limit.count && query.groupingSets.empty()) sampleKeywords({"SAMPLE"});
  if (!eat("SAMPLE")) return;
  auto sample = std::make_shared<TeradataSample>();
  sample->origin.begin = previous().range.begin;
  if (query.limit.count || !query.groupingSets.empty())
    fail("Teradata SAMPLE cannot be combined with TOP or extended GROUP BY in the same query block",
         DiagnosticCode::InvalidQueryShape);
  sampleKeywords({"WITH REPLACEMENT", "RANDOMIZED ALLOCATION", "WHEN"});
  if (eat("WITH")) {
    expect("REPLACEMENT");
    sample->withReplacement = true;
  }
  sampleKeywords({"RANDOMIZED ALLOCATION", "WHEN"});
  if (eat("RANDOMIZED")) {
    expect("ALLOCATION");
    sample->randomizedAllocation = true;
  }
  if (at("WHEN")) {
    sample->stratified = true;
    do {
      take();
      syntaxNode();
      TeradataSample::Group condition;
      condition.origin.begin = previous().range.begin;
      condition.predicate = expression();
      requireScalar(condition.predicate);
      expect("THEN");
      sampleAmounts(condition);
      sample->groups.push_back(std::move(condition));
      sampleKeywords({"WHEN", "ELSE", "END"});
    } while (at("WHEN"));
    if (eat("ELSE")) {
      auto &fallback = sample->groups.emplace_back();
      fallback.origin.begin = previous().range.begin;
      sampleAmounts(fallback);
    }
    expect("END");
  } else {
    auto &group = sample->groups.emplace_back();
    group.origin.begin = current().range.begin;
    sampleAmounts(group);
  }
  sample->origin.end = previous().range.end;
  query.teradataSample = std::move(sample);
}

void validateTeradataSamples(Compilation &c) {
  std::vector<bool> setOperands(c.model.queries.size());
  std::vector<bool> predicateSubqueries(c.model.queries.size());
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.setOperation) {
      setOperands[query.setOperation->left - 1] = true;
      setOperands[query.setOperation->right - 1] = true;
    }
    std::vector<ExprId> work{query.where, query.having, query.qualify};
    for (const auto &relation : query.relations) work.push_back(relation.condition);
    std::vector<bool> visited(query.expressions.size());
    while (!work.empty()) {
      checkStop(c);
      const auto id = work.back();
      work.pop_back();
      if (!id || visited[id]) continue;
      visited[id] = true;
      const auto &value = query.expressions.at(id);
      if (value.query) predicateSubqueries[value.query - 1] = true;
      if (query.teradataSample && sampleId(value))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "Teradata SAMPLEID is unavailable in predicates evaluated before sampling");
      work.insert(work.end(), value.operands.begin(), value.operands.end());
    }
  }
  for (std::size_t i = 0; i < c.model.queries.size(); ++i) {
    checkStop(c);
    const auto &query = c.model.queries[i];
    if (!query.teradataSample) {
      for (const auto &value : query.expressions)
        if (sampleId(value))
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "Teradata SAMPLEID requires a SAMPLE clause in the same query block");
      continue;
    }
    const auto &sample = *query.teradataSample;
    if (query.setOperation || setOperands[i] || predicateSubqueries[i])
      c.report(DiagnosticCode::InvalidQueryShape, sample.origin,
               "Teradata SAMPLE is unavailable on set operands and predicate subqueries");
    for (const auto &group : sample.groups) {
      if (!group.predicate) continue;
      const auto &value = query.expressions.at(group.predicate);
      const auto &type = c.model.types.get(value.sqlType);
      if (type.arrayDimensions || (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null &&
                                   type.family != TypeFamily::Boolean))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Teradata SAMPLE WHEN requires a predicate");
    }
  }
}
} // namespace navidog::sql::compiler
