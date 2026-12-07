#include "frontends.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <set>

namespace quesail::sql::compiler {

bool QuestDbParser::nativeTimeJoinAhead() const {
  return (at("ASOF") || at("LT") || at("SPLICE")) && at("JOIN", 1);
}

bool QuestDbParser::nameToken() const {
  if (nativeTimeJoinAhead() || at("TOLERANCE") || (at("TIMESTAMP") && at("(", 1)) ||
      (at("LATEST") && at("ON", 1)) || (at("SAMPLE") && at("BY", 1))) return false;
  return Parser::nameToken() || at("VALUE");
}

void QuestDbParser::fromPrimarySuffix(TableSource &source) {
  if (!at("TIMESTAMP") || !at("(", 1)) return;
  const auto begin = take().range.begin;
  expect("(");
  if (completionNameAhead() && !source.name.empty()) noteTableColumn(source.name);
  const auto column = namePart();
  expect(")");
  source.questDbTimestampOverride = {column, {begin, previous().range.end}, column.range};
  source.range.end = previous().range.end;
}

std::optional<JoinKind> QuestDbParser::dialectJoinOperator(Relation &relation) {
  if (!nativeTimeJoinAhead()) return std::nullopt;
  auto &time = relation.questDbTimeJoin.emplace();
  time.origin = current().range;
  if (eat("ASOF")) time.kind = QuestDbTimeJoinKind::AsOf;
  else if (eat("LT")) time.kind = QuestDbTimeJoinKind::LessThan;
  else {
    expect("SPLICE");
    time.kind = QuestDbTimeJoinKind::Splice;
  }
  expect("JOIN");
  time.origin.end = previous().range.end;
  return time.kind == QuestDbTimeJoinKind::Splice ? JoinKind::Full : JoinKind::Left;
}

bool QuestDbParser::dialectJoinCondition(Relation &relation) {
  if (!relation.questDbTimeJoin) return false;
  auto &time = *relation.questDbTimeJoin;
  if (eat("ON")) {
    const auto id = expression();
    const auto &on = context_.ast.expression(id);
    const auto key = [&](ExprId item) {
      const auto &column = context_.ast.expression(item);
      if (column.kind != ExprKind::Name || column.name.size() != 1) {
        context_.report(DiagnosticCode::InvalidQueryShape, column.range,
                        "QuestDB same-name join keys must be unqualified column names");
        throw ParseFailure{};
      }
      if (time.sameNameKeys.size() >= context_.options.limits.columnsPerQuery)
        fail("QuestDB time-series join key limit exceeded", DiagnosticCode::ResourceLimit);
      time.sameNameKeys.push_back({column.name.front(), column.range});
    };
    if (on.kind == ExprKind::Row && on.value.empty()) {
      for (auto item : on.operands) key(item);
    } else if (on.kind == ExprKind::Name) {
      key(id);
    } else {
      requireScalar(id);
      relation.condition = id;
    }
  } else if (at("USING")) {
    fail("QuestDB time-series joins use ON for same-name keys");
  }
  if (eat("TOLERANCE")) {
    if (time.kind == QuestDbTimeJoinKind::Splice)
      fail("QuestDB TOLERANCE is available for ASOF and LT joins only");
    time.tolerance.emplace();
    const auto token = current();
    const auto spelling = std::string_view(token.value);
    const auto unit = spelling.find_first_not_of("0123456789");
    if (token.kind != TokenKind::Duration || unit == std::string_view::npos ||
        unit + 1 != spelling.size() || std::string_view("nUTsmhdw").find(spelling[unit]) == std::string_view::npos)
      fail("QuestDB TOLERANCE requires a positive integer followed by n, U, T, s, m, h, d, or w",
           DiagnosticCode::InvalidQueryShape);
    std::uint32_t amount = 0;
    const auto result = std::from_chars(spelling.data(), spelling.data() + unit, amount);
    if (result.ec != std::errc{} || !amount || amount > std::numeric_limits<std::int32_t>::max())
      fail("QuestDB TOLERANCE must be between 1 and 2147483647", DiagnosticCode::InvalidQueryShape);
    time.tolerance = QuestDbJoinTolerance{amount, spelling[unit], token.range};
    take();
    if (at("ON")) fail("QuestDB ON must precede TOLERANCE");
  }
  return true;
}

bool QuestDbParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table ||
      !(at("TIMESTAMP") || (at("PARTITION") && at("BY", 1)))) return false;
  if (!ddl.questDbTable) ddl.questDbTable.emplace();
  auto &layout = *ddl.questDbTable;
  if (eat("TIMESTAMP")) {
    if (layout.timestamp) fail("duplicate QuestDB designated timestamp");
    expect("(");
    layout.timestamp = namePart();
    expect(")");
  } else {
    if (layout.partition) fail("duplicate QuestDB partition unit");
    const auto begin = take().range.begin;
    expect("BY");
    if (eat("HOUR")) layout.partition = QuestDbPartition::Hour;
    else if (eat("DAY")) layout.partition = QuestDbPartition::Day;
    else if (eat("WEEK")) layout.partition = QuestDbPartition::Week;
    else if (eat("MONTH")) layout.partition = QuestDbPartition::Month;
    else if (eat("YEAR")) layout.partition = QuestDbPartition::Year;
    else if (eat("NONE")) layout.partition = QuestDbPartition::None;
    else fail("unknown QuestDB partition unit");
    layout.partitionRange = {begin, previous().range.end};
  }
  return true;
}

