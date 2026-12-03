#include "parser.hpp"

#include <set>

namespace navidog::sql::compiler {
bool Parser::postgresForeignDataAhead() const {
  if (context_.dialect != Dialect::PostgreSQL || context_.options.extension != SqlExtension::None)
    return false;
  if (at("IMPORT")) return at("FOREIGN", 1) && at("SCHEMA", 2);
  return (at("CREATE") || at("ALTER") || at("DROP")) &&
      (at("SERVER", 1) || (at("USER", 1) && at("MAPPING", 2)) ||
       (at("FOREIGN", 1) && at("DATA", 2) && at("WRAPPER", 3)));
}

std::vector<PgForeignOption> Parser::postgresForeignOptions(bool edit) {
  using Action = PgForeignOptionAction;
  std::vector<PgForeignOption> options;
  if (!eat("OPTIONS")) return options;
  expect("(");
  std::set<std::string> names;
  do {
    syntaxNode();
    if (options.size() >= 1024) fail("foreign-data options exceed the limit", DiagnosticCode::ResourceLimit);
    PgForeignOption option;
    option.origin.begin = current().range.begin;
    if (edit) {
      if (eat("ADD")) option.action = Action::Add;
      else if (eat("SET")) option.action = Action::Set;
      else if (eat("DROP")) option.action = Action::Drop;
    }
    // PostgreSQL generic options use ColLabel, which includes keywords.
    const auto name = namePart(true);
    option.name = canonicalIdentifier(context_.dialect, context_.ast.identifier(name.identifier), name.quoted);
    if (!names.insert(option.name).second)
      fail("duplicate option name in a foreign-data command", DiagnosticCode::InvalidQueryShape);
    if (option.action != Action::Drop) {
      if (current().kind != TokenKind::String)
        fail("foreign-data options require string literals");
      option.value = take().value;
    }
    option.origin.end = previous().range.end;
    options.push_back(std::move(option));
  } while (eat(","));
  expect(")");
  return options;
}

Statement Parser::postgresForeignDataStatement() {
  using Action = PgForeignDataAction;
  using Object = PgForeignDataObject;
  using Principal = PgRoleReferenceKind;
  using Filter = PgForeignTableFilter;
  Statement statement;
  statement.kind = StatementKind::PostgresForeignData;
  auto command = std::make_shared<PgForeignDataSyntax>();
  statement.postgresForeignData = command;
  const auto choices = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) {
      nameCompletionProbe_->postgresForeignData = true;
      nameCompletionProbe_->keywords.assign(words.begin(), words.end());
    }
  };
  const auto literal = [&]() {
    if (current().kind != TokenKind::String) fail("expected a foreign-data string value");
    return take().value;
  };
  const auto name = [&](NameCompletionKind kind = NameCompletionKind::None) {
    if (completionNameAhead()) nameCompletionProbe_->postgresForeignData = true;
    noteReferencedName(kind);
    return namePart();
  };
  const auto principal = [&](bool mapping) {
    BasicPgRoleReference<NamePart> role;
    role.origin.begin = current().range.begin;
    if (eat("CURRENT_USER")) role.kind = Principal::CurrentUser;
    else if (eat("CURRENT_ROLE")) role.kind = Principal::CurrentRole;
    else if (!mapping && eat("SESSION_USER")) role.kind = Principal::SessionUser;
    else if (mapping && eat("USER")) role.kind = Principal::CurrentUser;
    else if (mapping && eat("PUBLIC")) role.kind = Principal::Public;
    else role.name = name();
    role.origin.end = previous().range.end;
    return role;
  };
  if (eat("IMPORT")) {
    command->action = Action::Import;
    command->object = Object::Schema;
    expect("FOREIGN");
    expect("SCHEMA");
    command->name = name();
    choices({"LIMIT TO", "EXCEPT", "FROM SERVER"});
    if (eat("LIMIT")) {
      expect("TO");
      command->filter = Filter::Limit;
    } else if (eat("EXCEPT")) {
      command->filter = Filter::Exclude;
    }
    if (command->filter != Filter::All) {
      expect("(");
      do {
        syntaxNode();
        if (command->tables.size() >= context_.options.limits.columnsPerQuery)
          fail("foreign schema table-list limit exceeded", DiagnosticCode::ResourceLimit);
        command->tables.push_back(name());
      } while (eat(","));
      expect(")");
    }
    expect("FROM");
    choices({"SERVER"});
    expect("SERVER");
    command->server = name(NameCompletionKind::PostgresForeignServer);
    choices({"INTO"});
    expect("INTO");
    command->namespaceTarget = name(NameCompletionKind::Schema);
    choices({"OPTIONS"});
    command->options = postgresForeignOptions(false);
  } else {
    if (eat("CREATE")) command->action = Action::Create;
    else if (eat("ALTER")) command->action = Action::Alter;
    else {
      expect("DROP");
      command->action = Action::Drop;
    }
    const bool creating = command->action == Action::Create;
    const bool dropping = command->action == Action::Drop;
    if (eat("SERVER")) {
      command->object = Object::Server;
    } else if (eat("USER")) {
      command->object = Object::UserMapping;
      expect("MAPPING");
    } else {
      expect("FOREIGN");
      expect("DATA");
      expect("WRAPPER");
    }
    const bool mapping = command->object == Object::UserMapping;
    const bool server = command->object == Object::Server;
    if (dropping) choices({"IF EXISTS"});
    else if (creating && (server || mapping)) choices({"IF NOT EXISTS"});
    if ((dropping || (creating && (server || mapping))) && eat("IF")) {
      if (creating) expect("NOT");
      expect("EXISTS");
      command->guarded = true;
    }
    if (mapping) {
      expect("FOR");
      choices({"CURRENT_USER", "CURRENT_ROLE", "USER", "PUBLIC"});
      command->principal = principal(true);
      choices({"SERVER"});
      expect("SERVER");
      command->server = name(NameCompletionKind::PostgresForeignServer);
    } else {
      command->name = name(creating ? NameCompletionKind::None :
          server ? NameCompletionKind::PostgresForeignServer : NameCompletionKind::PostgresForeignWrapper);
    }
    if (dropping) {
      if (!mapping) {
        choices({"CASCADE", "RESTRICT"});
        if (eat("CASCADE")) command->dropBehavior = DropBehavior::Cascade;
        else if (eat("RESTRICT")) command->dropBehavior = DropBehavior::Restrict;
      }
    } else if (!creating && !mapping && eat("OWNER")) {
      expect("TO");
      choices({"CURRENT_USER", "CURRENT_ROLE", "SESSION_USER"});
      command->owner = principal(false);
    } else if (!creating && !mapping && eat("RENAME")) {
      expect("TO");
      command->rename = name();
    } else {
      if (server) {
        if (creating) choices({"TYPE", "VERSION", "FOREIGN DATA WRAPPER"});
        else choices({"VERSION", "OPTIONS", "OWNER TO", "RENAME TO"});
        if (creating && eat("TYPE")) command->serverType = literal();
        if (eat("VERSION")) {
          command->setVersion = true;
          if (creating || !eat("NULL")) command->serverVersion = literal();
        }
        if (creating) {
          expect("FOREIGN");
          expect("DATA");
          expect("WRAPPER");
          command->wrapper = name(NameCompletionKind::PostgresForeignWrapper);
        }
      } else if (!mapping) {
        if (creating) choices({"HANDLER", "NO HANDLER", "VALIDATOR", "NO VALIDATOR", "OPTIONS"});
        else choices({"HANDLER", "NO HANDLER", "VALIDATOR", "NO VALIDATOR", "OPTIONS", "OWNER TO", "RENAME TO"});
        if (context_.options.postgresAtLeast(19) && completionNameAhead()) {
          nameCompletionProbe_->keywords.emplace_back("CONNECTION");
          nameCompletionProbe_->keywords.emplace_back("NO CONNECTION");
        }
        while (at("HANDLER") || at("VALIDATOR") || at("CONNECTION") || at("NO")) {
          const bool disable = eat("NO");
          std::optional<QualifiedName> *slot = nullptr;
          if (eat("HANDLER")) slot = &command->handler;
          else if (eat("VALIDATOR")) slot = &command->validator;
          else {
            if (at("CONNECTION") && !context_.options.postgresAtLeast(19))
              fail("foreign-data CONNECTION functions require PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
            expect("CONNECTION");
            slot = &command->connection;
          }
          if (*slot) fail("duplicate foreign-data callback", DiagnosticCode::InvalidQueryShape);
          if (!disable && completionNameAhead()) nameCompletionProbe_->postgresForeignData = true;
          *slot = disable ? QualifiedName{} : referencedName(NameCompletionKind::FunctionObject);
          if ((*slot)->size() > 2) fail("foreign-data callbacks allow at most one schema qualifier");
        }
      }
      if (completionNameAhead() && nameCompletionProbe_->keywords.empty()) choices({"OPTIONS"});
      command->options = postgresForeignOptions(!creating);
      if (!creating && command->options.empty() && !command->setVersion &&
          !command->handler && !command->validator && !command->connection)
        fail("ALTER foreign-data commands require a change");
    }
  }
  if (current().kind != TokenKind::End && !at(";"))
    fail("unexpected clause in PostgreSQL foreign-data command");
  return statement;
}

