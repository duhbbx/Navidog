#include "postgres_maintenance.hpp"
#include "frontends/frontends.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
#include "postgresql_keywords.hpp"
#include <algorithm>
#include <array>
#include <cerrno>
#include <charconv>
#include <cmath>
#include <cstdlib>
#include <limits>

namespace navidog::sql::compiler {
namespace {
constexpr std::array waitModes{PgWalWaitMode::StandbyReplay, PgWalWaitMode::StandbyWrite,
                              PgWalWaitMode::StandbyFlush, PgWalWaitMode::PrimaryFlush};

std::optional<std::uint64_t> walPosition(std::string_view value) {
  const auto split = value.find('/');
  if (split == value.npos || !split || split > 8 || split + 1 == value.size() || value.size() - split - 1 > 8)
    return {};
  const auto firstEnd = value.data() + split;
  const auto end = value.data() + value.size();
  std::uint32_t high = 0, low = 0;
  const auto parsedHigh = std::from_chars(value.data(), firstEnd, high, 16);
  const auto parsedLow = std::from_chars(firstEnd + 1, end, low, 16);
  if (parsedHigh.ptr != firstEnd || parsedHigh.ec != std::errc{} ||
      parsedLow.ptr != end || parsedLow.ec != std::errc{}) return {};
  return (std::uint64_t(high) << 32) | low;
}

std::optional<std::int64_t> maintenanceInteger(std::string_view text) {
  const bool negative = !text.empty() && text.front() == '-';
  if (!text.empty() && (text.front() == '+' || negative)) text.remove_prefix(1);
  int base = 10;
  if (text.size() >= 2 && text.front() == '0') {
    switch (text[1]) {
    case 'x': case 'X': base = 16; break;
    case 'o': case 'O': base = 8; break;
    case 'b': case 'B': base = 2; break;
    }
  }
  if (base != 10) text.remove_prefix(2);
  if (text.empty()) return {};
  std::int64_t value = 0;
  const auto end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, value, base);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
  return negative ? -value : value;
}

std::optional<int> durationMilliseconds(const std::string &text) {
  if (text.find('\0') != std::string::npos) return {};
  char *end = nullptr;
  errno = 0;
  double value = std::strtol(text.c_str(), &end, 0);
  if (errno == ERANGE || *end == '.' || *end == 'e' || *end == 'E') {
    errno = 0;
    value = std::strtod(text.c_str(), &end);
  }
  if (end == text.c_str() || errno == ERANGE || !std::isfinite(value)) return {};
  auto unit = std::string_view(end);
  constexpr auto whitespace = " \t\r\n\v\f";
  const auto start = unit.find_first_not_of(whitespace);
  if (start != unit.npos) {
    unit = unit.substr(start, unit.find_last_not_of(whitespace) - start + 1);
    constexpr std::pair<std::string_view, double> units[]{
        {"d", 86400000}, {"h", 3600000}, {"min", 60000}, {"s", 1000}, {"ms", 1}, {"us", 0.001}};
    const auto found = std::find_if(std::begin(units), std::end(units), [&](const auto &u) { return u.first == unit; });
    if (found == std::end(units)) return {};
    value *= found->second;
    // PostgreSQL rounds fractional units to the next smaller unit, then to milliseconds.
    if (std::next(found) != std::end(units)) {
      const auto smaller = std::next(found)->second;
      value = std::nearbyint(value / smaller) * smaller;
    }
  }
  value = std::nearbyint(value);
  if (value < 0 || value > std::numeric_limits<int>::max()) return {};
  return static_cast<int>(value);
}
} // namespace

std::optional<std::uint64_t> parsePgWalPosition(std::string_view text) { return walPosition(text); }

