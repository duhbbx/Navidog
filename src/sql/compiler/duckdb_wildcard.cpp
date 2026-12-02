#include "parser.hpp"
#include <algorithm>
#include <charconv>
#include <variant>
#include <map>

namespace navidog::sql::compiler {
void Parser::duckDbWildcardModifiers(Projection &projection, bool nested) {
  struct Target {
    std::vector<std::string> name;
    std::string_view keyword;
  };
  std::map<std::string, std::vector<Target>> targets;
  const auto record = [&](const QualifiedName &name, std::string_view keyword) {
    std::vector<std::string> folded;
    for (const auto &part : name)
      folded.push_back(asciiUpper(context_.ast.identifier(part.identifier)));
    auto &sameName = targets[folded.back()];
    for (const auto &other : sameName) {
      checkStop(context_);
      const auto length = std::min(other.name.size(), folded.size());
      if (!std::equal(folded.rbegin(), folded.rbegin() + length, other.name.rbegin())) continue;
      const auto message = other.keyword == keyword
          ? "duplicate DuckDB " + std::string(keyword) + " source column"
          : "DuckDB wildcard column cannot appear in both " + std::string(other.keyword) + " and " +
                std::string(keyword);
      context_.report(DiagnosticCode::ExpectedToken, {name.front().range.begin, name.back().range.end}, message);
      throw ParseFailure{};
    }
    sameName.push_back({std::move(folded), keyword});
  };
  const auto offer = [&](std::initializer_list<const char *> options) {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    auto &site = *nameCompletionProbe_;
    site.keywords.assign(options.begin(), options.end());
    if (nested && !site.keywords.empty() && site.keywords.back() == "FROM")
      site.keywords.back() = ")";
    site.keywordPunctuation = true;
  };
  const auto items = [&](auto parse, bool parenthesizedExpression = false) {
    const bool list = !parenthesizedExpression && eat("(");
    std::size_t count = 0;
    do {
      syntaxNode();
      if (++count > context_.options.limits.columnsPerQuery)
        fail("DuckDB wildcard modifier column limit exceeded", DiagnosticCode::ResourceLimit);
      parse();
    } while (list && eat(","));
    if (list) expect(")");
  };
  offer({"EXCLUDE", "REPLACE", "RENAME", "FROM"});
  if (eat("EXCLUDE")) {
    projection.exclusionKeyword = previous().range;
    items([&] {
      auto name = qualifiedName();
      record(name, "EXCLUDE");
      projection.excludedColumns.push_back(std::move(name));
    });
    offer({"REPLACE", "RENAME", "FROM"});
  }
  if (eat("REPLACE")) {
    projection.replacementKeyword = previous().range;
    bool parenthesizedExpression = false;
    if (at("(")) {
      std::size_t depth = 0;
      for (auto i = cursor_; i < tokens_.size(); ++i) {
        if ((i & 255u) == 0) checkStop(context_);
        if (tokens_[i].kind != TokenKind::Symbol) continue;
        if (tokens_[i].value == "(") ++depth;
        else if (tokens_[i].value == ")" && --depth == 0) {
          parenthesizedExpression = at("AS", i + 1 - cursor_);
          break;
        }
      }
    }
    items([&] {
      const auto value = expression();
      requireScalar(value);
      offer({"AS"});
      expect("AS");
      const auto target = namePart();
      record({target}, "REPLACE");
      projection.replacements.push_back({value, target, target.range});
    }, parenthesizedExpression);
    offer({"RENAME", "FROM"});
  }
  if (eat("RENAME")) {
    projection.renameKeyword = previous().range;
    items([&] {
      auto source = qualifiedName();
      const auto begin = source.front().range.begin;
      record(source, "RENAME");
      offer({"AS"});
      expect("AS");
      const auto target = namePart();
      projection.renames.push_back({std::move(source), target, {begin, target.range.end}});
    });
    offer({"FROM"});
  }
  if (at("EXCLUDE") || at("REPLACE") || at("RENAME"))
    fail("DuckDB wildcard modifiers must appear once in EXCLUDE, REPLACE, RENAME order");
}
ExprId Parser::duckDbColumnSelector() {
  using Kind = DuckDbColumnSelectionKind;
  using Completion = DuckDbColumnCompletion;
  const auto name = take();
  expect("(");
  DuckDbColumnSelection<Projection> syntax;
  std::vector<ExprId> operands;
  const auto note = [&](Completion completion) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->duckDbColumns = completion;
    for (const auto &literal : syntax.literals)
      nameCompletionProbe_->duckDbSelectedColumns.push_back(literal.value);
  };
  // DuckDB accepts harmless parentheses around a selection argument.
  std::size_t wrappers = 0;
  while (eat("(")) {
    if (++wrappers >= context_.options.limits.nesting)
      fail("DuckDB COLUMNS nesting limit exceeded", DiagnosticCode::ResourceLimit);
  }
  note(Completion::Argument);
  if (eat("[")) {
    syntax.kind = Kind::Names;
    if (!at("]")) {
      do {
        if (at("]")) break; // DuckDB lists permit a trailing comma.
        note(Completion::NameList);
        if (syntax.literals.size() >= context_.options.limits.columnsPerQuery)
          fail("DuckDB COLUMNS name-list limit exceeded", DiagnosticCode::ResourceLimit);
        if (current().kind != TokenKind::String)
          fail("DuckDB COLUMNS name lists require string literals");
        auto literal = take();
        syntax.literals.push_back({std::move(literal.value), literal.range});
      } while (eat(","));
    }
    expect("]");
  } else {
    const auto selected = [&] {
      if (!duckDbLambdaAhead()) return expression();
      struct Restore {
        bool &value;
        bool previous;
        ~Restore() { value = previous; }
      } restore{duckDbColumnLambdaBody_, duckDbColumnLambdaBody_};
      duckDbColumnLambdaBody_ = true;
      return duckDbLambda();
    }();
    const auto &argument = context_.ast.expression(selected);
    if (argument.kind == ExprKind::DuckDbLambda) {
      syntax.kind = Kind::Lambda;
      operands.push_back(selected);
    } else if (argument.kind == ExprKind::String) {
      syntax.kind = Kind::Regex;
      syntax.literals.push_back({argument.value, argument.range});
    } else if (argument.kind == ExprKind::Star) {
      if (!argument.name.empty())
        for (auto part = argument.name.begin(); part != argument.name.end() - 1; ++part)
          syntax.qualifierSpelling.push_back(context_.ast.identifier(part->identifier));
      auto wildcard = std::make_shared<Projection>();
      wildcard->expression = selected;
      duckDbWildcardModifiers(*wildcard, true);
      operands.push_back(selected);
      for (const auto &replacement : wildcard->replacements) operands.push_back(replacement.expression);
      syntax.wildcard = std::move(wildcard);
    } else {
      syntax.kind = Kind::Computed;
      operands.push_back(selected);
    }
  }
  for (std::size_t i = 0; i < wrappers; ++i) expect(")");
  expect(")");
  Expr result{ExprKind::Call, {name.range.begin, previous().range.end}, "",
              {{context_.ast.intern(name.value), false, name.range}}, std::move(operands)};
  result.duckDbColumns = std::make_shared<const DuckDbColumnSelection<Projection>>(std::move(syntax));
  return node(std::move(result));
}

