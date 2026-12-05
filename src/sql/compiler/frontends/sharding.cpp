#include "frontends.hpp"

#include <algorithm>
#include <map>
#include <set>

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

void PolarDbXParser::tableStorePrefix(DdlSyntax &ddl) {
  if (at("PARTITION") && at("TABLE", 1)) {
    if (ddl.temporary) fail("temporary tables cannot use PolarDB-X auto partitioning", DiagnosticCode::InvalidQueryShape);
    ddl.polarDbXPartitionPrefix = take().range;
  }
}

std::optional<PolarDbXIndexKind> PolarDbXParser::indexKind(std::size_t offset) const {
  if (at("LOCAL", offset)) return PolarDbXIndexKind::Local;
  if (at("GLOBAL", offset)) return PolarDbXIndexKind::Global;
  if (at("CLUSTERED", offset)) return PolarDbXIndexKind::Clustered;
  return {};
}

bool PolarDbXParser::customInlineIndexAhead(std::size_t offset) const {
  if (at("UNIQUE", offset)) ++offset;
  return indexKind(offset) && (at("INDEX", offset + 1) || at("KEY", offset + 1));
}

bool PolarDbXParser::takeGlobalIndexPrefix(DdlSyntax &ddl) {
  const bool unique = at("UNIQUE");
  const std::size_t offset = unique ? 1 : 0;
  const auto kind = indexKind(offset);
  if (!kind || !at("INDEX", offset + 1)) return false;
  if (unique) take();
  auto index = std::make_shared<BasicPolarDbXIndex<NamePart>>();
  index->kind = *kind;
  index->origin = take().range;
  ddl.polarDbXIndex = std::move(index);
  ddl.unique = unique;
  return true;
}

BasicTableIndex<NamePart> PolarDbXParser::customInlineIndex(const DdlSyntax &ddl) {
  const auto start = current().range.begin;
  const bool unique = eat("UNIQUE");
  const auto kind = *indexKind(0);
  const auto prefix = take().range;
  auto index = tableIndex(ddl);
  index.unique = unique;
  index.polarDbX = indexTail(kind, prefix, ddl.temporary);
  if (eat("COMMENT")) {
    if (current().kind != TokenKind::String) fail("index COMMENT requires a string");
    index.comment = take().value;
  }
  index.origin = {start, previous().range.end};
  return index;
}

void PolarDbXParser::customIndexTail(DdlSyntax &ddl) {
  if (!ddl.polarDbXIndex) return;
  ddl.polarDbXIndex = indexTail(ddl.polarDbXIndex->kind, ddl.polarDbXIndex->origin, false);
  if (eat("USING")) {
    if (ddl.mysqlIndexMethod != TableIndexMethod::Default) fail("duplicate index USING clause");
    if (eat("BTREE")) ddl.mysqlIndexMethod = TableIndexMethod::Btree;
    else if (eat("HASH")) ddl.mysqlIndexMethod = TableIndexMethod::Hash;
    else fail("expected BTREE or HASH");
  }
  if (eat("COMMENT")) {
    if (current().kind != TokenKind::String) fail("index COMMENT requires a string");
    ddl.mysqlIndexComment = take().value;
  }
}

