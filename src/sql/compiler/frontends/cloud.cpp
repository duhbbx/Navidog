#include "frontends.hpp"
#include "../conversion_internal.hpp"
#include <algorithm>
#include <array>
#include <stdexcept>

namespace quesail::sql::compiler {

namespace {
constexpr std::array redshiftSuperOptions{
    std::pair{"ENABLE_CASE_SENSITIVE_SUPER_ATTRIBUTE", RedshiftSuperOption::CaseSensitiveAttributes},
    std::pair{"ENABLE_CASE_SENSITIVE_IDENTIFIER", RedshiftSuperOption::CaseSensitiveIdentifiers},
    std::pair{"NAVIGATE_SUPER_NULL_ON_ERROR", RedshiftSuperOption::NullOnNavigationError},
    std::pair{"CAST_SUPER_NULL_ON_ERROR", RedshiftSuperOption::NullOnCastError},
    std::pair{"PARSE_SUPER_NULL_ON_ERROR", RedshiftSuperOption::NullOnParseError}};
}

bool &RedshiftSuperSettings::value(RedshiftSuperOption option) {
  switch (option) {
  case RedshiftSuperOption::CaseSensitiveAttributes: return caseSensitiveAttributes;
  case RedshiftSuperOption::CaseSensitiveIdentifiers: return caseSensitiveIdentifiers;
  case RedshiftSuperOption::NullOnNavigationError: return nullOnNavigationError;
  case RedshiftSuperOption::NullOnCastError: return nullOnCastError;
  case RedshiftSuperOption::NullOnParseError: return nullOnParseError;
  }
  throw std::logic_error("unknown Redshift SUPER option");
}

bool RedshiftParser::sessionStatementAhead() const {
  if (!at("SET") && !at("RESET") && !at("SHOW")) return false;
  if (at("RESET") && at("ALL", 1)) return true;
  const auto offset = at("SET") && (at("SESSION", 1) || at("LOCAL", 1)) ? 2u : 1u;
  if (nameCompletionProbe_ && cursor_ + offset < tokens_.size() &&
      tokens_[cursor_ + offset].range.begin == nameCompletionProbe_->offset) return true;
  return std::any_of(redshiftSuperOptions.begin(), redshiftSuperOptions.end(), [&](const auto &entry) {
    return at(entry.first, offset);
  });
}

Statement RedshiftParser::sessionStatement() {
  const bool set = at("SET");
  const auto offset = set && (at("SESSION", 1) || at("LOCAL", 1)) ? 2u : 1u;
  if (nameCompletionProbe_ && cursor_ + offset < tokens_.size()) {
    const auto &parameter = tokens_[cursor_ + offset];
    if (parameter.range.begin == nameCompletionProbe_->offset)
      for (const auto &entry : redshiftSuperOptions) nameCompletionProbe_->keywords.emplace_back(entry.first);
  }
  auto result = PostgreSQLParser::sessionStatement();
  const auto &original = result.postgresRuntimeSetting;
  if (!original || original->parameter.size() != 1 || original->action == PgSettingAction::Show) return result;
  const auto name = asciiUpper(original->parameter.front());
  const auto option = std::find_if(redshiftSuperOptions.begin(), redshiftSuperOptions.end(),
                                  [&](const auto &entry) { return entry.first == name; });
  if (option == redshiftSuperOptions.end()) return result;
  std::optional<bool> value;
  bool valid = original->action == PgSettingAction::Reset;
  if (original->values.size() == 1) {
    const auto &written = original->values.front();
    const auto word = asciiUpper(written.value);
    if (written.kind == PgSettingValueKind::Default) valid = true;
    else if (written.kind == PgSettingValueKind::Text || written.kind == PgSettingValueKind::Number) {
      if (word == "TRUE" || word == "ON" || word == "YES" || word == "1") value = true;
      else if (word == "FALSE" || word == "OFF" || word == "NO" || word == "0") value = false;
      valid = value.has_value();
    }
  }
  if (!valid) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, original->parameterOrigin,
                                       "Redshift SUPER configuration expects a Boolean or DEFAULT"});
    return result;
  }
  auto setting = std::make_shared<PgRuntimeSetting>(*original);
  setting->redshiftAssignment = PgRuntimeSetting::RedshiftAssignment{option->second, value};
  result.postgresRuntimeSetting = std::move(setting);
  return result;
}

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
      const auto key = node({ExprKind::String, field.range, name, {field}, {}});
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