namespace {
using SelectorValue = std::variant<std::monostate, bool, std::int64_t, std::string_view>;

std::optional<bool> columnLike(std::string_view name, std::string_view pattern, bool insensitive) {
  if (pattern.size() > 256 || name.size() > 1024 || pattern.find('_') != std::string_view::npos) return {};
  std::string foldedName, foldedPattern;
  if (insensitive) {
    const auto nonAscii = [](unsigned char ch) { return ch >= 128; };
    if (std::any_of(name.begin(), name.end(), nonAscii) || std::any_of(pattern.begin(), pattern.end(), nonAscii)) return {};
    foldedName = asciiUpper(name);
    foldedPattern = asciiUpper(pattern);
    name = foldedName;
    pattern = foldedPattern;
  }
  const auto firstWildcard = pattern.find('%');
  if (firstWildcard == std::string_view::npos) return name == pattern;
  const auto prefix = pattern.substr(0, firstWildcard);
  const auto suffix = pattern.substr(pattern.rfind('%') + 1);
  if (name.size() < prefix.size() + suffix.size() || name.substr(0, prefix.size()) != prefix ||
      name.substr(name.size() - suffix.size()) != suffix) return false;
  auto remaining = name.substr(prefix.size(), name.size() - prefix.size() - suffix.size());
  auto fragments = pattern.substr(firstWildcard);
  while (!fragments.empty()) {
    fragments.remove_prefix(1);
    const auto next = fragments.find('%');
    if (next == std::string_view::npos) break;
    const auto fragment = fragments.substr(0, next);
    const auto found = remaining.find(fragment);
    if (found == std::string_view::npos) return false;
    remaining.remove_prefix(found + fragment.size());
    fragments.remove_prefix(next);
  }
  return true;
}

struct ColumnSelectorEvaluation {
  const ModelStatement &query;
  std::uint32_t nameSymbol, indexSymbol;
  std::string_view name;
  std::int64_t index;
  std::size_t &budget;

