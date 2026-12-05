#include "frontends.hpp"
#include <unordered_map>
#include <unordered_set>

namespace navidog::sql::compiler {

void SunDbParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || type.name[0].quoted || !type.arguments.empty() ||
      asciiUpper(context_.ast.identifier(type.name[0].identifier)) != "LONG") return;
  if (eat("VARCHAR") || eat("VARBINARY")) {
    type.modifiers.push_back(asciiUpper(previous().value));
    type.origin.end = previous().range.end;
  }
}

BasicSunDbShard<NamePart> SunDbParser::shard(SunDbPlacement placement) {
  BasicSunDbShard<NamePart> result;
  result.origin.begin = current().range.begin;
  expect("SHARD");
  result.name = namePart();
  expect("VALUES");
  const bool range = placement == SunDbPlacement::Range;
  if (range) {
    expect("LESS");
    expect("THAN");
  } else {
    expect("IN");
  }
  expect("(");
  if (!range && eat("DEFAULT")) {
    result.boundary = SunDbBoundary::Default;
  } else {
    if (range && at("MAXVALUE") && at(")", 1)) {
      take();
      result.boundary = SunDbBoundary::Maximum;
    } else {
      do {
        if (result.values.size() >= context_.options.limits.columnsPerQuery)
          fail("SUNDB shard value count exceeds the list limit", DiagnosticCode::ResourceLimit);
        const auto value = expression();
        requireScalar(value);
        result.values.push_back(value);
      } while (eat(","));
    }
  }
  expect(")");
  if (eat("AT")) {
    expect("CLUSTER");
    expect("GROUP");
    result.group = namePart();
  }
  result.origin.end = previous().range.end;
  return result;
}

bool SunDbParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || (!at("CLONED") && !at("SHARDING"))) return false;
  if (ddl.sunDbLayout) fail("multiple SUNDB table placement clauses");
  auto &layout = ddl.sunDbLayout.emplace();
  layout.origin.begin = current().range.begin;
  if (!eat("CLONED")) {
    expect("SHARDING");
    expect("BY");
    if (eat("RANGE")) layout.placement = SunDbPlacement::Range;
    else if (eat("LIST")) layout.placement = SunDbPlacement::List;
    else {
      expect("HASH");
      layout.placement = SunDbPlacement::Hash;
    }
    expect("(");
    do {
      if (layout.keys.size() >= context_.options.limits.columnsPerQuery)
        fail("SUNDB sharding key count exceeds the list limit", DiagnosticCode::ResourceLimit);
      const auto key = namePart();
      layout.keys.push_back(key);
      layout.keyOrigins.push_back(key.range);
    } while (eat(","));
    expect(")");
    if (layout.placement == SunDbPlacement::Hash && eat("SHARD")) {
      expect("COUNT");
      layout.count = ddlUnsignedInteger();
    }
  }
  const bool explicitShards = layout.placement == SunDbPlacement::Range || layout.placement == SunDbPlacement::List;
  if (eat("AT")) {
    expect("CLUSTER");
    layout.clusterWide = eat("WIDE");
    if (!layout.clusterWide) {
      if (explicitShards) fail("specify a SUNDB cluster group on each named shard");
      expect("GROUP");
      do {
        if (layout.groups.size() >= context_.options.limits.columnsPerQuery)
          fail("SUNDB cluster group count exceeds the list limit", DiagnosticCode::ResourceLimit);
        const auto group = namePart();
        layout.groups.push_back(group);
        layout.groupOrigins.push_back(group.range);
      } while (eat(","));
    }
  }
  if (explicitShards) {
    do {
      if (layout.shards.size() >= context_.options.limits.columnsPerQuery)
        fail("SUNDB shard count exceeds the list limit", DiagnosticCode::ResourceLimit);
      layout.shards.push_back(shard(layout.placement));
    } while (eat(","));
  }
  layout.origin.end = previous().range.end;
  return true;
}