std::string pgWalPositionText(std::uint64_t value) {
  const auto hex = [](std::uint32_t segment) {
    char buffer[8];
    const auto printed = std::to_chars(buffer, buffer + sizeof buffer, segment, 16);
    return asciiUpper(std::string_view(buffer, printed.ptr - buffer));
  };
  return hex(static_cast<std::uint32_t>(value >> 32)) + "/" + hex(static_cast<std::uint32_t>(value));
}

std::optional<int> parsePgDurationMilliseconds(const std::string &text) {
  return durationMilliseconds(text);
}

std::string_view pgWalWaitModeName(PgWalWaitMode mode) {
  switch (mode) {
  case PgWalWaitMode::StandbyReplay: return "standby_replay";
  case PgWalWaitMode::StandbyWrite: return "standby_write";
  case PgWalWaitMode::StandbyFlush: return "standby_flush";
  case PgWalWaitMode::PrimaryFlush: return "primary_flush";
  }
  return {};
}

std::string_view pgRepackOptionName(PgRepackOption option) {
  switch (option) {
  case PgRepackOption::Verbose: return "VERBOSE";
  case PgRepackOption::Analyze: return "ANALYZE";
  case PgRepackOption::Concurrently: return "CONCURRENTLY";
  }
  return {};
}

std::string_view pgReindexTargetName(PgReindexTarget target) {
  switch (target) {
  case PgReindexTarget::Index: return "INDEX";
  case PgReindexTarget::Table: return "TABLE";
  case PgReindexTarget::Schema: return "SCHEMA";
  case PgReindexTarget::Database: return "DATABASE";
  case PgReindexTarget::System: return "SYSTEM";
  }
  return {};
}

Statement Parser::postgresRefreshMaterializedView() {
  Statement statement;
  statement.kind = StatementKind::RefreshMaterializedView;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::MaterializedView;
  auto &refresh = ddl.postgresRefresh.emplace();
  refresh.origin.begin = take().range.begin;
  const auto suggest = [&](std::initializer_list<const char *> keywords) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
  };
  suggest({"MATERIALIZED VIEW"});
  expect("MATERIALIZED");
  suggest({"VIEW"});
  expect("VIEW");
  suggest({"CONCURRENTLY"});
  refresh.concurrently = eat("CONCURRENTLY");
  ddl.name = referencedName(NameCompletionKind::MaterializedView);
  if (ddl.name.size() > 3) fail("PostgreSQL materialized view name has too many qualifiers");
  if (refresh.concurrently) suggest({"WITH DATA"});
  else suggest({"WITH DATA", "WITH NO DATA"});
  if (eat("WITH")) {
    if (refresh.concurrently) suggest({"DATA"});
    else suggest({"DATA", "NO DATA"});
    refresh.withData = !eat("NO");
    if (!*refresh.withData) suggest({"DATA"});
    expect("DATA");
  }
  refresh.origin.end = previous().range.end;
  return statement;
}

Statement Parser::postgresMaintenanceStatement() {
  fail("PostgreSQL maintenance requires the native PostgreSQL frontend", DiagnosticCode::UnsupportedSyntax);
}
Statement PostgreSQLParser::postgresMaintenanceStatement() {
  if (at("REINDEX")) return reindexStatement();
  const bool repack = at("REPACK");
  const auto feature = repack ? SqlFeature::PostgresRepack : SqlFeature::PostgresWalWait;
  if (featureStatus(context_.dialect, context_.options, feature) != FeatureStatus::Available)
    fail(repack ? "REPACK requires PostgreSQL 19 or later" : "WAIT FOR LSN requires PostgreSQL 19 or later",
         DiagnosticCode::UnsupportedVersion);
  return repack ? repackStatement() : walWaitStatement();
}

std::string PostgreSQLParser::maintenanceOptionName() {
  const auto &token = current();
  if (token.kind == TokenKind::Identifier) return take().value;
  if (token.kind != TokenKind::Word) fail("expected a PostgreSQL maintenance option");
  return canonicalIdentifier(context_.dialect, take().value, false);
}