  std::optional<SelectorValue> evaluate(ExprId id, std::size_t depth = 0) {
    if (!budget || depth == 24) return {};
    --budget;
    const auto &e = query.expressions.at(id);
    const auto child = [&](std::size_t at) { return evaluate(e.operands.at(at), depth + 1); };
    if (e.kind == ExprKind::Null) return std::monostate{};
    if (e.kind == ExprKind::Boolean) return asciiUpper(e.value) == "TRUE";
    if (e.kind == ExprKind::String) return std::string_view(e.value);
    if (e.kind == ExprKind::Name && e.name.size() == 1 && e.duckDbLambdaSymbol) {
      if (e.duckDbLambdaSymbol == nameSymbol) return name;
      if (e.duckDbLambdaSymbol == indexSymbol) return index;
    }
    if (e.kind == ExprKind::Number) {
      std::int64_t value = 0;
      const auto end = e.value.data() + e.value.size();
      const auto decoded = std::from_chars(e.value.data(), end, value);
      if (decoded.ec == std::errc{} && decoded.ptr == end) return value;
    }
    if (e.kind == ExprKind::IsNull || (e.kind == ExprKind::Unary && e.value == "NOT")) {
      const auto operand = child(0);
      if (!operand) return {};
      const bool isNull = std::holds_alternative<std::monostate>(*operand);
      if (e.kind == ExprKind::IsNull) return isNull != (e.value == "IS NOT NULL");
      if (isNull) return std::monostate{};
      if (const auto *value = std::get_if<bool>(&*operand)) return !*value;
    }
    if (e.kind == ExprKind::In && !e.query) {
      const auto lhs = child(0);
      if (!lhs || std::holds_alternative<std::monostate>(*lhs)) return {};
      for (std::size_t i = 1; i < e.operands.size(); ++i) {
        const auto rhs = child(i);
        if (!rhs || lhs->index() != rhs->index()) return {};
        if (*lhs == *rhs) return e.value != "NOT IN";
      }
      return e.value == "NOT IN";
    }
    if (e.kind == ExprKind::Binary && e.operands.size() == 2) {
      const auto lhs = child(0), rhs = child(1);
      if (!lhs || !rhs || lhs->index() != rhs->index()) return {};
      if (std::holds_alternative<std::monostate>(*lhs)) return std::monostate{};
      if (e.value == "=") return *lhs == *rhs;
      if (e.value == "<>" || e.value == "!=") return *lhs != *rhs;
      if (e.value == "<") return *lhs < *rhs;
      if (e.value == "<=") return *lhs <= *rhs;
      if (e.value == ">") return *lhs > *rhs;
      if (e.value == ">=") return *lhs >= *rhs;
      if (const auto *a = std::get_if<bool>(&*lhs)) {
        const auto b = std::get<bool>(*rhs);
        if (e.value == "AND") return *a && b;
        if (e.value == "OR") return *a || b;
      }
      if (const auto *a = std::get_if<std::int64_t>(&*lhs)) {
        const auto b = std::get<std::int64_t>(*rhs);
        if (e.value == "%" && *a >= 0 && b > 0) return *a % b;
      }
      if (const auto *a = std::get_if<std::string_view>(&*lhs)) {
        const bool insensitive = e.value == "ILIKE" || e.value == "NOT ILIKE";
        if (insensitive || e.value == "LIKE" || e.value == "NOT LIKE") {
          const auto matched = columnLike(*a, std::get<std::string_view>(*rhs), insensitive);
          if (matched) return *matched != (e.value == "NOT LIKE" || e.value == "NOT ILIKE");
        }
      }
    }
    return {};
  }
};
} // namespace

std::optional<bool> duckDbColumnLambdaMatches(const ModelStatement &query, ExprId id,
                                               std::string_view name, std::size_t index, std::size_t &budget) {
  const auto &lambda = query.expressions.at(id);
  const auto &params = *lambda.duckDbLambda;
  if (params.empty() || params.size() > 2) return {};
  ColumnSelectorEvaluation evaluator{query, params.front().symbol, params.size() == 2 ? params.back().symbol : 0,
                                     name, static_cast<std::int64_t>(index), budget};
  const auto result = evaluator.evaluate(lambda.operands.front());
  if (!result) return {};
  if (const auto *match = std::get_if<bool>(&*result)) return *match;
  if (const auto *number = std::get_if<std::int64_t>(&*result)) return *number != 0;
  if (std::holds_alternative<std::monostate>(*result)) return false;
  return {};
}
} // namespace navidog::sql::compiler