bool validateSnowflakeSnapshotExpression(Compilation &c, ModelStatement &query,
                                         const SnowflakeTimeTravel &snapshot) {
  std::vector<ExprId> pending{snapshot.value};
  while (!pending.empty()) {
    checkStop(c);
    auto &expression = query.expressions.at(pending.back());
    pending.pop_back();
    if (expression.query || expression.kind == ExprKind::Name || expression.kind == ExprKind::Star ||
        expression.kind == ExprKind::Subquery || expression.kind == ExprKind::Exists ||
        expression.kind == ExprKind::Window || expression.kind == ExprKind::AggregateFilter) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
               "Snowflake Time Travel references must be independent of table rows");
      return false;
    }
    if (expression.kind == ExprKind::Call && expression.name.size() == 1 && !expression.operands.empty() &&
        (expression.name.front() == "DATEADD" || expression.name.front() == "TIMEADD" ||
         expression.name.front() == "TIMESTAMPADD")) {
      auto &unit = query.expressions.at(expression.operands.front());
      if (unit.kind == ExprKind::Name && unit.name.size() == 1 && (unit.nameQuoted.empty() || !unit.nameQuoted.front())) {
        // The date part is an identifier in the function grammar, not a relation column.
        unit.kind = ExprKind::String;
        unit.value = std::move(unit.name.front());
        unit.name.clear();
        unit.nameQuoted.clear();
      }
    }
    pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
  }
  const auto &value = query.expressions.at(snapshot.value);
  using Kind = SnowflakeSnapshotKind;
  const auto integer = exactSignedIntegerLiteral(query, snapshot.value, false);
  const bool invalid = value.kind == ExprKind::Null ||
      (snapshot.kind == Kind::Offset && integer && *integer > 0) ||
      (snapshot.kind == Kind::Statement && value.kind == ExprKind::String && value.value.empty()) ||
      ((snapshot.kind == Kind::VersionTag || snapshot.kind == Kind::VersionReference) &&
       (value.kind != ExprKind::String || value.value.empty())) ||
      (snapshot.kind == Kind::Version && (!integer || *integer <= 0));
  if (!invalid) return true;
  c.report(DiagnosticCode::InvalidQueryShape, value.origin, "invalid Snowflake Time Travel reference value");
  return false;
}

void validateSnowflakeSnapshotTypes(Compilation &c) {
  using Kind = SnowflakeSnapshotKind;
  const auto validate = [&](const ModelStatement &query, const SnowflakeTimeTravel &snapshot) {
    checkStop(c);
    const auto &value = query.expressions.at(snapshot.value);
    const auto &type = c.model.types.get(value.sqlType);
    if (type.family == TypeFamily::Unknown || type.family == TypeFamily::Null) return;
    const bool text = type.family == TypeFamily::String || type.family == TypeFamily::Character ||
                      type.family == TypeFamily::VarCharacter;
    const bool number = type.family == TypeFamily::Integer || type.family == TypeFamily::Numeric ||
                        type.family == TypeFamily::Decimal || type.family == TypeFamily::Floating;
    const bool compatible = !type.arrayDimensions && !type.structured &&
        (snapshot.kind == Kind::Timestamp ? text || type.family == TypeFamily::Timestamp || type.family == TypeFamily::Date :
         snapshot.kind == Kind::Offset || snapshot.kind == Kind::Version ? number : text);
    if (!compatible)
      c.report(DiagnosticCode::InvalidQueryShape, value.origin,
               "Snowflake Time Travel reference has an incompatible type");
  };
  for (const auto &query : c.model.queries) {
    for (const auto &table : query.tables)
      if (table.snowflakeTimeTravel) validate(query, *table.snowflakeTimeTravel);
    if (query.ddl && query.ddl->snowflakeClone && query.ddl->snowflakeClone->snapshot)
      validate(query, *query.ddl->snowflakeClone->snapshot);
  }
}

bool SnowflakeParser::historicalReadAhead() const {
  return (at("AT") || at("BEFORE")) && at("(", 1);
}

SnowflakeTimeTravel SnowflakeParser::timeTravel(bool clone) {
  SnowflakeTimeTravel point;
  point.origin.begin = current().range.begin;
  point.before = eat("BEFORE");
  if (!point.before) expect("AT");
  expect("(");
  if (completionNameAhead()) {
    auto &keywords = nameCompletionProbe_->keywords;
    keywords = {"TIMESTAMP", "OFFSET", "STATEMENT"};
    if (!point.before && !clone)
      keywords.insert(keywords.end(), {"VERSION_TAG", "VERSION_REF", "VERSION"});
  }
  if (eat("TIMESTAMP")) point.kind = SnowflakeSnapshotKind::Timestamp;
  else if (eat("OFFSET")) point.kind = SnowflakeSnapshotKind::Offset;
  else if (eat("STATEMENT")) point.kind = SnowflakeSnapshotKind::Statement;
  else if (!point.before && !clone && eat("VERSION_TAG")) point.kind = SnowflakeSnapshotKind::VersionTag;
  else if (!point.before && !clone && eat("VERSION_REF")) point.kind = SnowflakeSnapshotKind::VersionReference;
  else if (!point.before && !clone && eat("VERSION")) point.kind = SnowflakeSnapshotKind::Version;
  else if (at("STREAM")) fail("Snowflake STREAM offsets require CREATE STREAM or CHANGES");
  else fail("expected a Snowflake Time Travel reference supported in this statement");
  expect("=>");
  point.value = expression();
  requireScalar(point.value);
  expect(")");
  point.origin.end = previous().range.end;
  return point;
}

