#include "postgres_extension.hpp"
#include "parser.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
namespace {
using Action = PgExtensionAction;
using Kind = PgExtensionMemberKind;
struct Member {
  constexpr Member(Kind kind, std::string_view words, unsigned maximumParts,
                   NameCompletionKind completion = NameCompletionKind::None)
      : kind(kind), words(words), maximumParts(maximumParts), completion(completion) {}
  Kind kind;
  std::string_view words;
  unsigned maximumParts;
  NameCompletionKind completion;
};
constexpr Member members[]{
    {Kind::MaterializedView, "MATERIALIZED VIEW", 3, NameCompletionKind::MaterializedView},
    {Kind::ForeignDataWrapper, "FOREIGN DATA WRAPPER", 1},
    {Kind::ForeignTable, "FOREIGN TABLE", 3, NameCompletionKind::Table},
    {Kind::TextSearchConfiguration, "TEXT SEARCH CONFIGURATION", 2},
    {Kind::TextSearchDictionary, "TEXT SEARCH DICTIONARY", 2},
    {Kind::TextSearchParser, "TEXT SEARCH PARSER", 2},
    {Kind::TextSearchTemplate, "TEXT SEARCH TEMPLATE", 2},
    {Kind::OperatorClass, "OPERATOR CLASS", 2},
    {Kind::OperatorFamily, "OPERATOR FAMILY", 2},
    {Kind::Language, "LANGUAGE", 1},
    {Kind::AccessMethod, "ACCESS METHOD", 1},
    {Kind::EventTrigger, "EVENT TRIGGER", 1},
    {Kind::Collation, "COLLATION", 2},
    {Kind::Conversion, "CONVERSION", 2},
    {Kind::Domain, "DOMAIN", 2},
    {Kind::Function, "FUNCTION", 3, NameCompletionKind::FunctionObject},
    {Kind::Procedure, "PROCEDURE", 3, NameCompletionKind::ProcedureObject},
    {Kind::Routine, "ROUTINE", 3},
    {Kind::Schema, "SCHEMA", 1, NameCompletionKind::Schema},
    {Kind::Sequence, "SEQUENCE", 3, NameCompletionKind::Sequence},
    {Kind::Server, "SERVER", 1},
    {Kind::Table, "TABLE", 3, NameCompletionKind::Table},
    {Kind::Type, "TYPE", 2},
    {Kind::View, "VIEW", 3, NameCompletionKind::View},
    {Kind::Cast, "CAST", 0},
    {Kind::Transform, "TRANSFORM", 0},
    {Kind::Language, "PROCEDURAL LANGUAGE", 1}};
std::optional<ObjectKind> routineObject(Kind kind) {
  if (kind == Kind::Function) return ObjectKind::Function;
  if (kind == Kind::Procedure) return ObjectKind::Procedure;
  if (kind == Kind::Routine) return ObjectKind::Routine;
  return {};
}
std::optional<ObjectKind> relationObject(Kind kind) {
  if (kind == Kind::View) return ObjectKind::View;
  if (kind == Kind::MaterializedView) return ObjectKind::MaterializedView;
  if (kind == Kind::Table) return ObjectKind::Table;
  return {};
}
} // namespace

std::string_view postgresExtensionMemberName(Kind kind) {
  const auto found = std::find_if(std::begin(members), std::end(members),
      [kind](const auto &member) { return member.kind == kind; });
  return found == std::end(members) ? std::string_view{} : found->words;
}

std::string_view postgresExtensionActionName(Action action) {
  switch (action) {
  case Action::Create: return "CREATE";
  case Action::Drop: return "DROP";
  case Action::Update: return "UPDATE";
  case Action::SetSchema: return "SET SCHEMA";
  case Action::AddMember: return "ADD MEMBER";
  case Action::DropMember: return "DROP MEMBER";
  }
  return {};
}

bool postgresExtensionMembershipOnly(Action action) {
  return action == Action::AddMember || action == Action::DropMember;
}