Token PostgreSQLParser::maintenanceValue() {
  const bool signedNumber = at("+") || at("-");
  const auto sign = signedNumber ? take() : Token{};
  if (current().kind != TokenKind::Number &&
      (signedNumber || (current().kind != TokenKind::String && !nameToken() && !at("TRUE") && !at("FALSE") && !at("ON"))))
    fail("expected a PostgreSQL maintenance option value");
  auto value = take();
  if (signedNumber) {
    value.range.begin = sign.range.begin;
    value.value.insert(0, sign.value);
  }
  if (value.kind == TokenKind::Number) {
    value.value.erase(std::remove(value.value.begin(), value.value.end(), '_'), value.value.end());
    if (const auto integer = maintenanceInteger(value.value)) value.value = std::to_string(*integer);
  }
  return value;
}

void PostgreSQLParser::maintenanceError(SourceRange origin, std::string message) {
  if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
    analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, origin, std::move(message)});
}
bool PostgreSQLParser::maintenanceBoolean() {
  if (at(",") || at(")")) return true;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"ON", "OFF", "TRUE", "FALSE"};
  const auto value = maintenanceValue();
  if (value.kind == TokenKind::Number) {
    if (value.value == "1") return true;
    if (value.value == "0") return false;
  } else {
    const auto folded = asciiUpper(value.value);
    if (folded == "1" || folded == "ON") return true;
    if (folded == "0" || folded == "OF" || folded == "OFF") return false;
    if (!folded.empty()) {
      for (const std::string_view yes : {"TRUE", "YES"})
        if (yes.substr(0, folded.size()) == folded) return true;
      for (const std::string_view no : {"FALSE", "NO"})
        if (no.substr(0, folded.size()) == folded) return false;
    }
  }
  maintenanceError(value.range, "invalid PostgreSQL Boolean option");
  return false;
}

