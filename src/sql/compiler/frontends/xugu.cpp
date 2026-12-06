#include "frontends.hpp"
#include <algorithm>
#include <charconv>
#include <set>

namespace navidog::sql::compiler {
Parser::DmlGrammar XuguParser::dmlGrammar() const {
  auto grammar = OracleParser::dmlGrammar();
  grammar.multiValues = true;
  return grammar;
}

BasicXuguPartitionLevel<NamePart> XuguParser::partitionLevel(bool subpartition) {
  using Boundary = XuguPartitionBoundary;
  BasicXuguPartitionLevel<NamePart> level;
  level.origin.begin = current().range.begin;
  expect(subpartition ? "SUBPARTITION" : "PARTITION");
  expect("BY");
  if (eat("LIST")) level.method = PartitionMethod::List;
  else if (eat("RANGE")) level.method = PartitionMethod::Range;
  else {
    expect("HASH");
    level.method = PartitionMethod::Hash;
  }
  expect("(");
  do {
    if (level.keys.size() >= context_.options.limits.columnsPerQuery)
      fail("XuguDB partition key count exceeds the limit", DiagnosticCode::ResourceLimit);
    level.keys.push_back(namePart());
    level.keyOrigins.push_back(level.keys.back().range);
  } while (eat(","));
  expect(")");

  if (!subpartition && level.method == PartitionMethod::Range && eat("INTERVAL")) {
    const auto amount = ddlUnsignedInteger();
    IntervalUnit unit;
    if (eat("HOUR")) unit = IntervalUnit::Hour;
    else if (eat("DAY")) unit = IntervalUnit::Day;
    else if (eat("MONTH")) unit = IntervalUnit::Month;
    else {
      expect("YEAR");
      unit = IntervalUnit::Year;
    }
    level.interval = XuguPartitionInterval{amount, unit};
  }

  expect(subpartition ? "SUBPARTITIONS" : "PARTITIONS");
  if (level.method == PartitionMethod::Hash && current().kind == TokenKind::Number) {
    level.count = ddlUnsignedInteger();
  } else {
    expect("(");
    do {
      if (level.entries.size() >= context_.options.limits.columnsPerQuery)
        fail("XuguDB partition count exceeds the limit", DiagnosticCode::ResourceLimit);
      auto &entry = level.entries.emplace_back();
      entry.origin.begin = current().range.begin;
      if (level.method == PartitionMethod::Hash) {
        entry.name = namePart();
      } else {
        if (!at("(")) {
          entry.name = namePart();
          expect("VALUES");
          if (level.method == PartitionMethod::Range) {
            expect("LESS");
            expect("THAN");
          }
        }
        expect("(");
        if (level.method == PartitionMethod::Range && eat("MAXVALUES")) entry.boundary = Boundary::Maximum;
        else if (level.method == PartitionMethod::List && eat("OTHERVALUES")) entry.boundary = Boundary::OtherValues;
        else {
          do {
            if (entry.values.size() >= context_.options.limits.columnsPerQuery)
              fail("XuguDB partition value list exceeds the limit", DiagnosticCode::ResourceLimit);
            const auto value = expression();
            requireScalar(value);
            entry.values.push_back(value);
          } while (eat(","));
        }
        expect(")");
      }
      entry.origin.end = previous().range.end;
    } while (eat(","));
    expect(")");
  }
  level.origin.end = previous().range.end;
  return level;
}

bool XuguParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("PARTITION") || !at("BY", 1)) return false;
  if (ddl.xuguPartitions) fail("duplicate XuguDB partition policy");
  auto &layout = ddl.xuguPartitions.emplace();
  layout.primary = partitionLevel(false);
  if (at("SUBPARTITION")) layout.secondary = partitionLevel(true);
  return true;
}

void XuguParser::tableRevision(TableSource &table, bool rowSource) {
  if (!rowSource || !(at("PARTITION") || at("SUBPARTITION")) || !at("(", 1)) return;
  const auto begin = current().range.begin;
  table.xuguSubpartition = eat("SUBPARTITION");
  if (!table.xuguSubpartition) expect("PARTITION");
  expect("(");
  do {
    if (table.partitionSelection.size() >= context_.options.limits.columnsPerQuery)
      fail("XuguDB table partition selection exceeds the limit", DiagnosticCode::ResourceLimit);
    table.partitionSelection.push_back(namePart());
  } while (eat(","));
  expect(")");
  table.partitionSelectionRange = {begin, previous().range.end};
}

