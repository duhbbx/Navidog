#include "frontends.hpp"
#include <algorithm>
#include <string_view>

namespace quesail::sql::compiler {
bool EmbeddedJavaParser::customIdentityOptions(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!eat("(")) return true;
  do {
    if (eat("START")) {
      if (column.identityStart) fail("duplicate identity START WITH option");
      expect("WITH");
      column.identityStart = sequenceIntegerLiteral(true);
    } else if (eat("INCREMENT")) {
      if (column.identityIncrement) fail("duplicate identity INCREMENT BY option");
      expect("BY");
      column.identityIncrement = sequenceIntegerLiteral(true);
    } else {
      if (column.identityCycle) fail("duplicate identity cycling option");
      const bool disable = eat("NO");
      expect("CYCLE");
      column.identityCycle = !disable;
    }
  } while (eat(",") || at("START") || at("INCREMENT") || at("CYCLE") || at("NO"));
  expect(")");
  return true;
}

bool EmbeddedJavaParser::ctasColumnListAhead() const {
  if (!at("(")) return false;
  std::size_t ahead = 1;
  while (cursor_ + ahead < tokens_.size()) {
    if ((ahead & 255u) == 1) checkStop(context_);
    const auto kind = tokens_[cursor_ + ahead].kind;
    if (kind != TokenKind::Word && kind != TokenKind::Identifier) return false;
    ++ahead;
    if (!at(",", ahead)) return at(")", ahead) && at("AS", ahead + 1);
    ++ahead;
  }
  return false;
}

bool EmbeddedJavaParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || (!at("AS") && !ctasColumnListAhead())) return false;
  if (at("(")) columnList(ddl.columns);
  expect("AS");
  const bool derby = context_.dialect == Dialect::Derby;
  if (!derby && !at("(")) fail("HyperSQL requires parentheses around the CREATE TABLE AS query");
  statement.source = storeQuery(select(false, true));
  expect("WITH");
  ddl.withNoData = eat("NO");
  if (derby && !ddl.withNoData) fail("Derby CREATE TABLE AS requires WITH NO DATA");
  expect("DATA");
  return true;
}

Statement HsqlDbParser::dialectExplain() {
  return h2Explain();
}

void HsqlDbParser::tableStorePrefix(DdlSyntax &ddl) {
  if (!at("TABLE", 1)) return;
  if (eat("MEMORY")) ddl.hsqlTableStorage = HsqlTableStorage::Memory;
  else if (eat("CACHED")) ddl.hsqlTableStorage = HsqlTableStorage::Cached;
  else if (eat("TEXT")) ddl.hsqlTableStorage = HsqlTableStorage::Text;
}

void HsqlDbParser::offerTemporal(std::initializer_list<const char *> words) {
  const auto &version = context_.options.nativeProductVersion;
  if ((!version || version->couldMeet(2, 5)) && completionNameAhead())
    nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), words.begin(), words.end());
}

void HsqlDbParser::requireTemporalVersion(SourceRange origin) {
  const auto &version = context_.options.nativeProductVersion;
  if (version && !version->couldMeet(2, 5)) {
    context_.report(DiagnosticCode::UnsupportedVersion, origin, "HyperSQL system-versioned tables require 2.5 or later");
    throw ParseFailure{};
  }
}

std::vector<ExprId> HsqlDbParser::periodBounds() {
  expect("PERIOD");
  expect("(");
  auto first = expression();
  if (!eat(",")) {
    const auto &row = context_.ast.expression(first);
    if (row.kind != ExprKind::Row || row.operands.size() != 2)
      fail("a HyperSQL period requires exactly two boundary expressions");
    expect(")");
    return row.operands;
  }
  auto second = expression();
  requireScalar(first);
  requireScalar(second);
  expect(")");
  return {first, second};
}

ExprId HsqlDbParser::specializedValue() {
  if (!at("PERIOD") || !at("(", 1)) return 0;
  const auto origin = current().range;
  const auto &version = context_.options.nativeProductVersion;
  if (version && !version->couldMeet(2, 5)) {
    context_.report(DiagnosticCode::UnsupportedVersion, origin, "HyperSQL period predicates require 2.5 or later");
    throw ParseFailure{};
  }
  auto operands = periodBounds();
  offerTemporal({"CONTAINS", "EQUALS", "OVERLAPS", "PRECEDES", "SUCCEEDS", "IMMEDIATELY PRECEDES",
                 "IMMEDIATELY SUCCEEDS"});
  const auto immediate = eat("IMMEDIATELY");
  if (immediate) offerTemporal({"PRECEDES", "SUCCEEDS"});
  const bool ordering = at("PRECEDES") || at("SUCCEEDS");
  if (!ordering && (immediate || !(at("CONTAINS") || at("EQUALS") || at("OVERLAPS"))))
    fail("expected a HyperSQL period predicate");
  const auto operation = asciiUpper(take().value);
  if (operation != "CONTAINS") offerTemporal({"PERIOD"});
  if (operation == "CONTAINS" && !at("PERIOD")) {
    const auto point = expression(precedence("=") + 1);
    requireScalar(point);
    if (context_.ast.expression(point).kind == ExprKind::Row)
      fail("CONTAINS expects a single point or a second PERIOD");
    operands.push_back(point);
  } else {
    auto bounds = periodBounds();
    operands.insert(operands.end(), bounds.begin(), bounds.end());
  }
  return node({ExprKind::HsqlDbPeriodPredicate, {origin.begin, previous().range.end},
               immediate ? "IMMEDIATELY " + operation : operation, {}, std::move(operands)});
}