bool SunDbParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !eat("REBALANCE")) return false;
  auto &layout = ddl.sunDbLayout.emplace();
  layout.placement = SunDbPlacement::Rebalance;
  layout.origin = previous().range;
  return true;
}

void validateSunDbLayouts(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl || !query.ddl->sunDbLayout) continue;
    const auto &ddl = *query.ddl;
    const auto &layout = *ddl.sunDbLayout;
    const bool range = layout.placement == SunDbPlacement::Range;
    const bool list = layout.placement == SunDbPlacement::List;
    const auto error = [&](SourceRange origin, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
    };
    if (layout.count == 0) error(layout.origin, "SUNDB SHARD COUNT must be positive");
    if (layout.keys.size() > (list ? 1 : 32))
      error(layout.keyOrigins[list ? 1 : 32], list ? "SUNDB list sharding requires one key column" :
                                                   "SUNDB allows at most 32 sharding key columns");
    std::unordered_map<std::string_view, const BasicTypeSpec<std::vector<std::string>> *> definitions;
    for (const auto &column : ddl.definitions) definitions.emplace(column.name, &column.type);
    std::unordered_set<std::string_view> keys;
    for (std::size_t i = 0; i < layout.keys.size(); ++i) {
      checkStop(c);
      const auto &key = layout.keys[i];
      const auto origin = layout.keyOrigins[i];
      if (!keys.insert(key).second) error(origin, "duplicate SUNDB sharding key: " + key);
      const auto type = definitions.find(key);
      if (type == definitions.end()) {
        if (!definitions.empty()) c.report(DiagnosticCode::UnknownColumn, origin, "unknown SUNDB sharding key: " + key);
      } else if (type->second->name.size() == 1 && type->second->name.front() == "LONG" &&
                 !type->second->modifiers.empty()) {
        error(origin, "LONG VARCHAR and LONG VARBINARY cannot be SUNDB sharding keys");
      }
    }
    const auto checkConstraint = [&](const auto &constraint) {
      checkStop(c);
      if (keys.empty() || (constraint.kind != ConstraintKind::PrimaryKey && constraint.kind != ConstraintKind::Unique)) return;
      std::unordered_set<std::string_view> available(constraint.columns.begin(), constraint.columns.end());
      for (const auto &key : layout.keys)
        if (!available.count(key)) {
          error(constraint.origin, "SUNDB PRIMARY KEY and UNIQUE constraints must include sharding key " + key);
          break;
        }
    };
    for (const auto &constraint : ddl.constraints) checkConstraint(constraint);
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints) checkConstraint(constraint);
    std::unordered_set<std::string_view> groups, shards;
    for (std::size_t i = 0; i < layout.groups.size(); ++i)
      if (!groups.insert(layout.groups[i]).second) error(layout.groupOrigins[i], "duplicate SUNDB placement group");
    bool defaultSeen = false;
    for (std::size_t i = 0; i < layout.shards.size(); ++i) {
      checkStop(c);
      const auto &shard = layout.shards[i];
      if (!shards.insert(shard.name).second) error(shard.origin, "duplicate SUNDB shard name: " + shard.name);
      if (layout.clusterWide && shard.group) error(shard.origin, "SUNDB CLUSTER WIDE cannot specify a shard group");
      if (range && shard.boundary == SunDbBoundary::Maximum && i + 1 != layout.shards.size())
        error(shard.origin, "SUNDB MAXVALUE must appear on the last range shard");
      if (range && shard.boundary == SunDbBoundary::Values && shard.values.size() != layout.keys.size())
        error(shard.origin, "SUNDB range bound width does not match its sharding key");
      if (shard.boundary == SunDbBoundary::Default) {
        if (defaultSeen) error(shard.origin, "SUNDB list sharding can have only one DEFAULT shard");
        defaultSeen = true;
      }
    }
  }
}
} // namespace navidog::sql::compiler