void SnowflakeParser::tableRevision(TableSource &table, bool rowSource) {
  if (rowSource && !table.name.empty() && completionNameAhead())
    nameCompletionProbe_->expressionKeywords = {"AT", "BEFORE"};
  if (!historicalReadAhead()) return;
  if (!rowSource || table.name.empty()) fail("Snowflake Time Travel requires a named read relation");
  table.snowflakeTimeTravel = timeTravel(false);
}

void SnowflakeParser::tableRevisionAfterAlias(TableSource &table, bool) {
  if (!historicalReadAhead()) return;
  if (table.snowflakeTimeTravel) fail("a Snowflake relation has only one Time Travel clause");
  if (table.query) fail("Snowflake Time Travel cannot be applied to a derived query");
  fail("Snowflake Time Travel must precede the relation alias");
}

bool SnowflakeParser::createDialectDdl(Statement &, DdlSyntax &ddl) {
  if (!at("CLONE") || (ddl.object != ObjectKind::Table && ddl.object != ObjectKind::Schema &&
                       ddl.object != ObjectKind::Database)) return false;
  if (ddl.orReplace && ddl.ifNotExists) fail("Snowflake CREATE CLONE cannot combine OR REPLACE and IF NOT EXISTS");
  if (ddl.unlogged || ddl.unique || (ddl.temporary && ddl.object != ObjectKind::Table))
    fail("invalid prefix for Snowflake CREATE CLONE");
  auto clone = std::make_shared<BasicSnowflakeClone<QualifiedName>>();
  clone->origin.begin = take().range.begin;
  const auto nameKind = ddl.object == ObjectKind::Table ? NameCompletionKind::Table :
      ddl.object == ObjectKind::Schema ? NameCompletionKind::Schema : NameCompletionKind::Database;
  clone->source = referencedName(nameKind);
  const std::size_t parts = ddl.object == ObjectKind::Table ? 3 : ddl.object == ObjectKind::Schema ? 2 : 1;
  if (clone->source.size() > parts || ddl.name.size() > parts)
    fail("Snowflake clone name has too many qualifiers");
  if (historicalReadAhead()) {
    if (ddl.temporary) fail("Snowflake historical clones require a nontemporary table");
    clone->snapshot = timeTravel(true);
  }
  if (completionNameAhead()) {
    if (!clone->snapshot) nameCompletionProbe_->keywords = {"AT", "BEFORE"};
    if (ddl.object == ObjectKind::Table)
      nameCompletionProbe_->keywords.push_back("COPY");
    else
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), {"IGNORE", "INCLUDE INTERNAL STAGES"});
  }
  if (at("IGNORE") && at("TABLES", 1)) {
    if (ddl.object == ObjectKind::Table) fail("Snowflake table clones do not accept retention filters");
    take();
    take();
    expect("WITH");
    expect("INSUFFICIENT");
    expect("DATA");
    expect("RETENTION");
    clone->ignoreRetention = true;
  }
  if (eat("IGNORE")) {
    if (ddl.object == ObjectKind::Table) fail("Snowflake table clones do not accept hybrid-table filters");
    expect("HYBRID");
    expect("TABLES");
    clone->ignoreHybridTables = true;
  }
  if (eat("INCLUDE")) {
    if (ddl.object == ObjectKind::Table) fail("Snowflake table clones do not include internal stages");
    expect("INTERNAL");
    expect("STAGES");
    clone->includeInternalStages = true;
  }
  bool copyList = false;
  while (eat("COPY")) {
    if (ddl.object != ObjectKind::Table) fail("Snowflake clone COPY options require a table");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"GRANTS", "TAGS"};
    if (eat("GRANTS")) {
      clone->copyGrants = true;
    } else if (eat("TAGS")) {
      clone->copyTags = true;
    } else {
      if (copyList) fail("duplicate Snowflake clone COPY list");
      expect("=");
      expect("(");
      copyList = true;
      do {
        if (eat("GRANTS")) clone->copyGrants = true;
        else if (at("TAGS") || at("COMMENTS")) {
          if (!ddl.orReplace) fail("Snowflake clone COPY list TAGS and COMMENTS require OR REPLACE");
          if (eat("TAGS")) clone->copyTags = true;
          else { take(); clone->copyComments = true; }
        } else fail("expected COMMENTS, TAGS or GRANTS in Snowflake clone COPY list");
      } while (eat(","));
      expect(")");
    }
  }
  clone->origin.end = previous().range.end;
  ddl.snowflakeClone = std::move(clone);
  return true;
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

} // namespace quesail::sql::compiler