ExprId HsqlDbParser::dialectPredicate(ExprId left, int minimum) {
  if (minimum > precedence("=") || !at("OVERLAPS")) return 0;
  const auto &row = context_.ast.expression(left);
  if (row.kind != ExprKind::Row || row.operands.size() != 2)
    fail("OVERLAPS requires two expressions in each row");
  auto operands = row.operands;
  const auto begin = row.range.begin;
  take();
  if (at("PERIOD")) fail("OVERLAPS requires matching period or row syntax on both sides");
  const auto right = expression(precedence("=") + 1);
  const auto &rightRow = context_.ast.expression(right);
  if (rightRow.kind != ExprKind::Row || rightRow.operands.size() != 2)
    fail("OVERLAPS requires two expressions in each row");
  operands.insert(operands.end(), rightRow.operands.begin(), rightRow.operands.end());
  return node({ExprKind::HsqlDbRowOverlaps, {begin, previous().range.end}, "OVERLAPS", {}, std::move(operands)});
}

bool HsqlDbParser::customGeneratedAs(BasicColumnSpec<NamePart, QualifiedName> &column, IdentityKind mode) {
  if (mode == IdentityKind::GeneratedAlways) offerTemporal({"ROW START", "ROW END"});
  if (!at("ROW")) return false;
  const auto origin = take().range;
  requireTemporalVersion(origin);
  if (mode != IdentityKind::GeneratedAlways)
    fail("HyperSQL period boundaries require GENERATED ALWAYS");
  offerTemporal({"START", "END"});
  const auto start = eat("START");
  if (!start) expect("END");
  column.hsqlDbBoundary = {start ? HsqlDbRowBoundary::Start : HsqlDbRowBoundary::End,
                           {origin.begin, previous().range.end}};
  return true;
}

BasicHsqlDbPeriod<NamePart> HsqlDbParser::period() {
  const auto first = current().range;
  expect("PERIOD");
  requireTemporalVersion(first);
  offerTemporal({"FOR SYSTEM_TIME"});
  expect("FOR");
  offerTemporal({"SYSTEM_TIME"});
  expect("SYSTEM_TIME");
  expect("(");
  const auto start = namePart();
  expect(",");
  const auto end = namePart();
  expect(")");
  return {start, end, start.range, end.range, {first.begin, previous().range.end}};
}

bool HsqlDbParser::customTableElement(DdlSyntax &ddl) {
  offerTemporal({"PERIOD FOR SYSTEM_TIME"});
  if (!at("PERIOD") || !at("FOR", 1)) return false;
  if (ddl.hsqlDbTemporal) fail("HyperSQL allows one SYSTEM_TIME period per table");
  auto temporal = std::make_shared<BasicHsqlDbTemporal<NamePart>>();
  temporal->period = period();
  temporal->origin = temporal->period->origin;
  ddl.hsqlDbTemporal = std::move(temporal);
  return true;
}

bool HsqlDbParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.hsqlDbTemporal) offerTemporal({"WITH SYSTEM VERSIONING"});
  if (!at("WITH") || !at("SYSTEM", 1)) return false;
  const auto first = take().range;
  requireTemporalVersion(first);
  expect("SYSTEM");
  offerTemporal({"VERSIONING"});
  expect("VERSIONING");
  auto temporal = ddl.hsqlDbTemporal ? std::make_shared<BasicHsqlDbTemporal<NamePart>>(*ddl.hsqlDbTemporal)
                                    : std::make_shared<BasicHsqlDbTemporal<NamePart>>();
  if (temporal->versioned) fail("duplicate WITH SYSTEM VERSIONING");
  temporal->versioned = true;
  temporal->versioningOrigin = {first.begin, previous().range.end};
  if (!temporal->period) temporal->origin = temporal->versioningOrigin;
  else temporal->origin.end = temporal->versioningOrigin.end;
  ddl.hsqlDbTemporal = std::move(temporal);
  return true;
}

