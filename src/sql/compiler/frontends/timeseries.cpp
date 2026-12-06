#include "frontends.hpp"
#include <charconv>
#include <limits>

namespace navidog::sql::compiler {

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
        else if (eat("PREV")) sample.fill.push_back({QuestDbFillKind::Previous, 0, fill.range});
        else if (eat("LINEAR")) sample.fill.push_back({QuestDbFillKind::Linear, 0, fill.range});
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
} // namespace

void validateQuestDbTimeJoins(Compilation &c, const std::vector<QueryId> &bindingOrder) {
  using State = QuestDbTimeAxis::State;
  std::vector<QuestDbTimeAxis> output(c.model.queries.size() + 1);
  for (const auto id : bindingOrder) {
    checkStop(c);
    auto &query = c.model.queries.at(id - 1);
    if (!query.from) continue;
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
    output[id] = questDbProjectionAxis(query, axes.at(query.from));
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

bool CnosDbParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!eat("CODEC")) return false;
  if (column.cnosDbCodec) fail("duplicate CnosDB CODEC clause");
  expect("(");
  const auto codec = current();
  if (codec.kind != TokenKind::Word) fail("CnosDB CODEC requires an encoding name");
  take();
  expect(")");
  column.cnosDbCodec = CodecOption{asciiUpper(codec.value), codec.range};
  return true;
}

} // namespace navidog::sql::compiler
