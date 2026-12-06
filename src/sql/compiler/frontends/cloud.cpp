#include "frontends.hpp"
#include <algorithm>

namespace navidog::sql::compiler {

Parser::DmlGrammar RedshiftParser::dmlGrammar() const {
  auto grammar = PostgreSQLParser::dmlGrammar();
  grammar.conflict = false;
  grammar.returning = false;
  return grammar;
}

ExprId RedshiftParser::postfix(ExprId base) {
  for (;;) {
    const auto begin = context_.ast.expression(base).range.begin;
    if (eat("::")) {
      base = castType(base, begin);
    } else if (eat("[")) {
      const auto index = expression();
      requireScalar(index);
      expect("]");
      base = node({ExprKind::Subscript, {begin, previous().range.end}, "[]", {}, {base, index}});
    } else if (eat(".")) {
      auto field = namePart(true);
      const auto name = context_.ast.identifier(field.identifier);
      const auto key = node({ExprKind::String, field.range, canonicalIdentifier(context_.dialect, name, false), {}, {}});
      base = node({ExprKind::Subscript, {begin, field.range.end}, ".", {}, {base, key}});
    } else {
      return base;
    }
  }
}

void validateRedshiftSuperCall(Compilation &c, const ModelStatement &query, const ModelExpression &call,
                               std::string_view function, const std::vector<SqlType> &types) {
  if (call.distinct)
    c.report(DiagnosticCode::InvalidQueryShape, call.origin,
             std::string(function) + " does not accept DISTINCT");
  for (std::size_t i = 0; i < types.size(); ++i) {
    checkStop(c);
    const auto &argument = query.expressions.at(call.operands.at(i));
    const auto &type = types[i];
    const auto family = type.family;
    if (argument.kind == ExprKind::Star) {
      c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
               std::string(function) + " does not accept a wildcard");
      continue;
    }
    if (family == TypeFamily::Unknown || family == TypeFamily::Null) continue;
    if (function == "ARRAY") {
      if (family == TypeFamily::Date || family == TypeFamily::Time || family == TypeFamily::Timestamp)
        c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
                 "Redshift ARRAY elements cannot have date or time types");
    } else if (function == "JSON_PARSE" || function == "CAN_JSON_PARSE") {
      const bool text = family == TypeFamily::String || family == TypeFamily::Character ||
                        family == TypeFamily::VarCharacter;
      const bool binary = family == TypeFamily::Bytes || family == TypeFamily::Binary ||
                          family == TypeFamily::VarBinary;
      if (type.arrayDimensions || (!text && !binary))
        c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
                 std::string(function) + " expects VARCHAR or VARBYTE input");
    }
  }
}

bool RedshiftParser::dialectRowSourceAhead() const {
  if ((at("UNNEST") && at("(", 1)) || at("UNPIVOT")) return true;
  const auto first = at("(") ? 1u : 0u;
  auto last = first;
  while (last - first < 6 && at(".", last + 1)) last += 2;
  return last > first && (at("[", last + 1) || (first && at(")", last + 1)));
}

void RedshiftParser::superSourceAlias(TableSource &table, BasicRedshiftSuperSource<NamePart> &source, bool requiresAs) {
  if (requiresAs) expect("AS");
  else eat("AS");
  table.alias = source.valueName = namePart();
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"AT"};
  if (eat("AT")) source.keyName = namePart();
}

TableSource RedshiftParser::dialectRowSource() {
  TableSource table;
  auto source = std::make_shared<BasicRedshiftSuperSource<NamePart>>();
  table.range.begin = source->origin.begin = current().range.begin;
  if (eat("UNNEST")) {
    expect("(");
    if (at("*")) fail("Redshift UNNEST requires a SUPER expression, not a wildcard");
    source->input = expression();
    requireScalar(source->input);
    expect(")");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"WITH OFFSET", "AS"};
    if (eat("WITH")) {
      expect("OFFSET");
      source->withOffset = true;
    }
    eat("AS");
    table.alias = namePart();
    expect("(");
    source->valueName = namePart();
    if (eat(",")) {
      if (!source->withOffset) fail("Redshift UNNEST needs WITH OFFSET to name its position column");
      source->keyName = namePart();
    }
    expect(")");
  } else {
    const bool unpivot = eat("UNPIVOT");
    source->kind = unpivot ? RedshiftSuperSourceKind::ObjectUnpivot : RedshiftSuperSourceKind::ArrayPath;
    source->input = expression();
    requireScalar(source->input);
    superSourceAlias(table, *source, unpivot);
  }
  table.range.end = source->origin.end = previous().range.end;
  table.redshiftSuperSource = std::move(source);
  return table;
}

