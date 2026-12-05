#include "frontends.hpp"

#include <algorithm>
#include <map>

namespace navidog::sql::compiler {
bool TdSqlParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !eat("SHARDKEY")) return false;
  if (ddl.sharding) fail("duplicate TDSQL SHARDKEY clause");
  auto &layout = ddl.sharding.emplace();
  layout.origin.begin = previous().range.begin;
  expect("=");
  if (eat("NOSHARDKEY_ALLSET")) layout.placement = ShardPlacement::Broadcast;
  else {
    layout.placement = ShardPlacement::Hash;
    layout.key = namePart();
    layout.keyOrigin = layout.key->range;
  }
  layout.origin.end = previous().range.end;
  return true;
}

bool OpenTenBaseParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !(at("DISTRIBUTE") || (at("TO") && at("GROUP", 1)))) return false;
  if (ddl.sharding) fail("duplicate or misplaced OpenTenBase distribution clause");
  auto &layout = ddl.sharding.emplace();
  layout.origin.begin = current().range.begin;
  if (eat("DISTRIBUTE")) {
    expect("BY");
    if (eat("REPLICATION")) layout.placement = ShardPlacement::Broadcast;
    else {
      expect("SHARD");
      layout.placement = ShardPlacement::Shard;
      expect("(");
      layout.key = namePart();
      layout.keyOrigin = layout.key->range;
      expect(")");
    }
  }
  if (eat("TO")) {
    expect("GROUP");
    layout.group = namePart();
  }
  layout.origin.end = previous().range.end;
  return true;
}

BasicDrdsPartitionRule<NamePart> PolarDbXParser::partitionRule(bool database) {
  BasicDrdsPartitionRule<NamePart> rule;
  rule.origin.begin = current().range.begin;
  if (current().kind != TokenKind::Word) fail("expected a PolarDB-X DRDS partition function");
  rule.algorithm = asciiUpper(current().value);
  constexpr std::string_view common[]{"HASH", "UNI_HASH", "RIGHT_SHIFT", "RANGE_HASH",
      "YYYYMM", "YYYYWEEK", "YYYYDD", "YYYYMM_OPT", "YYYYWEEK_OPT", "YYYYDD_OPT"};
  constexpr std::string_view tableOnly[]{"MM", "DD", "WEEK", "MMDD"};
  const auto includes = [&](const auto &values) {
    return std::find(std::begin(values), std::end(values), rule.algorithm) != std::end(values);
  };
  if (!includes(common) && (database || !includes(tableOnly)))
    fail("unsupported PolarDB-X DRDS partition function");
  take();
  expect("(");
  if (!(database && rule.algorithm == "HASH" && at(")"))) {
    rule.columns.push_back(namePart());
    if (rule.algorithm == "RANGE_HASH") {
      expect(",");
      rule.columns.push_back(namePart());
    }
    if (rule.algorithm == "RANGE_HASH" || rule.algorithm == "RIGHT_SHIFT") {
      expect(",");
      rule.argument = ddlUnsignedInteger();
    }
  }
  for (const auto &column : rule.columns) rule.columnOrigins.push_back(column.range);
  expect(")");
  rule.origin.end = previous().range.end;
  return rule;
}

