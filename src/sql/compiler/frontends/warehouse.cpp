#include "frontends.hpp"
#include <algorithm>

namespace navidog::sql::compiler {
Parser::DmlGrammar WarehouseSqlParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.updateFrom = context_.options.extension == SqlExtension::BigQuery;
  grammar.defaultValues = false;
  return grammar;
}

bool SparkSqlParser::nameToken() const {
  if ((at("CLUSTER") || at("DISTRIBUTE") || at("SORT")) && at("BY", 1)) return false;
  if (at("KEY") || at("VALUE") || at("RANGE")) return true;
  return Parser::nameToken();
}

std::pair<std::string, int> SparkSqlParser::binaryOperator() const {
  if (at("<=>")) return {"<=>", precedence("=")};
  if (at("%") || at("DIV")) return {asciiUpper(current().value), 90};
  return Parser::binaryOperator();
}

void SparkSqlParser::queryTail(SelectStatement &query) {
  if (at("DISTRIBUTE") || at("SORT") || at("CLUSTER")) {
    if (!query.orderBy.empty() || query.sparkPartitioning)
      fail("ORDER BY and partition ordering cannot share one query tail", DiagnosticCode::InvalidQueryShape);
    const auto begin = current().range.begin;
    auto partition = std::make_shared<SparkPartitioning>();
    partition->cluster = eat("CLUSTER");
    if (partition->cluster || eat("DISTRIBUTE")) {
      expect("BY");
      do {
        if (partition->keys.size() >= context_.options.limits.columnsPerQuery)
          fail("partition key limit exceeded", DiagnosticCode::ResourceLimit);
        const auto key = expression();
        requireScalar(key);
        partition->keys.push_back(key);
      } while (eat(","));
    }
    if (!partition->cluster && eat("SORT")) {
      expect("BY");
      do {
        if (partition->localOrder.size() >= context_.options.limits.columnsPerQuery)
          fail("local sort key limit exceeded", DiagnosticCode::ResourceLimit);
        partition->localOrder.push_back(orderItem());
      } while (eat(","));
    }
    if (at("CLUSTER") || at("DISTRIBUTE") || at("SORT") || at("ORDER"))
      fail("conflicting query distribution or sorting clauses", DiagnosticCode::InvalidQueryShape);
    partition->origin = {begin, previous().range.end};
    query.sparkPartitioning = std::move(partition);
  }
  limitOffset(query, false, false);
}

bool GoogleSqlParser::nameToken() const {
  return at("VALUE") || at("OFFSET") || Parser::nameToken();
}

bool GoogleSqlParser::dialectRowSourceAhead() const {
  return at("UNNEST") && at("(", 1);
}

ExprId Parser::googleSqlUnnestArgument() {
  expect("UNNEST");
  expect("(");
  if (at(")")) fail("GoogleSQL UNNEST requires one array expression");
  const auto argument = expression();
  requireScalar(argument);
  if (at(",")) fail("GoogleSQL UNNEST takes exactly one array expression");
  expect(")");
  return argument;
}

void GoogleSqlParser::unnestOffset(BasicGoogleSqlUnnest<NamePart> &unnest) {
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"WITH OFFSET"};
  if (at("WITH") && at("OFFSET", 1)) {
    take();
    take();
    unnest.withOffset = true;
    unnest.offsetAlias = alias(true);
  }
}

TableSource GoogleSqlParser::dialectRowSource() {
  const auto begin = current().range.begin;
  auto unnest = std::make_shared<BasicGoogleSqlUnnest<NamePart>>();
  unnest->expression = googleSqlUnnestArgument();
  TableSource source;
  source.alias = alias(true);
  unnestOffset(*unnest);
  source.range = unnest->origin = {begin, previous().range.end};
  source.googleSqlUnnest = std::move(unnest);
  return source;
}

