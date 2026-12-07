#include "frontends.hpp"
#include <set>

namespace quesail::sql::compiler {

bool GoldenDbParser::takeGlobalIndexPrefix(DdlSyntax &ddl) {
  if (!at("GLOBAL") || !(at("INDEX", 1) || (at("UNIQUE", 1) && at("INDEX", 2)))) return false;
  take();
  ddl.globalIndex = true;
  return true;
}

bool GoldenDbParser::customTableElement(DdlSyntax &ddl) {
  if (!at("GLOBAL") || !(at("INDEX", 1) || (at("UNIQUE", 1) && at("INDEX", 2)))) return false;
  take();
  auto index = tableIndex(ddl);
  index.global = true;
  ddl.tableIndexes.push_back(std::move(index));
  return true;
}

bool GoldenDbParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!eat("KEY")) return false;
  auto &key = column.constraints.emplace_back();
  key.kind = ConstraintKind::PrimaryKey;
  key.columns.push_back(column.name);
  key.origin = previous().range;
  return true;
}

bool GoldenDbParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("DISTRIBUTED") || !at("BY", 1)) return false;
  if (ddl.goldenDistribution) fail("duplicate GoldenDB distribution");
  auto &distribution = ddl.goldenDistribution.emplace();
  distribution.origin.begin = current().range.begin;
  expect("DISTRIBUTED");
  expect("BY");
  distribution.range = eat("RANGE");
  if (!distribution.range) expect("HASH");
  expect("(");
  do {
    if (distribution.keys.size() >= context_.options.limits.columnsPerQuery)
      fail("GoldenDB distribution key count exceeds the limit", DiagnosticCode::ResourceLimit);
    distribution.keys.push_back(namePart());
    distribution.keyOrigins.push_back(distribution.keys.back().range);
  } while (eat(","));
  expect(")");
  expect("(");
  do {
    if (distribution.shards.size() >= context_.options.limits.columnsPerQuery)
      fail("GoldenDB shard group count exceeds the limit", DiagnosticCode::ResourceLimit);
    auto &shard = distribution.shards.emplace_back();
    shard.origin.begin = current().range.begin;
    shard.group = namePart();
    if (distribution.range) {
      expect("VALUES");
      expect("LESS");
      expect("THAN");
      expect("(");
      shard.maximum = eat("MAXVALUE");
      if (!shard.maximum) {
        do {
          if (shard.bound.size() >= context_.options.limits.columnsPerQuery)
            fail("GoldenDB shard bound exceeds the column count limit", DiagnosticCode::ResourceLimit);
          const auto value = expression();
          requireScalar(value);
          shard.bound.push_back(value);
        } while (eat(","));
      }
      expect(")");
    }
    shard.origin.end = previous().range.end;
  } while (eat(","));
  expect(")");
  distribution.origin.end = previous().range.end;
  return true;
}

void validateGoldenDistribution(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl || !query.ddl->goldenDistribution) continue;
    const auto &ddl = *query.ddl;
    const auto &distribution = *ddl.goldenDistribution;
    std::set<std::string> knownColumns, keys;
    for (const auto &column : ddl.definitions) knownColumns.insert(asciiUpper(column.name));
    for (std::size_t i = 0; i < distribution.keys.size(); ++i) {
      checkStop(c);
      const auto &name = distribution.keys[i];
      const auto key = asciiUpper(name);
      const auto origin = distribution.keyOrigins[i];
      if (!keys.insert(key).second)
        c.report(DiagnosticCode::InvalidQueryShape, origin, "duplicate GoldenDB distribution key: " + name);
      if (!knownColumns.empty() && !knownColumns.count(key))
        c.report(DiagnosticCode::UnknownColumn, origin, "unknown GoldenDB distribution key: " + name);
    }
    for (std::size_t i = 0; i < distribution.shards.size(); ++i) {
      checkStop(c);
      const auto &shard = distribution.shards[i];
      if (shard.maximum && i + 1 != distribution.shards.size())
        c.report(DiagnosticCode::InvalidQueryShape, shard.origin, "GoldenDB MAXVALUE must be the last shard bound");
      if (distribution.range && !shard.maximum && shard.bound.size() != distribution.keys.size())
        c.report(DiagnosticCode::InvalidQueryShape, shard.origin,
                 "GoldenDB range bound width does not match the shard key");
      for (const auto id : shard.bound) {
        const auto &value = query.expressions.at(id);
        const bool signedNumber = value.kind == ExprKind::Unary && value.operands.size() == 1 &&
            (value.value == "+" || value.value == "-") &&
            query.expressions.at(value.operands.front()).kind == ExprKind::Number;
        if (value.kind != ExprKind::Number && value.kind != ExprKind::String &&
            value.kind != ExprKind::TypedLiteral && !signedNumber)
          c.report(DiagnosticCode::InvalidQueryShape, value.origin, "GoldenDB range bounds require literal values");
      }
    }
  }
}
} // namespace quesail::sql::compiler