void RedshiftParser::implicitRowSource(TableSource &table, const std::unordered_set<std::string> &aliases) {
  if (table.redshiftSuperSource || table.name.size() < 2 || !table.alias ||
      !aliases.count(asciiUpper(context_.ast.identifier(table.name.front().identifier)))) return;
  auto source = std::make_shared<BasicRedshiftSuperSource<NamePart>>();
  source->kind = RedshiftSuperSourceKind::ArrayPath;
  source->valueName = table.alias;
  const SourceRange path{table.name.front().range.begin, table.name.back().range.end};
  source->input = node({ExprKind::Name, path, {}, std::move(table.name), {}});
  table.name.clear();
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"AT"};
  if (eat("AT")) source->keyName = namePart();
  table.range.end = previous().range.end;
  source->origin = table.range;
  table.redshiftSuperSource = std::move(source);
}

void RedshiftParser::selectBeforeQuantifier(SelectStatement &query) {
  if (!eat("TOP")) return;
  if (current().kind != TokenKind::Number || current().value.find_first_not_of('0') == std::string::npos)
    fail("Redshift TOP requires a positive integer");
  query.limit.count = limitValue();
  query.limit.syntax = LimitSyntax::Top;
}

void RedshiftParser::queryTail(SelectStatement &query) {
  if (query.limit.syntax == LimitSyntax::Top && at("LIMIT"))
    fail("Redshift TOP cannot share a SELECT with LIMIT", DiagnosticCode::InvalidQueryShape);
  if (at("LIMIT")) limitOffset(query, false, true);
  else if (eat("OFFSET")) {
    query.limit.offset = limitValue();
    if (query.limit.syntax == LimitSyntax::None) query.limit.syntax = LimitSyntax::LimitOffset;
  }
}

bool RedshiftParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table ||
      !(at("DISTSTYLE") || at("DISTKEY") || at("SORTKEY") || at("COMPOUND") ||
        at("INTERLEAVED") || at("BACKUP") || at("ENCODE"))) return false;
  const auto begin = current().range.begin;
  // Options are parsed once and the resulting syntax payload is immutable.
  auto layout = ddl.redshiftLayout ? std::make_shared<BasicRedshiftLayout<NamePart>>(*ddl.redshiftLayout)
                                  : std::make_shared<BasicRedshiftLayout<NamePart>>();
  if (!ddl.redshiftLayout) layout->origin.begin = begin;
  if (eat("DISTSTYLE")) {
    if (layout->distribution) fail("duplicate Redshift DISTSTYLE clause");
    if (eat("AUTO")) layout->distribution = RedshiftDistribution::Auto;
    else if (eat("EVEN")) layout->distribution = RedshiftDistribution::Even;
    else if (eat("KEY")) layout->distribution = RedshiftDistribution::Key;
    else {
      expect("ALL");
      layout->distribution = RedshiftDistribution::All;
    }
  } else if (eat("DISTKEY")) {
    if (layout->distributionKey) fail("duplicate Redshift DISTKEY clause");
    expect("(");
    layout->distributionKey = namePart();
    expect(")");
  } else if (eat("BACKUP")) {
    if (layout->backup) fail("duplicate Redshift BACKUP clause");
    layout->backup = eat("YES");
    if (!*layout->backup) expect("NO");
  } else if (eat("ENCODE")) {
    if (layout->automaticEncoding) fail("duplicate Redshift ENCODE AUTO clause");
    expect("AUTO");
    layout->automaticEncoding = true;
  } else {
    if (layout->sortStyle) fail("duplicate Redshift SORTKEY clause");
    const bool compound = eat("COMPOUND");
    const bool interleaved = !compound && eat("INTERLEAVED");
    expect("SORTKEY");
    if (!compound && !interleaved && eat("AUTO")) layout->sortStyle = RedshiftSortStyle::Auto;
    else {
      layout->sortStyle = interleaved ? RedshiftSortStyle::Interleaved : RedshiftSortStyle::Compound;
      columnList(layout->sortKeys);
    }
  }
  layout->origin.end = previous().range.end;
  ddl.redshiftLayout = std::move(layout);
  return true;
}

void RedshiftParser::validateDialectStatement(const Statement &statement) {
  if (statement.kind != StatementKind::Create || !statement.ddl) return;
  if (statement.ddl->unlogged)
    fail("Redshift does not support UNLOGGED tables", DiagnosticCode::UnsupportedSyntax);
}

Parser::DmlGrammar SnowflakeParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.updateFrom = true;
  grammar.deleteUsing = true;
  return grammar;
}

void SnowflakeParser::selectPrefix(SelectStatement &query) {
  if (!eat("TOP")) return;
  if (current().kind != TokenKind::Number) fail("Snowflake TOP requires a nonnegative integer");
  query.limit.count = limitValue();
  query.limit.syntax = LimitSyntax::Top;
}

