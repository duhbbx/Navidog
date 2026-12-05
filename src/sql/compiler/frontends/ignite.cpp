#include "frontends.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <set>

namespace navidog::sql::compiler {
namespace {
std::string_view trimOption(std::string_view value) {
  constexpr std::string_view whitespace = " \t\r\n";
  const auto begin = value.find_first_not_of(whitespace);
  if (begin == std::string_view::npos) return {};
  const auto end = value.find_last_not_of(whitespace);
  return value.substr(begin, end - begin + 1);
}

bool knownCacheOption(std::string_view name) {
  constexpr std::string_view options[]{
      "AFFINITY_KEY", "ATOMICITY", "BACKUPS", "CACHE_GROUP", "CACHE_NAME", "DATA_REGION",
      "ENCRYPTED", "KEY_TYPE", "TEMPLATE", "VALUE_TYPE",
      "WRAP_KEY", "WRAP_VALUE", "WRITE_SYNCHRONIZATION_MODE"};
  return std::find(std::begin(options), std::end(options), name) != std::end(options);
}
} // namespace

Parser::DmlGrammar IgniteParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  return grammar;
}

Statement IgniteParser::dialectExplain() {
  return h2Explain();
}

void IgniteParser::pagination(SelectStatement &query) {
  if (query.limit.syntax == LimitSyntax::Top && (at("LIMIT") || at("OFFSET") || at("FETCH")))
    fail("Ignite TOP cannot be combined with another row limit");
  if (at("LIMIT")) {
    limitOffset(query, context_.dialect == Dialect::Ignite2, false);
    return;
  }
  if (eat("OFFSET")) {
    query.limit.offset = limitValue();
    query.limit.syntax = LimitSyntax::Fetch;
    if (!eat("ROW")) eat("ROWS");
  }
  offsetFetch(query, false);
  if (query.limit.withTies)
    fail("Ignite FETCH requires ONLY", DiagnosticCode::InvalidQueryShape);
}

std::optional<Statement> IgniteParser::dialectStatement() {
  if (!at("CREATE")) return {};
  if (at("UNIQUE", 1) && at("INDEX", 2)) fail("Ignite CREATE INDEX does not support UNIQUE");
  const bool legacy = context_.dialect == Dialect::Ignite2;
  const bool spatial = at("SPATIAL", 1) && at("INDEX", 2);
  if (!at("INDEX", 1) && !spatial) return {};
  take();
  if (spatial) {
    if (!legacy) fail("SPATIAL indexes are only available in Ignite 2");
    expect("SPATIAL");
  }
  expect("INDEX");
  Statement statement;
  statement.kind = StatementKind::Create;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Index;
  ifNotExists(ddl);
  if (at("ON") && (!legacy || ddl.ifNotExists)) fail("expected an Ignite index name");
  if (!at("ON")) {
    if (legacy) ddl.name = qualifiedName();
    else ddl.name.push_back(namePart());
  }
  expect("ON");
  ddl.indexedTable = referencedName(NameCompletionKind::Table);

  auto &layout = ddl.igniteIndex.emplace();
  layout.origin.begin = current().range.begin;
  if (spatial) layout.kind = IgniteSecondaryIndexKind::Spatial;
  if (!legacy && eat("USING")) {
    if (eat("HASH")) layout.kind = IgniteSecondaryIndexKind::Hash;
    else expect("SORTED");
  }
  expect("(");
  do {
    syntaxNode();
    if (ddl.keys.size() >= context_.options.limits.columnsPerQuery)
      fail("Ignite index key list exceeds the configured limit", DiagnosticCode::ResourceLimit);
    auto &key = ddl.keys.emplace_back();
    const auto column = namePart();
    key.expression = node({ExprKind::Name, column.range, {}, {column}, {}});
    if (layout.kind == IgniteSecondaryIndexKind::Hash) continue;
    key.descending = eat("DESC");
    if (!key.descending) eat("ASC");
    if (eat("NULLS")) {
      if (legacy) fail("Ignite 2 does not support NULLS FIRST or NULLS LAST on index keys");
      if (eat("FIRST")) key.nulls = "FIRST";
      else {
        expect("LAST");
        key.nulls = "LAST";
      }
    }
  } while (eat(","));
  expect(")");

  while (legacy && (at("INLINE_SIZE") || at("PARALLEL"))) {
    const auto key = asciiUpper(take().value);
    auto &option = key == "INLINE_SIZE" ? layout.inlineSize : layout.parallel;
    if (option) fail("duplicate Ignite index option: " + key);
    eat("+");
    const auto value = ddlUnsignedInteger();
    if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()))
      fail(key + " exceeds the integer option range");
    option = static_cast<std::uint32_t>(value);
  }
  if (at("USING")) fail("Ignite index method must precede the key list");
  layout.origin.end = previous().range.end;
  return statement;
}

