#include "frontends.hpp"
#include <charconv>

namespace navidog::sql::compiler {

std::string_view db2IsolationName(Db2Isolation isolation) {
  switch (isolation) {
  case Db2Isolation::UncommittedRead: return "UR";
  case Db2Isolation::CursorStability: return "CS";
  case Db2Isolation::ReadStability: return "RS";
  case Db2Isolation::RepeatableRead: return "RR";
  }
  return {};
}

std::string_view db2KeepLocksName(Db2KeepLocks locks) {
  switch (locks) {
  case Db2KeepLocks::Share: return "SHARE";
  case Db2KeepLocks::Update: return "UPDATE";
  case Db2KeepLocks::Exclusive: return "EXCLUSIVE";
  }
  return {};
}

Parser::DmlGrammar Db2Parser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  grammar.leadingWith = false;
  grammar.naturalUsing = false;
  return grammar;
}

bool Db2Parser::nameToken() const {
  return !(at("OPTIMIZE") && at("FOR", 1)) && Parser::nameToken();
}

std::string_view Db2Parser::requiredFromMessage() const {
  return "Db2 SELECT requires FROM in the local LUW baseline; use VALUES for standalone expressions";
}

std::pair<std::string, int> Db2Parser::binaryOperator() const {
  if (at("||") || at("CONCAT")) return {"CONCAT", 90};
  return Parser::binaryOperator();
}

void Db2Parser::queryTail(SelectStatement &query) {
  if (at("LIMIT")) limitOffset(query, true, false);
  else offsetFetch(query, false);
  if (query.limit.withTies)
    fail("Db2 FETCH uses ONLY; WITH TIES is unavailable in the local LUW grammar");

  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead())
      nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto begin = current().range.begin;
  Db2ReadOptions options;
  if (eat("FOR")) {
    offer({"READ ONLY", "FETCH ONLY"});
    if (!eat("READ")) expect("FETCH");
    offer({"ONLY"});
    expect("ONLY");
    options.readOnly = true;
    offer({"OPTIMIZE FOR", "WITH"});
  }
  if (eat("OPTIMIZE")) {
    offer({"FOR"});
    expect("FOR");
    const auto count = current();
    std::uint32_t rows = 0;
    const auto end = count.value.data() + count.value.size();
    const auto parsed = std::from_chars(count.value.data(), end, rows);
    if (count.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end ||
        rows == 0 || rows > 2147483647u)
      fail("OPTIMIZE FOR requires a positive integer row count within the INTEGER range");
    take();
    offer({"ROW", "ROWS"});
    if (!eat("ROW")) expect("ROWS");
    options.optimizeForRows = rows;
    offer({"WITH"});
  }
  if (eat("WITH")) {
    offer({"UR", "CS", "RS", "RR"});
    constexpr Db2Isolation levels[] = {Db2Isolation::UncommittedRead, Db2Isolation::CursorStability,
                                      Db2Isolation::ReadStability, Db2Isolation::RepeatableRead};
    for (const auto level : levels) {
      if (!eat(db2IsolationName(level))) continue;
      options.isolation = level;
      break;
    }
    if (!options.isolation) fail("Db2 WITH isolation requires UR, CS, RS or RR");
    const bool retainedLocks = *options.isolation == Db2Isolation::ReadStability ||
                               *options.isolation == Db2Isolation::RepeatableRead;
    if (retainedLocks) offer({"USE AND KEEP"});
    if (eat("USE")) {
      if (!retainedLocks) fail("Db2 USE AND KEEP LOCKS requires RS or RR isolation");
      offer({"AND KEEP"});
      expect("AND");
      offer({"KEEP"});
      expect("KEEP");
      offer({"SHARE LOCKS", "UPDATE LOCKS", "EXCLUSIVE LOCKS"});
      constexpr Db2KeepLocks strengths[] = {Db2KeepLocks::Share, Db2KeepLocks::Update,
                                          Db2KeepLocks::Exclusive};
      for (const auto strength : strengths) {
        if (!eat(db2KeepLocksName(strength))) continue;
        options.keepLocks = strength;
        break;
      }
      if (!options.keepLocks) fail("expected SHARE, UPDATE or EXCLUSIVE before LOCKS");
      offer({"LOCKS"});
      expect("LOCKS");
    }
  }
  if (options.readOnly || options.optimizeForRows || options.isolation) {
    options.origin = {begin, previous().range.end};
    query.db2Read = options;
  }
}

} // namespace navidog::sql::compiler