bool PolarDbXParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (at("DBPARTITION") || at("SINGLE") || at("BROADCAST")) {
    if (ddl.sharding || (ddl.drdsLayout && ddl.drdsLayout->database))
      fail("conflicting PolarDB-X table distribution");
    if (eat("DBPARTITION")) {
      expect("BY");
      if (!ddl.drdsLayout) ddl.drdsLayout.emplace();
      auto &drds = *ddl.drdsLayout;
      drds.database = partitionRule(true);
      if (eat("TBPARTITION")) {
        expect("BY");
        drds.table = partitionRule(false);
        if (eat("TBPARTITIONS")) {
          const auto count = ddlUnsignedInteger();
          if (!count) fail("PolarDB-X TBPARTITIONS must be positive", DiagnosticCode::InvalidQueryShape);
          drds.tablePartitions = count;
        }
      }
    } else {
      const auto token = take();
      auto &layout = ddl.sharding.emplace();
      layout.placement = asciiUpper(token.value) == "BROADCAST" ? ShardPlacement::Broadcast : ShardPlacement::Single;
      layout.origin = token.range;
    }
    return true;
  }
  if (eat("LOCALITY")) {
    if (!ddl.drdsLayout) ddl.drdsLayout.emplace();
    if (ddl.drdsLayout->locality) fail("duplicate PolarDB-X LOCALITY clause");
    expect("=");
    if (current().kind != TokenKind::String) fail("PolarDB-X LOCALITY requires a string");
    ddl.drdsLayout->locality = take().value;
    return true;
  }
  return false;
}
void validateShardLayouts(Compilation &c) {
  const bool tdSql = c.options.extension == SqlExtension::TdSql;
  const bool mysql = isMySqlDialect(c.dialect);
  const auto folded = [&](std::string_view value) { return mysql ? asciiUpper(value) : std::string(value); };
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.kind != StatementKind::Create || !query.ddl || query.ddl->object != ObjectKind::Table) continue;
    const auto &ddl = *query.ddl;
    if ((!ddl.sharding && !ddl.drdsLayout) || ddl.definitions.empty()) continue;
    using Column = BasicColumnSpec<std::string, std::vector<std::string>>;
    std::map<std::string, const Column *> columns;
    for (const auto &column : ddl.definitions) {
      checkStop(c);
      columns.emplace(folded(column.name), &column);
    }
    const auto columnFor = [&](const std::string &name, SourceRange origin) -> const Column * {
      const auto found = columns.find(folded(name));
      if (found != columns.end()) return found->second;
      c.report(DiagnosticCode::UnknownColumn, origin, "unknown table distribution column: " + name);
      return nullptr;
    };
    if (ddl.drdsLayout) {
      const auto &drds = *ddl.drdsLayout;
      for (const auto *rule : {&drds.database, &drds.table}) {
        if (!*rule) continue;
        for (std::size_t i = 0; i < (*rule)->columns.size(); ++i)
          columnFor((*rule)->columns[i], (*rule)->columnOrigins[i]);
      }
    }
    if (!ddl.sharding || !ddl.sharding->key) continue;
    const auto &layout = *ddl.sharding;
    const auto *key = columnFor(*layout.key, layout.keyOrigin);
    if (!key) continue;
    const auto keyName = folded(key->name);
    if (tdSql) {
      constexpr std::string_view types[] {"DATE", "DATETIME", "TINYINT", "SMALLINT", "MEDIUMINT",
          "INT", "INTEGER", "BIGINT", "CHAR", "CHARACTER", "VARCHAR"};
      const auto name = asciiUpper(key->type.name.back());
      if (std::find(std::begin(types), std::end(types), name) == std::end(types))
        c.report(DiagnosticCode::InvalidQueryShape, key->origin, "this type is unavailable for a TDSQL shard key");
    }
    bool hasPrimary = false;
    const auto constraint = [&](const auto &item) {
      if (item.kind != ConstraintKind::PrimaryKey && item.kind != ConstraintKind::Unique) return;
      hasPrimary |= item.kind == ConstraintKind::PrimaryKey;
      const auto included = std::any_of(item.columns.begin(), item.columns.end(),
                                       [&](const auto &name) { return folded(name) == keyName; });
      if (!included)
        c.report(DiagnosticCode::InvalidQueryShape, item.origin, "primary and unique keys must include the shard column");
    };
    for (const auto &item : ddl.constraints) constraint(item);
    for (const auto &column : ddl.definitions)
      for (const auto &item : column.constraints) constraint(item);
    if (tdSql && !hasPrimary)
      c.report(DiagnosticCode::InvalidQueryShape, layout.keyOrigin, "TDSQL sharded tables require a primary key");
    for (const auto &index : ddl.tableIndexes) {
      if (!index.unique) continue;
      const auto included = std::any_of(index.keys.begin(), index.keys.end(), [&](const auto &part) {
        const auto &value = query.expressions.at(part.expression);
        return value.kind == ExprKind::Name && !value.name.empty() && folded(value.name.back()) == keyName;
      });
      if (!included)
        c.report(DiagnosticCode::InvalidQueryShape, index.origin, "unique indexes must include the shard column");
    }
  }
}
} // namespace navidog::sql::compiler