void QuestDbParser::beforeSelectOrder(SelectStatement &query) {
  if (eat("LATEST")) {
    const auto begin = previous().range.begin;
    auto &latest = query.questDbLatest.emplace();
    expect("ON");
    latest.timestamp = nameExpression();
    expect("PARTITION");
    expect("BY");
    do {
      if (latest.keys.size() >= context_.options.limits.columnsPerQuery)
        fail("QuestDB latest partition column limit exceeded", DiagnosticCode::ResourceLimit);
      latest.keys.push_back(nameExpression());
    } while (eat(","));
    latest.origin = {begin, previous().range.end};
  }
  if (eat("SAMPLE")) {
    auto &sample = query.questDbSample.emplace();
    const auto begin = previous().range.begin;
    expect("BY");
    const auto spec = std::string_view(current().value);
    const auto unit = spec.find_first_not_of("0123456789");
    if ((current().kind != TokenKind::Duration && current().kind != TokenKind::Word) ||
        unit == std::string_view::npos || unit + 1 != spec.size() ||
        std::string_view("nUTsmhdwMy").find(spec[unit]) == std::string_view::npos)
      fail("QuestDB SAMPLE BY requires a time unit immediately after the optional count");
    if (unit) {
      const auto result = std::from_chars(spec.data(), spec.data() + unit, sample.amount);
      if (result.ec != std::errc{} || sample.amount == 0)
        fail("QuestDB SAMPLE BY interval must be a positive integer", DiagnosticCode::InvalidQueryShape);
    }
    sample.unit = spec[unit];
    take();
    if (eat("FILL")) {
      expect("(");
      do {
        if (sample.fill.size() >= context_.options.limits.columnsPerQuery)
          fail("QuestDB sample fill limit exceeded", DiagnosticCode::ResourceLimit);
        const auto fill = current();
        if (eat("NONE")) sample.fill.push_back({QuestDbFillKind::None, 0, fill.range});
        else if (eat("NULL")) sample.fill.push_back({QuestDbFillKind::Null, 0, fill.range});
        else if (eat("PREV")) {
          ExprId value = 0;
          if (eat("(")) {
            value = expression();
            requireScalar(value);
            expect(")");
          }
          sample.fill.push_back({QuestDbFillKind::Previous, value, {fill.range.begin, previous().range.end}});
        } else if (eat("LINEAR")) sample.fill.push_back({QuestDbFillKind::Linear, 0, fill.range});
        else {
          const auto value = expression();
          requireScalar(value);
          sample.fill.push_back({QuestDbFillKind::Value, value, context_.ast.expression(value).range});
        }
      } while (eat(","));
      expect(")");
    }
    if (eat("ALIGN")) {
      expect("TO");
      if (eat("CALENDAR")) {
        sample.alignment = QuestDbSampleAlignment::Calendar;
      } else {
        expect("FIRST");
        expect("OBSERVATION");
        sample.alignment = QuestDbSampleAlignment::FirstObservation;
      }
    }
    sample.origin = {begin, previous().range.end};
  }
}

ExprId QuestDbParser::nameExpression() {
  const auto part = namePart();
  QualifiedName name{part};
  const auto range = part.range;
  return node({ExprKind::Name, range, {}, std::move(name), {}});
}

void QuestDbParser::pagination(SelectStatement &query) {
  if (!eat("LIMIT")) return;
  query.limit.syntax = LimitSyntax::LimitOffset;
  const auto endpoint = [&] {
    if (at("-")) {
      const auto begin = take().range.begin;
      const auto count = limitValue();
      return node({ExprKind::Unary, {begin, previous().range.end}, "-", {}, {count}});
    }
    return limitValue();
  };
  const auto begin = current().range.begin;
  const auto first = endpoint();
  if (eat(",")) {
    query.limit.rowNumberRange = RowNumberRange{first, endpoint(), {begin, previous().range.end}};
    query.limit.syntax = LimitSyntax::CommaLimit;
  } else {
    query.limit.count = first;
  }
}

