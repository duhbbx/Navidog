#include "frontends.hpp"
#include <charconv>

namespace navidog::sql::compiler {

bool QuestDbParser::nameToken() const {
  if ((at("LATEST") && at("ON", 1)) || (at("SAMPLE") && at("BY", 1))) return false;
  return Parser::nameToken() || at("VALUE");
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
