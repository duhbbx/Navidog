#include "parser.hpp"

namespace navidog::sql::compiler {
bool Parser::postgresTableControl(const DdlSyntax &ddl, BasicAlterAction<NamePart, QualifiedName> &action) {
  if (context_.dialect != Dialect::PostgreSQL || context_.options.extension != SqlExtension::None)
    return false;
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  if (eat("REPLICA")) {
    action.kind = AlterKind::PostgresReplicaIdentity;
    suggest({"IDENTITY"});
    expect("IDENTITY");
    suggest({"DEFAULT", "USING INDEX", "FULL", "NOTHING"});
    if (eat("DEFAULT")) action.replicaIdentity = PgReplicaIdentity::Default;
    else if (eat("FULL")) action.replicaIdentity = PgReplicaIdentity::Full;
    else if (eat("NOTHING")) action.replicaIdentity = PgReplicaIdentity::Nothing;
    else {
      expect("USING");
      suggest({"INDEX"});
      expect("INDEX");
      if (completionNameAhead()) {
        noteTableColumn(ddl.name);
        nameCompletionProbe_->kind = NameCompletionKind::PostgresTableIndexName;
      }
      action.replicaIdentity = PgReplicaIdentity::Index;
      action.name = namePart();
      if (at(".")) fail("a replica identity index name must be unqualified");
    }
    return true;
  }
  const bool enable = at("ENABLE");
  if (!enable && !at("DISABLE")) return false;
  take();
  suggest(enable ? std::initializer_list<const char *>{"TRIGGER", "RULE", "REPLICA", "ALWAYS", "ROW LEVEL SECURITY"}
                 : std::initializer_list<const char *>{"TRIGGER", "RULE", "ROW LEVEL SECURITY"});
  action.fireMode = enable ? PgTableFireMode::Origin : PgTableFireMode::Disabled;
  if (enable && eat("REPLICA")) action.fireMode = PgTableFireMode::Replica;
  else if (enable && eat("ALWAYS")) action.fireMode = PgTableFireMode::Always;
  const bool namedOnly = action.fireMode == PgTableFireMode::Replica || action.fireMode == PgTableFireMode::Always;
  if (namedOnly) suggest({"TRIGGER", "RULE"});
  if (eat("RULE")) {
    action.kind = AlterKind::PostgresRuleMode;
    action.name = namePart();
    return true;
  }
  expect("TRIGGER");
  action.kind = AlterKind::PostgresTriggerMode;
  if (!namedOnly) suggest({"ALL", "USER"});
  if (!namedOnly && eat("ALL")) action.triggerSelector = PgTriggerSelector::All;
  else if (!namedOnly && eat("USER")) action.triggerSelector = PgTriggerSelector::User;
  else {
    if (completionNameAhead()) {
      noteTableColumn(ddl.name);
      nameCompletionProbe_->kind = NameCompletionKind::PostgresTableTriggerName;
    }
    action.name = namePart();
  }
  return true;
}
} // namespace navidog::sql::compiler
