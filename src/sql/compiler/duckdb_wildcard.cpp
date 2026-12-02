#include "parser.hpp"
#include <algorithm>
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
    if (at("LAMBDA"))
      fail("DuckDB COLUMNS with an inline lambda needs lambda scope and expansion",
           DiagnosticCode::UnsupportedSyntax);
    const auto selected = expression();
    const auto &argument = context_.ast.expression(selected);
    if (argument.kind == ExprKind::String) {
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
} // namespace navidog::sql::compiler