namespace {
struct QuestDbTimeAxis {
  enum class State { Unknown, Absent, Ascending, Descending };
  State state = State::Unknown;
  std::string column;
  std::optional<int> precision;
  // Ordinary joins can feed SAMPLE BY even when they expose no timestamp to a time-series join.
  bool sampleOrderUnknown = false;
};

struct QuestDbJoinKeyLookup {
  std::optional<ColumnBinding> binding;
  bool complete = true;
  bool ambiguous = false;
};

QuestDbJoinKeyLookup questDbJoinKey(Compilation &c, const ModelStatement &query,
                                    const std::vector<std::size_t> &tables, std::string_view key) {
  QuestDbJoinKeyLookup result;
  const auto folded = asciiUpper(key);
  for (auto i : tables) {
    checkStop(c);
    const auto &definition = query.tables.at(i).definition;
    if (!definition) {
      result.complete = false;
      continue;
    }
    result.complete &= definition->complete;
    for (std::size_t j = 0; j < definition->columns.size(); ++j) {
      if ((j & 63) == 0) checkStop(c);
      if (asciiUpper(definition->columns[j].name) != folded) continue;
      result.ambiguous |= result.binding.has_value();
      result.binding = ColumnBinding{i, j, query.id};
    }
  }
  return result;
}

SqlType questDbJoinColumnType(const Compilation &c, const ModelStatement &query, ColumnBinding binding) {
  const auto &table = query.tables.at(binding.table);
  if (table.query) {
    const auto &source = c.model.queries.at(table.query - 1);
    if (source.projections.size() == table.definition->columns.size() &&
        std::none_of(source.projections.begin(), source.projections.end(), [&](const auto &projection) {
          return source.expressions.at(projection.expression).kind == ExprKind::Star;
        }))
      return c.model.types.get(source.expressions.at(source.projections.at(binding.column).expression).sqlType);
  }
  const auto &type = table.definition->columns.at(binding.column).sqlType;
  return type ? *type : SqlType{};
}

void checkQuestDbJoinKeyType(Compilation &c, const SqlType &a, const SqlType &b, SourceRange origin) {
  if (a.family == TypeFamily::Unknown || b.family == TypeFamily::Unknown) return;
  if (a.family != b.family || a.arrayDimensions != b.arrayDimensions ||
      (a.bits && b.bits && a.bits != b.bits) ||
      (a.family == TypeFamily::Timestamp && a.precision && b.precision && a.precision != b.precision))
    c.report(DiagnosticCode::InvalidQueryShape, origin, "QuestDB time-series join key types differ");
}

void validateQuestDbJoinTolerance(Compilation &c, const QuestDbJoinTolerance &tolerance,
                                  const QuestDbTimeAxis &left, const QuestDbTimeAxis &right) {
  constexpr std::string_view units = "nUTsmhdw";
  constexpr std::uint64_t nanos[]{1, 1000, 1000000, 1000000000, 60000000000ULL,
                                 3600000000000ULL, 86400000000000ULL, 604800000000000ULL};
  const auto scale = left.precision == 9 || right.precision == 9 ? 1u : 1000u;
  const auto ticks = nanos[units.find(tolerance.unit)] / scale;
  if (ticks && tolerance.amount > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) / ticks)
    c.report(DiagnosticCode::InvalidQueryShape, tolerance.origin,
             "QuestDB TOLERANCE overflows the join timestamp precision");
}

void resolveQuestDbJoinKeys(Compilation &c, const ModelStatement &query, const ModelRelation &relation,
                             ModelQuestDbTimeJoin &time) {
  const auto stop = [&] { checkStop(c); };
  const auto left = relationLeaves(query, relation.left, stop);
  const auto right = relationLeaves(query, relation.right, stop);
  for (const auto &key : time.sameNameKeys) {
    const auto a = questDbJoinKey(c, query, left, key.name);
    const auto b = questDbJoinKey(c, query, right, key.name);
    if (a.ambiguous || b.ambiguous) {
      c.report(DiagnosticCode::AmbiguousColumn, key.origin, "QuestDB time-series join key is ambiguous: " + key.name);
    } else if ((!a.binding && a.complete) || (!b.binding && b.complete)) {
      c.report(DiagnosticCode::UnknownColumn, key.origin, "QuestDB time-series join key must occur on both sides: " + key.name);
    } else if (a.binding && b.binding && a.complete && b.complete) {
      checkQuestDbJoinKeyType(c, questDbJoinColumnType(c, query, *a.binding),
                              questDbJoinColumnType(c, query, *b.binding), key.origin);
      time.boundKeys.emplace_back(*a.binding, *b.binding);
    }
  }
  if (!relation.condition) return;
  const auto in = [&](const ColumnBinding &binding, const auto &side) {
    return binding.scope == query.id && std::find(side.begin(), side.end(), binding.table) != side.end();
  };
  std::vector<ExprId> terms{relation.condition};
  while (!terms.empty()) {
    checkStop(c);
    const auto id = terms.back();
    terms.pop_back();
    const auto &term = query.expressions.at(id);
    if (term.kind == ExprKind::Binary && term.value == "AND") {
      terms.push_back(term.operands.at(1));
      terms.push_back(term.operands.at(0));
      continue;
    }
    if (term.kind != ExprKind::Binary || term.value != "=" ||
        query.expressions.at(term.operands.at(0)).kind != ExprKind::Name ||
        query.expressions.at(term.operands.at(1)).kind != ExprKind::Name) {
      c.report(DiagnosticCode::InvalidQueryShape, term.origin,
               "QuestDB time-series joins require equality between columns, optionally combined with AND");
      continue;
    }
    const auto &a = query.expressions.at(term.operands.at(0));
    const auto &b = query.expressions.at(term.operands.at(1));
    if (!a.binding || !b.binding) continue;
    const auto &first = *a.binding;
    const auto &second = *b.binding;
    if (in(first, left) && in(second, right)) {
      checkQuestDbJoinKeyType(c, c.model.types.get(a.sqlType), c.model.types.get(b.sqlType), term.origin);
      time.boundKeys.emplace_back(first, second);
    } else if (in(second, left) && in(first, right)) {
      checkQuestDbJoinKeyType(c, c.model.types.get(a.sqlType), c.model.types.get(b.sqlType), term.origin);
      time.boundKeys.emplace_back(second, first);
    } else {
      c.report(DiagnosticCode::InvalidQueryShape, term.origin,
               "QuestDB time-series join equality must compare opposite inputs");
    }
  }
}