std::shared_ptr<const BasicPolarDbXIndex<NamePart>> PolarDbXParser::indexTail(
    PolarDbXIndexKind kind, SourceRange prefix, bool temporary) {
  auto index = std::make_shared<BasicPolarDbXIndex<NamePart>>();
  index->kind = kind;
  index->origin = prefix;
  if (kind == PolarDbXIndexKind::Local && (at("COVERING") || at("PARTITION") || at("DBPARTITION")))
    fail("a local index cannot declare covering columns or its own partitions", DiagnosticCode::InvalidQueryShape);
  if (temporary && kind != PolarDbXIndexKind::Local)
    fail("a temporary table cannot have a distributed index", DiagnosticCode::InvalidQueryShape);
  if (eat("COVERING")) {
    expect("(");
    do {
      if (index->coveringColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("COVERING column limit exceeded", DiagnosticCode::ResourceLimit);
      const auto column = namePart();
      index->coveringColumns.push_back(column);
      index->coveringOrigins.push_back(column.range);
    } while (eat(","));
    expect(")");
  }
  if (at("PARTITION")) index->partition = mysqlPartitionSpec(false);
  else if (at("DBPARTITION")) index->drds = drdsPartition();
  if (at("COVERING")) fail("COVERING must appear once, before the index partition clause");
  index->origin.end = previous().range.end;
  return index;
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

BasicDrdsLayout<NamePart> PolarDbXParser::drdsPartition() {
  BasicDrdsLayout<NamePart> drds;
  expect("DBPARTITION");
  expect("BY");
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
  return drds;
}

bool PolarDbXParser::databaseOption(DdlSyntax &ddl) {
  if (!(at("MODE") || at("PARTITION_MODE") || at("DEFAULT_SINGLE") || at("LOCALITY"))) return false;
  auto options = ddl.polarDbXDatabase
      ? std::make_shared<PolarDbXDatabaseOptions>(*ddl.polarDbXDatabase)
      : std::make_shared<PolarDbXDatabaseOptions>();
  const auto keyword = take();
  const auto key = asciiUpper(keyword.value);
  expect("=");
  if (key == "LOCALITY" && current().kind != TokenKind::String)
    fail("PolarDB-X LOCALITY requires a string");
  if (current().kind != TokenKind::String && current().kind != TokenKind::Word)
    fail("expected a PolarDB-X database option value");
  const auto token = take();
  const auto value = asciiUpper(token.value);
  const SourceRange origin{keyword.range.begin, token.range.end};
  if (key == "MODE" || key == "PARTITION_MODE") {
    if (options->mode) fail("duplicate PolarDB-X partition mode");
    options->modeOrigin = origin;
    if (value == "AUTO" || value == "PARTITIONING") options->mode = PolarDbXDatabaseMode::Auto;
    else if (value == "DRDS" || value == "SHARDING") options->mode = PolarDbXDatabaseMode::Drds;
    else fail("PolarDB-X database partition mode must be AUTO or DRDS");
  } else if (key == "DEFAULT_SINGLE") {
    if (options->defaultSingle) fail("duplicate PolarDB-X DEFAULT_SINGLE clause");
    if (value != "ON" && value != "OFF") fail("PolarDB-X DEFAULT_SINGLE requires ON or OFF");
    options->defaultSingle = value == "ON";
    options->defaultSingleOrigin = origin;
  } else {
    if (options->locality) fail("duplicate PolarDB-X database LOCALITY clause");
    options->locality = token.value;
    options->localityOrigin = origin;
  }
  ddl.polarDbXDatabase = std::move(options);
  return true;
}

bool PolarDbXParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Schema) return databaseOption(ddl);
  if (ddl.object != ObjectKind::Table) return false;
  if (!ddl.definitions.empty() && at("PARTITION") && at("BY", 1)) {
    if (ddl.partition) fail("duplicate PolarDB-X PARTITION BY clause");
    ddl.partition = mysqlPartitionSpec(ddl.temporary);
    return true;
  }
  if (at("DBPARTITION") || at("SINGLE") || at("BROADCAST")) {
    if (ddl.sharding || (ddl.drdsLayout && ddl.drdsLayout->database))
      fail("conflicting PolarDB-X table distribution");
    if (at("DBPARTITION")) {
      auto layout = drdsPartition();
      if (ddl.drdsLayout) layout.locality = std::move(ddl.drdsLayout->locality);
      ddl.drdsLayout = std::move(layout);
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
namespace {
const TableDefinition *indexTarget(const ModelStatement &query, bool altered) {
  const TableDefinition *result = nullptr;
  for (const auto &table : query.tables)
    if (table.definition && (!table.pseudo || altered)) result = table.definition.get();
  return result;
}

template <class Keys>
void validatePolarDbXIndex(Compilation &c, const ModelStatement &query,
                          const BasicPolarDbXIndex<std::string> &index, const Keys &keys,
                          const std::set<std::string> *columns) {
  const auto validateColumn = [&](std::string_view column, SourceRange origin) {
    if (!columns || columns->count(asciiUpper(column))) return true;
    c.report(DiagnosticCode::UnknownColumn, origin, "unknown index column: " + std::string(column));
    return false;
  };
  for (std::size_t i = 0; i < index.coveringColumns.size(); ++i) {
    checkStop(c);
    validateColumn(index.coveringColumns[i], index.coveringOrigins[i]);
  }
  std::set<std::string> keyColumns;
  for (const auto &key : keys) {
    const auto &expr = query.expressions.at(key.expression);
    if (expr.kind == ExprKind::Name && expr.name.size() == 1) keyColumns.insert(asciiUpper(expr.name.front()));
  }
  const auto requireKey = [&](std::string_view column, SourceRange origin) {
    if (validateColumn(column, origin) && !keyColumns.count(asciiUpper(column)))
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "global index partition columns must be in its index key: " + std::string(column));
  };
  const auto validateRule = [&](const auto &columns, const auto &origin) {
    for (std::size_t i = 0; i < columns.size(); ++i) {
      checkStop(c);
      requireKey(columns[i], origin(i));
    }
  };
  if (index.drds) {
    for (const auto *rule : {&index.drds->database, &index.drds->table})
      if (*rule) validateRule((*rule)->columns, [&](std::size_t i) { return (*rule)->columnOrigins[i]; });
  }
  if (index.partition) {
    const auto validatePartition = [&](const auto &partition) {
      validateRule(partition.columns, [&](std::size_t) { return partition.origin; });
      if (!partition.keyExpression) return;
      std::vector<ExprId> pending{partition.keyExpression};
      while (!pending.empty()) {
        checkStop(c);
        const auto &expr = query.expressions.at(pending.back());
        pending.pop_back();
        if (expr.kind == ExprKind::Name && expr.name.size() == 1) requireKey(expr.name.front(), expr.origin);
        pending.insert(pending.end(), expr.operands.begin(), expr.operands.end());
      }
    };
    validatePartition(*index.partition);
    if (index.partition->subpartition) validatePartition(*index.partition->subpartition);
  }
}

void validatePolarDbXLayouts(Compilation &c, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  if (ddl.polarDbXDatabase) {
    const auto &options = *ddl.polarDbXDatabase;
    if (options.defaultSingle && options.mode == PolarDbXDatabaseMode::Drds)
      c.report(DiagnosticCode::InvalidQueryShape, options.defaultSingleOrigin,
               "DEFAULT_SINGLE is available for PolarDB-X AUTO databases");
  }
  const bool definingTable = query.kind == StatementKind::Create && ddl.object == ObjectKind::Table;
  const bool alteringTable = query.kind == StatementKind::Alter && ddl.object == ObjectKind::Table;
  if (definingTable && ddl.partition && (ddl.sharding || (ddl.drdsLayout && ddl.drdsLayout->database)))
    c.report(DiagnosticCode::InvalidQueryShape, ddl.partition->origin,
             "PARTITION BY conflicts with the other PolarDB-X table distribution");
  if (!ddl.polarDbXIndex && ddl.tableIndexes.empty() &&
      std::none_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
        return action.index && action.index->polarDbX;
      })) return;

  std::set<std::string> columns;
  bool complete = false;
  if (definingTable && !ddl.definitions.empty() && !query.source) {
    complete = true;
    for (const auto &column : ddl.definitions) columns.insert(asciiUpper(column.name));
  } else if (const auto *table = indexTarget(query, alteringTable); table && table->complete && table->arityKnown) {
    complete = true;
    for (const auto &column : table->columns) columns.insert(asciiUpper(column.name));
  }
  const auto validateIndex = [&](const auto &layout, const auto &keys) {
    if (layout) validatePolarDbXIndex(c, query, *layout, keys, complete ? &columns : nullptr);
  };
  validateIndex(ddl.polarDbXIndex, ddl.keys);
  for (const auto &index : ddl.tableIndexes) validateIndex(index.polarDbX, index.keys);
  for (const auto &action : ddl.actions)
    if (action.index && !action.indexCreationSkipped) validateIndex(action.index->polarDbX, action.index->keys);
}
} // namespace

void validateShardLayouts(Compilation &c) {
  const bool tdSql = c.options.extension == SqlExtension::TdSql;
  const bool mysql = isMySqlDialect(c.dialect);
  const auto folded = [&](std::string_view value) { return mysql ? asciiUpper(value) : std::string(value); };
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl) continue;
    if (c.options.extension == SqlExtension::PolarDbX) validatePolarDbXLayouts(c, query);
    if (query.kind != StatementKind::Create || query.ddl->object != ObjectKind::Table) continue;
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
