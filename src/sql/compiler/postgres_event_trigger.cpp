#include "parser.hpp"

#include <algorithm>
#include <iterator>

namespace navidog::sql::compiler {
namespace {
using Event = PgEventTriggerEvent;
constexpr std::pair<Event, std::string_view> events[] = {
    {Event::DdlStart, "ddl_command_start"}, {Event::DdlEnd, "ddl_command_end"},
    {Event::SqlDrop, "sql_drop"}, {Event::TableRewrite, "table_rewrite"}, {Event::Login, "login"},
};

// Event-trigger capability data from PostgreSQL REL_19_STABLE, src/include/tcop/cmdtaglist.h.
constexpr std::string_view ddlTags[] = {
    "ALTER ACCESS METHOD", "ALTER AGGREGATE", "ALTER CAST", "ALTER COLLATION", "ALTER CONSTRAINT",
    "ALTER CONVERSION", "ALTER DEFAULT PRIVILEGES", "ALTER DOMAIN", "ALTER EXTENSION",
    "ALTER FOREIGN DATA WRAPPER", "ALTER FOREIGN TABLE", "ALTER FUNCTION", "ALTER INDEX",
    "ALTER LANGUAGE", "ALTER LARGE OBJECT", "ALTER MATERIALIZED VIEW", "ALTER OPERATOR",
    "ALTER OPERATOR CLASS", "ALTER OPERATOR FAMILY", "ALTER POLICY", "ALTER PROCEDURE",
    "ALTER PUBLICATION", "ALTER ROUTINE", "ALTER RULE", "ALTER SCHEMA", "ALTER SEQUENCE",
    "ALTER SERVER", "ALTER STATISTICS", "ALTER SUBSCRIPTION", "ALTER TABLE",
    "ALTER TEXT SEARCH CONFIGURATION", "ALTER TEXT SEARCH DICTIONARY", "ALTER TEXT SEARCH PARSER",
    "ALTER TEXT SEARCH TEMPLATE", "ALTER TRANSFORM", "ALTER TRIGGER", "ALTER TYPE",
    "ALTER USER MAPPING", "ALTER VIEW", "COMMENT", "CREATE ACCESS METHOD", "CREATE AGGREGATE",
    "CREATE CAST", "CREATE COLLATION", "CREATE CONSTRAINT", "CREATE CONVERSION", "CREATE DOMAIN",
    "CREATE EXTENSION", "CREATE FOREIGN DATA WRAPPER", "CREATE FOREIGN TABLE", "CREATE FUNCTION",
    "CREATE INDEX", "CREATE LANGUAGE", "CREATE MATERIALIZED VIEW", "CREATE OPERATOR",
    "CREATE OPERATOR CLASS", "CREATE OPERATOR FAMILY", "CREATE POLICY", "CREATE PROCEDURE",
    "CREATE PUBLICATION", "CREATE ROUTINE", "CREATE RULE", "CREATE SCHEMA", "CREATE SEQUENCE",
    "CREATE SERVER", "CREATE STATISTICS", "CREATE SUBSCRIPTION", "CREATE TABLE", "CREATE TABLE AS",
    "CREATE TEXT SEARCH CONFIGURATION", "CREATE TEXT SEARCH DICTIONARY",
    "CREATE TEXT SEARCH PARSER", "CREATE TEXT SEARCH TEMPLATE", "CREATE TRANSFORM",
    "CREATE TRIGGER", "CREATE TYPE", "CREATE USER MAPPING", "CREATE VIEW", "DROP ACCESS METHOD",
    "DROP AGGREGATE", "DROP CAST", "DROP COLLATION", "DROP CONSTRAINT", "DROP CONVERSION",
    "DROP DOMAIN", "DROP EXTENSION", "DROP FOREIGN DATA WRAPPER", "DROP FOREIGN TABLE",
    "DROP FUNCTION", "DROP INDEX", "DROP LANGUAGE", "DROP MATERIALIZED VIEW", "DROP OPERATOR",
    "DROP OPERATOR CLASS", "DROP OPERATOR FAMILY", "DROP OWNED", "DROP POLICY", "DROP PROCEDURE",
    "DROP PUBLICATION", "DROP ROUTINE", "DROP RULE", "DROP SCHEMA", "DROP SEQUENCE", "DROP SERVER",
    "DROP STATISTICS", "DROP SUBSCRIPTION", "DROP TABLE", "DROP TEXT SEARCH CONFIGURATION",
    "DROP TEXT SEARCH DICTIONARY", "DROP TEXT SEARCH PARSER", "DROP TEXT SEARCH TEMPLATE",
    "DROP TRANSFORM", "DROP TRIGGER", "DROP TYPE", "DROP USER MAPPING", "DROP VIEW", "GRANT",
    "IMPORT FOREIGN SCHEMA", "LOGIN", "REFRESH MATERIALIZED VIEW", "REINDEX", "REVOKE",
    "SECURITY LABEL", "SELECT INTO",
};
bool supportsTag(Event event, std::string_view tag, const LanguageOptions &options) {
  if (event == Event::Login) return false;
  if (event == Event::TableRewrite)
    return tag == "ALTER TABLE" || tag == "ALTER TYPE" || tag == "ALTER MATERIALIZED VIEW";
  const auto separator = tag.find(' ');
  const auto object = separator == std::string_view::npos ? tag : tag.substr(separator + 1);
  if (tag == "LOGIN" && !options.postgresAtLeast(17)) return false;
  if ((object == "PROCEDURE" || object == "ROUTINE") && !options.postgresAtLeast(11)) return false;
  if ((object == "PUBLICATION" || object == "SUBSCRIPTION" || object == "STATISTICS") &&
      !options.postgresAtLeast(10)) return false;
  return std::binary_search(std::begin(ddlTags), std::end(ddlTags), tag);
}
} // namespace

std::string_view postgresEventTriggerEventName(PgEventTriggerEvent event) {
  for (const auto &entry : events)
    if (event == entry.first) return entry.second;
  return {};
}

bool Parser::postgresEventTriggerAhead() const {
  if (context_.dialect != Dialect::PostgreSQL || context_.options.extension != SqlExtension::None)
    return false;
  if (at("COMMENT")) return at("ON", 1) && at("EVENT", 2) && at("TRIGGER", 3);
  return (at("CREATE") || at("ALTER") || at("DROP")) && at("EVENT", 1) && at("TRIGGER", 2);
}

Statement Parser::postgresEventTriggerStatement() {
  using Action = PgEventTriggerAction;
  Statement statement;
  statement.kind = StatementKind::PostgresEventTrigger;
  auto trigger = std::make_shared<PgEventTriggerSyntax>();
  statement.postgresEventTrigger = trigger;
  if (eat("CREATE")) trigger->action = Action::Create;
  else if (eat("DROP")) trigger->action = Action::Drop;
  else if (eat("COMMENT")) {
    trigger->action = Action::Comment;
    expect("ON");
  } else {
    expect("ALTER");
    trigger->action = Action::FireMode;
  }
  expect("EVENT");
  expect("TRIGGER");
  const auto choices = [&](std::initializer_list<const char *> candidates) {
    if (completionNameAhead()) {
      nameCompletionProbe_->postgresEventTrigger = true;
      nameCompletionProbe_->keywords.assign(candidates.begin(), candidates.end());
    }
  };
  if (trigger->action == Action::Drop) {
    choices({"IF EXISTS"});
    if (eat("IF")) {
      expect("EXISTS");
      trigger->guarded = true;
    }
  }
  if (trigger->action != Action::Create) noteReferencedName(NameCompletionKind::PostgresEventTrigger);
  trigger->name = namePart();
  if (trigger->action == Action::Create) {
    choices({"ON"});
    expect("ON");
    if (completionNameAhead()) {
      nameCompletionProbe_->postgresEventTrigger = true;
      for (const auto &entry : events)
        if (entry.first != Event::Login || context_.options.postgresAtLeast(17))
          nameCompletionProbe_->keywords.emplace_back(entry.second);
    }
    const auto eventName = namePart();
    const auto spelling = canonicalIdentifier(context_.dialect, context_.ast.identifier(eventName.identifier), eventName.quoted);
    const auto event = std::find_if(std::begin(events), std::end(events),
        [&](const auto &entry) { return entry.second == spelling; });
    if (event == std::end(events)) {
      context_.report(DiagnosticCode::InvalidQueryShape, eventName.range, "unknown PostgreSQL event trigger event");
      throw ParseFailure{};
    }
    trigger->event = event->first;
    if (trigger->event == Event::Login && !context_.options.postgresAtLeast(17)) {
      context_.report(DiagnosticCode::UnsupportedVersion, eventName.range, "LOGIN event triggers require PostgreSQL 17 or later");
      throw ParseFailure{};
    }
    if (trigger->event == Event::Login) choices({"EXECUTE FUNCTION", "EXECUTE PROCEDURE"});
    else choices({"WHEN TAG IN", "EXECUTE FUNCTION", "EXECUTE PROCEDURE"});
    if (eat("WHEN")) {
      if (trigger->event == Event::Login)
        fail("LOGIN event triggers do not allow a TAG filter", DiagnosticCode::InvalidQueryShape);
      choices({"TAG"});
      expect("TAG");
      choices({"IN"});
      expect("IN");
      expect("(");
      do {
        syntaxNode();
        if (trigger->tags.size() >= context_.options.limits.columnsPerQuery)
          fail("event trigger tag-list limit exceeded", DiagnosticCode::ResourceLimit);
        if (current().kind != TokenKind::String) fail("event trigger tags must be strings");
        auto tag = asciiUpper(current().value);
        if (!supportsTag(trigger->event, tag, context_.options))
          fail("command tag is unavailable for this event and PostgreSQL version", DiagnosticCode::InvalidQueryShape);
        trigger->tags.push_back(std::move(tag));
        take();
      } while (eat(","));
      expect(")");
      if (at("AND")) fail("TAG can appear only once in an event trigger filter", DiagnosticCode::InvalidQueryShape);
      choices({"EXECUTE FUNCTION", "EXECUTE PROCEDURE"});
    }
    expect("EXECUTE");
    if (context_.options.postgresAtLeast(11)) choices({"FUNCTION", "PROCEDURE"});
    else choices({"PROCEDURE"});
    if (at("FUNCTION") && !context_.options.postgresAtLeast(11))
      fail("EXECUTE FUNCTION requires PostgreSQL 11 or later", DiagnosticCode::UnsupportedVersion);
    trigger->executeProcedure = !eat("FUNCTION");
    if (trigger->executeProcedure) expect("PROCEDURE");
    trigger->functionOrigin.begin = current().range.begin;
    trigger->function = referencedName(NameCompletionKind::PostgresEventTriggerFunction);
    trigger->functionOrigin.end = previous().range.end;
    if (trigger->function.size() > 2) fail("event trigger function permits at most one schema qualifier");
    expect("(");
    expect(")");
  } else if (trigger->action == Action::Drop) {
    choices({"CASCADE", "RESTRICT"});
    if (eat("CASCADE")) trigger->dropBehavior = DropBehavior::Cascade;
    else if (eat("RESTRICT")) trigger->dropBehavior = DropBehavior::Restrict;
  } else if (trigger->action == Action::Comment) {
    choices({"IS"});
    expect("IS");
    if (!eat("NULL")) {
      if (current().kind != TokenKind::String) fail("expected an event trigger comment or NULL");
      trigger->comment = take().value;
    }
  } else {
    choices({"DISABLE", "ENABLE", "ENABLE REPLICA", "ENABLE ALWAYS", "OWNER TO", "RENAME TO"});
    if (eat("DISABLE")) trigger->fireMode = PgTableFireMode::Disabled;
    else if (eat("ENABLE")) {
      choices({"REPLICA", "ALWAYS"});
      if (eat("REPLICA")) trigger->fireMode = PgTableFireMode::Replica;
      else if (eat("ALWAYS")) trigger->fireMode = PgTableFireMode::Always;
    } else if (eat("RENAME")) {
      trigger->action = Action::Rename;
      expect("TO");
      trigger->rename = namePart();
    } else {
      expect("OWNER");
      expect("TO");
      trigger->action = Action::Owner;
      auto &owner = trigger->owner.emplace();
      owner.origin.begin = current().range.begin;
      if (eat("CURRENT_USER")) owner.kind = PgRoleReferenceKind::CurrentUser;
      else if (eat("CURRENT_ROLE")) owner.kind = PgRoleReferenceKind::CurrentRole;
      else if (eat("SESSION_USER")) owner.kind = PgRoleReferenceKind::SessionUser;
      else owner.name = namePart();
      owner.origin.end = previous().range.end;
    }
  }
  if (current().kind != TokenKind::End && !at(";"))
    fail("unexpected PostgreSQL event trigger clause");
  return statement;
}
} // namespace navidog::sql::compiler