namespace {
bool validPartitionLiteral(const ModelStatement &query, ExprId id) {
  const auto &value = query.expressions.at(id);
  if (value.kind == ExprKind::Number || value.kind == ExprKind::String ||
      value.kind == ExprKind::TypedLiteral || value.kind == ExprKind::Null || value.kind == ExprKind::Boolean)
    return true;
  return value.kind == ExprKind::Unary && (value.value == "+" || value.value == "-") &&
         value.operands.size() == 1 && query.expressions.at(value.operands.front()).kind == ExprKind::Number;
}

std::optional<std::int64_t> integerBoundary(const ModelStatement &query, ExprId id) {
  auto *value = &query.expressions.at(id);
  bool negative = false;
  if (value->kind == ExprKind::Unary && (value->value == "+" || value->value == "-") && value->operands.size() == 1) {
    negative = value->value == "-";
    value = &query.expressions.at(value->operands.front());
  }
  if (value->kind != ExprKind::Number) return {};
  std::int64_t result = 0;
  const auto &text = value->value;
  const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), result);
  if (error != std::errc{} || end != text.data() + text.size()) return {};
  return negative ? -result : result;
}
} // namespace

void validateXuguPartitions(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl || !query.ddl->xuguPartitions) continue;
    const auto &ddl = *query.ddl;
    const auto &layout = *ddl.xuguPartitions;
    using Column = BasicColumnSpec<std::string, std::vector<std::string>>;
    std::map<std::string_view, const Column *> columns;
    for (const auto &column : ddl.definitions) columns.emplace(column.name, &column);
    const auto checkLevel = [&](const BasicXuguPartitionLevel<std::string> &level) {
      std::set<std::string_view> keys, names;
      for (std::size_t i = 0; i < level.keys.size(); ++i) {
        const auto &name = level.keys[i];
        if (!keys.insert(name).second)
          c.report(DiagnosticCode::InvalidQueryShape, level.keyOrigins[i], "duplicate XuguDB partition key");
        if (!columns.empty() && columns.find(name) == columns.end())
          c.report(DiagnosticCode::UnknownColumn, level.keyOrigins[i], "unknown XuguDB partition column: " + name);
      }
      if (level.count == 0)
        c.report(DiagnosticCode::InvalidQueryShape, level.origin, "XuguDB hash partition count must be positive");
      if (level.interval) {
        bool temporal = level.keys.size() == 1;
        if (temporal) {
          if (const auto found = columns.find(level.keys.front()); found != columns.end()) {
            const auto &name = found->second->type.name;
            const auto type = name.empty() ? std::string{} : asciiUpper(name.back());
            temporal = type == "DATE" || type == "DATETIME" || type == "TIMESTAMP";
          }
        }
        if (!temporal || level.interval->amount == 0)
          c.report(DiagnosticCode::InvalidQueryShape, level.origin,
                   "XuguDB automatic partitioning requires a positive interval and one date/time key");
      }
      std::optional<std::int64_t> previousBound;
      std::set<std::pair<ExprKind, std::string>> singleKeyValues;
      for (std::size_t i = 0; i < level.entries.size(); ++i) {
        checkStop(c);
        const auto &entry = level.entries[i];
        if (entry.name && !names.insert(*entry.name).second)
          c.report(DiagnosticCode::InvalidQueryShape, entry.origin, "duplicate XuguDB partition name");
        if (entry.boundary != XuguPartitionBoundary::Values) {
          if (i + 1 != level.entries.size())
            c.report(DiagnosticCode::InvalidQueryShape, entry.origin, "the XuguDB catch-all partition must appear last");
        } else if (level.method != PartitionMethod::Hash) {
          if ((level.method == PartitionMethod::Range || level.keys.size() > 1) &&
              entry.values.size() != level.keys.size())
            c.report(DiagnosticCode::InvalidQueryShape, entry.origin, "XuguDB partition value count does not match the key count");
          if (level.method == PartitionMethod::Range && level.keys.size() == 1 && !entry.values.empty()) {
            const auto bound = integerBoundary(query, entry.values.front());
            if (bound && previousBound && *bound <= *previousBound)
              c.report(DiagnosticCode::InvalidQueryShape, entry.origin, "XuguDB range partition bounds must increase");
            previousBound = bound;
          }
          for (const auto id : entry.values) {
            const auto &value = query.expressions.at(id);
            if (!validPartitionLiteral(query, id))
              c.report(DiagnosticCode::InvalidQueryShape, value.origin, "XuguDB partition bounds require literal values");
            if (level.method == PartitionMethod::List && level.keys.size() == 1) {
              if (value.kind != ExprKind::TypedLiteral && value.kind != ExprKind::Unary &&
                  !singleKeyValues.emplace(value.kind, value.value).second)
                c.report(DiagnosticCode::InvalidQueryShape, value.origin, "duplicate XuguDB list partition value");
            }
          }
        }
      }
    };
    checkLevel(layout.primary);
    if (layout.secondary) {
      if (layout.primary.method == PartitionMethod::Hash)
        c.report(DiagnosticCode::InvalidQueryShape, layout.secondary->origin,
                 "XuguDB hash-partitioned tables cannot have subpartitions");
      checkLevel(*layout.secondary);
    }
  }
}
} // namespace navidog::sql::compiler