Statement Parser::postgresExtensionStatement() {
  Statement statement;
  statement.kind = StatementKind::PostgresExtension;
  auto edit = std::make_shared<PgExtensionSyntax>();
  edit->origin.begin = current().range.begin;
  const bool create = eat("CREATE");
  const bool drop = !create && eat("DROP");
  if (!create && !drop) expect("ALTER");
  expect("EXTENSION");
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto version = [&] {
    if (current().kind == TokenKind::String) return take().value;
    const auto spelling = namePart();
    return canonicalIdentifier(context_.dialect, context_.ast.identifier(spelling.identifier), spelling.quoted);
  };
  const auto name = [&] {
    syntaxNode();
    edit->names.push_back(namePart());
    if (at(".")) fail("a PostgreSQL extension name cannot be schema-qualified");
  };
  if (create || drop) suggest({create ? "IF NOT EXISTS" : "IF EXISTS"});
  if ((create || drop) && eat("IF")) {
    if (create) expect("NOT");
    expect("EXISTS");
    edit->hasExistenceGuard = true;
  }
  name();
  if (create) {
    edit->action = Action::Create;
    suggest({"WITH", "SCHEMA", "VERSION", "CASCADE"});
    eat("WITH");
    while (at("SCHEMA") || at("VERSION") || at("CASCADE")) {
      if (eat("SCHEMA")) {
        if (edit->schema) fail("duplicate PostgreSQL extension SCHEMA");
        auto schema = referencedName(NameCompletionKind::Schema);
        if (schema.size() != 1) fail("a PostgreSQL extension schema must be unqualified");
        edit->schema = schema.front();
      } else if (eat("VERSION")) {
        if (edit->version) fail("duplicate PostgreSQL extension VERSION");
        edit->version = version();
      } else {
        expect("CASCADE");
        if (edit->cascade) fail("duplicate PostgreSQL extension CASCADE");
        edit->cascade = true;
      }
    }
  } else if (drop) {
    edit->action = Action::Drop;
    while (eat(",")) name();
    suggest({"CASCADE", "RESTRICT"});
    if (eat("CASCADE")) edit->dropBehavior = DropBehavior::Cascade;
    else if (eat("RESTRICT")) edit->dropBehavior = DropBehavior::Restrict;
  } else {
    suggest({"UPDATE", "SET SCHEMA", "ADD", "DROP"});
    if (eat("UPDATE")) {
      edit->action = Action::Update;
      suggest({"TO"});
      if (eat("TO")) edit->version = version();
    } else if (eat("SET")) {
      edit->action = Action::SetSchema;
      suggest({"SCHEMA"});
      expect("SCHEMA");
      auto schema = referencedName(NameCompletionKind::Schema);
      if (schema.size() != 1) fail("a PostgreSQL extension schema must be unqualified");
      edit->schema = schema.front();
    } else {
      edit->action = eat("ADD") ? Action::AddMember : Action::DropMember;
      if (edit->action == Action::DropMember) expect("DROP");
      if (completionNameAhead()) {
        auto &choices = nameCompletionProbe_->keywords;
        choices.clear();
        for (const auto &member : members) choices.emplace_back(member.words);
      }
      const auto found = std::find_if(std::begin(members), std::end(members), [&](const auto &member) {
        return keywordPhraseLength(member.words) != 0;
      });
      if (found == std::end(members))
        fail("unsupported PostgreSQL extension member kind", DiagnosticCode::UnsupportedSyntax);
      auto &member = edit->member.emplace();
      member.kind = found->kind;
      member.origin.begin = current().range.begin;
      const auto words = keywordPhraseLength(found->words);
      for (std::size_t i = 0; i < words; ++i) take();
      if (member.kind == Kind::Cast) {
        expect("(");
        member.sourceType = typeSpec();
        expect("AS");
        member.targetType = typeSpec();
        expect(")");
      } else if (member.kind == Kind::Transform) {
        expect("FOR");
        member.sourceType = typeSpec();
        expect("LANGUAGE");
        member.language = namePart();
      } else {
        member.name = referencedName(found->completion);
        if (member.name.size() > found->maximumParts) fail("PostgreSQL extension member name has too many qualifiers");
        if (const auto object = routineObject(member.kind))
          member.signature = routineIdentity(member.name, *object);
        if (member.kind == Kind::OperatorClass || member.kind == Kind::OperatorFamily) {
          expect("USING");
          member.accessMethod = namePart();
        }
      }
      member.origin.end = previous().range.end;
    }
  }
  edit->origin.end = previous().range.end;
  statement.postgresExtension = std::move(edit);
  return statement;
}

void validatePostgresExtension(Compilation &c, const ModelStatement &statement, const CatalogSnapshot *catalog) {
  const auto &edit = *statement.postgresExtension;
  if (edit.version && edit.version->empty())
    c.report(DiagnosticCode::InvalidQueryShape, edit.origin, "PostgreSQL extension version cannot be empty");
  if (!edit.member) return;
  const auto &member = *edit.member;
  if (!c.options.postgresAtLeast(11) &&
      (member.kind == Kind::Procedure || member.kind == Kind::Routine))
    c.report(DiagnosticCode::UnsupportedVersion, member.origin, "extension procedure and routine members require PostgreSQL 11 or later");
  if (const auto required = relationObject(member.kind); required && catalog && catalog->current()) {
    const auto relation = catalog->findTable(statement.context, member.name);
    if (relation && relation->kind != *required)
      c.report(DiagnosticCode::InvalidQueryShape, member.origin, "extension membership targets a different PostgreSQL relation kind");
    else if (!relation && catalog->tableLookupComplete(statement.context, member.name))
      c.report(DiagnosticCode::UnknownTable, member.origin, "PostgreSQL extension member relation does not exist");
  }
}
} // namespace quesail::sql::compiler