QuestDbTimeAxis questDbProjectionAxis(const ModelStatement &query, QuestDbTimeAxis axis) {
  using State = QuestDbTimeAxis::State;
  if (axis.state != State::Ascending && axis.state != State::Descending) return axis;
  if (query.distinct || query.setOperation || query.questDbSample || query.questDbLatest ||
      !query.groupBy.empty())
    return {};
  const auto refersToAxis = [&](const ModelExpression &value) {
    return value.kind == ExprKind::Name && !value.name.empty() &&
        asciiUpper(value.name.back()) == asciiUpper(axis.column);
  };
  if (!query.orderBy.empty()) {
    const auto &sort = query.orderBy.front();
    const auto &order = query.expressions.at(sort.expression);
    const auto &source = order.outputColumn && *order.outputColumn < query.projections.size()
        ? query.expressions.at(query.projections[*order.outputColumn].expression) : order;
    if (refersToAxis(source))
      axis.state = sort.descending ? State::Descending : State::Ascending;
    else
      return order.kind == ExprKind::Name ? QuestDbTimeAxis{State::Absent, {}, {}} : QuestDbTimeAxis{};
  }
  for (const auto &projection : query.projections)
    if (!projection.alias.empty() && refersToAxis(query.expressions.at(projection.expression))) {
      axis.column = projection.alias;
      break;
    }
  return axis; // QuestDB preserves a designated timestamp hidden by a simple projection.
}
void validateQuestDbSample(Compilation &c, const ModelStatement &query, const QuestDbTimeAxis &axis) {
  if (!query.questDbSample) return;
  const auto &sample = *query.questDbSample;
  using AxisState = QuestDbTimeAxis::State;
  if (!query.from || (!axis.sampleOrderUnknown &&
      (axis.state == AxisState::Absent || axis.state == AxisState::Descending)))
    c.report(DiagnosticCode::InvalidQueryShape, sample.origin,
             "QuestDB SAMPLE BY requires an ascending designated timestamp in its source");
  if (sample.fill.empty()) return;
  if (sample.fill.size() > 1) {
    const auto none = std::find_if(sample.fill.begin(), sample.fill.end(),
        [](const auto &fill) { return fill.kind == QuestDbFillKind::None; });
    if (none != sample.fill.end()) {
      c.report(DiagnosticCode::InvalidQueryShape, none->origin, "QuestDB FILL(NONE) must be used alone");
      return;
    }
  } else if (sample.fill.front().kind != QuestDbFillKind::Value) {
    return; // A single named strategy can be applied to several aggregates.
  }
  // Equal aggregate calls may share a single fill slot on the server. Count only
  // distinct known aggregate names at the projection level to get a lower bound.
  std::set<std::string> aggregateNames;
  for (const auto &projection : query.projections) {
    checkStop(c);
    const auto &value = query.expressions.at(projection.expression);
    if (value.kind != ExprKind::Call || value.window || value.name.size() != 1) continue;
    const auto routine = builtinOperator(c.dialect, value.name, value.nameQuoted, value.argumentCount());
    if (routine && routine->kind == RoutineKind::Aggregate)
      aggregateNames.insert(asciiUpper(value.name.front()));
  }
  if (sample.fill.size() < aggregateNames.size())
    c.report(DiagnosticCode::InvalidQueryShape, sample.fill.back().origin,
             "QuestDB SAMPLE BY has too few FILL values for its aggregate outputs");
}
} // namespace

void validateQuestDbTimeJoins(Compilation &c, const std::vector<QueryId> &bindingOrder) {
  using State = QuestDbTimeAxis::State;
  std::vector<QuestDbTimeAxis> output(c.model.queries.size() + 1);
  for (const auto id : bindingOrder) {
    checkStop(c);
    auto &query = c.model.queries.at(id - 1);
    if (!query.from) {
      validateQuestDbSample(c, query, {});
      continue;
    }
    std::vector<QuestDbTimeAxis> axes(query.relations.size() + 1);
    for (std::size_t i = 0; i < query.relations.size(); ++i) {
      checkStop(c);
      auto &relation = query.relations[i];
      auto &axis = axes[i + 1];
      if (!relation.left) {
        const auto &table = query.tables.at(relation.table);
        if (table.query) {
          axis = output.at(table.query);
        } else if (table.definition && table.definition->questDbTimestamp) {
          const auto &column = *table.definition->questDbTimestamp;
          axis = {column.empty() ? State::Absent : State::Ascending, column, {}};
        }
        if (table.questDbTimestampOverride || (!axis.precision && axis.state == State::Ascending)) {
          const auto &explicitAxis = table.questDbTimestampOverride;
          const auto &name = explicitAxis ? explicitAxis->column : axis.column;
          const auto found = questDbJoinKey(c, query, {relation.table}, name);
          if (explicitAxis && !found.binding && found.complete) {
            c.report(DiagnosticCode::UnknownColumn, explicitAxis->columnOrigin, "unknown QuestDB timestamp column: " + name);
          } else if (found.binding) {
            const auto type = questDbJoinColumnType(c, query, *found.binding);
            if (explicitAxis && type.family != TypeFamily::Unknown &&
                (type.family != TypeFamily::Timestamp || type.arrayDimensions)) {
              c.report(DiagnosticCode::InvalidQueryShape, explicitAxis->columnOrigin,
                       "QuestDB TIMESTAMP designation requires a timestamp column");
            } else if (explicitAxis) {
              // The declaration supplies the expected order. The server still
              // checks the actual row order when reading the data.
              axis = {State::Ascending, name, type.precision};
            } else {
              axis.precision = type.precision;
            }
          }
        }
      } else if (!relation.questDbTimeJoin) {
        axis.state = State::Absent;
        axis.sampleOrderUnknown = true;
      } else {
        auto time = std::make_shared<ModelQuestDbTimeJoin>(*relation.questDbTimeJoin);
        const auto requireAxis = [&](const QuestDbTimeAxis &input, const char *side) {
          if (input.state == State::Absent || input.state == State::Descending)
            c.report(DiagnosticCode::InvalidQueryShape, time->origin, std::string(side) +
                     (input.state == State::Absent ? " side of QuestDB time-series join has no designated timestamp"
                                                   : " side of QuestDB time-series join needs ascending timestamp order"));
        };
        const auto &left = axes.at(relation.left);
        const auto &right = axes.at(relation.right);
        requireAxis(left, "left");
        requireAxis(right, "right");
        if (time->tolerance) validateQuestDbJoinTolerance(c, *time->tolerance, left, right);
        resolveQuestDbJoinKeys(c, query, relation, *time);
        axis = time->kind == QuestDbTimeJoinKind::Splice ? QuestDbTimeAxis{State::Absent, {}, {}}
                                                       : axes.at(relation.left);
        relation.questDbTimeJoin = std::move(time);
      }
    }
    const auto &source = axes.at(query.from);
    validateQuestDbSample(c, query, source);
    output[id] = questDbProjectionAxis(query, source);
  }
}