void GoogleSqlParser::implicitRowSource(TableSource &source, const std::unordered_set<std::string> &aliases) {
  if (source.googleSqlUnnest) return;
  const bool offset = at("WITH") && at("OFFSET", 1);
  if (source.name.size() >= 2) {
    const auto &first = source.name.front();
    const auto spelling = context_.source.slice(first.range);
    // Splitting a quoted BigQuery table path does not make its first component a range variable.
    const bool quotedTablePath = first.quoted && !spelling.empty() && spelling.front() != '`';
    if (!quotedTablePath && aliases.count(asciiUpper(context_.ast.identifier(first.identifier)))) {
      auto unnest = std::make_shared<BasicGoogleSqlUnnest<NamePart>>();
      unnest->implicit = true;
      const SourceRange path{first.range.begin, source.name.back().range.end};
      if (!source.alias) source.alias = source.name.back();
      unnest->expression = node({ExprKind::Name, path, {}, std::move(source.name), {}});
      source.name.clear();
      unnestOffset(*unnest);
      source.range.end = previous().range.end;
      unnest->origin = source.range;
      source.googleSqlUnnest = std::move(unnest);
      return;
    }
  }
  if (offset)
    fail("WITH OFFSET requires UNNEST or an array path beginning with a visible range variable",
         DiagnosticCode::InvalidQueryShape);
}

void GoogleSqlParser::selectPrefix(SelectStatement &query) {
  if (!eat("AS")) return;
  const auto start = previous().range.begin;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"STRUCT", "VALUE"};
  const auto mode = eat("STRUCT") ? GoogleSqlSelectAs::Struct : GoogleSqlSelectAs::Value;
  if (mode == GoogleSqlSelectAs::Value) expect("VALUE");
  if (at("DISTINCT") || at("ALL")) fail("GoogleSQL SELECT quantifiers precede AS STRUCT or AS VALUE");
  query.googleSqlValueTable = GoogleSqlValueTableSyntax{mode, {start, previous().range.end}};
}

void GoogleSqlParser::pagination(SelectStatement &query) {
  limitOffset(query, false, false);
}

void GoogleSqlParser::tableRevision(TableSource &source, bool) {
  if (context_.options.extension != SqlExtension::BigQuery || source.name.size() != 1 ||
      !source.name.front().quoted) return;
  const auto original = source.name.front();
  const std::string spelling(context_.ast.identifier(original.identifier));
  const auto raw = context_.source.slice(original.range);
  if (raw.size() != spelling.size() + 2 || spelling.find_first_not_of(
      "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789_.-") != std::string_view::npos ||
      spelling.find('.') == std::string_view::npos) return;
  QualifiedName path;
  std::size_t start = 0;
  do {
    auto end = spelling.find('.', start);
    if (end == std::string_view::npos) end = spelling.size();
    if (start == end || path.size() == 3)
      fail("a quoted BigQuery table path must contain up to three nonempty components");
    path.push_back({context_.ast.intern(spelling.substr(start, end - start)), true,
                    {original.range.begin + start + 1, original.range.begin + end + 1}});
    start = end + 1;
  } while (start <= spelling.size());
  source.name = std::move(path);
}

bool WarehouseSqlParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  return (isWarehouseSql(context_.dialect) || context_.dialect == Dialect::Impala) &&
      warehouseAngleTypeArguments(type);
}