bool HsqlDbParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || (!at("ADD") && !at("DROP"))) return false;
  const bool add = at("ADD");
  if (!at("PERIOD", 1) && !at("SYSTEM", 1)) return false;
  const auto first = take().range;
  requireTemporalVersion(first);
  auto temporal = std::make_shared<BasicHsqlDbTemporal<NamePart>>();
  if (eat("SYSTEM")) {
    offerTemporal({"VERSIONING"});
    expect("VERSIONING");
    temporal->operation = add ? HsqlDbTemporalOperation::EnableVersioning : HsqlDbTemporalOperation::DisableVersioning;
    temporal->versioned = add;
    temporal->versioningOrigin = {first.begin, previous().range.end};
  } else if (add) {
    temporal->operation = HsqlDbTemporalOperation::AddPeriod;
    temporal->period = period();
    for (auto role : {HsqlDbRowBoundary::Start, HsqlDbRowBoundary::End}) {
      expect("ADD");
      expect("COLUMN");
      auto column = columnSpec();
      const auto &name = role == HsqlDbRowBoundary::Start ? temporal->period->start : temporal->period->end;
      const auto canonical = [&](const NamePart &part) {
        return canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
      };
      if (canonical(name) != canonical(column.name)) {
        context_.report(DiagnosticCode::InvalidQueryShape, column.name.range,
                         "HyperSQL ADD PERIOD requires its start and end columns in declaration order");
        throw ParseFailure{};
      }
      ddl.definitions.push_back(std::move(column));
    }
  } else {
    temporal->operation = HsqlDbTemporalOperation::DropPeriod;
    expect("PERIOD");
    expect("FOR");
    expect("SYSTEM_TIME");
    if (eat("CASCADE")) temporal->dropBehavior = DropBehavior::Cascade;
    else if (eat("RESTRICT")) temporal->dropBehavior = DropBehavior::Restrict;
  }
  temporal->origin = {first.begin, previous().range.end};
  ddl.hsqlDbTemporal = std::move(temporal);
  return true;
}

void HsqlDbParser::validateDialectStatement(const Statement &statement) {
  if (!statement.ddl || statement.ddl->object != ObjectKind::Table) return;
  const auto &ddl = *statement.ddl;
  const auto report = [&](SourceRange origin, std::string message) {
    context_.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
    throw ParseFailure{};
  };
  const auto *temporal = ddl.hsqlDbTemporal.get();
  const auto *written = temporal && temporal->period ? &*temporal->period : nullptr;
  if (!written && temporal && temporal->operation == HsqlDbTemporalOperation::Define && temporal->versioned)
    report(temporal->versioningOrigin, "WITH SYSTEM VERSIONING requires a SYSTEM_TIME period");
  const auto canonical = [&](const NamePart &part) {
    return canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
  };
  const auto validateColumn = [&](const auto &column) {
    if (!column.hsqlDbBoundary) return;
    const auto &boundary = *column.hsqlDbBoundary;
    if (!written)
      report(boundary.origin, "HyperSQL ROW START or ROW END requires a SYSTEM_TIME period");
    const auto &name = boundary.role == HsqlDbRowBoundary::Start ? written->start : written->end;
    if (canonical(column.name) != canonical(name))
      report(column.name.range, "the generated period column is not the matching SYSTEM_TIME boundary");
    const auto &type = column.type;
    if (type.name.size() != 1 || type.name.front().quoted ||
        asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "TIMESTAMP" ||
        type.arrayDimensions != 0)
      report(type.origin, "HyperSQL period boundaries require a TIMESTAMP type");
    if (!type.arguments.empty()) {
      if (type.arguments.front().kind != TokenKind::Number)
        report(type.origin, "HyperSQL TIMESTAMP precision must be an integer");
      const auto &precision = type.arguments.front().value;
      if (type.arguments.size() != 1 || precision.size() != 1 || precision.front() < '0' || precision.front() > '9')
        report(type.origin, "HyperSQL TIMESTAMP precision must be between 0 and 9");
    }
  };
  if (written) {
    if (ddl.temporary || ddl.hsqlTableStorage == HsqlTableStorage::Text)
      report(written->origin, "HyperSQL temporary and text tables do not support SYSTEM_TIME periods");
    if (canonical(written->start) == canonical(written->end))
      report(written->endOrigin, "SYSTEM_TIME period boundaries must use different columns");
    const auto check = [&](const NamePart &name, HsqlDbRowBoundary role) {
      const auto key = canonical(name);
      const auto found = std::find_if(ddl.definitions.begin(), ddl.definitions.end(),
                                      [&](const auto &candidate) { return canonical(candidate.name) == key; });
      if (found == ddl.definitions.end() || !found->hsqlDbBoundary || found->hsqlDbBoundary->role != role)
        report(name.range, role == HsqlDbRowBoundary::Start ? "the period start requires a generated ROW START column"
                                                          : "the period end requires a generated ROW END column");
    };
    check(written->start, HsqlDbRowBoundary::Start);
    check(written->end, HsqlDbRowBoundary::End);
  }
  for (const auto &column : ddl.definitions) validateColumn(column);
  for (const auto &action : ddl.actions)
    if (action.column) validateColumn(*action.column);
}