void IgniteParser::validateDialectStatement(const Statement &statement) {
  if (statement.kind != StatementKind::Create || !statement.ddl ||
      statement.ddl->object != ObjectKind::Table) return;
  if (statement.source)
    fail("Ignite does not support CREATE TABLE AS SELECT", DiagnosticCode::UnsupportedSyntax);
  if (statement.ddl->temporary || statement.ddl->unlogged)
    fail("Ignite does not support temporary or unlogged tables", DiagnosticCode::UnsupportedSyntax);
}

void Ignite2Parser::selectPrefix(SelectStatement &query) {
  if (!eat("TOP")) return;
  query.limit.count = limitValue();
  query.limit.syntax = LimitSyntax::Top;
}

bool Ignite2Parser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !eat("WITH")) return false;
  if (ddl.igniteTable) fail("duplicate Ignite 2 cache option clause");
  auto &table = ddl.igniteTable.emplace();
  std::set<std::string> seen;
  do {
    if (current().kind != TokenKind::Identifier)
      fail("expected a double-quoted Ignite 2 cache option list");
    const auto part = take();
    std::string_view rest(part.value);
    while (true) {
      checkStop(context_);
      const auto comma = rest.find(',');
      const auto option = rest.substr(0, comma);
      const auto equal = option.find('=');
      const auto key = asciiUpper(trimOption(option.substr(0, equal)));
      const auto value = equal == std::string_view::npos ? std::string_view{} : trimOption(option.substr(equal + 1));
      const auto error = [&](std::string message) {
        context_.report(DiagnosticCode::InvalidQueryShape, part.range, std::move(message));
        throw ParseFailure{};
      };
      if (key.empty() || value.empty()) error("Ignite 2 cache options require name=value");
      if (!knownCacheOption(key)) error("unknown Ignite 2 cache option: " + key);
      if (!seen.insert(key).second) error("duplicate Ignite 2 cache option: " + key);
      if (key == "BACKUPS") {
        int count = 0;
        const auto digits = value.front() == '+' ? value.substr(1) : value;
        const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), count);
        if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size() ||
            count < 0)
          error("invalid Ignite 2 cache option value: " + key);
      }
      table.cacheOptions.push_back({key, std::string(value), part.range});
      if (comma == std::string_view::npos) break;
      rest.remove_prefix(comma + 1);
    }
  } while (eat(","));
  return true;
}

const char *igniteZoneParameterName(IgniteZoneParameter kind) {
  switch (kind) {
  case IgniteZoneParameter::Partitions: return "PARTITIONS";
  case IgniteZoneParameter::Replicas: return "REPLICAS";
  case IgniteZoneParameter::NodesFilter: return "NODES FILTER";
  case IgniteZoneParameter::ScaleUp: return "AUTO SCALE UP";
  case IgniteZoneParameter::ScaleDown: return "AUTO SCALE DOWN";
  case IgniteZoneParameter::Consistency: return "CONSISTENCY MODE";
  case IgniteZoneParameter::Quorum: return "QUORUM SIZE";
  }
  return "";
}

