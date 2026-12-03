#include "oracle_privileges.hpp"
#include "frontends/frontends.hpp"
#include <algorithm>
#include <set>

namespace navidog::sql::compiler {
namespace {
using Syntax = BasicOraclePrivilegeChange<NamePart, QualifiedName>;
using Model = BasicOraclePrivilegeChange<std::string, std::vector<std::string>>;
using Target = OraclePrivilegeTarget;
using Delegation = OraclePrivilegeDelegation;
constexpr std::string_view objectPrivileges[] = {
    "ALL", "ALTER", "ASSERTION REFERENCES", "DEBUG", "DELETE", "DEQUEUE", "ENQUEUE", "EXECUTE", "FLASHBACK",
    "INDEX", "INHERIT PRIVILEGES", "INSERT", "MERGE VIEW", "NOTIFICATION DIRECTIVE", "ON COMMIT REFRESH",
    "QUERY REWRITE", "READ", "REFERENCES", "SELECT", "UNDER", "UPDATE", "USE", "WRITE"};
constexpr std::string_view systemPrivileges[] = {
    "ADVISOR", "ALL PRIVILEGES", "ALTER ANY INDEX", "ALTER ANY MATERIALIZED VIEW", "ALTER ANY PROCEDURE",
    "ALTER ANY ROLE", "ALTER ANY SEQUENCE", "ALTER ANY TABLE", "ALTER ANY TRIGGER", "ALTER ANY TYPE", "ALTER DATABASE",
    "ALTER PROFILE", "ALTER SESSION", "ALTER SYSTEM", "ALTER TABLESPACE", "ALTER USER", "ANALYZE ANY",
    "AUDIT ANY", "AUDIT SYSTEM", "BACKUP ANY TABLE", "BECOME USER", "CHANGE NOTIFICATION", "COMMENT ANY TABLE",
    "CREATE ANY DIRECTORY", "CREATE ANY INDEX", "CREATE ANY JOB", "CREATE ANY MATERIALIZED VIEW", "CREATE ANY PROCEDURE",
    "CREATE ANY SEQUENCE", "CREATE ANY SYNONYM", "CREATE ANY TABLE", "CREATE ANY TRIGGER", "CREATE ANY TYPE",
    "CREATE ANY VIEW", "CREATE DATABASE LINK", "CREATE EXTERNAL JOB", "CREATE JOB", "CREATE MATERIALIZED VIEW",
    "CREATE PROCEDURE", "CREATE PROFILE", "CREATE PUBLIC DATABASE LINK", "CREATE PUBLIC SYNONYM", "CREATE ROLE",
    "CREATE SEQUENCE", "CREATE SESSION", "CREATE SYNONYM", "CREATE TABLE", "CREATE TABLESPACE", "CREATE TRIGGER",
    "CREATE TYPE", "CREATE USER", "CREATE VIEW", "DEBUG ANY PROCEDURE", "DEBUG CONNECT SESSION", "DELETE ANY TABLE",
    "DROP ANY DIRECTORY", "DROP ANY INDEX", "DROP ANY MATERIALIZED VIEW", "DROP ANY PROCEDURE", "DROP ANY ROLE",
    "DROP ANY SEQUENCE", "DROP ANY SYNONYM", "DROP ANY TABLE", "DROP ANY TRIGGER", "DROP ANY TYPE", "DROP ANY VIEW",
    "DROP PROFILE", "DROP PUBLIC DATABASE LINK", "DROP PUBLIC SYNONYM", "DROP TABLESPACE", "DROP USER",
    "EXECUTE ANY PROCEDURE", "EXECUTE ANY TYPE", "EXEMPT ACCESS POLICY", "FLASHBACK ANY TABLE", "FLASHBACK DATABASE",
    "FORCE ANY TRANSACTION", "FORCE TRANSACTION", "GLOBAL QUERY REWRITE", "GRANT ANY OBJECT PRIVILEGE",
    "GRANT ANY PRIVILEGE", "GRANT ANY ROLE", "GRANT ANY SCHEMA PRIVILEGE", "INHERIT ANY PRIVILEGES",
    "INSERT ANY TABLE", "LOCK ANY TABLE", "MANAGE TABLESPACE", "MERGE ANY VIEW", "ON COMMIT REFRESH", "QUERY REWRITE", "READ ANY TABLE",
    "RESTRICTED SESSION", "RESUMABLE", "SELECT ANY DICTIONARY", "SELECT ANY SEQUENCE", "SELECT ANY TABLE",
    "SELECT ANY TRANSACTION", "SET CONTAINER", "SYSASM", "SYSBACKUP", "SYSDBA", "SYSDG", "SYSKM", "SYSOPER",
    "UNDER ANY TYPE", "UNDER ANY VIEW", "UNLIMITED TABLESPACE", "UPDATE ANY TABLE"};
constexpr std::pair<Target, std::string_view> targetNames[] = {
    {Target::Schema, "SCHEMA"}, {Target::User, "USER"}, {Target::Directory, "DIRECTORY"},
    {Target::Edition, "EDITION"}, {Target::MiningModel, "MINING MODEL"}, {Target::JavaSource, "JAVA SOURCE"},
    {Target::JavaResource, "JAVA RESOURCE"}, {Target::TranslationProfile, "SQL TRANSLATION PROFILE"}};
bool objectGrant(const std::optional<Target> &kind) { return kind && *kind != Target::Schema; }
} // namespace

std::string_view oraclePrivilegeTargetName(OraclePrivilegeTarget kind) {
  for (const auto &[type, spelling] : targetNames)
    if (kind == type) return spelling;
  return {};
}
std::string_view oraclePrivilegeDelegationName(OraclePrivilegeDelegation delegation) {
  switch (delegation) {
  case Delegation::None: return {};
  case Delegation::Grant: return "GRANT";
  case Delegation::Admin: return "ADMIN";
  case Delegation::Delegate: return "DELEGATE";
  }
  return {};
}
bool oraclePrivilegeKeyword(std::string_view word, std::optional<OraclePrivilegeTarget> kind) {
  if (objectGrant(kind)) return std::find(std::begin(objectPrivileges), std::end(objectPrivileges), word) != std::end(objectPrivileges);
  return std::find(std::begin(systemPrivileges), std::end(systemPrivileges), word) != std::end(systemPrivileges);
}

bool OracleParser::privilegeStatementAhead() const {
  return context_.options.extension == SqlExtension::None && (at("GRANT") || at("REVOKE"));
}

Statement OracleParser::privilegeStatement() {
  Statement statement;
  const bool revoke = eat("REVOKE");
  if (!revoke) expect("GRANT");
  statement.kind = revoke ? StatementKind::Revoke : StatementKind::Grant;
  auto grant = std::make_shared<Syntax>();
  statement.oraclePrivilege = grant;
  const auto connector = revoke ? "FROM" : "TO";
  const auto limit = [&](std::size_t count) {
    if (count >= std::min<std::size_t>(256, context_.options.limits.columnsPerQuery))
      fail("Oracle privilege list exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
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
  const auto read = [&](std::size_t count) {
    for (std::size_t i = 0; i < count; ++i) take();
  };
  std::size_t ahead = 0, depth = 0;
  std::optional<Target> namespaceKind;
  while (cursor_ + ahead < tokens_.size() && tokens_[cursor_ + ahead].kind != TokenKind::End) {
    if ((ahead & 255u) == 0) checkStop(context_);
    if (at(";", ahead) || (!depth && at(connector, ahead))) break;
    if (!depth && at("ON", ahead)) {
      if (!at("COMMIT", ahead + 1)) {
        namespaceKind = at("SCHEMA", ahead + 1) && !at(".", ahead + 2) ? Target::Schema : Target::Named;
        break;
      }
    }
    if (at("(", ahead)) ++depth;
    if (depth && at(")", ahead)) --depth;
    ++ahead;
  }
  std::size_t totalColumns = 0;
  do {
    limit(grant->items.size());
    Syntax::Item item;
    item.origin.begin = current().range.begin;
    std::string_view keyword;
    std::size_t keyTokens = 0;
    const auto recognize = [&](const auto &spellings) {
      for (const auto spelling : spellings) {
        const auto count = phrase(spelling);
        if (count <= keyTokens) continue;
        keyword = spelling;
        keyTokens = count;
      }
    };
    if (objectGrant(namespaceKind)) recognize(objectPrivileges);
    else recognize(systemPrivileges);
    if (completionNameAhead()) {
      const auto suggest = [&](const auto &spellings) {
        for (const auto spelling : spellings) nameCompletionProbe_->keywords.emplace_back(spelling);
      };
      if (!namespaceKind || objectGrant(namespaceKind)) suggest(objectPrivileges);
      if (!objectGrant(namespaceKind)) suggest(systemPrivileges);
    }
    if (keyTokens) {
      read(keyTokens);
      item.keyword = keyword;
      if (keyword == "ALL") eat("PRIVILEGES");
    } else if (!namespaceKind) {
      item.role = namePart();
    } else {
      fail("unknown Oracle privilege for this target");
    }
    if (eat("(")) {
      do {
        limit(totalColumns++);
        const auto column = namePart();
        item.columns.push_back(column);
        item.columnOrigins.push_back(column.range);
      } while (eat(","));
      expect(")");
    }
    item.origin.end = previous().range.end;
    grant->items.push_back(std::move(item));
  } while (eat(","));
  if (eat("ON")) {
    auto target = Target::Named;
    choices({"SCHEMA", "DIRECTORY", "USER", "EDITION", "MINING MODEL", "JAVA SOURCE", "JAVA RESOURCE", "SQL TRANSLATION PROFILE"});
    for (const auto &[kind, spelling] : targetNames) {
      const auto count = phrase(spelling);
      if (!count || at(".", count)) continue;
      read(count);
      target = kind;
      break;
    }
    if (target == Target::Schema && !context_.options.oracleAtLeast(23))
      fail("Oracle schema-level privileges require Oracle 23 or later", DiagnosticCode::UnsupportedVersion);
    grant->targetKind = target;
    grant->targetOrigin.begin = current().range.begin;
    if (target == Target::Directory || target == Target::User || target == Target::Edition || target == Target::Schema) {
      if (target == Target::Schema && completionNameAhead()) nameCompletionProbe_->privilegeCatalogObject = CatalogObjectKind::Schema;
      grant->target.push_back(namePart());
    } else {
      grant->target = qualifiedName();
      if (grant->target.size() > 2) fail("Oracle privilege targets permit at most a schema qualifier");
    }
    grant->targetOrigin.end = previous().range.end;
  }
  choices({connector});
  expect(connector);
  do {
    limit(grant->grantees.size());
    Syntax::Grantee grantee;
    grantee.origin.begin = current().range.begin;
    choices({"PUBLIC"});
    if (!eat("PUBLIC")) grantee.name = namePart();
    grantee.origin.end = previous().range.end;
    grant->grantees.push_back(std::move(grantee));
  } while (eat(","));
  if (!revoke && eat("WITH")) {
    if (eat("HIERARCHY")) {
      expect("OPTION");
      grant->hierarchy = true;
      if (eat("WITH")) {
        expect("GRANT");
        expect("OPTION");
        grant->delegation = Delegation::Grant;
      }
    } else {
      choices({"GRANT", "ADMIN", "DELEGATE"});
      if (eat("GRANT")) grant->delegation = Delegation::Grant;
      else if (eat("ADMIN")) grant->delegation = Delegation::Admin;
      else {
        expect("DELEGATE");
        grant->delegation = Delegation::Delegate;
      }
      expect("OPTION");
    }
  }
  if (revoke) {
    if (eat("CASCADE")) {
      expect("CONSTRAINTS");
      grant->cascadeConstraints = true;
    }
    grant->force = eat("FORCE");
  }
  if (eat("CONTAINER")) {
    if (!context_.options.oracleAtLeast(12)) fail("CONTAINER requires Oracle 12c or later", DiagnosticCode::UnsupportedVersion);
    expect("=");
    if (eat("ALL")) grant->container = OraclePrivilegeContainer::All;
    else {
      expect("CURRENT");
      grant->container = OraclePrivilegeContainer::Current;
    }
  }
  return statement;
}

std::shared_ptr<const Model> lowerOraclePrivilege(const Compilation &compilation, const Syntax &input) {
  auto model = std::make_shared<Model>();
  const auto name = [&](const NamePart &part) {
    return canonicalIdentifier(compilation.dialect, compilation.ast.identifier(part.identifier), part.quoted);
  };
  model->targetKind = input.targetKind;
  for (const auto &part : input.target) model->target.push_back(name(part));
  model->targetOrigin = input.targetOrigin;
  model->delegation = input.delegation;
  model->container = input.container;
  model->hierarchy = input.hierarchy;
  model->cascadeConstraints = input.cascadeConstraints;
  model->force = input.force;
  for (const auto &item : input.items) {
    auto &output = model->items.emplace_back();
    output.keyword = item.keyword;
    output.origin = item.origin;
    if (item.role) output.role = name(*item.role);
    for (const auto &column : item.columns) output.columns.push_back(name(column));
    output.columnOrigins = item.columnOrigins;
  }
  for (const auto &grantee : input.grantees)
    model->grantees.push_back({grantee.name ? std::optional<std::string>{name(*grantee.name)} : std::nullopt, grantee.origin});
  return model;
}

void validateOraclePrivilege(Compilation &compilation, const ModelStatement &statement, const CatalogSnapshot *catalog) {
  const auto &grant = *statement.oraclePrivilege;
  const auto issue = [&](SourceRange origin, std::string message) {
    compilation.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  const bool object = objectGrant(grant.targetKind);
  const bool schema = grant.targetKind == Target::Schema;
  const bool named = grant.targetKind == Target::Named;
  const bool revoke = statement.kind == StatementKind::Revoke;
  if ((grant.delegation == Delegation::Grant && !object) ||
      (object && (grant.delegation == Delegation::Admin || grant.delegation == Delegation::Delegate)) ||
      (schema && grant.delegation == Delegation::Delegate))
    issue(statement.origin, "Oracle delegation option does not match the privilege target");
  if (schema && grant.target.front() == "SYS")
    issue(grant.targetOrigin, "Oracle does not allow schema privileges on SYS");
  std::set<std::string> keywords;
  std::set<std::string> roles;
  for (const auto &item : grant.items) {
    checkStop(compilation);
    if (item.role) {
      if (grant.targetKind) issue(item.origin, "Oracle roles do not take an ON target");
      if (!roles.insert(*item.role).second) issue(item.origin, "duplicate Oracle role in the privilege statement");
    } else if (!keywords.insert(item.keyword).second) {
      issue(item.origin, "duplicate Oracle privilege in the statement");
    }
    if (!item.columns.empty() && (revoke || !named ||
          (item.keyword != "INSERT" && item.keyword != "UPDATE" && item.keyword != "REFERENCES")))
      issue(item.origin, "Oracle column lists are supported for INSERT, UPDATE and REFERENCES object grants");
    if (grant.targetKind == Target::Directory && item.keyword != "ALL" && item.keyword != "READ" &&
        item.keyword != "WRITE" && item.keyword != "EXECUTE")
      issue(item.origin, "Oracle directory privileges are READ, WRITE or EXECUTE");
    if (grant.targetKind == Target::Edition && item.keyword != "ALL" && item.keyword != "USE")
      issue(item.origin, "Oracle edition privileges use USE");
    if (grant.targetKind == Target::User && item.keyword != "ALL" && item.keyword != "INHERIT PRIVILEGES")
      issue(item.origin, "Oracle user object privileges use INHERIT PRIVILEGES");
    if (schema && (item.keyword == "CREATE SESSION" || item.keyword == "ALTER SESSION" || item.keyword == "ALTER SYSTEM" ||
                   item.keyword == "UNLIMITED TABLESPACE" || item.keyword == "SET CONTAINER"))
      issue(item.origin, "the Oracle privilege is database-wide and cannot be granted on a schema");
  }
  std::set<std::optional<std::string>> grantees;
  for (const auto &grantee : grant.grantees)
    if (!grantees.insert(grantee.name).second) issue(grantee.origin, "duplicate Oracle grantee");
  if (grant.hierarchy && (!named || (!keywords.count("SELECT") && !keywords.count("READ") && !keywords.count("ALL"))))
    issue(statement.origin, "WITH HIERARCHY OPTION requires READ or SELECT on an Oracle object");
  if (grant.cascadeConstraints && (!named || (!keywords.count("REFERENCES") && !keywords.count("ASSERTION REFERENCES") && !keywords.count("ALL"))))
    issue(statement.origin, "CASCADE CONSTRAINTS requires a reference privilege on an Oracle object");
  if (grant.force && (!named || (!keywords.count("EXECUTE") && !keywords.count("ALL"))))
    issue(statement.origin, "FORCE is relevant to revoking EXECUTE on an Oracle type");

  if (!named || !catalog || !catalog->current() ||
      std::none_of(grant.items.begin(), grant.items.end(), [](const auto &item) { return !item.columns.empty(); })) return;
  const auto relation = catalog->findTable(statement.context, grant.target);
  if (!relation) {
    if (catalog->tableLookupComplete(statement.context, grant.target))
      compilation.report(DiagnosticCode::UnknownTable, grant.targetOrigin, "unknown column privilege target: " + grant.target.back());
    return;
  }
  if (!relation->complete) return;
  for (const auto &item : grant.items)
    for (std::size_t i = 0; i < item.columns.size(); ++i) {
      auto columnMatches = [&](const auto &column) {
        checkStop(compilation);
        return catalog->columnNameEquals(column.name, item.columns[i]);
      };
      if (std::none_of(relation->columns.begin(), relation->columns.end(), columnMatches))
        compilation.report(DiagnosticCode::UnknownColumn, item.columnOrigins[i], "unknown column in privilege target: " + item.columns[i]);
    }
}
} // namespace navidog::sql::compiler