void HsqlDbParser::tableRevision(TableSource &table, bool rowSource) {
  if (rowSource) offerTemporal({"FOR SYSTEM_TIME"});
  if (!at("FOR") || !at("SYSTEM_TIME", 1)) return;
  if (!rowSource) fail("FOR SYSTEM_TIME can only be applied to a query row source");
  auto history = std::make_shared<HsqlDbHistoricalRead>();
  const auto first = take().range;
  requireTemporalVersion(first);
  expect("SYSTEM_TIME");
  offerTemporal({"AS OF", "FROM", "BETWEEN"});
  const auto bound = [&](int minimum = 0) {
    offerTemporal({"CURRENT_TIMESTAMP", "CURRENT_DATE", "CAST("});
    struct BoundScope {
      bool &mode;
      bool previous;
      explicit BoundScope(bool &flag) : mode(flag), previous(flag) { mode = true; }
      ~BoundScope() { mode = previous; }
    } scope(temporalBound_);
    auto id = expression(minimum);
    requireScalar(id);
    return id;
  };
  if (eat("AS")) {
    offerTemporal({"OF"});
    expect("OF");
    history->lower = bound();
  } else if (eat("FROM")) {
    history->mode = HsqlDbHistoricalReadMode::FromTo;
    history->lower = bound();
    offerTemporal({"TO"});
    expect("TO");
    history->upper = bound();
  } else if (eat("BETWEEN")) {
    history->mode = HsqlDbHistoricalReadMode::Between;
    history->lower = bound(precedence("AND") + 1);
    offerTemporal({"AND"});
    expect("AND");
    history->upper = bound();
  } else {
    fail("HyperSQL FOR SYSTEM_TIME requires AS OF, FROM ... TO, or BETWEEN ... AND");
  }
  history->origin = {first.begin, previous().range.end};
  table.hsqlDbHistory = std::move(history);
}

void HsqlDbParser::tableRevisionAfterAlias(TableSource &, bool) {
  if (at("FOR") && at("SYSTEM_TIME", 1))
    fail("HyperSQL FOR SYSTEM_TIME precedes the table alias and may only be written once");
}

ExprId HsqlDbParser::postfix(ExprId base) {
  if (!temporalBound_) return base;
  const auto &value = context_.ast.expression(base);
  if (value.kind != ExprKind::Number) return base;
  const auto field = [&](std::size_t ahead) {
    for (auto candidate : {IntervalField::Year, IntervalField::Month, IntervalField::Day,
                           IntervalField::Hour, IntervalField::Minute, IntervalField::Second})
      if (at(intervalFieldName(candidate), ahead)) return candidate;
    return IntervalField::None;
  };
  IntervalSpec interval;
  interval.leading = field(0);
  if (interval.leading == IntervalField::None) return base;
  take();
  if (at("TO") && field(1) != IntervalField::None) {
    take();
    interval.trailing = field(0);
    take();
  }
  if (const auto error = validateIntervalSpec(interval, context_.dialect); !error.empty()) fail(error);
  Expr result{ExprKind::Interval, {value.range.begin, previous().range.end}, value.value, {}, {}};
  result.interval = std::make_shared<const IntervalSpec>(std::move(interval));
  return node(std::move(result));
}

namespace {
std::optional<std::string> hsqlDbComparableTimestamp(const ModelExpression &expression) {
  if (expression.kind != ExprKind::TypedLiteral || !expression.castType ||
      expression.castType->name.size() != 1 || !expression.castType->modifiers.empty()) return {};
  const auto name = asciiUpper(expression.castType->name.front());
  const auto &value = expression.value;
  const auto digits = [&](std::size_t from, std::size_t count) {
    return value.size() >= from + count &&
        value.find_first_not_of("0123456789", from) >= from + count;
  };
  if (!digits(0, 4) || !digits(5, 2) || !digits(8, 2) || value[4] != '-' || value[7] != '-') return {};
  if (name == "DATE" && value.size() == 10) return value + " 00:00:00";
  if (name != "TIMESTAMP" || !digits(11, 2) || !digits(14, 2) || !digits(17, 2) ||
      value[10] != ' ' || value[13] != ':' || value[16] != ':') return {};
  if (value.size() != 19 && (value.size() <= 20 || value.size() > 29 || value[19] != '.' ||
                             !digits(20, value.size() - 20))) return {};
  return value.substr(0, 19);
}
} // namespace