bool Parser::warehouseAngleTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || type.name.front().quoted) return false;
  const bool google = context_.dialect == Dialect::GoogleSql;
  const auto name = asciiUpper(context_.ast.identifier(type.name.front().identifier));
  if (google && name == "STRUCT" && eat("<>")) {
    auto fields = std::make_shared<BasicTypeSpec<QualifiedName>::Structured>();
    fields->kind = StructuredTypeKind::Row;
    type.structured = std::move(fields);
    return true;
  }
  if (!at("<")) return false;
  if (name != "ARRAY" && name != "STRUCT" && (name != "MAP" || google)) return false;
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("structured type nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting {
    std::size_t &depth;
    ~Nesting() { --depth; }
  } nesting{depth_};
  ++depth_;
  expect("<");
  if (name == "ARRAY") {
    auto element = typeSpec();
    expect(">");
    if (google && element.arrayDimensions)
      fail("GoogleSQL ARRAY elements cannot be arrays", DiagnosticCode::InvalidQueryShape);
    ++element.arrayDimensions;
    element.origin.begin = type.origin.begin;
    type = std::move(element);
    return true;
  }
  auto fields = std::make_shared<BasicTypeSpec<QualifiedName>::Structured>();
  fields->kind = name == "MAP" ? StructuredTypeKind::Map : StructuredTypeKind::Row;
  if (name == "MAP") {
    fields->fields.push_back(typeSpec());
    expect(",");
    fields->fields.push_back(typeSpec());
  } else if (!google || !at(">")) {
    do {
      if (fields->fields.size() >= context_.options.limits.columnsPerQuery)
        fail("STRUCT field limit exceeded", DiagnosticCode::ResourceLimit);
      auto &field = fields->names.emplace_back();
      const auto next = tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1)).kind;
      if (!google || (nameToken() && (next == TokenKind::Word || next == TokenKind::Identifier)))
        field.push_back(namePart());
      if (!google) expect(":");
      fields->fields.push_back(typeSpec());
    } while (eat(","));
  }
  expect(">");
  type.structured = std::move(fields);
  return true;
}

Token Parser::googleSqlLiteralChunks(bool typed) {
  auto literal = take();
  while (current().kind == TokenKind::String || current().kind == TokenKind::BinaryLiteral) {
    if (literal.range.end == current().range.begin)
      fail("GoogleSQL literal chunks require whitespace or a comment separator");
    if (literal.kind != current().kind)
      fail("GoogleSQL string and bytes literal chunks cannot be mixed");
    if (!typed && context_.options.extension == SqlExtension::Spanner)
      fail("Spanner requires an explicit operator to concatenate string or bytes literals");
    auto chunk = take();
    literal.value += chunk.value;
    literal.range.end = chunk.range.end;
  }
  return literal;
}

ExprId Parser::googleSqlArrayConstructor() {
  if (at("[") || at("[", 1)) return arrayConstructor(!at("["));
  if (at("<", 1)) {
    const auto start = current().range.begin;
    auto type = typeSpec(true);
    const auto rejectParameters = [&](const auto &visit, const auto &item) -> void {
      if (!item.arguments.empty()) fail("GoogleSQL array literals cannot specify type parameters");
      if (item.structured)
        for (const auto &field : item.structured->fields) visit(visit, field);
    };
    rejectParameters(rejectParameters, type);
    const auto id = arrayConstructor(false);
    auto &literal = context_.ast.mutableExpression(id);
    literal.value = "ARRAY";
    literal.range.begin = start;
    literal.castType = std::make_shared<const BasicTypeSpec<QualifiedName>>(std::move(type));
    return id;
  }
  const auto start = take().range.begin;
  expect("(");
  if (!queryAhead()) fail("GoogleSQL ARRAY(...) requires a subquery");
  const auto query = nestedQuery();
  expect(")");
  Expr array{ExprKind::ArrayConstructor, {start, previous().range.end}, "ARRAY", {}, {}};
  array.query = query;
  return node(std::move(array));
}