bool DataFusionSqlParser::nameToken() const {
  return Parser::nameToken() || at("TIME") || at("VALUE");
}

void DataFusionSqlParser::pagination(SelectStatement &query) {
  limitOffset(query, false, true);
}

ExprId DataFusionSqlParser::specializedValue() {
  if (!eat("INTERVAL")) return 0;
  const auto begin = previous().range.begin;
  if (current().kind != TokenKind::String) fail("INTERVAL requires a string literal");
  const auto literal = take();
  Expr interval{ExprKind::Interval, {begin, literal.range.end}, literal.value, {}, {}};
  interval.interval = std::make_shared<const IntervalSpec>();
  return node(std::move(interval));
}

ExprId DataFusionSqlParser::postfix(ExprId value) {
  for (;;) {
    const auto begin = context_.ast.expression(value).range.begin;
    if (eat("::")) value = castType(value, begin);
    else if (eat("[")) {
      if (current().kind != TokenKind::String)
        fail("this SQL field access requires a string key", DiagnosticCode::UnsupportedSyntax);
      const auto key = primary();
      expect("]");
      value = node({ExprKind::Subscript, {begin, previous().range.end}, "[]", {}, {value, key}});
    } else {
      return value;
    }
  }
}

void InfluxDb3Parser::validateDialectStatement(const Statement &statement) {
  if (statement.kind != StatementKind::Select)
    fail("InfluxDB 3 Core SQL endpoint accepts queries", DiagnosticCode::UnsupportedSyntax);
}

Statement CnosDbParser::inspectionStatement() {
  Statement statement;
  statement.kind = StatementKind::Inspect;
  auto &inspection = statement.inspection.emplace();
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  if (eat("DESCRIBE") || eat("DESC")) {
    inspection.kind = InspectionKind::Describe;
    offer({"TABLE", "DATABASE"});
    if (eat("TABLE")) {
      inspection.target = referencedName(NameCompletionKind::Relation);
      if (inspection.target.size() > 2) fail("CnosDB DESCRIBE TABLE accepts at most database.table");
    } else {
      expect("DATABASE");
      inspection.object = InspectionObject::Database;
      inspection.target = referencedName(NameCompletionKind::Database);
      if (inspection.target.size() != 1) fail("CnosDB DESCRIBE DATABASE requires an unqualified name");
    }
  } else {
    expect("SHOW");
    offer({"TABLES", "DATABASES", "QUERIES"});
    if (eat("TABLES")) inspection.kind = InspectionKind::Tables;
    else if (eat("DATABASES")) inspection.kind = InspectionKind::Databases;
    else if (eat("QUERIES")) inspection.kind = InspectionKind::CnosDbQueries;
    else if (at("SERIES") || at("TAG"))
      fail("CnosDB series and tag inspection requires a separate grammar", DiagnosticCode::UnsupportedSyntax);
    else fail("expected TABLES, DATABASES or QUERIES after CnosDB SHOW");
  }
  if (current().kind != TokenKind::End && !at(";"))
    fail("expected end of CnosDB inspection statement");
  return statement;
}

bool CnosDbParser::customTableElement(DdlSyntax &ddl) {
  if (!at("TAGS") || !at("(", 1)) return false;
  if (ddl.definitions.empty())
    fail("CnosDB TAGS follows at least one field definition");
  if (!ddl.cnosDbTags.empty()) fail("duplicate CnosDB TAGS clause");
  take();
  columnList(ddl.cnosDbTags);
  if (!at(")")) fail("CnosDB TAGS must end the table definition");
  return true;
}