void validateHsqlDbHistoricalBounds(Compilation &compilation) {
  for (const auto &query : compilation.model.queries) {
    checkStop(compilation);
    for (const auto &table : query.tables) {
      if (!table.hsqlDbHistory) continue;
      const auto &history = *table.hsqlDbHistory;
      for (const auto bound : {history.lower, history.upper}) {
        if (!bound) continue;
        const auto &value = query.expressions.at(bound);
        const auto &type = compilation.model.types.get(value.sqlType);
        if (value.kind == ExprKind::Parameter) {
          compilation.report(DiagnosticCode::InvalidQueryShape, value.origin,
                             "HyperSQL SYSTEM_TIME parameter needs an explicit temporal CAST");
        } else if (type.arrayDimensions || (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null &&
                   type.family != TypeFamily::Date && type.family != TypeFamily::Time &&
                   type.family != TypeFamily::Timestamp)) {
          compilation.report(DiagnosticCode::InvalidQueryShape, value.origin,
                             "HyperSQL SYSTEM_TIME bounds require temporal values");
        }
      }
      if (!history.upper) continue;
      const auto lower = hsqlDbComparableTimestamp(query.expressions.at(history.lower));
      const auto upper = hsqlDbComparableTimestamp(query.expressions.at(history.upper));
      if (lower && upper && *upper < *lower)
        compilation.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(history.upper).origin,
                           "HyperSQL SYSTEM_TIME upper bound precedes its lower bound");
    }
  }
}

void HsqlDbParser::selectPrefix(SelectStatement &query) {
  if (eat("TOP")) {
    query.limit.count = limitValue();
    query.limit.syntax = LimitSyntax::Top;
  } else if (eat("LIMIT")) {
    query.limit.offset = limitValue();
    query.limit.count = limitValue();
    query.limit.syntax = LimitSyntax::HsqlPrefix;
  }
}

void HsqlDbParser::pagination(SelectStatement &query) {
  if (query.limit.syntax != LimitSyntax::None && (at("LIMIT") || at("OFFSET") || at("FETCH")))
    fail("HyperSQL SELECT can have only one row limit", DiagnosticCode::InvalidQueryShape);
  if (at("LIMIT")) {
    limitOffset(query, true, false);
    return;
  }
  if (eat("OFFSET")) {
    query.limit.offset = limitValue();
    query.limit.syntax = LimitSyntax::Fetch;
    if (!eat("ROW")) eat("ROWS");
  }
  offsetFetch(query, false);
  if (query.limit.withTies) fail("HyperSQL FETCH requires ONLY", DiagnosticCode::InvalidQueryShape);
}

std::pair<std::string, int> HsqlDbParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 65};
  return Parser::binaryOperator();
}