Statement PostgreSQLParser::reindexStatement() {
  using Target = PgReindexTarget;
  constexpr Target targets[]{Target::Index, Target::Table, Target::Schema, Target::Database, Target::System};
  expect("REINDEX");
  Statement statement;
  statement.kind = StatementKind::PostgresReindex;
  auto index = std::make_shared<PgReindexSyntax>();
  statement.postgresReindex = index;
  const bool utilityOptions = context_.options.postgresAtLeast(14);
  if (eat("(")) {
    do {
      syntaxNode();
      if (completionNameAhead()) {
        auto &site = *nameCompletionProbe_;
        site.keywords = {"VERBOSE"};
        if (utilityOptions) site.keywords.insert(site.keywords.end(), {"CONCURRENTLY", "TABLESPACE"});
      }
      const auto origin = current().range;
      const auto option = maintenanceOptionName();
      if (!utilityOptions && (option != "verbose" || (!at(",") && !at(")"))))
        fail("these REINDEX options require PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
      if (option == "verbose") index->verbose = maintenanceBoolean();
      else if (option == "concurrently") index->concurrently = maintenanceBoolean();
      else if (option == "tablespace") {
        if (current().kind == TokenKind::String) {
          const auto token = take();
          index->tablespace = NamePart{context_.ast.intern(token.value), true, token.range};
        } else index->tablespace = namePart();
      } else {
        context_.report(DiagnosticCode::ExpectedToken, origin, "unknown PostgreSQL REINDEX option");
        throw ParseFailure{};
      }
    } while (eat(","));
    expect(")");
  }
  if (completionNameAhead()) {
    auto &words = nameCompletionProbe_->keywords;
    for (const auto target : targets) words.emplace_back(pgReindexTargetName(target));
  }
  const auto target = std::find_if(std::begin(targets), std::end(targets),
      [&](Target t) { return at(pgReindexTargetName(t)); });
  if (target == std::end(targets)) fail("expected an index, table, schema, database or system REINDEX scope");
  index->target = *target;
  index->targetOrigin = take().range;
  if (at("CONCURRENTLY") && !context_.options.postgresAtLeast(12))
    fail("REINDEX CONCURRENTLY requires PostgreSQL 12 or later", DiagnosticCode::UnsupportedVersion);
  index->concurrentlyKeyword = eat("CONCURRENTLY");
  if (completionNameAhead()) {
    auto &site = *nameCompletionProbe_;
    site.postgresReindexTarget = *target;
    if (!index->concurrentlyKeyword && *target != Target::System && context_.options.postgresAtLeast(12))
      site.keywords.push_back("CONCURRENTLY");
  }
  const bool database = *target == Target::Database || *target == Target::System;
  if (database && (at(";") || current().kind == TokenKind::End)) {
    if (!context_.options.postgresAtLeast(16))
      fail("omitting the REINDEX database name requires PostgreSQL 16 or later", DiagnosticCode::UnsupportedVersion);
    return statement;
  }
  if (*target == Target::Index || *target == Target::Table) {
    index->name = qualifiedName();
    if (index->name.size() > 3) fail("too many PostgreSQL REINDEX target qualifiers");
  } else {
    index->name.push_back(namePart());
    if (at(".")) fail("this PostgreSQL REINDEX scope requires a single unqualified name");
  }
  index->nameOrigin = {index->name.front().range.begin, index->name.back().range.end};
  return statement;
}

Statement PostgreSQLParser::repackStatement() {
  expect("REPACK");
  Statement statement;
  statement.kind = StatementKind::PostgresRepack;
  auto repack = std::make_shared<PgRepackSyntax>();
  repack->tableOrigin = previous().range;
  statement.postgresRepack = repack;
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  if (eat("(")) {
    do {
      syntaxNode();
      suggest({"VERBOSE", "ANALYZE", "CONCURRENTLY"});
      const auto option = maintenanceOptionName();
      if (option == "verbose") repack->settings.verbose = maintenanceBoolean();
      else if (option == "analyze" || option == "analyse") repack->settings.analyze = maintenanceBoolean();
      else if (option == "concurrently") repack->settings.concurrently = maintenanceBoolean();
      else fail("unknown PostgreSQL REPACK option");
    } while (eat(","));
    expect(")");
  }
  suggest({"USING INDEX"});
  if (!at("USING") && !at(";") && current().kind != TokenKind::End) {
    repack->table = referencedName(NameCompletionKind::LockRelation);
    repack->tableOrigin = {repack->table.front().range.begin, repack->table.back().range.end};
    if (repack->table.size() > 3) fail("REPACK table name has too many qualifiers");
    if (eat("(")) {
      do {
        syntaxNode();
        noteTableColumn(repack->table);
        auto column = namePart();
        repack->columnOrigins.push_back(column.range);
        repack->columns.push_back(column);
      } while (eat(","));
      expect(")");
    }
  }
  suggest({"USING INDEX"});
  if (eat("USING")) {
    suggest({"INDEX"});
    expect("INDEX");
    repack->usingIndex = true;
    if (!repack->table.empty()) {
      if (completionNameAhead()) {
        auto &site = *nameCompletionProbe_;
        site.kind = NameCompletionKind::PostgresTableIndexName;
        for (const auto &table : repack->table) {
          const auto spelling = context_.ast.identifier(table.identifier);
          site.columnTable.push_back(canonicalIdentifier(context_.dialect, spelling, table.quoted));
        }
      }
      if (!at(";") && current().kind != TokenKind::End) {
        repack->index = namePart();
        repack->indexOrigin = repack->index->range;
      }
    }
  }
  return statement;
}

Statement PostgreSQLParser::walWaitStatement() {
  expect("WAIT");
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  suggest({"FOR LSN"});
  expect("FOR");
  suggest({"LSN"});
  expect("LSN");
  if (current().kind != TokenKind::String) fail("WAIT FOR LSN requires a quoted WAL position");
  const auto position = take();
  auto wait = std::make_shared<PgWalWait>();
  Statement statement;
  statement.kind = StatementKind::PostgresWalWait;
  statement.postgresWalWait = wait;
  wait->lsnOrigin = position.range;
  if (const auto lsn = parsePgWalPosition(position.value)) wait->lsn = *lsn;
  else maintenanceError(position.range, "invalid PostgreSQL WAL position");
  suggest({"WITH"});
  if (eat("WITH")) {
    expect("(");
    do {
      syntaxNode();
      suggest({"MODE", "TIMEOUT", "NO_THROW"});
      const auto origin = current().range;
      const auto option = maintenanceOptionName();
      if (option == "mode") {
        if (wait->mode) maintenanceError(origin, "duplicate WAIT MODE");
        if (completionNameAhead()) {
          nameCompletionProbe_->keywords.clear();
          for (const auto mode : waitModes) nameCompletionProbe_->keywords.emplace_back(pgWalWaitModeName(mode));
        }
        const auto value = maintenanceValue();
        const auto mode = canonicalIdentifier(context_.dialect, value.value, false);
        const auto found = std::find_if(waitModes.begin(), waitModes.end(),
                                       [&](auto candidate) { return pgWalWaitModeName(candidate) == mode; });
        if (found != waitModes.end()) wait->mode = *found;
        else maintenanceError(value.range, "unrecognized PostgreSQL WAL wait mode");
      } else if (option == "timeout") {
        if (wait->timeoutMilliseconds)
          maintenanceError(origin, "duplicate WAIT TIMEOUT");
        const auto timeout = maintenanceValue();
        if (const auto milliseconds = parsePgDurationMilliseconds(timeout.value)) wait->timeoutMilliseconds = *milliseconds;
        else maintenanceError(timeout.range,
                             "WAIT TIMEOUT requires a nonnegative value of at most 2147483647 milliseconds");
      } else if (option == "no_throw") {
        if (wait->noThrow) maintenanceError(origin, "duplicate WAIT NO_THROW");
        wait->noThrow = maintenanceBoolean();
      } else fail("unknown PostgreSQL WAIT option");
    } while (eat(","));
    expect(")");
  }
  return statement;
}

std::shared_ptr<const ModelPgRepack> lowerPgRepack(Compilation &compilation, const PgRepackSyntax &syntax,
    const NameResolutionContext &context, const CatalogSnapshot *catalog) {
  auto model = std::make_shared<ModelPgRepack>();
  const auto name = [&](const NamePart &part) {
    return canonicalIdentifier(compilation.dialect, compilation.ast.identifier(part.identifier), part.quoted);
  };
  model->settings = syntax.settings;
  for (const auto &part : syntax.table) model->table.push_back(name(part));
  model->tableOrigin = syntax.tableOrigin;
  for (const auto &column : syntax.columns) model->columns.push_back(name(column));
  model->columnOrigins = syntax.columnOrigins;
  model->usingIndex = syntax.usingIndex;
  if (syntax.index) model->index = name(*syntax.index);
  model->indexOrigin = syntax.indexOrigin;
  const bool concurrent = model->settings.concurrently.value_or(false);
  const bool analyze = model->settings.analyze.value_or(false);
  if (model->table.empty() && (concurrent || analyze)) {
    compilation.report(DiagnosticCode::InvalidQueryShape, model->tableOrigin,
                       "REPACK ANALYZE and CONCURRENTLY require an explicit table");
  }
  if (!model->columns.empty() && !analyze)
    compilation.report(DiagnosticCode::InvalidQueryShape, model->columnOrigins.front(),
                       "REPACK column lists require the ANALYZE option");
  if (model->table.empty() || !catalog || !catalog->current()) return model;
  const auto table = catalog->findTable(context, model->table);
  if (!table) {
    if (catalog->tableLookupComplete(context, model->table))
      compilation.report(DiagnosticCode::UnknownTable, model->tableOrigin, "unknown PostgreSQL REPACK relation");
    return model;
  }
  model->partitionedTarget = table->postgresPartitionStrategy &&
      table->postgresPartitionStrategy != PgPartitionStrategy::Unpartitioned;
  if (model->partitionedTarget && (concurrent || analyze))
    compilation.report(DiagnosticCode::InvalidQueryShape, model->tableOrigin,
                       "REPACK ANALYZE and CONCURRENTLY cannot target partitioned tables");
  if (table->kind != ObjectKind::Table && (table->kind != ObjectKind::MaterializedView || concurrent))
    compilation.report(DiagnosticCode::InvalidQueryShape, model->tableOrigin,
                       "this relation kind cannot be repacked with the selected options");
  if (table->complete && table->arityKnown) {
    for (std::size_t i = 0; i < model->columns.size(); ++i) {
      checkStop(compilation);
      if (std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
            return catalog->columnNameEquals(column.name, model->columns[i]);
          }))
        compilation.report(DiagnosticCode::UnknownColumn, model->columnOrigins[i], "unknown PostgreSQL REPACK column");
    }
  }
  // The catalog can suggest known indexes but cannot prove the list is complete.
  return model;
}
std::shared_ptr<const ModelPgReindex> lowerPgReindex(Compilation &compilation, const PgReindexSyntax &syntax,
    const NameResolutionContext &context, const CatalogSnapshot *catalog) {
  using Target = PgReindexTarget;
  auto model = std::make_shared<ModelPgReindex>();
  const auto name = [&](const NamePart &part) {
    return canonicalIdentifier(compilation.dialect, compilation.ast.identifier(part.identifier), part.quoted);
  };
  model->target = syntax.target;
  model->targetOrigin = syntax.targetOrigin;
  model->nameOrigin = syntax.nameOrigin;
  for (const auto &part : syntax.name) model->name.push_back(name(part));
  model->verbose = syntax.verbose;
  model->concurrently = syntax.concurrently;
  model->concurrentlyKeyword = syntax.concurrentlyKeyword;
  if (syntax.tablespace) model->tablespace = name(*syntax.tablespace);

  if (model->usesConcurrentRebuild() && model->target == Target::System)
    compilation.report(DiagnosticCode::InvalidQueryShape, model->targetOrigin,
                       "PostgreSQL cannot reindex system catalogs concurrently");
  const bool usesDatabase = model->target == Target::Database || model->target == Target::System || model->name.size() == 3;
  if (usesDatabase && !model->name.empty() && !context.database.empty() && model->name.front() != context.database)
    compilation.report(DiagnosticCode::InvalidQueryShape, syntax.name.front().range,
                       "REINDEX can only target the current PostgreSQL database");
  if (model->target != Target::Table || !catalog || !catalog->current()) return model;
  const auto table = catalog->findTable(context, model->name);
  if (!table) {
    if (catalog->tableLookupComplete(context, model->name))
      compilation.report(DiagnosticCode::UnknownTable, model->nameOrigin, "unknown PostgreSQL REINDEX relation");
    return model;
  }
  const auto allowed = table->kind == ObjectKind::Table || table->kind == ObjectKind::MaterializedView;
  if (!allowed)
    compilation.report(DiagnosticCode::InvalidQueryShape, model->nameOrigin,
                       "REINDEX TABLE requires a table or materialized view");
  model->partitionedTarget = table->postgresPartitionStrategy &&
      table->postgresPartitionStrategy != PgPartitionStrategy::Unpartitioned;
  if (model->partitionedTarget && !compilation.options.postgresAtLeast(14))
    compilation.report(DiagnosticCode::UnsupportedVersion, model->nameOrigin,
                       "REINDEX on a partitioned table requires PostgreSQL 14 or later");
  return model;
}
} // namespace navidog::sql::compiler
