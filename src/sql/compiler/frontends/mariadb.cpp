#include "frontends.hpp"
namespace navidog::sql::compiler {
MariaDBParser::MariaDBParser(Compilation &c) : MySQLParser(c) {}
Parser::DmlGrammar MariaDBParser::dmlGrammar() const {
  auto grammar = MySQLParser::dmlGrammar();
  grammar.returning = true;
  return grammar;
}
void MariaDBParser::lockingRead(SelectStatement &s) {
  if (!at("FOR") && !at("LOCK")) return;
  auto lock = rowLockPrefix(false, false);
  if (eat("NOWAIT")) lock.wait = RowLockWait::NoWait;
  else if (eat("SKIP")) {
    expect("LOCKED");
    lock.wait = RowLockWait::SkipLocked;
  } else if (eat("WAIT")) {
    eat("+");
    if (current().kind != TokenKind::Number) fail("MariaDB WAIT requires an unsigned numeric literal");
    lock.waitSeconds = take().value;
  }
  if (at("FOR") || at("LOCK") || at("WAIT") || at("NOWAIT") || at("SKIP"))
    fail("MariaDB accepts one locking clause with one wait option");
  lock.origin.end = previous().range.end;
  s.rowLocks.push_back(std::move(lock));
}
int MariaDBParser::precedence(std::string_view op) const {
  // MariaDB's recursive predicate/boolean_test productions additionally allow
  // predicate chains and comparisons after truth tests; expression() enforces
  // those dialect-specific operand categories.
  return MySQLParser::precedence(op);
}
} // namespace navidog::sql::compiler
