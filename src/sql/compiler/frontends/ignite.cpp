#include "frontends.hpp"

#include <algorithm>
#include <charconv>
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
