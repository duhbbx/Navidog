#include "parser.hpp"
#include <algorithm>
#include <array>

namespace navidog::sql::compiler {
namespace {
struct LockModeSpelling {
  TableLockMode mode;
  std::string_view words;
};

constexpr std::array<LockModeSpelling, 9> lockModes{{
    {TableLockMode::AccessShare, "ACCESS SHARE"},
    {TableLockMode::RowShare, "ROW SHARE"},
    {TableLockMode::RowExclusive, "ROW EXCLUSIVE"},
    {TableLockMode::ShareUpdateExclusive, "SHARE UPDATE EXCLUSIVE"},
    {TableLockMode::Share, "SHARE"},
    {TableLockMode::ShareRowExclusive, "SHARE ROW EXCLUSIVE"},
    {TableLockMode::Exclusive, "EXCLUSIVE"},
    {TableLockMode::AccessExclusive, "ACCESS EXCLUSIVE"},
    {TableLockMode::ShareUpdate, "SHARE UPDATE"},
}};
constexpr std::array<LockModeSpelling, 5> mysqlLockModes{{
    {TableLockMode::Read, "READ"},
    {TableLockMode::ReadLocal, "READ LOCAL"},
    {TableLockMode::Write, "WRITE"},
    {TableLockMode::LowPriorityWrite, "LOW_PRIORITY WRITE"},
    {TableLockMode::WriteConcurrent, "WRITE CONCURRENT"},
}};

bool available(TableLockMode mode, Dialect dialect) {
  if (dialect == Dialect::Db2) return mode == TableLockMode::Share || mode == TableLockMode::Exclusive;
  const bool postgres = dialect == Dialect::PostgreSQL;
  if (mode == TableLockMode::ShareUpdate) return !postgres;
  return postgres || (mode != TableLockMode::AccessShare &&
         mode != TableLockMode::AccessExclusive &&
         mode != TableLockMode::ShareUpdateExclusive);
}
} // namespace

std::string_view tableLockModeName(TableLockMode mode) {
  for (const auto &syntax : lockModes)
    if (syntax.mode == mode) return syntax.words;
  for (const auto &syntax : mysqlLockModes)
    if (syntax.mode == mode) return syntax.words;
  return {};
}

Statement Parser::tableLockStatement() {
  const bool pg = context_.dialect == Dialect::PostgreSQL;
  const bool db2 = context_.dialect == Dialect::Db2;
  Statement result;
  result.kind = StatementKind::LockTable;
  auto lock = std::make_shared<TableLockSyntax>();
  const auto words = [&](const std::initializer_list<std::string_view> choices) {
    if (!nameCompletionProbe_ || nameCompletionProbe_->offset != current().range.begin) return;
    for (const auto choice : choices) nameCompletionProbe_->keywords.emplace_back(choice);
  };

  expect("LOCK");
  if (pg) {
    words({"TABLE"});
    eat("TABLE");
  } else {
    words({"TABLE"});
    expect("TABLE");
  }
  do {
    syntaxNode();
    BasicTableLockTarget<NamePart, QualifiedName> target;
    target.origin.begin = current().range.begin;
    if (pg) words({"ONLY"});
    if (pg && eat("ONLY")) target.inheritance = TableInheritance::Only;
    target.name = referencedName(NameCompletionKind::LockRelation);
    if (target.name.size() > (pg ? 3u : 2u))
      fail("LOCK TABLE target has too many qualifiers");
    if (pg && target.inheritance == TableInheritance::Default && eat("*"))
      target.inheritance = TableInheritance::IncludeDescendants;
    if (!pg && !db2) {
      if (at("PARTITION") || at("SUBPARTITION")) {
        target.subpartition = eat("SUBPARTITION");
        if (!target.subpartition) expect("PARTITION");
        if (at("FOR"))
          fail("LOCK TABLE PARTITION FOR requires a partition-key expression model",
               DiagnosticCode::UnsupportedSyntax);
        expect("(");
        target.partition = namePart();
        expect(")");
      }
      if (at("@") || current().kind == TokenKind::Variable || current().kind == TokenKind::Parameter)
        fail("remote table locks use Oracle database link semantics", DiagnosticCode::UnsupportedSyntax);
    }
    target.origin.end = previous().range.end;
    lock->targets.push_back(std::move(target));
  } while (!db2 && eat(","));

  if (db2) {
    if (at(",")) fail("Db2 LUW LOCK TABLE accepts one relation per statement");
    words({"IN"});
  } else if (pg) words({"IN", "NOWAIT"});
  else if (!lock->targets.back().partition) words({"IN", "PARTITION", "SUBPARTITION"});
  else words({"IN"});
  if (!pg || at("IN")) {
    expect("IN");
    std::string prefix;
    while (!at("MODE")) {
      if (nameCompletionProbe_ && nameCompletionProbe_->offset == current().range.begin) {
        auto &choices = nameCompletionProbe_->keywords;
        for (const auto &syntax : lockModes) {
          if (!available(syntax.mode, context_.dialect)) continue;
          if (syntax.words == prefix) choices.emplace_back("MODE");
          else if (prefix.empty()) choices.emplace_back(syntax.words);
          else if (syntax.words.size() > prefix.size() && syntax.words[prefix.size()] == ' ' &&
                   syntax.words.substr(0, prefix.size()) == prefix)
            choices.emplace_back(syntax.words.substr(prefix.size() + 1));
        }
      }
      if (current().kind != TokenKind::Word || prefix.size() >= 32 || current().value.size() > 12)
        fail("expected a table lock mode");
      if (!prefix.empty()) prefix += ' ';
      prefix += asciiUpper(current().value);
      const auto validPrefix = [&](const auto &syntax) {
        return available(syntax.mode, context_.dialect) &&
            (syntax.words == prefix || (syntax.words.size() > prefix.size() &&
             syntax.words[prefix.size()] == ' ' && syntax.words.substr(0, prefix.size()) == prefix));
      };
      if (std::none_of(lockModes.begin(), lockModes.end(), validPrefix))
        fail("unknown table lock mode");
      take();
    }
    for (const auto &syntax : lockModes)
      if (syntax.words == prefix && available(syntax.mode, context_.dialect)) lock->mode = syntax.mode;
    if (!lock->mode) fail("expected a complete table lock mode before MODE");
    expect("MODE");
    if (pg) words({"NOWAIT"});
    else if (!db2) words({"NOWAIT", "WAIT"});
  }
  if (db2 && (at("WAIT") || at("NOWAIT")))
    fail("Db2 LUW LOCK TABLE uses the session lock timeout");
  if (eat("NOWAIT")) lock->nowait = true;
  else if (!pg && eat("WAIT")) lock->waitSeconds = ddlUnsignedInteger();
  if (pg && at("WAIT")) fail("PostgreSQL LOCK TABLE accepts NOWAIT instead of WAIT");
  result.tableLock = std::move(lock);
  return result;
}

Statement Parser::mysqlSessionLocks() {
  using Mode = TableLockMode;
  const bool maria = context_.dialect == Dialect::MariaDB;
  const bool lowPriority = maria || context_.options.mysqlLegacyLockPriority;
  auto offer = [&](std::initializer_list<std::string_view> choices) {
    if (!nameCompletionProbe_ || nameCompletionProbe_->offset != current().range.begin) return;
    for (const auto choice : choices) nameCompletionProbe_->keywords.emplace_back(choice);
  };
  const bool release = eat("UNLOCK");
  if (!release) expect("LOCK");
  offer({"TABLES"});
  if (!eat("TABLES")) expect("TABLE");

  Statement result;
  if (release) {
    result.kind = StatementKind::UnlockTables;
    return result;
  }
  result.kind = StatementKind::LockTable;
  auto lock = std::make_shared<TableLockSyntax>();
  do {
    syntaxNode();
    auto &target = lock->targets.emplace_back();
    target.origin.begin = current().range.begin;
    target.name = referencedName(NameCompletionKind::LockRelation);
    if (target.name.size() > 2) fail("MySQL-family table locks allow a database qualifier");
    const auto modeHints = [&] {
      offer({"READ", "READ LOCAL", "WRITE"});
      if (lowPriority) offer({"LOW_PRIORITY WRITE"});
      if (maria) offer({"WRITE CONCURRENT"});
    };
    offer({"AS"});
    modeHints();
    if (eat("AS")) target.alias = namePart();
    else if (!at("READ") && !at("WRITE") && !at("LOW_PRIORITY") &&
             !at("NOWAIT") && !at("WAIT") && nameToken()) target.alias = namePart();
    if (target.alias) modeHints();
    if (eat("READ")) {
      offer({"LOCAL"});
      target.sessionMode = eat("LOCAL") ? Mode::ReadLocal : Mode::Read;
    } else if (eat("LOW_PRIORITY")) {
      if (!lowPriority)
        fail("LOW_PRIORITY WRITE was removed in MySQL 8.4", DiagnosticCode::UnsupportedVersion);
      offer({"WRITE"});
      expect("WRITE");
      target.sessionMode = Mode::LowPriorityWrite;
    } else {
      expect("WRITE");
      if (maria) offer({"CONCURRENT"});
      if (eat("CONCURRENT")) {
        if (!maria) fail("WRITE CONCURRENT requires MariaDB");
        target.sessionMode = Mode::WriteConcurrent;
      } else target.sessionMode = Mode::Write;
    }
    target.origin.end = previous().range.end;
  } while (eat(","));

  if (maria) {
    offer({"WAIT", "NOWAIT"});
    if (eat("NOWAIT")) lock->nowait = true;
    else if (eat("WAIT")) {
      eat("+");
      if (current().kind != TokenKind::Number)
        fail("MariaDB WAIT requires a nonnegative numeric literal");
      lock->decimalWaitSeconds = take().value;
    }
  } else if (at("NOWAIT") || at("WAIT"))
    fail("explicit WAIT/NOWAIT on LOCK TABLES requires MariaDB");
  if (at(",") || at("WAIT") || at("NOWAIT"))
    fail("WAIT or NOWAIT may occur once after the entire table lock list");
  result.tableLock = std::move(lock);
  return result;
}
} // namespace navidog::sql::compiler