namespace {
constexpr auto cnosDbOptions = std::array{
    "TTL", "SHARD", "VNODE_DURATION", "REPLICA", "PRECISION", "MAX_MEMCACHE_SIZE",
    "MEMCACHE_PARTITIONS", "WAL_MAX_FILE_SIZE", "WAL_SYNC", "STRICT_WRITE", "MAX_CACHE_READERS"};

std::optional<std::uint64_t> cnosDbUnsigned(std::string_view text) {
  if (text.empty()) return std::nullopt;
  std::uint64_t value = 0;
  const auto parsed = std::from_chars(text.data(), text.data() + text.size(), value);
  if (parsed.ec != std::errc{} || parsed.ptr != text.data() + text.size()) return std::nullopt;
  return value;
}

std::optional<CnosDbDuration> cnosDbDuration(std::string_view text) {
  if (asciiUpper(text) == "INF") return CnosDbDuration{0, 0, true};
  constexpr auto maximum = std::numeric_limits<std::uint64_t>::max();
  constexpr std::uint64_t nanosPerSecond = 1000000000;
  if (const auto days = cnosDbUnsigned(text.size() && text.front() == '+' ? text.substr(1) : text)) {
    if (*days > maximum / 86400) return std::nullopt;
    return CnosDbDuration{*days * 86400, 0, false};
  }
  const auto spaces = [](std::string_view &value) {
    const auto start = value.find_first_not_of(" \t\r\n\f\v");
    value = start == std::string_view::npos ? std::string_view{} : value.substr(start);
  };
  CnosDbDuration result;
  bool any = false;
  spaces(text);
  while (!text.empty()) {
    static constexpr std::pair<std::string_view, std::uint64_t> units[]{
      {"ns", 1}, {"nsec", 1}, {"us", 1000}, {"usec", 1000}, {"ms", 1000000}, {"msec", 1000000},
      {"s", nanosPerSecond}, {"sec", nanosPerSecond}, {"second", nanosPerSecond}, {"seconds", nanosPerSecond},
      {"m", 60000000000ULL}, {"min", 60000000000ULL}, {"minute", 60000000000ULL}, {"minutes", 60000000000ULL},
      {"h", 3600000000000ULL}, {"hr", 3600000000000ULL}, {"hrs", 3600000000000ULL},
      {"hour", 3600000000000ULL}, {"hours", 3600000000000ULL},
      {"d", 86400000000000ULL}, {"day", 86400000000000ULL}, {"days", 86400000000000ULL},
      {"w", 604800000000000ULL}, {"wk", 604800000000000ULL}, {"wks", 604800000000000ULL},
      {"week", 604800000000000ULL}, {"weeks", 604800000000000ULL},
      {"M", 2630016000000000ULL}, {"month", 2630016000000000ULL}, {"months", 2630016000000000ULL},
      {"y", 31557600000000000ULL}, {"yr", 31557600000000000ULL}, {"yrs", 31557600000000000ULL},
      {"year", 31557600000000000ULL}, {"years", 31557600000000000ULL}};
    const auto split = text.find_first_not_of("0123456789");
    if (!split || split == std::string_view::npos) return std::nullopt;
    const auto amount = cnosDbUnsigned(text.substr(0, split));
    if (!amount) return std::nullopt;
    text.remove_prefix(split);
    spaces(text);
    const auto unitEnd = text.find_first_not_of("abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ");
    const auto unit = text.substr(0, unitEnd);
    const auto found = std::find_if(std::begin(units), std::end(units),
                                   [&](const auto &entry) { return entry.first == unit; });
    if (found == std::end(units)) return std::nullopt;
    const auto factor = found->second;
    std::uint64_t seconds = 0, fraction = result.nanoseconds;
    if (factor < nanosPerSecond) {
      const auto unitsPerSecond = nanosPerSecond / factor;
      seconds = *amount / unitsPerSecond;
      fraction += (*amount % unitsPerSecond) * factor;
    } else {
      if (*amount > maximum / (factor / nanosPerSecond)) return std::nullopt;
      seconds = *amount * (factor / nanosPerSecond);
    }
    const auto carry = fraction / nanosPerSecond;
    if (seconds > maximum - result.seconds || carry > maximum - result.seconds - seconds)
      return std::nullopt;
    result.seconds += seconds + carry;
    result.nanoseconds = static_cast<std::uint32_t>(fraction % nanosPerSecond);
    text.remove_prefix(unit.size());
    spaces(text);
    any = true;
  }
  return any ? std::optional<CnosDbDuration>(result) : std::nullopt;
}
} // namespace

const char *cnosDbDatabaseOptionName(CnosDbDatabaseOptionKind option) {
  const auto index = static_cast<std::size_t>(option);
  return index < cnosDbOptions.size() ? cnosDbOptions[index] : "";
}

