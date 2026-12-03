#include "frontends.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"

namespace navidog::sql::compiler {
OceanBaseParser::OceanBaseParser(Compilation &c) : MySQLParser(c) {}
void OceanBaseParser::lockingRead(SelectStatement &s) {
  if (!at("FOR") && !at("LOCK")) return;
  auto lock = rowLockPrefix(false, false);
  if (!lock.legacyShare) {
    if (eat("NOWAIT") || eat("NO_WAIT")) lock.wait = RowLockWait::NoWait;
    else if (eat("SKIP")) {
      expect("LOCKED");
      lock.wait = RowLockWait::SkipLocked;
    } else if (eat("WAIT")) {
      if (current().kind != TokenKind::Number)
        fail("OceanBase WAIT requires an unsigned numeric literal");
      lock.waitSeconds = take().value;
    }
  }
  if (at("FOR") || at("LOCK") || at("WAIT") || at("NOWAIT") || at("NO_WAIT") || at("SKIP"))
    fail("unsupported wait option or additional locking clause in OceanBase MySQL mode");
  lock.origin.end = previous().range.end;
  s.rowLocks.push_back(std::move(lock));
}

Parser::DdlGrammar OceanBaseParser::ddlGrammar() const {
  auto grammar = MySQLParser::ddlGrammar();
  grammar.oceanbase = true;
  return grammar;
}

Statement OceanBaseParser::inspectionStatement() {
  const bool list = at("SHOW") && at("TABLEGROUPS", 1);
  const bool definition = at("SHOW") && at("CREATE", 1) && at("TABLEGROUP", 2);
  if ((!list && !definition) ||
      !hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::OceanBaseShowTableGroups))
    return MySQLParser::inspectionStatement();
  Statement statement;
  statement.kind = StatementKind::Inspect;
  auto &inspection = statement.inspection.emplace();
  expect("SHOW");
  if (list) {
    expect("TABLEGROUPS");
    inspection.kind = InspectionKind::TableGroups;
  } else {
    expect("CREATE");
    expect("TABLEGROUP");
    inspection.kind = InspectionKind::CreateDefinition;
    inspection.object = InspectionObject::TableGroup;
    noteReferencedName(NameCompletionKind::OceanBaseTableGroup);
    inspection.target = {namePart()};
  }
  return statement;
}
} // namespace navidog::sql::compiler