ExprId Parser::warehouseStructConstructor() {
  const auto start = current().range.begin;
  const bool spark = context_.dialect == Dialect::SparkSql;
  const bool hive = context_.options.extension == SqlExtension::Hive;
  Expr structure{ExprKind::Row, {start, start}, "STRUCT", {}, {}};
  if (!spark && (at("<", 1) || at("<>", 1)))
    structure.castType = std::make_shared<const BasicTypeSpec<QualifiedName>>(typeSpec(true));
  else
    expect("STRUCT");
  expect("(");
  if (!at(")")) do {
    if (structure.operands.size() >= context_.options.limits.columnsPerQuery)
      fail("STRUCT field count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
    const auto field = expression();
    requireScalar(field);
    structure.operands.push_back(field);
    if (eat("AS")) {
      if (structure.castType) fail("typed GoogleSQL STRUCT fields cannot use AS aliases");
      if (hive) fail("Hive STRUCT uses NAMED_STRUCT for explicit field names");
      structure.name.push_back(namePart());
    } else if (!structure.castType) {
      const auto end = previous().range.end;
      const auto &value = context_.ast.expression(field);
      if (spark && !hive && value.kind == ExprKind::Name && !value.name.empty()) {
        structure.name.push_back(value.name.back());
      } else {
        const auto name = spark ? context_.ast.intern("col" + std::to_string(structure.operands.size())) : 0;
        structure.name.push_back({name, false, {end, end}});
      }
    }
  } while (eat(","));
  expect(")");
  structure.range.end = previous().range.end;
  return node(std::move(structure));
}

ExprId WarehouseSqlParser::specializedValue() {
  if (context_.dialect == Dialect::GoogleSql) {
    if (at("[") || (at("ARRAY") && (at("[", 1) || at("<", 1) || at("(", 1))))
      return googleSqlArrayConstructor();
    if (at("STRUCT") && (at("<", 1) || at("<>", 1) || at("(", 1))) return warehouseStructConstructor();
    if (current().kind != TokenKind::String && current().kind != TokenKind::BinaryLiteral) return 0;
    auto literal = googleSqlLiteralChunks();
    const auto kind = literal.kind == TokenKind::BinaryLiteral ? ExprKind::BinaryLiteral : ExprKind::String;
    return node({kind, literal.range, std::move(literal.value), {}, {}});
  }
  if (context_.dialect != Dialect::SparkSql) return 0;
  const bool hive = context_.options.extension == SqlExtension::Hive;
  if (hive && at(".") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::Number)
    fail("Hive numeric literals require a digit before the decimal point");
  if (at("X") && current().kind == TokenKind::Word && cursor_ + 1 < tokens_.size() &&
      tokens_[cursor_ + 1].kind == TokenKind::String) {
    if (hive) fail("Hive does not accept the Spark X prefix on string literals");
    const auto start = take().range.begin;
    const auto text = std::string_view(current().value);
    if (text.find_first_not_of("0123456789abcdefABCDEF") != text.npos)
      fail("Spark binary literals require hexadecimal digits", DiagnosticCode::InvalidQueryShape);
    auto hex = asciiUpper(text);
    if (hex.size() % 2) hex.insert(hex.begin(), '0');
    const auto end = take().range.end;
    return node({ExprKind::BinaryLiteral, {start, end}, std::move(hex), {}, {}});
  }
  if (at("STRUCT") && at("(", 1)) return warehouseStructConstructor();
  if (at(":") && context_.options.extension != SqlExtension::Hive) {
    const auto marker = take();
    if (marker.range.end != current().range.begin || current().kind != TokenKind::Word)
      fail("expected a parameter name after ':'");
    const auto parameter = take();
    context_.identifierRanges.push_back(parameter.range);
    return node({ExprKind::Parameter, {marker.range.begin, parameter.range.end}, ":" + parameter.value, {}, {}});
  }
  if (!at("ARRAY") || !at("(", 1)) return 0;
  const auto begin = take().range.begin;
  expect("(");
  std::vector<ExprId> elements;
  if (!at(")")) do {
    const auto id = expression();
    requireScalar(id);
    elements.push_back(id);
  } while (eat(","));
  expect(")");
  return node({ExprKind::ArrayConstructor, {begin, previous().range.end}, "ARRAY", {}, std::move(elements)});
}

void WarehouseSqlParser::validateDialectStatement(const Statement &statement) {
  if (context_.options.extension != SqlExtension::BigQuery) return;
  bool named = false, positional = false;
  const auto begin = std::lower_bound(tokens_.begin(), tokens_.end(), statement.range.begin,
      [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
  for (auto token = begin; token != tokens_.end() && token->range.begin < statement.range.end; ++token) {
    if (token->kind != TokenKind::Parameter) continue;
    named |= token->value.front() == '@';
    positional |= token->value == "?";
    if (!named || !positional) continue;
    context_.report(DiagnosticCode::InvalidQueryShape, token->range,
                    "BigQuery cannot mix named and positional parameters");
    throw ParseFailure{};
  }
}
} // namespace navidog::sql::compiler