void SnowflakeParser::pagination(SelectStatement &query) {
  if (query.limit.syntax == LimitSyntax::Top && (at("LIMIT") || at("OFFSET") || at("FETCH")))
    fail("Snowflake TOP cannot share a SELECT with LIMIT, OFFSET or FETCH", DiagnosticCode::InvalidQueryShape);
  if (!at("OFFSET") && !at("FETCH")) {
    limitOffset(query, false, false);
    return;
  }
  if (eat("OFFSET")) {
    query.limit.offset = limitValue();
    if (!eat("ROW")) eat("ROWS");
  }
  expect("FETCH");
  if (!eat("FIRST")) eat("NEXT");
  query.limit.count = limitValue();
  if (!eat("ROW")) eat("ROWS");
  eat("ONLY");
  query.limit.syntax = LimitSyntax::Fetch;
}

bool SnowflakeParser::contextualIdentifier(std::string_view word) const {
  const auto name = asciiUpper(word);
  return name == "KEY" || name == "VALUE" || name == "INDEX";
}

bool SnowflakeParser::dialectRowSourceAhead() const {
  const auto functionAhead = [&](std::size_t distance) {
    return at("FLATTEN", distance) || (nameCompletionProbe_ && cursor_ + distance < tokens_.size() &&
        tokens_[cursor_ + distance].range.begin == nameCompletionProbe_->offset);
  };
  return (at("TABLE") && at("(", 1) && functionAhead(2)) || (at("LATERAL") && functionAhead(1));
}

TableSource SnowflakeParser::dialectRowSource() {
  TableSource source;
  auto flatten = std::make_shared<SnowflakeFlattenSyntax>();
  source.range.begin = flatten->origin.begin = current().range.begin;
  source.sourceLateralKeyword = eat("LATERAL");
  if (!source.sourceLateralKeyword) {
    expect("TABLE");
    expect("(");
  }
  noteReferencedName(NameCompletionKind::RowFunction);
  const auto name = current().range;
  expect("FLATTEN");
  source.name.push_back({context_.ast.intern("FLATTEN"), false, name});
  expect("(");
  while (!at(")")) {
    if (completionNameAhead()) {
      auto &keywords = nameCompletionProbe_->keywords;
      if (!flatten->input) keywords.emplace_back("INPUT");
      if (!flatten->path) keywords.emplace_back("PATH");
      if (!flatten->outer) keywords.emplace_back("OUTER");
      if (!flatten->recursive) keywords.emplace_back("RECURSIVE");
      if (!flatten->mode) keywords.emplace_back("MODE");
    }
    if (current().kind != TokenKind::Word) fail("expected a named Snowflake FLATTEN argument");
    const auto option = asciiUpper(take().value);
    expect("=>");
    const auto checkDuplicate = [&](bool present) {
      if (present) fail("duplicate Snowflake FLATTEN argument: " + option);
    };
    if (option == "INPUT" || option == "PATH") {
      auto &argument = option == "INPUT" ? flatten->input : flatten->path;
      checkDuplicate(argument != 0);
      argument = expression();
      requireScalar(argument);
    } else if (option == "OUTER" || option == "RECURSIVE") {
      auto &setting = option == "OUTER" ? flatten->outer : flatten->recursive;
      checkDuplicate(setting.has_value());
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"TRUE", "FALSE"};
      if (eat("TRUE")) setting = true;
      else if (eat("FALSE")) setting = false;
      else fail("Snowflake FLATTEN " + option + " requires TRUE or FALSE");
    } else if (option == "MODE") {
      checkDuplicate(flatten->mode.has_value());
      if (current().kind != TokenKind::String) fail("Snowflake FLATTEN MODE requires a string literal");
      const auto mode = asciiUpper(take().value);
      if (mode == "OBJECT") flatten->mode = SnowflakeFlattenMode::Object;
      else if (mode == "ARRAY") flatten->mode = SnowflakeFlattenMode::Array;
      else if (mode == "BOTH") flatten->mode = SnowflakeFlattenMode::Both;
      else fail("Snowflake FLATTEN MODE must be OBJECT, ARRAY or BOTH", DiagnosticCode::InvalidQueryShape);
    } else {
      fail("unknown Snowflake FLATTEN argument: " + option);
    }
    if (!eat(",")) break;
    if (at(")")) fail("expected a Snowflake FLATTEN argument after the comma");
  }
  if (!flatten->input) fail("Snowflake FLATTEN requires INPUT");
  expect(")");
  if (!source.sourceLateralKeyword) expect(")");
  flatten->origin.end = previous().range.end;
  source.alias = alias(true);
  source.range.end = previous().range.end;
  source.snowflakeFlatten = std::move(flatten);
  return source;
}