std::optional<Statement> Ignite3Parser::dialectStatement() {
  if (!(at("CREATE") || at("ALTER") || at("DROP")) || !at("ZONE", 1))
    return IgniteParser::dialectStatement();
  Statement statement;
  statement.kind = eat("CREATE") ? StatementKind::Create :
                   eat("ALTER") ? StatementKind::Alter : StatementKind::Drop;
  const bool creating = statement.kind == StatementKind::Create;
  if (statement.kind == StatementKind::Drop) expect("DROP");
  const auto begin = previous().range.begin;
  expect("ZONE");
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::IgniteZone;
  if (creating) ifNotExists(ddl);
  else if (eat("IF")) {
    expect("EXISTS");
    ddl.ifExists = true;
  }
  ddl.name = qualifiedName();
  auto zone = std::make_shared<BasicIgniteZone<NamePart>>();
  zone->origin.begin = begin;
  if (creating) zoneOptions(*zone, true);
  else if (statement.kind == StatementKind::Alter) {
    if (eat("RENAME")) {
      expect("TO");
      zone->renameTo = namePart();
      if (at(".")) fail("Ignite RENAME TO requires an unqualified zone name");
    } else {
      expect("SET");
      if (eat("DEFAULT")) zone->makeDefault = true;
      else zoneOptions(*zone, false);
    }
  }
  zone->origin.end = previous().range.end;
  ddl.igniteZone = std::move(zone);
  return statement;
}

void Ignite3Parser::zoneOptions(BasicIgniteZone<NamePart> &zone, bool creating) {
  zone.legacySyntax = creating ? eat("WITH") : at("=", 1);
  if (zone.legacySyntax) {
    do { zoneOption(zone); } while (eat(","));
    return;
  }
  if (eat("(")) {
    do { zoneOption(zone); } while (eat(","));
    expect(")");
  } else if (!creating) {
    zoneOption(zone);
    if (at(",")) fail("multiple Ignite SET options require parentheses");
  }
  if (!creating) return;
  expect("STORAGE");
  expect("PROFILES");
  expect("[");
  do {
    checkStop(context_);
    if (zone.storageProfiles.size() >= context_.options.limits.columnsPerQuery)
      fail("Ignite storage profile list exceeds the configured limit", DiagnosticCode::ResourceLimit);
    if (current().kind != TokenKind::String) fail("Ignite STORAGE PROFILES requires string literals");
    if (current().value.empty()) fail("Ignite storage profiles cannot be empty");
    const auto profile = take();
    zone.storageProfiles.push_back({profile.value, profile.range});
  } while (eat(","));
  expect("]");
}

