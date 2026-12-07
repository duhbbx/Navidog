#include "mysql_privileges.hpp"
#include "frontends/frontends.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
namespace {
using Syntax = BasicMySqlPrivilegeChange<NamePart, QualifiedName>;
using Model = BasicMySqlPrivilegeChange<std::string, std::vector<std::string>>;
using Scope = MySqlPrivilegeScope;
using Form = MySqlPrivilegeForm;
constexpr std::string_view staticPrivileges[] = {
    "ALL", "ALTER", "ALTER ROUTINE", "CREATE", "CREATE ROLE", "CREATE ROUTINE", "CREATE TABLESPACE",
    "CREATE TEMPORARY TABLES", "CREATE USER", "CREATE VIEW", "DELETE", "DROP", "DROP ROLE", "EVENT",
    "EXECUTE", "FILE", "GRANT OPTION", "INDEX", "INSERT", "LOCK TABLES", "PROCESS", "REFERENCES",
    "RELOAD", "REPLICATION CLIENT", "REPLICATION SLAVE", "SELECT", "SHOW DATABASES", "SHOW VIEW",
    "SHUTDOWN", "SUPER", "TRIGGER", "UPDATE", "USAGE"};
bool staticPrivilege(std::string_view name) {
  return std::find(std::begin(staticPrivileges), std::end(staticPrivileges), name) != std::end(staticPrivileges);
}
bool columnPrivilege(std::string_view name) {
  return name == "SELECT" || name == "INSERT" || name == "UPDATE" || name == "REFERENCES";
}
bool globalOnlyPrivilege(std::string_view name) {
  constexpr std::string_view globalOnly[] = {
      "CREATE TABLESPACE", "CREATE USER", "FILE", "PROCESS", "RELOAD", "REPLICATION CLIENT",
      "REPLICATION SLAVE", "SHOW DATABASES", "SHUTDOWN", "SUPER", "CREATE ROLE", "DROP ROLE"};
  return std::find(std::begin(globalOnly), std::end(globalOnly), name) != std::end(globalOnly);
}
bool routineScope(Scope scope) { return scope == Scope::Function || scope == Scope::Procedure; }
} // namespace

bool mySqlPrivilegeName(std::string_view name) {
  if (staticPrivilege(name)) return true;
  if (name.empty() || name.size() > 64 || name.front() < 'A' || name.front() > 'Z') return false;
  return std::all_of(name.begin(), name.end(), [](unsigned char ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
  });
}
bool MySQLParser::privilegeStatementAhead() const {
  return context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None &&
         (at("GRANT") || at("REVOKE"));
}