ExprId SnowflakeParser::postfix(ExprId base) {
  bool path = false;
  for (;;) {
    const auto begin = context_.ast.expression(base).range.begin;
    if (eat("::")) {
      base = castType(base, begin);
      path = false;
    } else if (at(":") || (path && at("."))) {
      const auto op = take().value;
      if (current().kind != TokenKind::Identifier && current().kind != TokenKind::Word)
        fail("expected a Snowflake object key");
      auto key = take();
      context_.identifierRanges.push_back(key.range);
      const auto part = node({ExprKind::String, key.range, std::move(key.value), {}, {}});
      base = node({ExprKind::Subscript, {begin, key.range.end}, op, {}, {base, part}});
      path = true;
    } else if (eat("[")) {
      const auto key = expression();
      requireScalar(key);
      expect("]");
      base = node({ExprKind::Subscript, {begin, previous().range.end}, "[]", {}, {base, key}});
      path = true;
    } else {
      return base;
    }
  }
}

void validateSnowflakeSemiStructuredCall(Compilation &c, const ModelStatement &query,
                                        const ModelExpression &call, std::string_view function,
                                        const std::vector<SqlType> &types) {
  const auto argument = [&](std::size_t i) -> const ModelExpression & {
    return query.expressions.at(call.operands.at(i));
  };
  const auto error = [&](SourceRange range, std::string reason) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::string(function) + " " + reason);
  };
  const auto text = [](const SqlType &type) {
    return !type.arrayDimensions && (type.family == TypeFamily::String ||
        type.family == TypeFamily::VarCharacter || type.family == TypeFamily::Character);
  };
  const auto integer = [](const SqlType &type) {
    return !type.arrayDimensions && (type.family == TypeFamily::Integer ||
        (type.family == TypeFamily::Decimal && type.scale == 0));
  };
  const auto unresolved = [](const SqlType &type) {
    return type.family == TypeFamily::Null ||
        (type.family == TypeFamily::Unknown && type.opaqueName.empty() && !type.structured);
  };
  const bool objectConstructor = function == "OBJECT_CONSTRUCT" || function == "OBJECT_CONSTRUCT_KEEP_NULL";
  if (call.distinct) error(call.origin, "does not accept DISTINCT");
  bool wildcard = false;
  for (std::size_t i = 0; i < types.size(); ++i) {
    checkStop(c);
    if (argument(i).kind == ExprKind::Star) {
      wildcard = true;
      if (!objectConstructor || types.size() != 1)
        error(argument(i).origin, "does not accept a wildcard here");
    }
  }
  if (objectConstructor && !wildcard) {
    if (types.size() % 2) error(call.origin, "requires key/value pairs");
    for (std::size_t i = 0; i < types.size(); i += 2)
      if (!text(types[i]) && !unresolved(types[i]))
        error(argument(i).origin, "keys must be strings");
  } else if ((function == "PARSE_JSON" || function == "TRY_PARSE_JSON") && types.size() == 2) {
    const auto &mode = argument(1);
    if (mode.kind == ExprKind::String && mode.value != "d" && mode.value != "s")
      error(mode.origin, "duplicate-key mode must be 'd' or 's'");
  } else if ((function == "GET" || function == "GET_IGNORE_CASE" || function == "GET_PATH") &&
             types.size() == 2 && !wildcard) {
    const auto &source = types.front();
    const auto &key = types.back();
    const auto &keyExpression = argument(1);
    const bool semiStructured = source.flavor == "snowflake-semi-structured" && !source.opaqueName.empty();
    const bool knownContainer = semiStructured || source.structured || source.arrayDimensions;
    if (!knownContainer && !unresolved(source)) {
      error(argument(0).origin, "requires a VARIANT, OBJECT or ARRAY value");
      return;
    }
    if (function == "GET_PATH" || function == "GET_IGNORE_CASE") {
      if (!text(key) && !unresolved(key))
        error(keyExpression.origin, "requires a string path or key");
    } else if (semiStructured) {
      const auto &kind = source.opaqueName.front();
      const bool byName = kind != "ARRAY" && text(key);
      const bool byIndex = kind != "OBJECT" && integer(key);
      if (!byName && !byIndex && !unresolved(key))
        error(keyExpression.origin, kind == "ARRAY" ? "requires an integer array index"
            : kind == "OBJECT" ? "requires a string object key" : "requires an integer index or string key");
    }
    if (function != "GET_PATH" && keyExpression.kind == ExprKind::String && keyExpression.value.empty())
      error(keyExpression.origin, "object keys cannot be empty");
  }
}

} // namespace navidog::sql::compiler
