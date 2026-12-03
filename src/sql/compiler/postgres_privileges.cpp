#include "postgres_privileges.hpp"
#include "frontends/frontends.hpp"
#include <algorithm>
#include <charconv>
#include <map>
#include <set>

namespace navidog::sql::compiler {
namespace {
using Privilege = PgPrivilege;
using Object = PgPrivilegeObject;
using Option = PgPrivilegeOption;
using Role = PgRoleReferenceKind;
using Syntax = BasicPgPrivilegeChange<NamePart, QualifiedName>;
using Model = BasicPgPrivilegeChange<std::string, std::vector<std::string>>;

constexpr std::pair<Privilege, std::string_view> privilegeNames[] = {
    {Privilege::All, "ALL"}, {Privilege::Select, "SELECT"}, {Privilege::Insert, "INSERT"},
    {Privilege::Update, "UPDATE"}, {Privilege::Delete, "DELETE"}, {Privilege::Truncate, "TRUNCATE"},
    {Privilege::References, "REFERENCES"}, {Privilege::Trigger, "TRIGGER"}, {Privilege::Maintain, "MAINTAIN"},
    {Privilege::Usage, "USAGE"}, {Privilege::Create, "CREATE"}, {Privilege::Connect, "CONNECT"},
    {Privilege::Temporary, "TEMPORARY"}, {Privilege::Execute, "EXECUTE"}, {Privilege::Set, "SET"},
    {Privilege::AlterSystem, "ALTER SYSTEM"}};
constexpr std::pair<Object, std::string_view> objectNames[] = {
    {Object::Table, "TABLE"}, {Object::Sequence, "SEQUENCE"}, {Object::Database, "DATABASE"},
    {Object::Domain, "DOMAIN"}, {Object::ForeignDataWrapper, "FOREIGN DATA WRAPPER"},
    {Object::ForeignServer, "FOREIGN SERVER"}, {Object::Function, "FUNCTION"}, {Object::Procedure, "PROCEDURE"},
    {Object::Routine, "ROUTINE"}, {Object::Language, "LANGUAGE"}, {Object::LargeObject, "LARGE OBJECT"},
    {Object::Parameter, "PARAMETER"}, {Object::Schema, "SCHEMA"}, {Object::Tablespace, "TABLESPACE"},
    {Object::Type, "TYPE"}};
constexpr std::pair<Object, std::string_view> pluralNames[] = {
    {Object::Table, "TABLES"}, {Object::Sequence, "SEQUENCES"}, {Object::Function, "FUNCTIONS"},
    {Object::Procedure, "PROCEDURES"}, {Object::Routine, "ROUTINES"}};
constexpr std::pair<Option, std::string_view> optionNames[] = {
    {Option::Grant, "GRANT"}, {Option::Admin, "ADMIN"}, {Option::Inherit, "INHERIT"}, {Option::Set, "SET"}};
constexpr std::pair<Role, std::string_view> roleNames[] = {
    {Role::Public, "PUBLIC"}, {Role::CurrentRole, "CURRENT_ROLE"}, {Role::CurrentUser, "CURRENT_USER"},
    {Role::SessionUser, "SESSION_USER"}};
template <class Kind, std::size_t N>
std::string_view findName(const std::pair<Kind, std::string_view> (&entries)[N], Kind kind) {
  for (const auto &entry : entries)
    if (entry.first == kind) return entry.second;
  return {};
}
std::optional<ObjectKind> routineKind(Object object) {
  if (object == Object::Function) return ObjectKind::Function;
  if (object == Object::Procedure) return ObjectKind::Procedure;
  if (object == Object::Routine) return ObjectKind::Routine;
  return {};
}
bool qualifiedObject(Object object) {
  return object == Object::Table || object == Object::Sequence || object == Object::Domain ||
         object == Object::Type || object == Object::Parameter || routineKind(object).has_value();
}
bool columnPrivilege(Privilege privilege) {
  return privilege == Privilege::All || privilege == Privilege::Select || privilege == Privilege::Insert ||
         privilege == Privilege::Update || privilege == Privilege::References;
}
bool privilegeOnObject(Privilege privilege, Object object) {
  if (privilege == Privilege::All) return true;
  switch (object) {
  case Object::Table:
    return columnPrivilege(privilege) || privilege == Privilege::Delete || privilege == Privilege::Truncate ||
           privilege == Privilege::Trigger || privilege == Privilege::Maintain;
  case Object::Sequence:
    return privilege == Privilege::Usage || privilege == Privilege::Select || privilege == Privilege::Update;
  case Object::Database:
    return privilege == Privilege::Create || privilege == Privilege::Connect || privilege == Privilege::Temporary;
  case Object::Function: case Object::Procedure: case Object::Routine:
    return privilege == Privilege::Execute;
  case Object::LargeObject:
    return privilege == Privilege::Select || privilege == Privilege::Update;
  case Object::Parameter:
    return privilege == Privilege::Set || privilege == Privilege::AlterSystem;
  case Object::Schema:
    return privilege == Privilege::Create || privilege == Privilege::Usage;
  case Object::Tablespace:
    return privilege == Privilege::Create;
  case Object::Domain: case Object::Type: case Object::Language: case Object::ForeignDataWrapper: case Object::ForeignServer:
    return privilege == Privilege::Usage;
  }
  return false;
}
} // namespace

std::string_view postgresPrivilegeName(PgPrivilege kind) { return findName(privilegeNames, kind); }
std::string_view postgresPrivilegeObjectName(PgPrivilegeObject kind, bool allInSchema) {
  return allInSchema ? findName(pluralNames, kind) : findName(objectNames, kind);
}
std::string_view postgresPrivilegeOptionName(PgPrivilegeOption kind) { return findName(optionNames, kind); }
std::string_view postgresRoleReferenceName(PgRoleReferenceKind kind) { return findName(roleNames, kind); }

Statement Parser::privilegeStatement() {
  fail("this dialect has no local privilege statement grammar", DiagnosticCode::UnsupportedSyntax);
}
bool PostgreSQLParser::privilegeStatementAhead() const {
  return context_.options.extension == SqlExtension::None && (at("GRANT") || at("REVOKE"));
}

Statement PostgreSQLParser::privilegeStatement() {
  Statement statement;
  const bool revoke = eat("REVOKE");
  if (!revoke) expect("GRANT");
  statement.kind = revoke ? StatementKind::Revoke : StatementKind::Grant;
  auto change = std::make_shared<Syntax>();
  statement.postgresPrivilege = change;
  const auto diagnose = [&](DiagnosticCode code, SourceRange range, std::string message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({code, range, std::move(message)});
  };
  const auto choices = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto phrase = [&](std::string_view words) {
    std::size_t offset = 0;
    while (!words.empty()) {
      const auto space = words.find(' ');
      if (!at(words.substr(0, space), offset++)) return std::size_t{0};
      if (space == std::string_view::npos) break;
      words.remove_prefix(space + 1);
    }
    return offset;
  };
  const auto option = [&] {
    choices({"ADMIN", "INHERIT", "SET", "GRANT"});
    for (const auto &[kind, name] : optionNames) {
      if (!at(name)) continue;
      const auto token = take();
      if ((kind == Option::Set || kind == Option::Inherit) && !context_.options.postgresAtLeast(16))
        diagnose(DiagnosticCode::UnsupportedVersion, token.range, "PostgreSQL role membership options require version 16 or later");
      return kind;
    }
    fail("expected PostgreSQL privilege option");
  };
  if (revoke && (at("OPTION", 1) || at("GRANT"))) {
    change->revokeOption = option();
    expect("OPTION");
    expect("FOR");
  }
  const auto connector = revoke ? "FROM" : "TO";
  std::size_t lookahead = 0, depth = 0;
  bool objectPrivileges = false;
  while (cursor_ + lookahead < tokens_.size() && tokens_[cursor_ + lookahead].kind != TokenKind::End) {
    if ((lookahead & 255u) == 0) checkStop(context_);
    if (at(";", lookahead) || (!depth && at(connector, lookahead))) break;
    if (!depth && at("ON", lookahead)) { objectPrivileges = true; break; }
    if (at("(", lookahead)) ++depth;
    if (depth && at(")", lookahead)) --depth;
    ++lookahead;
  }
  const auto allowedEntries = std::min<std::size_t>(256, context_.options.limits.columnsPerQuery);
  const auto limit = [&](std::size_t count) {
    if (count >= allowedEntries) fail("PostgreSQL privilege list exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
  };
  if (objectPrivileges || completionNameAhead()) {
    std::size_t totalColumns = 0;
    do {
      limit(change->privileges.size());
      if (completionNameAhead()) {
        for (const auto &[kind, name] : privilegeNames)
          if (kind != Privilege::Maintain || context_.options.postgresAtLeast(17))
            nameCompletionProbe_->keywords.emplace_back(name);
      }
      Syntax::Privilege privilege;
      privilege.origin.begin = current().range.begin;
      if (eat("TEMP")) {
        privilege.kind = Privilege::Temporary;
      } else {
        bool found = false;
        for (const auto &[kind, name] : privilegeNames) {
          const auto count = phrase(name);
          if (!count) continue;
          for (std::size_t i = 0; i < count; ++i) take();
          privilege.kind = kind;
          found = true;
          break;
        }
        if (!found) fail("expected a PostgreSQL object privilege");
      }
      if (privilege.kind == Privilege::All) eat("PRIVILEGES");
      if (eat("(")) {
        do {
          limit(totalColumns++);
          const auto column = namePart();
          privilege.columns.push_back(column);
          privilege.columnOrigins.push_back(column.range);
        } while (eat(","));
        expect(")");
      }
      privilege.origin.end = previous().range.end;
      if (privilege.kind == Privilege::Maintain && !context_.options.postgresAtLeast(17))
        diagnose(DiagnosticCode::UnsupportedVersion, privilege.origin, "PostgreSQL MAINTAIN privilege requires version 17 or later");
      change->privileges.push_back(std::move(privilege));
    } while (eat(","));
    choices({"ON"});
    expect("ON");
    if (completionNameAhead()) {
      for (const auto &[kind, name] : objectNames)
        if (kind != Object::Parameter || context_.options.postgresAtLeast(15)) nameCompletionProbe_->keywords.emplace_back(name);
      nameCompletionProbe_->keywords.emplace_back("ALL TABLES IN SCHEMA");
    }
    Object object = Object::Table;
    const bool all = eat("ALL");
    const auto readKind = [&](const auto &names) {
      for (const auto &[kind, name] : names) {
        const auto count = phrase(name);
        if (!count) continue;
        for (std::size_t i = 0; i < count; ++i) take();
        object = kind;
        return true;
      }
      return false;
    };
    if (all) {
      if (!readKind(pluralNames)) fail("expected TABLES, SEQUENCES, FUNCTIONS, PROCEDURES or ROUTINES after ALL");
      expect("IN");
      expect("SCHEMA");
    } else {
      readKind(objectNames);
    }
    if (object == Object::Parameter && !context_.options.postgresAtLeast(15))
      diagnose(DiagnosticCode::UnsupportedVersion, previous().range, "PostgreSQL parameter privileges require version 15 or later");
    change->objectKind = object;
    change->allInSchema = all;
    const auto routine = routineKind(object);
    do {
      limit(change->objects.size());
      Syntax::Object target;
      target.origin.begin = current().range.begin;
      if (object == Object::LargeObject) {
        const auto &token = current();
        std::uint32_t oid = 0;
        const auto *end = token.value.data() + token.value.size();
        const auto parsed = std::from_chars(token.value.data(), end, oid);
        if (token.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end)
          fail("expected a PostgreSQL large object OID");
        take();
        target.oid = oid;
      } else if (all || !qualifiedObject(object)) {
        if (completionNameAhead() && (all || object == Object::Schema || object == Object::Database))
          nameCompletionProbe_->privilegeCatalogObject = all || object == Object::Schema
              ? CatalogObjectKind::Schema : CatalogObjectKind::Database;
        target.name.push_back(namePart());
      } else {
        const auto hint = object == Object::Table ? NameCompletionKind::Relation :
            object == Object::Function ? NameCompletionKind::FunctionObject :
            object == Object::Procedure ? NameCompletionKind::ProcedureObject :
            object == Object::Routine ? NameCompletionKind::RoutineObject : NameCompletionKind::None;
        if (completionNameAhead() && (object == Object::Sequence || object == Object::Type || object == Object::Domain))
          nameCompletionProbe_->privilegeCatalogObject = object == Object::Sequence ? CatalogObjectKind::Sequence : CatalogObjectKind::Type;
        target.name = referencedName(hint);
        if (routine) target.signature = routineIdentity(target.name, *routine);
      }
      target.origin.end = previous().range.end;
      change->objects.push_back(std::move(target));
    } while (eat(","));
    if (nameCompletionProbe_ && object == Object::Table && !all && change->objects.size() == 1) {
      for (const auto &privilege : change->privileges)
        for (const auto &range : privilege.columnOrigins)
          if (range.begin == nameCompletionProbe_->offset) {
            auto &site = *nameCompletionProbe_;
            site.kind = NameCompletionKind::TableColumn;
            for (const auto &part : change->objects.front().name)
              site.columnTable.push_back(canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted));
            site.columnAlias = site.columnTable.back();
          }
    }
  } else {
    do {
      limit(change->roles.size());
      change->roles.push_back(namePart());
    } while (eat(","));
  }
  choices({connector});
  expect(connector);
  const auto principal = [&](bool allowGroup) {
    Syntax::Principal role;
    role.origin.begin = current().range.begin;
    choices({"PUBLIC", "CURRENT_ROLE", "CURRENT_USER", "SESSION_USER"});
    const bool group = allowGroup && eat("GROUP");
    for (const auto &[kind, word] : roleNames)
      if (!group && eat(word)) {
        role.kind = kind;
        break;
      }
    if (role.kind == Role::Named) role.name = namePart();
    role.origin.end = previous().range.end;
    return role;
  };
  do {
    limit(change->grantees.size());
    change->grantees.push_back(principal(change->objectKind.has_value() || !revoke));
  } while (eat(","));
  choices(revoke ? std::initializer_list<const char *>{"GRANTED BY", "CASCADE", "RESTRICT"}
                 : std::initializer_list<const char *>{"WITH", "GRANTED BY"});
  if (!revoke && eat("WITH")) {
    if (objectPrivileges) {
      choices({"GRANT OPTION"});
      expect("GRANT");
      expect("OPTION");
      change->options.push_back({Option::Grant, true});
    } else {
      do {
        limit(change->options.size());
        const auto kind = option();
        if (kind == Option::Grant) fail("role membership uses ADMIN, INHERIT or SET");
        choices({"OPTION", "TRUE", "FALSE"});
        const bool spelledOption = eat("OPTION");
        bool enabled = true;
        if (!spelledOption && !eat("TRUE")) {
          expect("FALSE");
          enabled = false;
        }
        if (!spelledOption && !context_.options.postgresAtLeast(16))
          diagnose(DiagnosticCode::UnsupportedVersion, previous().range, "explicit membership booleans require PostgreSQL 16 or later");
        change->options.push_back({kind, enabled});
      } while (eat(","));
    }
  }
  if (eat("GRANTED")) {
    expect("BY");
    change->grantor = principal(false);
  }
  if (revoke) {
    if (eat("CASCADE")) change->behavior = DropBehavior::Cascade;
    else if (eat("RESTRICT")) change->behavior = DropBehavior::Restrict;
  }
  return statement;
}

std::shared_ptr<const Model> lowerPostgresPrivilege(const Compilation &compilation, const Syntax &input) {
  auto model = std::make_shared<Model>();
  const auto name = [&](const NamePart &part) {
    return canonicalIdentifier(compilation.dialect, compilation.ast.identifier(part.identifier), part.quoted);
  };
  const auto principal = [&](const Syntax::Principal &role) {
    Model::Principal result;
    result.kind = role.kind;
    if (role.name) result.name = name(*role.name);
    result.origin = role.origin;
    return result;
  };
  model->objectKind = input.objectKind;
  model->allInSchema = input.allInSchema;
  model->options = input.options;
  model->revokeOption = input.revokeOption;
  model->behavior = input.behavior;
  if (input.grantor) model->grantor = principal(*input.grantor);
  for (const auto &role : input.roles) model->roles.push_back(name(role));
  for (const auto &role : input.grantees) model->grantees.push_back(principal(role));
  for (const auto &item : input.privileges) {
    auto &privilege = model->privileges.emplace_back();
    privilege.kind = item.kind;
    privilege.origin = item.origin;
    privilege.columnOrigins = item.columnOrigins;
    for (const auto &column : item.columns) privilege.columns.push_back(name(column));
  }
  for (const auto &item : input.objects) {
    auto &object = model->objects.emplace_back();
    for (const auto &part : item.name) object.name.push_back(name(part));
    object.oid = item.oid;
    object.origin = item.origin;
    if (item.signature) {
      auto &signature = object.signature.emplace();
      for (const auto &arg : item.signature->arguments) {
        auto &argument = signature.arguments.emplace_back();
        argument.mode = arg.mode;
        if (arg.name) argument.name = name(*arg.name);
        argument.type = lowerTypeSpec(compilation, arg.type);
      }
    }
  }
  return model;
}

void validatePostgresPrivilege(Compilation &compilation, const ModelStatement &statement, const CatalogSnapshot *catalog) {
  const auto &change = *statement.postgresPrivilege;
  const auto issue = [&](SourceRange origin, std::string message) {
    compilation.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  const bool objectPrivileges = change.objectKind.has_value();
  if (change.revokeOption && ((*change.revokeOption == Option::Grant) != objectPrivileges))
    issue(statement.origin, "the revoke option does not match the privilege or role membership");
  std::set<Option> options;
  for (const auto &entry : change.options)
    if (!options.insert(entry.first).second)
      issue(statement.origin, "duplicate PostgreSQL role option");
  const auto isPublic = [](const auto &role) { return role.kind == Role::Public; };
  if (change.grantor && isPublic(*change.grantor)) issue(change.grantor->origin, "PUBLIC cannot grant privileges");
  for (const auto &role : change.grantees)
    if (isPublic(role) && (!objectPrivileges || options.count(Option::Grant)))
      issue(role.origin, "PUBLIC cannot hold role membership or a grant option");
  if (!objectPrivileges) return;
  const auto object = *change.objectKind;
  std::map<std::string, SourceRange> requiredColumns;
  for (const auto &item : change.privileges) {
    checkStop(compilation);
    const bool implicitSequence = item.kind == Privilege::Usage && object == Object::Table && !change.allInSchema;
    if (!implicitSequence && !privilegeOnObject(item.kind, object))
      issue(item.origin, "privilege " + std::string(postgresPrivilegeName(item.kind)) + " is unavailable on " +
            std::string(postgresPrivilegeObjectName(object)));
    if (!item.columns.empty() && (object != Object::Table || change.allInSchema || !columnPrivilege(item.kind)))
      issue(item.origin, "column privileges require supported operations on named tables");
    for (std::size_t i = 0; i < item.columns.size(); ++i)
      requiredColumns.try_emplace(item.columns[i], item.columnOrigins[i]);
  }
  if (object != Object::Table || change.allInSchema || !catalog || !catalog->current()) return;
  for (const auto &target : change.objects) {
    checkStop(compilation);
    const auto relation = catalog->findTable(statement.context, target.name);
    if (!relation) {
      if (!requiredColumns.empty() && catalog->tableLookupComplete(statement.context, target.name))
        compilation.report(DiagnosticCode::UnknownTable, target.origin, "unknown privilege target: " + target.name.back());
      continue;
    }
    if (relation->kind != ObjectKind::Sequence)
      for (const auto &item : change.privileges)
        if (item.kind == Privilege::Usage) issue(item.origin, "USAGE requires a sequence rather than a table privilege target");
    if (!relation->complete || requiredColumns.empty()) continue;
    std::set<std::string_view> columns;
    for (const auto &column : relation->columns) {
      checkStop(compilation);
      columns.insert(column.name);
    }
    for (const auto &[column, range] : requiredColumns)
      if (!columns.count(column))
        compilation.report(DiagnosticCode::UnknownColumn, range,
            "unknown column in privilege target " + target.name.back() + ": " + column);
  }
}
} // namespace navidog::sql::compiler
