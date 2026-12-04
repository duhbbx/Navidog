#include "frontends.hpp"
#include <algorithm>

namespace navidog::sql::compiler {

Parser::DmlGrammar TrinoParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  grammar.defaultExpression = false;
  grammar.leadingWith = false;
  return grammar;
}

std::pair<std::string, int> TrinoParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 70};
  if (at("%")) return {"%", 90};
  return Parser::binaryOperator();
}

void TrinoParser::pagination(SelectStatement &query) {
  const auto offer = [&](std::initializer_list<const char *> keywords) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
  };
  if (query.limit.syntax != LimitSyntax::None && (at("OFFSET") || at("LIMIT") || at("FETCH")))
    fail("a second row limit requires an outer Trino query");
  offer({"OFFSET", "LIMIT", "FETCH FIRST", "FETCH NEXT"});
  if (eat("OFFSET")) {
    query.limit.offset = limitValue();
    query.limit.syntax = LimitSyntax::Fetch;
    if (!eat("ROW")) eat("ROWS");
    offer({"LIMIT", "FETCH FIRST", "FETCH NEXT"});
  }
  if (eat("LIMIT")) {
    offer({"ALL"});
    if (!eat("ALL")) query.limit.count = limitValue();
    query.limit.syntax = LimitSyntax::LimitOffset;
    if (at("OFFSET")) fail("Trino OFFSET must precede LIMIT");
  } else {
    offsetFetch(query, false);
  }
}

bool TrinoParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || type.name.front().quoted)
    return false;
  const auto name = asciiUpper(context_.ast.identifier(type.name.front().identifier));
  if (name != "ARRAY" && name != "MAP" && name != "ROW") return false;
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("Trino structured type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting {
    std::size_t &depth;
    explicit Nesting(std::size_t &value) : depth(value) { ++depth; }
    ~Nesting() { --depth; }
  } nesting(depth_);
  const auto begin = type.origin.begin;
  expect("(");
  if (name != "ARRAY") {
    using Structured = BasicTypeSpec<QualifiedName>::Structured;
    auto structure = std::make_shared<Structured>();
    if (name == "MAP") {
      structure->kind = StructuredTypeKind::Map;
      structure->fields.push_back(typeSpec());
      expect(",");
      structure->fields.push_back(typeSpec());
    } else {
      structure->kind = StructuredTypeKind::Row;
      do {
        if (structure->fields.size() >= context_.options.limits.columnsPerQuery)
          fail("Trino ROW field limit exceeded", DiagnosticCode::ResourceLimit);
        auto &field = structure->names.emplace_back();
        const auto next = cursor_ + 1 < tokens_.size() ? tokens_[cursor_ + 1].kind : TokenKind::End;
        const bool typeModifier = (at("DOUBLE") && at("PRECISION", 1)) ||
            ((at("TIME") || at("TIMESTAMP")) && (at("WITH", 1) || at("WITHOUT", 1))) ||
            ((at("CHAR") || at("CHARACTER")) && at("VARYING", 1));
        if (nameToken() && !typeModifier && (next == TokenKind::Word || next == TokenKind::Identifier))
          field.push_back(namePart());
        structure->fields.push_back(typeSpec());
      } while (eat(","));
    }
    expect(")");
    type.structured = std::move(structure);
    return true;
  }
  std::size_t dimensions = 1;
  while (at("ARRAY") && at("(", 1)) {
    if (++dimensions + depth_ > 33 || dimensions + depth_ - 1 > context_.options.limits.nesting)
      fail("Trino ARRAY type nesting limit exceeded", DiagnosticCode::ResourceLimit);
    take();
    take();
  }
  auto element = typeSpec();
  for (std::size_t i = 0; i < dimensions; ++i) expect(")");
  element.arrayDimensions += static_cast<int>(dimensions);
  if (element.arrayDimensions > 32)
    fail("Trino ARRAY type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  element.origin.begin = begin;
  type = std::move(element);
  return true;
}

bool TrinoParser::dialectRowSourceAhead() const {
  return at("UNNEST") && at("(", 1);
}

TableSource TrinoParser::dialectRowSource() {
  const auto begin = take().range.begin;
  expect("(");
  TableSource source;
  auto &unnest = source.trinoUnnest.emplace();
  do {
    if (unnest.arguments.size() >= context_.options.limits.columnsPerQuery)
      fail("Trino UNNEST argument limit exceeded", DiagnosticCode::ResourceLimit);
    const auto argument = expression();
    requireScalar(argument);
    unnest.arguments.push_back(argument);
  } while (eat(","));
  expect(")");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"WITH ORDINALITY", "AS"};
  if (eat("WITH")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"ORDINALITY"};
    expect("ORDINALITY");
    unnest.withOrdinality = true;
  }
  unnest.origin = {begin, previous().range.end};
  source.alias = alias(true);
  if (source.alias && eat("(")) {
    do {
      if (source.columnAliases.size() >= context_.options.limits.columnsPerQuery)
        fail("Trino UNNEST column alias limit exceeded", DiagnosticCode::ResourceLimit);
      source.columnAliases.push_back(namePart());
    } while (eat(","));
    expect(")");
  }
  source.range = {begin, previous().range.end};
  return source;
}

bool trinoMapConstructor(const ModelExpression &expression) {
  return expression.kind == ExprKind::Call && expression.name.size() == 1 &&
      (expression.nameQuoted.empty() || !expression.nameQuoted.front()) &&
      asciiUpper(expression.name.front()) == "MAP" &&
      (expression.operands.empty() || expression.operands.size() == 2);
}

SqlType trinoOrdinalityType() {
  SqlType type;
  type.family = TypeFamily::Integer;
  type.bits = 64;
  type.unsignedInteger = false;
  type.nullability = Nullability::Nullable; // An outer join on UNNEST can null-pad this field.
  return type;
}

std::vector<ColumnDefinition> trinoUnnestFields(const SqlType &argument) {
  std::vector<ColumnDefinition> result;
  const auto append = [&](std::string name, SqlType type) {
    type.nullability = Nullability::Nullable;
    const auto category = valueCategory(type);
    result.push_back({std::move(name), category, std::make_shared<const SqlType>(std::move(type))});
  };
  if (argument.structured &&
      ((argument.arrayDimensions == 1 && argument.structured->kind == StructuredTypeKind::Row) ||
       (!argument.arrayDimensions && argument.structured->kind == StructuredTypeKind::Map))) {
    const auto &structure = *argument.structured;
    for (std::size_t i = 0; i < structure.fields.size(); ++i)
      append(i < structure.names.size() ? structure.names[i] : std::string{}, structure.fields[i]);
  } else if (argument.arrayDimensions > 0) {
    auto element = argument;
    --element.arrayDimensions;
    append({}, std::move(element));
  }
  return result;
}

ExprId TrinoParser::postfix(ExprId base) {
  std::size_t depth = 0;
  while (eat("[")) {
    if (++depth >= context_.options.limits.nesting)
      fail("Trino subscript nesting limit exceeded", DiagnosticCode::ResourceLimit);
    const auto begin = context_.ast.expression(base).range.begin;
    const auto index = expression();
    requireScalar(index);
    expect("]");
    base = node({ExprKind::Subscript, {begin, previous().range.end},
                 std::string(1, static_cast<char>(SubscriptKind::Index)), {}, {base, index}});
  }
  return base;
}

} // namespace navidog::sql::compiler