Statement MySQLParser::privilegeStatement() {
  Statement statement;
  const bool revoke = eat("REVOKE");
  if (!revoke) expect("GRANT");
  statement.kind = revoke ? StatementKind::Revoke : StatementKind::Grant;
  auto grant = std::make_shared<Syntax>();
  statement.mySqlPrivilege = grant;
  const auto requireVersion = [&](int major, int minor, int patch, const char *message) {
    if (context_.options.mySqlAtLeast(major, minor, patch)) return;
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::UnsupportedVersion, previous().range, message});
  };
  const auto limit = [&](std::size_t count) {
    if (count >= std::min<std::size_t>(256, context_.options.limits.columnsPerQuery))
      fail("MySQL privilege list exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
  };
  const auto choices = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto accounts = [&](std::vector<RoleAccount> &list, bool currentUser = false) {
    do {
      limit(list.size());
      if (currentUser) choices({"CURRENT_USER"});
      list.push_back(mySqlRoleAccount(currentUser));
    } while (eat(","));
  };
  if (revoke && eat("IF")) {
    expect("EXISTS");
    grant->ifExists = true;
    requireVersion(8, 0, 30, "REVOKE IF EXISTS requires MySQL 8.0.30 or later");
  }
  const auto connector = revoke ? "FROM" : "TO";
  const bool on = privilegeOnOffset(connector).has_value();
  if (on && at("PROXY") && at("ON", 1)) {
    grant->form = Form::Proxy;
    take();
    expect("ON");
    grant->proxyTarget = mySqlRoleAccount(true);
  } else if (revoke && !on && eat("ALL")) {
    grant->form = Form::RevokeAll;
    eat("PRIVILEGES");
    expect(",");
    expect("GRANT");
    expect("OPTION");
  } else if (on || completionNameAhead()) {
    std::size_t totalColumns = 0;
    do {
      limit(grant->items.size());
      if (completionNameAhead()) {
        for (const auto spelling : staticPrivileges) nameCompletionProbe_->keywords.emplace_back(spelling);
        nameCompletionProbe_->keywords.emplace_back("PROXY");
        if (context_.options.mySqlAtLeast(8, 2)) nameCompletionProbe_->keywords.emplace_back("SET_ANY_DEFINER");
      }
      Syntax::Item item;
      item.origin.begin = current().range.begin;
      std::size_t tokens = 0;
      for (const auto spelling : staticPrivileges) {
        const auto count = keywordPhraseLength(spelling);
        if (count <= tokens) continue;
        tokens = count;
        item.privilege = spelling;
      }
      if (tokens) {
        for (std::size_t i = 0; i < tokens; ++i) take();
        if (item.privilege == "ALL") eat("PRIVILEGES");
        if (item.privilege == "CREATE ROLE" || item.privilege == "DROP ROLE")
          requireVersion(8, 0, 11, "role administration privileges require MySQL 8.0 or later");
      } else {
        if (!nameToken()) fail("expected a MySQL privilege name");
        const auto token = take();
        item.privilege = asciiUpper(token.value);
        if (!mySqlPrivilegeName(item.privilege)) fail("invalid MySQL dynamic privilege spelling");
        requireVersion(8, 0, 11, "dynamic privileges require MySQL 8.0 or later");
        if (item.privilege == "SET_ANY_DEFINER" || item.privilege == "ALLOW_NONEXISTENT_DEFINER")
          requireVersion(8, 2, 0, "this definer privilege requires MySQL 8.2 or later");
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
    choices({"ON"});
    expect("ON");
    choices({"TABLE", "FUNCTION", "PROCEDURE"});
    if (eat("FUNCTION")) grant->scope = Scope::Function;
    else if (eat("PROCEDURE")) grant->scope = Scope::Procedure;
    else eat("TABLE");
    grant->targetOrigin.begin = current().range.begin;
    if (eat("*")) {
      if (routineScope(grant->scope)) fail("stored routine privileges require a routine name");
      grant->scope = Scope::CurrentDatabase;
      if (eat(".")) {
        expect("*");
        grant->scope = Scope::Global;
      }
    } else {
      noteReferencedName(grant->scope == Scope::Function ? NameCompletionKind::FunctionObject :
                         grant->scope == Scope::Procedure ? NameCompletionKind::ProcedureObject :
                         NameCompletionKind::Relation);
      grant->target.push_back(namePart());
      if (eat(".")) {
        if (eat("*")) {
          if (routineScope(grant->scope)) fail("stored routine privileges require a routine name");
          grant->scope = Scope::Database;
        } else grant->target.push_back(namePart(true));
      }
    }
    grant->targetOrigin.end = previous().range.end;
  } else {
    grant->form = Form::Roles;
    accounts(grant->roles);
    requireVersion(8, 0, 11, "role membership requires MySQL 8.0 or later");
  }
  choices({connector});
  expect(connector);
  accounts(grant->grantees, true);
  if (revoke) {
    choices({"IGNORE UNKNOWN USER"});
    if (eat("IGNORE")) {
      expect("UNKNOWN");
      expect("USER");
      grant->ignoreUnknownUser = true;
      requireVersion(8, 0, 30, "IGNORE UNKNOWN USER requires MySQL 8.0.30 or later");
    }
    return statement;
  }
  if (eat("WITH")) {
    if (grant->form == Form::Roles) {
      choices({"ADMIN OPTION"});
      expect("ADMIN");
      grant->adminOption = true;
    } else {
      choices({"GRANT OPTION"});
      expect("GRANT");
      grant->grantOption = true;
    }
    expect("OPTION");
  }
  if (grant->form == Form::Objects && eat("AS")) {
    grant->grantor = mySqlRoleAccount(true);
    requireVersion(8, 0, 16, "GRANT AS requires MySQL 8.0.16 or later");
    if (eat("WITH")) {
      expect("ROLE");
      choices({"DEFAULT", "NONE", "ALL"});
      if (eat("DEFAULT")) grant->grantorRoleMode = RoleMode::Default;
      else if (eat("NONE")) grant->grantorRoleMode = RoleMode::None;
      else if (eat("ALL")) {
        grant->grantorRoleMode = RoleMode::All;
        if (eat("EXCEPT")) {
          grant->grantorRoleMode = RoleMode::AllExcept;
          accounts(grant->grantorRoles);
        }
      } else {
        grant->grantorRoleMode = RoleMode::Named;
        accounts(grant->grantorRoles);
      }
    }
  }
  return statement;
}

std::shared_ptr<const Model> lowerMySqlPrivilege(const Compilation &compilation, const Syntax &input) {
  auto model = std::make_shared<Model>();
  const auto name = [&](const NamePart &part) {
    return canonicalIdentifier(compilation.dialect, compilation.ast.identifier(part.identifier), part.quoted);
  };
  model->form = input.form;
  model->scope = input.scope;
  for (const auto &part : input.target) model->target.push_back(name(part));
  model->targetOrigin = input.targetOrigin;
  model->grantees = input.grantees;
  model->roles = input.roles;
  model->proxyTarget = input.proxyTarget;
  model->grantor = input.grantor;
  model->grantorRoleMode = input.grantorRoleMode;
  model->grantorRoles = input.grantorRoles;
  model->ifExists = input.ifExists;
  model->ignoreUnknownUser = input.ignoreUnknownUser;
  model->grantOption = input.grantOption;
  model->adminOption = input.adminOption;
  for (const auto &item : input.items) {
    auto &output = model->items.emplace_back();
    output.privilege = item.privilege;
    output.origin = item.origin;
    output.columnOrigins = item.columnOrigins;
    for (const auto &column : item.columns) output.columns.push_back(name(column));
  }
  return model;
}

void validateMySqlPrivilege(Compilation &compilation, const ModelStatement &statement, const CatalogSnapshot *catalog) {
  const auto &grant = *statement.mySqlPrivilege;
  if (grant.form != Form::Objects) return;
  const auto issue = [&](SourceRange origin, std::string message) {
    compilation.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  const auto compatibilityOnly = statement.kind == StatementKind::Revoke && grant.ifExists;
  if (grant.grantor && grant.scope != Scope::Global)
    issue(grant.grantor->range, "MySQL GRANT AS requires global scope (*.*)");
  const auto tableOnly = [&](std::string_view name) {
    return columnPrivilege(name) || name == "ALTER" || name == "CREATE" || name == "CREATE VIEW" ||
        name == "DELETE" || name == "DROP" || name == "INDEX" || name == "SHOW VIEW" || name == "TRIGGER";
  };
  std::optional<TableDefinition> definition;
  if (catalog && catalog->current() && grant.scope == Scope::Table &&
      std::any_of(grant.items.begin(), grant.items.end(), [](const auto &item) { return !item.columns.empty(); })) {
    definition = catalog->findTable(statement.context, grant.target);
    if (!compatibilityOnly && !definition && catalog->tableLookupComplete(statement.context, grant.target))
      compilation.report(DiagnosticCode::UnknownTable, grant.targetOrigin, "unknown MySQL column privilege target: " + grant.target.back());
  }
  for (const auto &item : grant.items) {
    checkStop(compilation);
    const auto &name = item.privilege;
    if (!item.columns.empty() && (grant.scope != Scope::Table || !columnPrivilege(name)))
      issue(item.origin, "MySQL column privileges require SELECT, INSERT, UPDATE or REFERENCES on one table");
    if (!compatibilityOnly && grant.scope != Scope::Global &&
        (!staticPrivilege(name) || globalOnlyPrivilege(name))) {
      issue(item.origin, "this MySQL privilege requires global scope (*.*)");
      continue;
    }
    if (!compatibilityOnly && grant.scope == Scope::Table && name != "ALL" && name != "GRANT OPTION" &&
        name != "USAGE" && staticPrivilege(name) && !tableOnly(name))
      issue(item.origin, "this MySQL privilege is not available at table scope");
    if (!compatibilityOnly && routineScope(grant.scope) && name != "ALL" && name != "GRANT OPTION" &&
        name != "ALTER ROUTINE" && name != "EXECUTE" && name != "USAGE" && staticPrivilege(name))
      issue(item.origin, "this MySQL privilege is not available at routine scope");
    if (compatibilityOnly || !definition || !definition->complete) continue;
    for (std::size_t i = 0; i < item.columns.size(); ++i) {
      const auto matches = [&](const auto &column) {
        checkStop(compilation);
        return catalog->columnNameEquals(column.name, item.columns[i]);
      };
      if (std::none_of(definition->columns.begin(), definition->columns.end(), matches))
        compilation.report(DiagnosticCode::UnknownColumn, item.columnOrigins[i], "unknown MySQL grant column: " + item.columns[i]);
    }
  }
}
} // namespace quesail::sql::compiler