CnosDbDatabaseOption CnosDbParser::databaseOption(bool alter) {
  using Kind = CnosDbDatabaseOptionKind;
  syntaxNode();
  const auto key = current();
  const auto found = std::find(cnosDbOptions.begin(), cnosDbOptions.end(), asciiUpper(key.value));
  if (key.kind != TokenKind::Word || found == cnosDbOptions.end()) fail("expected a CnosDB database option");
  const auto kind = static_cast<Kind>(found - cnosDbOptions.begin());
  if (alter && kind >= Kind::Precision)
    fail("CnosDB ALTER DATABASE can change only TTL, SHARD, VNODE_DURATION or REPLICA");
  take();
  const auto value = current();
  CnosDbDatabaseOption option{kind, std::uint64_t{0}, value.value, {key.range.begin, value.range.end}, value.range};
  if (kind == Kind::Shard || kind == Kind::Replica || kind == Kind::MemcachePartitions ||
      kind == Kind::MaxCacheReaders) {
    const auto number = value.kind == TokenKind::Number ? cnosDbUnsigned(value.value) : std::nullopt;
    if (!number || (!*number && (kind == Kind::Shard || kind == Kind::Replica)))
      fail("CnosDB SHARD and REPLICA require positive integers, and cache counts require unsigned integers",
           DiagnosticCode::InvalidQueryShape);
    option.value = *number;
  } else {
    if (value.kind != TokenKind::String) fail("CnosDB database option requires a quoted string");
    if (kind == Kind::Ttl || kind == Kind::VnodeDuration) {
      const auto duration = cnosDbDuration(value.value);
      if (!duration) fail("invalid CnosDB database duration", DiagnosticCode::InvalidQueryShape);
      option.value = *duration;
    } else if (kind == Kind::Precision) {
      const auto precision = asciiUpper(value.value);
      if (precision == "MS") option.value = CnosDbPrecision::Millisecond;
      else if (precision == "US") option.value = CnosDbPrecision::Microsecond;
      else if (precision == "NS") option.value = CnosDbPrecision::Nanosecond;
      else fail("CnosDB PRECISION requires ms, us or ns", DiagnosticCode::InvalidQueryShape);
    } else if (kind == Kind::WalSync || kind == Kind::StrictWrite) {
      if (value.value != "true" && value.value != "false")
        fail("CnosDB boolean database options require 'true' or 'false'", DiagnosticCode::InvalidQueryShape);
      option.value = value.value == "true";
    } else {
      // The engine accepts storage-size text that may fall back to a default.
      option.value = value.value;
    }
  }
  take();
  return option;
}

bool CnosDbParser::createDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object == ObjectKind::Table && ddl.name.size() > 2)
    fail("CnosDB table names permit at most a database qualifier");
  if (ddl.object != ObjectKind::Database) return false;
  if (ddl.name.size() != 1 || ddl.orReplace || ddl.temporary || ddl.unlogged)
    fail("CnosDB CREATE DATABASE requires an unqualified database name");
  if (eat("WITH")) {
    do {
      if (completionNameAhead())
        nameCompletionProbe_->keywords.assign(cnosDbOptions.begin(), cnosDbOptions.end());
      ddl.cnosDbDatabaseOptions.push_back(databaseOption(false));
    } while (current().kind != TokenKind::End && !at(";"));
  }
  return true;
}

bool CnosDbParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object == ObjectKind::Database) {
    if (ddl.name.size() != 1) fail("CnosDB ALTER DATABASE requires an unqualified database name");
    expect("SET");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"TTL", "SHARD", "VNODE_DURATION", "REPLICA"};
    ddl.cnosDbDatabaseOptions.push_back(databaseOption(true));
  } else if (ddl.object == ObjectKind::Table) {
    if (ddl.name.size() > 2) fail("CnosDB table names permit at most a database qualifier");
    auto &action = ddl.actions.emplace_back();
    action.origin.begin = current().range.begin;
    if (eat("ADD")) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"FIELD", "TAG"};
      action.kind = AlterKind::AddColumn;
      if (eat("TAG")) {
        auto &column = action.column.emplace();
        column.name = namePart();
        column.type.name.push_back({context_.ast.intern("STRING"), false, column.name.range});
        column.origin = column.name.range;
        column.cnosDbRole = CnosDbColumnRole::Tag;
      } else {
        expect("FIELD");
        action.column = columnSpec();
        action.column->cnosDbRole = CnosDbColumnRole::Field;
        if (action.column->defaultValue || !action.column->constraints.empty() ||
            action.column->nullable || action.column->generated || action.column->identity != IdentityKind::None)
          fail("CnosDB ADD FIELD accepts a type and optional CODEC");
      }
    } else if (eat("DROP")) {
      action.kind = AlterKind::DropColumn;
      if (at("COLUMN")) fail("CnosDB DROP takes the column name directly");
      if (completionNameAhead()) noteTableColumn(ddl.name);
      action.name = namePart();
    } else if (eat("RENAME")) {
      expect("COLUMN");
      action.kind = AlterKind::RenameColumn;
      if (completionNameAhead()) noteTableColumn(ddl.name);
      action.name = namePart();
      expect("TO");
      action.newName = namePart();
    } else if (eat("ALTER")) {
      action.kind = AlterKind::CnosDbSetCodec;
      if (completionNameAhead()) noteTableColumn(ddl.name);
      action.name = namePart();
      expect("SET");
      expect("CODEC");
      action.cnosDbCodec = cnosDbCodec(true);
    } else {
      fail("expected ADD FIELD, ADD TAG, ALTER, DROP or RENAME COLUMN");
    }
    action.origin.end = previous().range.end;
  } else return false;
  if (current().kind != TokenKind::End && !at(";"))
    fail("CnosDB ALTER accepts one action per statement");
  return true;
}

void CnosDbParser::validateDialectStatement(const Statement &statement) {
  if (statement.kind != StatementKind::Drop || !statement.ddl ||
      statement.ddl->object != ObjectKind::Database) return;
  const auto &ddl = *statement.ddl;
  if (ddl.name.size() != 1 || ddl.names.size() != 1 || ddl.dropBehavior != DropBehavior::Default)
    context_.report(DiagnosticCode::ExpectedToken, statement.range, "CnosDB DROP DATABASE accepts one unqualified name");
}

