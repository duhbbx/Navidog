#include "sqlserver_permissions.hpp"
#include "frontends/frontends.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
namespace {
using Securable = SqlServerSecurable;
struct SecurableSyntax {
  Securable kind;
  std::string_view keyword;
  std::size_t maxParts = 1;
};
constexpr SecurableSyntax securables[]{
    {Securable::Object, "OBJECT", 3}, {Securable::Schema, "SCHEMA"}, {Securable::Database, "DATABASE"},
    {Securable::Type, "TYPE", 2}, {Securable::User, "USER"}, {Securable::Role, "ROLE"},
    {Securable::ApplicationRole, "APPLICATION ROLE"}, {Securable::Login, "LOGIN"},
    {Securable::ServerRole, "SERVER ROLE"}, {Securable::Assembly, "ASSEMBLY"}, {Securable::Endpoint, "ENDPOINT"},
    {Securable::Certificate, "CERTIFICATE"}, {Securable::AsymmetricKey, "ASYMMETRIC KEY"},
    {Securable::SymmetricKey, "SYMMETRIC KEY"}, {Securable::FullTextCatalog, "FULLTEXT CATALOG"},
    {Securable::FullTextStoplist, "FULLTEXT STOPLIST"}, {Securable::SearchPropertyList, "SEARCH PROPERTY LIST"},
    {Securable::DatabaseScopedCredential, "DATABASE SCOPED CREDENTIAL"},
    {Securable::XmlSchemaCollection, "XML SCHEMA COLLECTION", 2},
    {Securable::MessageType, "MESSAGE TYPE"}, {Securable::Contract, "CONTRACT"}, {Securable::Service, "SERVICE"},
    {Securable::RemoteServiceBinding, "REMOTE SERVICE BINDING"}, {Securable::Route, "ROUTE"}};
constexpr std::string_view permissionHints[]{
    "ALL", "ALTER", "ALTER ANY SCHEMA", "ALTER ANY USER", "BACKUP DATABASE", "BACKUP LOG", "CONNECT", "CONTROL",
    "CREATE FUNCTION", "CREATE PROCEDURE", "CREATE TABLE", "CREATE VIEW", "DELETE", "EXECUTE", "IMPERSONATE", "INSERT",
    "RECEIVE", "REFERENCES", "SELECT", "TAKE OWNERSHIP", "UNMASK", "UPDATE", "VIEW CHANGE TRACKING",
    "VIEW DEFINITION", "VIEW PERFORMANCE DEFINITION", "VIEW SECURITY DEFINITION"};
bool permissionBoundary(std::string_view word) {
  return word == "TO" || word == "FROM" || word == "ON" || word == "AS" ||
      word == "WITH" || word == "CASCADE" || word == "GO";
}
bool objectOrSchemaPermission(std::string_view permission, Securable scope) {
  constexpr std::string_view common[]{
      "ALTER", "CONTROL", "DELETE", "EXECUTE", "INSERT", "REFERENCES", "SELECT", "TAKE OWNERSHIP",
      "UNMASK", "UPDATE", "VIEW CHANGE TRACKING", "VIEW DEFINITION", "VIEW PERFORMANCE DEFINITION",
      "VIEW SECURITY DEFINITION"};
  if (scope == Securable::Schema && permission == "CREATE SEQUENCE") return true;
  if (scope == Securable::Object && (permission == "ALL" || permission == "RECEIVE")) return true;
  return std::find(std::begin(common), std::end(common), permission) != std::end(common);
}
bool supportsColumnPermission(std::string_view permission) {
  return permission == "SELECT" || permission == "UPDATE" || permission == "REFERENCES" || permission == "UNMASK";
}
} // namespace

std::string_view sqlServerSecurableName(SqlServerSecurable kind) {
  const auto found = std::find_if(std::begin(securables), std::end(securables),
      [&](const auto &candidate) { return candidate.kind == kind; });
  return found == std::end(securables) ? std::string_view{} : found->keyword;
}

