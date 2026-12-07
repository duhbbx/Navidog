#include "frontends.hpp"
#include <set>

namespace quesail::sql::compiler {
bool GBase8aParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !(at("DISTRIBUTED") || at("REPLICATED"))) return false;
  if (ddl.mppLayout) fail("duplicate GBase 8a distribution");
  auto &layout = ddl.mppLayout.emplace();
  layout.origin.begin = current().range.begin;
  if (eat("REPLICATED")) {
    layout.replicated = true;
    layout.placement = MppPlacement::Replicated;
  } else {
    expect("DISTRIBUTED");
    expect("BY");
    eat("HASH");
    expect("(");
    layout.placement = MppPlacement::Hash;
    do {
      if (layout.distributionColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("GBase 8a distribution key exceeds the column limit", DiagnosticCode::ResourceLimit);
      if (current().kind == TokenKind::String) {
        const auto key = take();
        if (key.value.empty()) fail("empty GBase 8a distribution column");
        layout.distributionColumns.push_back({context_.ast.intern(key.value), false, key.range});
      } else layout.distributionColumns.push_back(namePart());
    } while (eat(","));
    expect(")");
  }
  layout.origin.end = previous().range.end;
  return true;
}

void GBase8sParser::tableStorePrefix(DdlSyntax &ddl) {
  if (!at("TABLE", 1) || !(at("RAW") || at("STANDARD"))) return;
  auto &layout = ddl.gbase8sLayout.emplace();
  layout.tableKind = eat("RAW") ? GBase8sTableKind::Raw : GBase8sTableKind::Standard;
  if (layout.tableKind == GBase8sTableKind::Standard) expect("STANDARD");
}

bool GBase8sParser::createDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Database) return false;
  if (ddl.ifNotExists || ddl.orReplace || ddl.unique || ddl.temporary || ddl.unlogged)
    fail("invalid GBase 8s database modifier");
  auto &layout = ddl.gbase8sLayout.emplace();
  if (eat("IN")) layout.dbspace = namePart();
  if (eat("WITH")) {
    const bool buffered = eat("BUFFERED");
    expect("LOG");
    if (buffered) layout.logging = GBase8sDatabaseLogging::Buffered;
    else if (eat("MODE")) {
      expect("ANSI");
      layout.logging = GBase8sDatabaseLogging::Ansi;
    } else layout.logging = GBase8sDatabaseLogging::Unbuffered;
  }
  if (eat("NLSCASE")) {
    if (eat("INSENSITIVE")) layout.nlsCaseInsensitive = true;
    else {
      expect("SENSITIVE");
      layout.nlsCaseInsensitive = false;
    }
  }
  return true;
}

bool GBase8sParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !(at("FRAGMENT") || at("IN") || (at("LOCK") && at("MODE", 1))))
    return InformixParser::customTableOption(ddl);
  if (!ddl.gbase8sLayout) ddl.gbase8sLayout.emplace();
  auto &layout = *ddl.gbase8sLayout;
  if (eat("IN")) {
    if (layout.dbspace || layout.fragmentation)
      fail("GBase 8s table cannot have more than one storage layout clause");
    layout.dbspace = namePart();
  } else if (eat("LOCK")) {
    if (layout.lockMode) fail("duplicate GBase 8s LOCK MODE clause");
    expect("MODE");
    if (eat("ROW")) layout.lockMode = GBase8sLockMode::Row;
    else {
      expect("PAGE");
      layout.lockMode = GBase8sLockMode::Page;
    }
  } else {
    if (layout.dbspace || layout.fragmentation)
      fail("GBase 8s table cannot have more than one storage layout clause");
    fragmentation(layout);
  }
  return true;
}

void GBase8sParser::fragmentation(BasicGBase8sLayout<NamePart> &layout) {
  expect("FRAGMENT");
  const auto begin = previous().range.begin;
  expect("BY");
  const bool roundRobin = eat("ROUND");
  if (roundRobin) {
    expect("ROBIN");
    expect("IN");
  } else expect("EXPRESSION");
  auto &fragments = layout.fragmentation.emplace();
  fragments.roundRobin = roundRobin;
  do {
    if (fragments.entries.size() >= context_.options.limits.columnsPerQuery)
      fail("GBase 8s fragment count exceeds the limit", DiagnosticCode::ResourceLimit);
    auto &entry = fragments.entries.emplace_back();
    entry.origin.begin = current().range.begin;
    if (!roundRobin) {
      if (eat("PARTITION")) entry.name = namePart();
      entry.remainder = eat("REMAINDER");
      if (!entry.remainder) {
        struct ResetFragmentPredicate {
          bool &enabled;
          ~ResetFragmentPredicate() { enabled = false; }
        } reset{gbaseFragmentPredicate_};
        gbaseFragmentPredicate_ = true;
        entry.predicate = expression();
        requireScalar(entry.predicate);
      }
      expect("IN");
    }
    entry.dbspace = namePart();
    entry.origin.end = previous().range.end;
  } while (eat(","));
  fragments.origin = {begin, previous().range.end};
}
void validateGBase8sLayouts(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.kind != StatementKind::Create || !query.ddl || !query.ddl->gbase8sLayout) continue;
    const auto &ddl = *query.ddl;
    const auto &layout = *ddl.gbase8sLayout;
    if (layout.tableKind == GBase8sTableKind::Raw) {
      const auto constraint = [&](const auto &item) {
        if (item.kind == ConstraintKind::PrimaryKey || item.kind == ConstraintKind::Unique ||
            item.kind == ConstraintKind::ForeignKey)
          c.report(DiagnosticCode::InvalidQueryShape, item.origin,
                   "GBase 8s RAW tables do not support primary, unique or foreign keys");
      };
      for (const auto &item : ddl.constraints) constraint(item);
      for (const auto &column : ddl.definitions)
        for (const auto &item : column.constraints) constraint(item);
    }
    if (!layout.fragmentation) continue;
    const auto &fragments = *layout.fragmentation;
    if (fragments.entries.size() < 2)
      c.report(DiagnosticCode::InvalidQueryShape, fragments.origin, "GBase 8s fragmentation requires at least two entries");
    std::set<std::string> partitionNames;
    for (std::size_t i = 0; i < fragments.entries.size(); ++i) {
      checkStop(c);
      const auto &entry = fragments.entries[i];
      if (entry.remainder && i + 1 != fragments.entries.size())
        c.report(DiagnosticCode::InvalidQueryShape, entry.origin, "GBase 8s REMAINDER must be the final fragment");
      if (!partitionNames.insert(asciiUpper(entry.name.value_or(entry.dbspace))).second)
        c.report(DiagnosticCode::InvalidQueryShape, entry.origin, "duplicate GBase 8s fragment name");
    }
  }
}
} // namespace quesail::sql::compiler