void Parser::postgresCreateForeignTable(DdlSyntax &ddl) {
  if (ddl.temporary || ddl.unlogged || ddl.orReplace || ddl.unique)
    fail("CREATE FOREIGN TABLE does not accept this prefix");
  if (ddl.name.size() > 2) fail("a foreign table allows at most one schema qualifier");
  auto table = std::make_shared<BasicPgForeignTable<NamePart, QualifiedName>>();
  ddl.postgresForeignTable = table;
  if (at("PARTITION") && at("OF", 1)) {
    postgresPartitionLink(ddl, true);
    if (ddl.postgresPartition) fail("a foreign table cannot be partitioned");
  } else {
    expect("(");
    if (!at(")")) do {
      if (constraintStart()) ddl.constraints.push_back(constraintSpec());
      else ddl.definitions.push_back(columnSpec(false, true));
    } while (eat(","));
    expect(")");
    if (eat("INHERITS")) {
      expect("(");
      do {
        syntaxNode();
        if (table->parents.size() >= context_.options.limits.columnsPerQuery)
          fail("foreign table inheritance limit exceeded", DiagnosticCode::ResourceLimit);
        table->parents.push_back(referencedName(NameCompletionKind::Table));
        if (table->parents.back().size() > 2) fail("a foreign parent table allows at most one schema qualifier");
      } while (eat(","));
      expect(")");
    }
  }
  const auto supported = [&](const auto &constraint) {
    if (constraint.kind == ConstraintKind::Check) return;
    context_.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                    "this constraint cannot be declared on a PostgreSQL foreign table");
    throw ParseFailure{};
  };
  for (const auto &constraint : ddl.constraints) supported(constraint);
  for (const auto &col : ddl.definitions) {
    if (col.identity != IdentityKind::None || col.autoRandom)
      fail("foreign tables cannot declare an identity column", DiagnosticCode::InvalidQueryShape);
    for (const auto &constraint : col.constraints) supported(constraint);
  }
  if (completionNameAhead()) {
    nameCompletionProbe_->postgresForeignData = true;
    nameCompletionProbe_->keywords = {"SERVER"};
  }
  expect("SERVER");
  noteReferencedName(NameCompletionKind::PostgresForeignServer);
  table->server = namePart();
  if (completionNameAhead()) {
    nameCompletionProbe_->postgresForeignData = true;
    nameCompletionProbe_->keywords = {"OPTIONS"};
  }
  table->options = postgresForeignOptions(false);
}
} // namespace navidog::sql::compiler