Statement DerbyParser::triggerStatement() {
  auto trigger = std::make_shared<TriggerSyntax>();
  auto derby = std::make_shared<BasicDerbyTrigger<NamePart>>();
  trigger->derby = derby;
  Statement result;
  result.kind = StatementKind::Trigger;
  result.trigger = trigger;
  trigger->drop = eat("DROP");
  if (!trigger->drop) expect("CREATE");
  expect("TRIGGER");
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead())
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), words.begin(), words.end());
  };
  if (trigger->drop && at("IF") && at("EXISTS", 1))
    fail("Derby DROP TRIGGER does not allow IF EXISTS", DiagnosticCode::ExpectedToken);
  trigger->name = qualifiedName();
  if (trigger->name.size() > 2) fail("Derby trigger names permit at most one schema qualifier");
  if (trigger->drop) return result;
  offer({"AFTER", "NO CASCADE BEFORE"});
  if (eat("AFTER")) trigger->timing = TriggerTiming::After;
  else {
    expect("NO");
    offer({"CASCADE BEFORE"});
    expect("CASCADE");
    offer({"BEFORE"});
    expect("BEFORE");
    trigger->timing = TriggerTiming::Before;
  }
  offer({"INSERT", "UPDATE", "DELETE"});
  if (eat("INSERT")) trigger->event = TriggerEvent::Insert;
  else if (eat("DELETE")) trigger->event = TriggerEvent::Delete;
  else {
    expect("UPDATE");
    trigger->event = TriggerEvent::Update;
    offer({"OF", "ON"});
    if (eat("OF")) do {
      syntaxNode();
      trigger->updateColumns.push_back(namePart());
    } while (eat(","));
  }
  offer({"ON"});
  expect("ON");
  trigger->target = referencedName(NameCompletionKind::Table);
  if (trigger->target.size() > 2) fail("Derby trigger targets permit at most one schema qualifier");
  trigger->targetOrigin = {trigger->target.front().range.begin, trigger->target.back().range.end};
  if (nameCompletionProbe_ &&
      std::any_of(trigger->updateColumns.begin(), trigger->updateColumns.end(),
                  [&](const auto &column) { return column.range.begin == nameCompletionProbe_->offset; })) {
    auto &site = *nameCompletionProbe_;
    site.kind = NameCompletionKind::TableColumn;
    for (const auto &part : trigger->target)
      site.columnTable.push_back(canonicalIdentifier(context_.dialect,
          context_.ast.identifier(part.identifier), part.quoted));
  }
  offer({"REFERENCING", "FOR EACH", "MODE DB2SQL", "WHEN", "VALUES", "INSERT", "UPDATE", "DELETE", "CALL"});
  if (eat("REFERENCING")) {
    offer({"OLD", "NEW", "OLD_TABLE", "NEW_TABLE"});
    do {
      const auto begin = current().range.begin;
      bool table = false, old = false;
      if (eat("OLD")) { old = true; eat("ROW"); }
      else if (eat("NEW")) eat("ROW");
      else if (eat("OLD_TABLE")) table = old = true;
      else if (eat("NEW_TABLE")) table = true;
      else fail("expected a Derby OLD, NEW, OLD_TABLE or NEW_TABLE transition");
      if (derby->transitions.size() == 2) fail("Derby triggers have at most two transitions");
      eat("AS");
      auto name = namePart();
      derby->transitions.push_back({name, old, table, {begin, previous().range.end}});
    } while (at("OLD") || at("NEW") || at("OLD_TABLE") || at("NEW_TABLE"));
  }
  offer({"FOR EACH", "MODE DB2SQL", "WHEN", "VALUES", "INSERT", "UPDATE", "DELETE", "CALL"});
  if (eat("FOR")) {
    expect("EACH");
    offer({"ROW", "STATEMENT"});
    if (eat("ROW")) trigger->explicitRow = true;
    else {
      expect("STATEMENT");
      derby->explicitStatement = true;
    }
  }
  offer({"MODE DB2SQL", "WHEN", "VALUES", "INSERT", "UPDATE", "DELETE", "CALL"});
  if (eat("MODE")) {
    expect("DB2SQL");
    derby->db2SqlMode = true;
  }
  if (nameCompletionProbe_ && nameCompletionProbe_->offset >= current().range.begin) {
    auto &site = nameCompletionProbe_->derbyTrigger.emplace();
    const auto spelling = [&](const NamePart &part) {
      return canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
    };
    for (const auto &part : trigger->target) site.target.push_back(spelling(part));
    for (const auto &transition : derby->transitions) {
      if (transition.table == trigger->explicitRow ||
          (transition.table && trigger->timing == TriggerTiming::Before) ||
          (transition.oldValue && trigger->event == TriggerEvent::Insert) ||
          (!transition.oldValue && trigger->event == TriggerEvent::Delete)) continue;
      (transition.table ? site.tables : site.rows).push_back(spelling(transition.name));
    }
  }
  if (eat("WHEN")) {
    const auto &version = context_.options.nativeProductVersion;
    if (version && !version->couldMeet(10, 11))
      fail("Derby trigger WHEN requires 10.11 or later", DiagnosticCode::UnsupportedVersion);
    expect("(");
    trigger->when = expression();
    requireScalar(trigger->when);
    expect(")");
  }
  offer({"VALUES", "INSERT", "UPDATE", "DELETE", "CALL", "SELECT"});
  if (!at("VALUES") && !at("SELECT") && !at("INSERT") && !at("UPDATE") &&
      !at("DELETE") && !at("MERGE") && !at("CALL"))
    fail("Derby trigger requires a query, DML statement or CALL action");
  auto action = statement();
  trigger->body.push_back(storeQuery(std::move(action)));
  return result;
}

void validateDerbyPersistentTables(Compilation &c, std::size_t first) {
  for (std::size_t i = first; i < c.model.queries.size(); ++i) {
    const auto &query = c.model.queries[i];
    for (const auto &table : query.tables) {
      checkStop(c);
      if (table.pseudo || table.query || table.name.empty()) continue;
      const auto &schema = table.definition ? table.definition->schema :
          table.name.size() > 1 ? table.name[table.name.size() - 2] : query.context.schema;
      if (schema == "SESSION" || (table.definition && table.definition->sessionTemporary))
        c.report(DiagnosticCode::InvalidQueryShape, table.sourceNameOrigin,
                 "Derby views and triggers cannot reference SESSION schema relations");
    }
  }
}