CodecOption CnosDbParser::cnosDbCodec(bool requireKnown) {
  expect("(");
  const auto codec = current();
  const auto name = asciiUpper(codec.value);
  constexpr auto names = std::array{"DEFAULT", "NULL", "DELTA", "QUANTILE", "GORILLA",
                                   "BITPACK", "GZIP", "BZIP", "SNAPPY", "ZSTD", "ZLIB"};
  if (codec.kind != TokenKind::Word || (requireKnown && std::find(names.begin(), names.end(), name) == names.end()))
    fail("CnosDB CODEC requires a supported encoding name", DiagnosticCode::InvalidQueryShape);
  take();
  expect(")");
  return {name, codec.range};
}

void validateCnosDbDdl(Compilation &c, const ModelStatement &query) {
  if (!query.ddl || query.ddl->object != ObjectKind::Table) return;
  const auto &ddl = *query.ddl;
  const auto checkField = [&](const auto &column) {
    if (column.cnosDbRole != CnosDbColumnRole::Field) return;
    const auto &declaration = column.type;
    const auto type = declaration.name.empty() ? std::string{} : asciiUpper(declaration.name.back());
    if (declaration.name.size() != 1 || (!declaration.nameQuoted.empty() && declaration.nameQuoted.front()) ||
        !declaration.arguments.empty() || declaration.arrayDimensions ||
        (type != "BIGINT" && type != "DOUBLE" && type != "BOOLEAN" && type != "STRING")) {
      c.report(DiagnosticCode::InvalidQueryShape, declaration.origin,
               "CnosDB fields use BIGINT, BIGINT UNSIGNED, DOUBLE, BOOLEAN or STRING");
      return;
    }
    if (type != "BIGINT" && !declaration.modifiers.empty())
      c.report(DiagnosticCode::InvalidQueryShape, declaration.origin,
               "CnosDB UNSIGNED applies to BIGINT fields");
    if (!column.cnosDbCodec) return;
    const auto &codec = column.cnosDbCodec->name;
    const bool compatible = codec == "DEFAULT" || codec == "NULL" ||
        (type == "BIGINT" && (codec == "DELTA" || codec == "QUANTILE")) ||
        (type == "DOUBLE" && (codec == "GORILLA" || codec == "QUANTILE")) ||
        (type == "BOOLEAN" && codec == "BITPACK") ||
        (type == "STRING" && (codec == "GZIP" || codec == "BZIP" || codec == "SNAPPY" ||
                              codec == "ZSTD" || codec == "ZLIB"));
    if (!compatible)
      c.report(DiagnosticCode::InvalidQueryShape, column.cnosDbCodec->origin,
               "CnosDB encoding " + codec + " is unavailable for " + type);
  };
  if (query.kind == StatementKind::Create) {
    std::unordered_set<std::string_view> names;
    for (const auto &column : ddl.definitions) {
      checkStop(c);
      if (!names.insert(column.name).second)
        c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                 "CnosDB field, tag and implicit time names must be distinct: " + column.name);
      checkField(column);
    }
  } else if (query.kind == StatementKind::Alter) {
    for (const auto &action : ddl.actions)
      if (action.column) checkField(*action.column);
  }
}

std::optional<Diagnostic> validateCnosDbTableAlteration(const TableDefinition &table, const ModelDdl &ddl) {
  using Role = CnosDbColumnRole;
  for (const auto &action : ddl.actions) {
    if (!action.name) continue;
    const auto found = std::find_if(table.columns.begin(), table.columns.end(),
                                   [&](const auto &column) { return column.name == *action.name; });
    const auto invalid = [&](std::string message) {
      return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, std::move(message)};
    };
    if (action.kind == AlterKind::RenameColumn && action.newName &&
        std::any_of(table.columns.begin(), table.columns.end(),
                    [&](const auto &column) { return column.name == *action.newName; }))
      return invalid("CnosDB column already exists: " + *action.newName);
    if (found == table.columns.end()) {
      if (table.complete)
        return Diagnostic{DiagnosticCode::UnknownColumn, action.origin, "unknown CnosDB column: " + *action.name};
      continue;
    }
    if (found->cnosDbRole == Role::Time)
      return invalid("CnosDB does not rename, drop or re-encode the implicit time column");
    if (found->cnosDbRole == Role::Tag &&
        (action.kind == AlterKind::DropColumn || action.kind == AlterKind::CnosDbSetCodec))
      return invalid("CnosDB tags cannot be dropped or re-encoded");
    if (action.kind == AlterKind::DropColumn && found->cnosDbRole == Role::Field && table.complete &&
        std::all_of(table.columns.begin(), table.columns.end(),
                    [](const auto &column) { return column.cnosDbRole.has_value(); }) &&
        std::count_if(table.columns.begin(), table.columns.end(),
                      [](const auto &column) { return column.cnosDbRole == Role::Field; }) == 1)
      return invalid("CnosDB table must retain at least one field");
  }
  return std::nullopt;
}

bool CnosDbParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!eat("CODEC")) return false;
  if (column.cnosDbCodec) fail("duplicate CnosDB CODEC clause");
  column.cnosDbCodec = cnosDbCodec();
  return true;
}

} // namespace quesail::sql::compiler
