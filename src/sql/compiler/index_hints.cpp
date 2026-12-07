#include "index_hints.hpp"
#include "parser.hpp"
#include <algorithm>
#include <iterator>
#include <limits>

namespace quesail::sql::compiler {
bool Parser::tableIndexHintAhead() const {
  if (context_.dialect == Dialect::SQLite)
    return at("INDEXED") || (at("NOT") && at("INDEXED", 1));
  return supportsMySqlIndexHints(context_.dialect, context_.options.extension) &&
      (at("USE") || at("FORCE") || at("IGNORE"));
}

void Parser::tableIndexHints(TableSource &table, bool deleteTarget) {
  if (!tableIndexHintAhead()) return;
  if (context_.dialect == Dialect::SQLite) {
    BasicIndexHint<NamePart> hint{IndexHintKind::NotIndexed, {}, {}, current().range};
    syntaxNode();
    if (eat("INDEXED")) {
      hint.kind = IndexHintKind::IndexedBy;
      expect("BY");
      hint.indexes.push_back(namePart());
    } else {
      expect("NOT");
      expect("INDEXED");
    }
    hint.origin.end = previous().range.end;
    table.indexHints.push_back(std::move(hint));
    return;
  }
  if (deleteTarget && !supportsDeleteTargetIndexHints(context_.dialect))
    fail("index hints belong to the source relations of a multi-table DELETE");
  do {
    syntaxNode();
    BasicIndexHint<NamePart> hint{IndexHintKind::Use, {}, {}, current().range};
    if (eat("FORCE")) hint.kind = IndexHintKind::Force;
    else if (eat("IGNORE")) hint.kind = IndexHintKind::Ignore;
    else expect("USE");
    if (!eat("INDEX")) expect("KEY");
    if (eat("FOR")) {
      if (eat("JOIN")) hint.scope = IndexHintScope::Join;
      else {
        if (eat("ORDER")) hint.scope = IndexHintScope::OrderBy;
        else { expect("GROUP"); hint.scope = IndexHintScope::GroupBy; }
        expect("BY");
      }
    }
    expect("(");
    if (!at(")") || (hint.kind != IndexHintKind::Use && context_.dialect != Dialect::TiDB)) {
      do {
        syntaxNode();
        if (at("PRIMARY")) {
          const auto token = take();
          hint.indexes.push_back({context_.ast.intern(token.value), false, token.range});
        } else
          hint.indexes.push_back(namePart());
      } while (eat(","));
    }
    expect(")");
    hint.origin.end = previous().range.end;
    table.indexHints.push_back(std::move(hint));
  } while (tableIndexHintAhead());
}

namespace {
constexpr std::string_view sqlServerHintNames[] = {
    "NOEXPAND", "INDEX", "FORCESEEK", "FORCESCAN", "HOLDLOCK", "NOLOCK", "NOWAIT", "PAGLOCK",
    "READCOMMITTED", "READCOMMITTEDLOCK", "READPAST", "READUNCOMMITTED", "REPEATABLEREAD",
    "ROWLOCK", "SERIALIZABLE", "SNAPSHOT", "SPATIAL_WINDOW_MAX_CELLS", "TABLOCK", "TABLOCKX",
    "UPDLOCK", "XLOCK", "KEEPIDENTITY", "KEEPDEFAULTS", "IGNORE_CONSTRAINTS", "IGNORE_TRIGGERS"};
static_assert(std::size(sqlServerHintNames) == static_cast<std::size_t>(SqlServerTableHintKind::IgnoreTriggers) + 1);
}

std::string_view sqlServerTableHintName(SqlServerTableHintKind kind) {
  return sqlServerHintNames[static_cast<std::size_t>(kind)];
}

std::optional<SqlServerTableHintKind> sqlServerTableHintKind(std::string_view uppercase) {
  for (std::size_t i = 0; i < std::size(sqlServerHintNames); ++i)
    if (uppercase == sqlServerHintNames[i]) return static_cast<SqlServerTableHintKind>(i);
  return {};
}

bool sqlServerLegacyTableHint(SqlServerTableHintKind hint) {
  using H = SqlServerTableHintKind;
  return hint == H::NoExpand || (hint >= H::HoldLock && hint <= H::ExclusiveLock &&
      hint != H::SpatialWindowMaxCells && hint != H::ReadCommittedLock);
}

bool sqlServerTableHintConflict(SqlServerTableHintKind a, SqlServerTableHintKind b) {
  using H = SqlServerTableHintKind;
  if (a == b) return a == H::Index || a == H::ForceSeek;
  const auto group = [](H hint) {
    switch (hint) {
    case H::NoLock: return 3;
    case H::PageLock: case H::ReadCommittedLock: case H::RowLock: case H::TableLock: case H::TableLockX:
      return 1;
    case H::HoldLock: case H::ReadCommitted: case H::RepeatableRead: case H::Serializable:
      return 2;
    default: return 0;
    }
  };
  return (group(a) & group(b)) != 0 ||
      ((a == H::ForceSeek && b == H::ForceScan) || (a == H::ForceScan && b == H::ForceSeek));
}

void validateSqlServerTableHints(Compilation &c, const TableSource &source, const ModelTable &table,
                                 StatementKind site, const CatalogSnapshot *catalog, const NameResolutionContext &names) {
  using H = SqlServerTableHintKind;
  constexpr auto kindCount = static_cast<std::size_t>(H::IgnoreTriggers) + 1;
  bool seen[kindCount]{};
  const auto has = [&](H hint) { return seen[static_cast<std::size_t>(hint)]; };
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  const bool target = site == StatementKind::Insert || site == StatementKind::Update ||
      site == StatementKind::Delete;
  bool seekHasParameters = false;
  for (std::size_t i = 0; i < table.sqlServerHints.size(); ++i) {
    const auto &hint = table.sqlServerHints[i];
    for (std::size_t j = 0; j < kindCount; ++j)
      if (seen[j] && sqlServerTableHintConflict(hint.kind, static_cast<H>(j))) {
        report(hint.origin, std::string(sqlServerTableHintName(hint.kind)) +
               " conflicts with " + std::string(sqlServerTableHintName(static_cast<H>(j))));
        break;
      }
    seen[static_cast<std::size_t>(hint.kind)] = true;
    if (hint.kind == H::Index && seekHasParameters)
      report(hint.origin, "INDEX conflicts with parameterized FORCESEEK");
    if (hint.kind == H::ForceSeek && !hint.indexes.empty()) {
      seekHasParameters = true;
      if (has(H::Index)) report(hint.origin, "parameterized FORCESEEK conflicts with INDEX");
      if (const auto *number = std::get_if<std::uint32_t>(&hint.indexes.front()); number && *number == 0)
        report(hint.origin, "FORCESEEK requires an index and cannot use heap ID 0");
      if (catalog && !table.query) {
        const auto *indexName = std::get_if<std::string>(&hint.indexes.front());
        const auto key = indexName ? catalog->tableIndexKeys(names, table.name, *indexName) : std::vector<std::string>{};
        for (std::size_t col = 0; col < hint.seekColumns.size(); ++col) {
          const auto &written = hint.seekColumns[col];
          const auto location = source.sqlServerHints[i].seekColumns[col].range;
          if (table.definition && table.definition->complete &&
              std::none_of(table.definition->columns.begin(), table.definition->columns.end(), [&](const auto &known) {
                return catalog->columnNameEquals(known.name, written);
              })) {
            c.report(DiagnosticCode::UnknownColumn, location, "FORCESEEK column not found on the hinted table");
            break;
          }
          if (!key.empty() && (col >= key.size() || !catalog->columnNameEquals(key[col], written))) {
            report(location, col < key.size() ? "FORCESEEK requires the next index key: " + key[col] :
                                                "FORCESEEK has more columns than the index key");
            break;
          }
        }
      }
    }
    if (hint.kind == H::ForceScan && target)
      report(hint.origin, "FORCESCAN is unavailable on an INSERT, UPDATE or DELETE target");
    if ((target || site == StatementKind::Merge) && (hint.kind == H::NoLock || hint.kind == H::ReadUncommitted))
      report(hint.origin, "dirty-read hints are unavailable on a direct DML target");
    if (site == StatementKind::Insert && (hint.kind == H::ReadPast || hint.kind == H::ReadCommittedLock))
      report(hint.origin, "this locking hint is unavailable on an INSERT target");
    if (hint.kind >= H::KeepIdentity)
      report(hint.origin, "this table hint requires INSERT from a bulk row source");
    if (hint.spatialCells && (*hint.spatialCells == 0 || *hint.spatialCells > 8192))
      report(hint.origin, "SPATIAL_WINDOW_MAX_CELLS requires an integer between 1 and 8192");
  }
}

bool Parser::sqlServerLegacyHintAhead(std::size_t offset) const {
  if (context_.dialect != Dialect::SQLServer || !at("(", offset) ||
      cursor_ + offset + 1 >= tokens_.size()) return false;
  const auto &token = tokens_[cursor_ + offset + 1];
  if (token.kind != TokenKind::Word ||
      (!at(")", offset + 2) && !at(",", offset + 2) && cursor_ + offset + 2 < tokens_.size() &&
       tokens_[cursor_ + offset + 2].kind != TokenKind::End)) return false;
  const auto hint = sqlServerTableHintKind(asciiUpper(token.value));
  return hint && sqlServerLegacyTableHint(*hint);
}

void Parser::sqlServerTableHints(TableSource &table, SqlServerHintSite site) {
  if (context_.dialect != Dialect::SQLServer) return;
  const bool modern = at("WITH") && at("(", 1);
  if (!modern && site == SqlServerHintSite::From && at("HOLDLOCK")) {
    syntaxNode();
    const auto token = take();
    table.sqlServerHints.push_back({SqlServerTableHintKind::HoldLock, {}, {}, {}, token.range});
    return;
  }
  if (!modern && (site != SqlServerHintSite::From || !sqlServerLegacyHintAhead())) return;
  if (modern) take();
  expect("(");
  const auto number = [&]() -> std::uint32_t {
    const auto &token = current();
    if (token.kind != TokenKind::Number || token.value.empty() || token.value.size() > 10 ||
        token.value.find_first_not_of("0123456789") != std::string::npos)
      fail("expected a nonnegative integer literal in the table hint");
    const auto value = std::stoull(token.value);
    if (value > static_cast<unsigned long long>(std::numeric_limits<std::int32_t>::max()))
      fail("table hint integer is outside the SQL Server int range");
    take();
    return static_cast<std::uint32_t>(value);
  };
  const auto index = [&]() -> std::variant<NamePart, std::uint32_t> {
    if (current().kind == TokenKind::Number) return number();
    return namePart();
  };
  using H = SqlServerTableHintKind;
  do {
    const auto kind = current().kind == TokenKind::Word
        ? sqlServerTableHintKind(asciiUpper(current().value)) : std::optional<H>{};
    if (!kind || (!modern && !sqlServerLegacyTableHint(*kind)))
      fail("expected a supported SQL Server table hint");
    if (*kind >= H::KeepIdentity && site != SqlServerHintSite::Insert)
      fail("bulk import hints require an INSERT target");
    BasicSqlServerTableHint<NamePart> hint{*kind, {}, {}, {}, current().range};
    syntaxNode();
    take();
    const bool dmlTarget = site == SqlServerHintSite::Insert || site == SqlServerHintSite::Update ||
        site == SqlServerHintSite::Delete;
    if (*kind == H::Index) {
      if (dmlTarget) fail("INDEX in this statement belongs on a FROM source");
      if (eat("=")) hint.indexes.push_back(index());
      else {
        expect("(");
        do {
          if (hint.indexes.size() >= 250) fail("SQL Server INDEX supports up to 250 indexes");
          syntaxNode();
          hint.indexes.push_back(index());
        } while (eat(","));
        expect(")");
      }
    } else if (*kind == H::ForceSeek && eat("(")) {
      if (dmlTarget) fail("parameterized FORCESEEK belongs on a FROM source");
      hint.indexes.push_back(index());
      expect("(");
      do {
        syntaxNode();
        hint.seekColumns.push_back(namePart());
      } while (eat(","));
      expect(")");
      expect(")");
    } else if (*kind == H::SpatialWindowMaxCells) {
      expect("=");
      hint.spatialCells = number();
    }
    hint.origin.end = previous().range.end;
    table.sqlServerHints.push_back(std::move(hint));
    if (!modern) break;
    if (eat(",")) continue;
    if (at(")")) break;
  } while (true);
  expect(")");
}
}