void validateDerbyTrigger(Compilation &c, const ModelStatement &query, std::size_t first) {
  const auto &trigger = *query.trigger;
  validateDerbyPersistentTables(c, first);
  const auto inspect = [&](const ModelStatement &step) {
    for (const auto &expression : step.expressions) {
      checkStop(c);
      if (expression.kind == ExprKind::Parameter)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "Derby triggers cannot contain dynamic parameters");
      if (!expression.binding && expression.kind == ExprKind::Name && expression.name.size() == 2 &&
          (expression.name.front() == "OLD" || expression.name.front() == "NEW") &&
          std::none_of(trigger.derby->transitions.begin(), trigger.derby->transitions.end(), [&](const auto &transition) {
            return transition.name == expression.name.front();
          }))
        c.report(DiagnosticCode::UnknownColumn, expression.origin, "Derby trigger rows require a declared REFERENCING alias");
      if (trigger.timing != TriggerTiming::Before || !expression.binding || expression.binding->scope != query.id) continue;
      const auto &table = query.tables.at(expression.binding->table);
      if (table.rowVersion == DmlRowVersion::New && table.definition &&
          table.definition->columns.at(expression.binding->column).derbyGeneratedExpression)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "Derby BEFORE triggers cannot read a generated NEW column");
    }
  };
  inspect(query);
  for (std::size_t i = first; i < c.model.queries.size(); ++i) inspect(c.model.queries[i]);
  for (const auto id : trigger.body) {
    const auto &action = c.model.at(id - 1);
    if (action.target && action.target->pseudo)
      c.report(DiagnosticCode::InvalidQueryShape, action.target->sourceNameOrigin, "Derby transition tables are read-only");
    if (trigger.timing == TriggerTiming::Before &&
        (action.kind == StatementKind::Insert || action.kind == StatementKind::Update ||
         action.kind == StatementKind::Delete || action.kind == StatementKind::Merge))
      c.report(DiagnosticCode::InvalidQueryShape, action.origin, "Derby BEFORE triggers cannot perform DML");
  }
}

TableSource DerbyParser::dialectRowSource() {
  TableSource source;
  source.range.begin = current().range.begin;
  expect("TABLE");
  expect("(");
  const auto functionBegin = current().range.begin;
  source.name = referencedName(NameCompletionKind::RowFunction);
  if (source.name.size() > 2) fail("Derby table functions only allow a schema qualifier");
  expect("(");
  std::vector<ExprId> arguments;
  if (!eat(")")) {
    do {
      if (arguments.size() >= context_.options.limits.columnsPerQuery)
        fail("Derby table function argument limit exceeded", DiagnosticCode::ResourceLimit);
      const auto value = expression();
      requireScalar(value);
      arguments.push_back(value);
    } while (eat(","));
    expect(")");
  }
  source.derbyTableFunction = node({ExprKind::Call, {functionBegin, previous().range.end}, {},
                                   source.name, std::move(arguments)});
  expect(")");
  source.alias = alias(true);
  if (!source.alias) fail("Derby TABLE(function) requires a correlation name");
  if (at("(")) columnList(source.columnAliases);
  source.range.end = previous().range.end;
  return source;
}

std::optional<Statement> DerbyParser::dialectStatement() {
  if ((at("CREATE") || at("DROP")) && at("TRIGGER", 1)) return triggerStatement();
  if (at("DECLARE") && at("CURSOR", 2)) fail("Derby cursor names are assigned by JDBC");
  if (at("SET") && at("SQLID", 1)) fail("Derby SET SQLID requires CURRENT");
  if (at("SET") && (at("SCHEMA", 1) ||
      (at("CURRENT", 1) && (at("SCHEMA", 2) || at("SQLID", 2))))) {
    take();
    if (!eat("CURRENT") || !eat("SQLID")) expect("SCHEMA");
    eat("=");
    Statement statement;
    statement.kind = StatementKind::UseSchema;
    if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("USER");
    if (eat("USER")) {
      const auto origin = previous().range;
      statement.arguments.push_back(node({ExprKind::Call, origin, "KEYWORD",
                                          {{context_.ast.intern("USER"), false, origin}}, {}}));
    } else if (current().kind == TokenKind::Parameter && current().value == "?") {
      statement.arguments.push_back(primary());
    } else if (current().kind == TokenKind::String) {
      const auto schema = take();
      statement.useSchema = NamePart{context_.ast.intern(schema.value), true, schema.range};
    } else {
      const auto schema = referencedName(NameCompletionKind::Schema);
      if (schema.size() != 1) fail("Derby SET SCHEMA expects an unqualified schema name");
      statement.useSchema = schema.front();
    }
    if (statement.useSchema && context_.ast.identifier(statement.useSchema->identifier).empty())
      fail("Derby schema name must be nonempty");
    return statement;
  }
  if (!at("DECLARE") || !at("GLOBAL", 1)) return {};
  const auto begin = take().range.begin;
  expect("GLOBAL");
  expect("TEMPORARY");
  expect("TABLE");
  Statement statement;
  statement.kind = StatementKind::Create;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  ddl.temporary = ddl.globalTemporary = ddl.unlogged = true;
  auto &temporary = ddl.derbyTemporaryTable.emplace();
  ddl.name = qualifiedName();
  expect("(");
  do {
    syntaxNode();
    if (constraintStart()) ddl.constraints.push_back(constraintSpec());
    else ddl.definitions.push_back(columnSpec());
  } while (eat(","));
  expect(")");
  bool notLogged = false;
  for (;;) {
    if (completionNameAhead()) {
      auto &keywords = nameCompletionProbe_->keywords;
      if (!notLogged) keywords.emplace_back("NOT LOGGED");
      if (!temporary.preserveRowsOnCommit) keywords.emplace_back("ON COMMIT");
      if (!temporary.explicitRollback) keywords.emplace_back("ON ROLLBACK DELETE ROWS");
    }
    if (eat("NOT")) {
      if (notLogged) fail("duplicate Derby temporary table NOT LOGGED clause");
      expect("LOGGED");
      notLogged = true;
    } else if (eat("ON")) {
      if (eat("COMMIT")) {
        if (temporary.preserveRowsOnCommit) fail("duplicate Derby temporary table ON COMMIT clause");
        temporary.preserveRowsOnCommit = eat("PRESERVE");
        if (!*temporary.preserveRowsOnCommit) expect("DELETE");
      } else {
        expect("ROLLBACK");
        if (temporary.explicitRollback) fail("duplicate Derby temporary table ON ROLLBACK clause");
        expect("DELETE");
        temporary.explicitRollback = true;
      }
      expect("ROWS");
    } else {
      break;
    }
  }
  if (!notLogged) fail("Derby temporary table declarations require NOT LOGGED");
  temporary.origin = {begin, previous().range.end};
  return statement;
}