bool sqlServerPermissionPhrase(std::string_view phrase) {
  if (phrase.empty() || phrase.back() == ' ') return false;
  std::size_t count = 0;
  for (std::size_t start = 0; start < phrase.size();) {
    const auto end = phrase.find(' ', start);
    const auto word = phrase.substr(start, end == phrase.npos ? phrase.size() - start : end - start);
    if (word.empty() || word.size() > 64 || ++count > 8 || permissionBoundary(word) ||
        word.front() < 'A' || word.front() > 'Z' ||
        !std::all_of(word.begin(), word.end(), [](unsigned char ch) {
          return (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '_';
        })) return false;
    start = end == phrase.npos ? phrase.size() : end + 1;
  }
  return true;
}

bool SQLServerParser::privilegeStatementAhead() const {
  return at("GRANT") || at("DENY") || at("REVOKE");
}

Statement SQLServerParser::privilegeStatement() {
  Statement statement;
  statement.kind = eat("GRANT") ? StatementKind::Grant : eat("DENY") ? StatementKind::Deny : StatementKind::Revoke;
  const bool revoke = statement.kind == StatementKind::Revoke;
  const bool grant = statement.kind == StatementKind::Grant;
  if (revoke) expect("REVOKE");
  auto command = std::make_shared<SqlServerPermissionSyntax>();
  statement.sqlServerPermission = command;
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  if (revoke && eat("GRANT")) {
    suggest({"OPTION"});
    expect("OPTION");
    suggest({"FOR"});
    expect("FOR");
    command->grantOptionFor = true;
  }
  const auto listLimit = std::min<std::size_t>(256, context_.options.limits.columnsPerQuery);
  std::size_t columnCount = 0;
  const auto readColumns = [&](std::vector<NamePart> &columns, std::vector<SourceRange> &origins) {
    if (!eat("(")) return;
    do {
      if (columnCount++ >= listLimit) fail("SQL Server permission column list exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
      if (!command->target.empty()) noteTableColumn(command->target);
      const auto part = namePart(true);
      columns.push_back(part);
      origins.push_back(part.range);
    } while (eat(","));
    expect(")");
  };
  do {
    if (command->permissions.size() >= listLimit)
      fail("SQL Server permission list exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords.clear();
      for (const auto hint : permissionHints) {
        if (hint == "UNMASK" && !context_.options.sqlServerAtLeast(13)) continue;
        if ((hint == "VIEW PERFORMANCE DEFINITION" || hint == "VIEW SECURITY DEFINITION") &&
            !context_.options.sqlServerAtLeast(16)) continue;
        nameCompletionProbe_->keywords.emplace_back(hint);
      }
      if (revoke && !command->grantOptionFor && command->permissions.empty())
        nameCompletionProbe_->keywords.push_back("GRANT OPTION FOR");
    }
    auto &permission = command->permissions.emplace_back();
    permission.origin.begin = current().range.begin;
    if (eat("ALL")) {
      permission.name = "ALL";
      permission.privilegesSpelling = eat("PRIVILEGES");
    } else {
      std::size_t count = 0;
      while (current().kind == TokenKind::Word) {
        const auto word = asciiUpper(current().value);
        if (permissionBoundary(word)) break;
        if (++count > 8) fail("SQL Server permission name exceeds the local word limit", DiagnosticCode::ResourceLimit);
        if (!permission.name.empty()) {
          permission.name += ' ';
          if (completionNameAhead()) {
            auto &keywords = nameCompletionProbe_->keywords;
            keywords.clear();
            for (const auto hint : permissionHints) {
              if ((hint == "VIEW PERFORMANCE DEFINITION" || hint == "VIEW SECURITY DEFINITION") &&
                  !context_.options.sqlServerAtLeast(16)) continue;
              if (hint.compare(0, permission.name.size(), permission.name) == 0)
                keywords.emplace_back(hint.substr(permission.name.size()));
            }
          }
        }
        permission.name += word;
        take();
      }
      if (!sqlServerPermissionPhrase(permission.name)) fail("expected a SQL Server permission name");
      if (permission.name == "EXEC") permission.name = "EXECUTE";
    }
    readColumns(permission.columns, permission.columnOrigins);
    permission.origin.end = previous().range.end;
  } while (eat(","));
  suggest(revoke ? std::initializer_list<const char *>{"ON", "FROM", "TO"}
                 : std::initializer_list<const char *>{"ON", "TO"});
  if (eat("ON")) {
    if (completionNameAhead()) {
      for (const auto &kind : securables) nameCompletionProbe_->keywords.emplace_back(kind.keyword);
    }
    const auto selected = std::find_if(std::begin(securables), std::end(securables), [&](const auto &kind) {
      const auto words = keywordPhraseLength(kind.keyword);
      return words && at("::", words);
    });
    command->securable = selected == std::end(securables) ? Securable::Object : selected->kind;
    if (selected != std::end(securables)) {
      auto words = keywordPhraseLength(selected->keyword);
      while (words--) take();
      expect("::");
      command->explicitSecurable = true;
    }
    command->target = referencedName(command->securable == Securable::Object
        ? NameCompletionKind::Relation : NameCompletionKind::None);
    if (command->target.size() > (selected == std::end(securables) ? 3 : selected->maxParts))
      fail("SQL Server permission target has too many qualifiers");
    command->targetOrigin = {command->target.front().range.begin, command->target.back().range.end};
    readColumns(command->targetColumns, command->targetColumnOrigins);
  }
  if (revoke && eat("TO")) command->revokeTo = true;
  else expect(revoke ? "FROM" : "TO");
  do {
    if (command->principals.size() >= listLimit)
      fail("SQL Server permission principal list exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
    suggest({"PUBLIC"});
    auto &principal = command->principals.emplace_back();
    principal.origin.begin = current().range.begin;
    if (eat("PUBLIC")) principal.kind = SqlServerPrincipalKind::Public;
    else if (eat("NULL")) principal.kind = SqlServerPrincipalKind::Null;
    else principal.name = namePart();
    principal.origin.end = previous().range.end;
  } while (eat(","));
  if (grant) {
    suggest({"WITH GRANT OPTION", "AS"});
    if (at("WITH") && at("GRANT", 1)) {
      take();
      take();
      expect("OPTION");
      command->grantOption = true;
    }
  } else {
    suggest({"CASCADE", "AS"});
    command->cascade = eat("CASCADE");
  }
  if (eat("AS")) command->asPrincipal = namePart();
  return statement;
}

std::shared_ptr<const ModelSqlServerPermission> lowerSqlServerPermissions(
    Compilation &compilation, const SqlServerPermissionSyntax &syntax) {
  auto model = std::make_shared<ModelSqlServerPermission>();
  const auto name = [&](const NamePart &part) {
    return canonicalIdentifier(compilation.dialect, compilation.ast.identifier(part.identifier), part.quoted);
  };
  model->securable = syntax.securable;
  model->explicitSecurable = syntax.explicitSecurable;
  for (const auto &part : syntax.target) model->target.push_back(name(part));
  model->targetOrigin = syntax.targetOrigin;
  for (const auto &part : syntax.targetColumns) model->targetColumns.push_back(name(part));
  model->targetColumnOrigins = syntax.targetColumnOrigins;
  model->grantOption = syntax.grantOption;
  model->grantOptionFor = syntax.grantOptionFor;
  model->cascade = syntax.cascade;
  model->revokeTo = syntax.revokeTo;
  if (syntax.asPrincipal) model->asPrincipal = name(*syntax.asPrincipal);
  for (const auto &principal : syntax.principals)
    model->principals.push_back({principal.kind, principal.name ? std::optional<std::string>(name(*principal.name)) :
                                std::nullopt, principal.origin});
  for (const auto &permission : syntax.permissions) {
    auto &item = model->permissions.emplace_back();
    item.name = permission.name;
    item.origin = permission.origin;
    item.privilegesSpelling = permission.privilegesSpelling;
    item.columnOrigins = permission.columnOrigins;
    for (const auto &column : permission.columns) item.columns.push_back(name(column));
  }
  return model;
}

void validateSqlServerPermissions(Compilation &compilation, const ModelStatement &statement,
                                  const CatalogSnapshot *catalog) {
  const auto &command = *statement.sqlServerPermission;
  const auto object = command.securable == Securable::Object;
  const bool objectColumns = !command.targetColumns.empty() ||
      std::any_of(command.permissions.begin(), command.permissions.end(),
                  [](const auto &permission) { return !permission.columns.empty(); });
  std::optional<TableDefinition> table;
  if (object && objectColumns && catalog && catalog->current())
    table = catalog->findTable(statement.context, command.target);

  const auto issue = [&](SourceRange origin, std::string message) {
    compilation.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  const auto validateColumns = [&](const auto &columns, const auto &origins) {
    if (!table || !table->complete || !table->arityKnown) return;
    for (std::size_t i = 0; i < columns.size(); ++i) {
      checkStop(compilation);
      if (std::none_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
            return catalog->columnNameEquals(column.name, columns[i]);
          }))
        compilation.report(DiagnosticCode::UnknownColumn, origins[i], "unknown SQL Server permission column: " + columns[i]);
    }
  };
  validateColumns(command.targetColumns, command.targetColumnOrigins);
  for (const auto &permission : command.permissions) {
    checkStop(compilation);
    const auto &name = permission.name;
    const bool hasColumns = !permission.columns.empty() || !command.targetColumns.empty();
    if ((object || command.securable == Securable::Schema) && !objectOrSchemaPermission(name, command.securable)) {
      issue(permission.origin, "this permission is unavailable at the selected SQL Server securable scope");
      continue;
    }
    if (hasColumns && (!object || !supportsColumnPermission(name))) {
      issue(permission.origin, "this SQL Server permission cannot target individual columns");
      continue;
    }
    if (!permission.columns.empty() && !command.targetColumns.empty())
      issue(permission.origin, "the column list must appear in the permission list or after the object");
    if (name == "UNMASK" || name == "ALTER ANY MASK") {
      const auto requiredMajor = name == "UNMASK" && (object || command.securable == Securable::Schema) ? 16u : 13u;
      if (!compilation.options.sqlServerAtLeast(requiredMajor))
        compilation.report(DiagnosticCode::UnsupportedVersion, permission.origin,
                           "this SQL Server masking permission is unavailable on the selected server version");
    } else if ((name == "VIEW PERFORMANCE DEFINITION" || name == "VIEW SECURITY DEFINITION") &&
               !compilation.options.sqlServerAtLeast(16)) {
      compilation.report(DiagnosticCode::UnsupportedVersion, permission.origin,
                         "this SQL Server definition permission requires SQL Server 2022 or later");
    }
    validateColumns(permission.columns, permission.columnOrigins);
  }
}
} // namespace quesail::sql::compiler