void Ignite3Parser::zoneOption(BasicIgniteZone<NamePart> &zone) {
  syntaxNode();
  if (zone.options.size() >= context_.options.limits.columnsPerQuery)
    fail("Ignite zone options exceed the configured limit", DiagnosticCode::ResourceLimit);
  using Parameter = IgniteZoneParameter;
  const auto begin = current().range.begin;
  std::optional<Parameter> kind;
  if (zone.legacySyntax) {
    if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier)
      fail("Ignite zone option requires a name");
    const auto key = asciiUpper(take().value);
    expect("=");
    if (key == "STORAGE_PROFILES") {
      if (!zone.storageProfiles.empty()) fail("duplicate Ignite STORAGE_PROFILES option");
      if (current().kind != TokenKind::String) fail("Ignite STORAGE_PROFILES requires a string");
      const auto profiles = take();
      std::string_view remaining(profiles.value);
      while (true) {
        checkStop(context_);
        if (zone.storageProfiles.size() >= context_.options.limits.columnsPerQuery)
          fail("Ignite storage profile list exceeds the configured limit", DiagnosticCode::ResourceLimit);
        const auto comma = remaining.find(',');
        zone.storageProfiles.push_back({std::string(trimOption(remaining.substr(0, comma))), profiles.range});
        if (comma == std::string_view::npos) break;
        remaining.remove_prefix(comma + 1);
      }
      return;
    }
    if (key == "PARTITIONS") kind = Parameter::Partitions;
    else if (key == "REPLICAS") kind = Parameter::Replicas;
    else if (key == "DATA_NODES_FILTER") kind = Parameter::NodesFilter;
    else if (key == "DATA_NODES_AUTO_ADJUST_SCALE_UP") kind = Parameter::ScaleUp;
    else if (key == "DATA_NODES_AUTO_ADJUST_SCALE_DOWN") kind = Parameter::ScaleDown;
    else if (key == "CONSISTENCY_MODE") kind = Parameter::Consistency;
    else if (key == "QUORUM_SIZE") kind = Parameter::Quorum;
    else fail("unknown Ignite zone option: " + key, DiagnosticCode::UnsupportedSyntax);
  } else if (eat("PARTITIONS")) kind = Parameter::Partitions;
  else if (eat("REPLICAS")) kind = Parameter::Replicas;
  else if (eat("NODES")) {
    expect("FILTER");
    kind = Parameter::NodesFilter;
  } else if (eat("AUTO")) {
    expect("SCALE");
    if (eat("UP")) kind = Parameter::ScaleUp;
    else {
      expect("DOWN");
      kind = Parameter::ScaleDown;
    }
  } else if (eat("CONSISTENCY")) {
    expect("MODE");
    kind = Parameter::Consistency;
  } else if (eat("QUORUM")) {
    expect("SIZE");
    kind = Parameter::Quorum;
  } else fail("expected an Ignite zone parameter");

  auto &option = zone.options.emplace_back(IgniteZoneOption{*kind, std::int64_t{}, {begin, 0}});
  if (*kind == Parameter::Replicas && eat("ALL")) option.value = IgniteZoneKeywordValue::All;
  else if (!zone.legacySyntax && (*kind == Parameter::ScaleUp || *kind == Parameter::ScaleDown) && eat("OFF"))
    option.value = IgniteZoneKeywordValue::Off;
  else if (*kind == Parameter::NodesFilter || *kind == Parameter::Consistency) {
    if (current().kind != TokenKind::String) fail("Ignite zone parameter requires a string");
    option.value = take().value;
  } else {
    const bool negative = zone.legacySyntax && eat("-");
    if (!negative && zone.legacySyntax) eat("+");
    const auto value = ddlUnsignedInteger();
    if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()))
      fail("Ignite zone parameter is outside the integer range", DiagnosticCode::InvalidQueryShape);
    option.value = negative ? -static_cast<std::int64_t>(value) : static_cast<std::int64_t>(value);
  }
  option.origin.end = previous().range.end;
}

bool Ignite3Parser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (at("WITH"))
    fail("Ignite 3 uses COLOCATE, ZONE and STORAGE PROFILE for table layout", DiagnosticCode::UnsupportedSyntax);
  if (!(at("COLOCATE") || at("ZONE") || at("STORAGE"))) return false;
  if (ddl.igniteTable) fail("duplicate or misplaced Ignite 3 table layout option");
  auto &layout = ddl.igniteTable.emplace();
  if (eat("COLOCATE")) {
    eat("BY");
    columnList(layout.colocation);
    for (const auto &key : layout.colocation) layout.colocationOrigins.push_back(key.range);
  }
  if (eat("ZONE")) layout.zone = namePart();
  if (eat("STORAGE")) {
    expect("PROFILE");
    if (current().kind != TokenKind::String)
      fail("Ignite 3 STORAGE PROFILE requires a string");
    layout.storageProfile = take().value;
  }
  return true;
}

bool Ignite3Parser::customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &constraint) {
  if (constraint.kind != ConstraintKind::PrimaryKey || !eat("USING")) return false;
  auto &index = constraint.ignitePrimaryKey.emplace();
  index.origin.begin = previous().range.begin;
  if (!eat("HASH")) {
    expect("SORTED");
    index.method = IgnitePrimaryIndex::Sorted;
  }
  expect("(");
  do {
    syntaxNode();
    constraint.columns.push_back(namePart());
    if (index.method == IgnitePrimaryIndex::Sorted) {
      auto &descending = index.descending.emplace_back();
      if (eat("ASC")) descending = false;
      else if (eat("DESC")) descending = true;
    }
  } while (eat(","));
  expect(")");
  index.origin.end = previous().range.end;
  return true;
}
} // namespace navidog::sql::compiler