void DerbyParser::validateDialectStatement(const Statement &statement) {
  if (statement.ddl && (statement.ddl->ifExists || statement.ddl->ifNotExists))
    fail("Derby DDL does not support IF EXISTS or IF NOT EXISTS", DiagnosticCode::UnsupportedSyntax);
}

void DerbyParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  const auto base = asciiUpper(context_.ast.identifier(type.name.front().identifier));
  const bool longCharacter = type.name.size() == 1 && base == "LONG" && eat("VARCHAR");
  if (longCharacter) type.modifiers.emplace_back("VARCHAR");
  if (!at("FOR") || !at("BIT", 1)) return;
  if (type.name.size() != 1 ||
      (!longCharacter && base != "VARCHAR" && base != "CHAR" && base != "CHARACTER"))
    fail("Derby FOR BIT DATA requires a character string type");
  take();
  expect("BIT");
  expect("DATA");
  type.modifiers.emplace_back("FOR BIT DATA");
}

void DerbyParser::pagination(SelectStatement &query) {
  offsetFetch(query, false);
  if (query.limit.withTies) fail("Derby FETCH requires ONLY", DiagnosticCode::InvalidQueryShape);
}

void DerbyParser::queryTail(SelectStatement &query) {
  pagination(query);
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  BasicDerbyCursorClause<NamePart> cursor;
  cursor.origin.begin = current().range.begin;
  if (eat("FOR")) {
    offer({"UPDATE", "READ ONLY", "FETCH ONLY"});
    if (eat("UPDATE")) {
      cursor.mode = DerbyCursorMode::Update;
      offer({"OF", "WITH"});
      if (eat("OF")) {
        do {
          syntaxNode();
          if (query.tables.size() == 1) noteTableColumn(query.tables.front().name);
          cursor.columns.push_back(namePart());
          if (at(".")) fail("Derby FOR UPDATE OF requires unqualified column names");
        } while (eat(","));
      }
    } else {
      cursor.mode = eat("READ") ? DerbyCursorMode::ReadOnly : DerbyCursorMode::FetchOnly;
      if (*cursor.mode == DerbyCursorMode::FetchOnly) expect("FETCH");
      offer({"ONLY"});
      expect("ONLY");
    }
  }
  constexpr std::array levels{Db2Isolation::UncommittedRead, Db2Isolation::CursorStability,
                              Db2Isolation::ReadStability, Db2Isolation::RepeatableRead};
  if (at("WITH") && !at("NO", 1) && !at("DATA", 1) && !at("CHECK", 1)) {
    take();
    offer({"UR", "CS", "RS", "RR"});
    const auto level = std::find_if(levels.begin(), levels.end(), [&](auto candidate) {
      return at(db2IsolationName(candidate));
    });
    if (level == levels.end()) fail("Derby WITH isolation requires UR, CS, RS or RR");
    cursor.isolation = *level;
    take();
  }
  if (cursor.mode == DerbyCursorMode::Update && (at("NOWAIT") || at("SKIP") || at("WAIT")))
    fail("Derby FOR UPDATE has no lock-wait modifier");
  if (cursor.mode || cursor.isolation) {
    if (at("FOR")) fail("Derby allows one cursor mode before WITH isolation");
    if (cursor.isolation && at("WITH")) fail("duplicate Derby isolation clause");
    cursor.origin.end = previous().range.end;
    query.derbyCursor = std::move(cursor);
  }
}

std::pair<std::string, int> DerbyParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 65};
  return Parser::binaryOperator();
}
} // namespace quesail::sql::compiler
