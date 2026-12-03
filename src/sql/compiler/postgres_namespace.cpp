#include "postgres_namespace.hpp"
#include "parser.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>

namespace navidog::sql::compiler {
namespace {
using Kind = PgDatabaseOptionKind;
using Action = PgNamespaceAction;
constexpr std::array databaseOptions{
  PgDatabaseOptionInfo{Kind::Owner, "OWNER", 0, false, true},
  PgDatabaseOptionInfo{Kind::Template, "TEMPLATE", 0, false, true},
  PgDatabaseOptionInfo{Kind::Encoding, "ENCODING", 0, false, true},
  PgDatabaseOptionInfo{Kind::Strategy, "STRATEGY", 15, false},
  PgDatabaseOptionInfo{Kind::Locale, "LOCALE", 13, false},
  PgDatabaseOptionInfo{Kind::LcCollate, "LC_COLLATE", 0, false, true},
  PgDatabaseOptionInfo{Kind::LcCtype, "LC_CTYPE", 0, false, true},
  PgDatabaseOptionInfo{Kind::BuiltinLocale, "BUILTIN_LOCALE", 17, false},
  PgDatabaseOptionInfo{Kind::IcuLocale, "ICU_LOCALE", 15, false},
  PgDatabaseOptionInfo{Kind::IcuRules, "ICU_RULES", 16, false},
  PgDatabaseOptionInfo{Kind::LocaleProvider, "LOCALE_PROVIDER", 15, false},
  PgDatabaseOptionInfo{Kind::CollationVersion, "COLLATION_VERSION", 15, false},
  PgDatabaseOptionInfo{Kind::Tablespace, "TABLESPACE", 0, false, true},
  PgDatabaseOptionInfo{Kind::AllowConnections, "ALLOW_CONNECTIONS", 0, true},
  PgDatabaseOptionInfo{Kind::ConnectionLimit, "CONNECTION LIMIT", 0, true, true},
  PgDatabaseOptionInfo{Kind::IsTemplate, "IS_TEMPLATE", 0, true},
  PgDatabaseOptionInfo{Kind::Oid, "OID", 15, false},
  PgDatabaseOptionInfo{Kind::OpenGaussCompatibility, "DBCOMPATIBILITY", 0, false, true},
};
}

const PgDatabaseOptionInfo &postgresDatabaseOption(PgDatabaseOptionKind kind) {
  return databaseOptions.at(static_cast<std::size_t>(kind));
}

std::string_view postgresNamespaceActionName(PgNamespaceAction action) {
  switch (action) {
  case Action::Define: return "CREATE";
  case Action::Options: return "ALTER OPTIONS";
  case Action::Rename: return "RENAME TO";
  case Action::Owner: return "OWNER TO";
  case Action::Tablespace: return "SET TABLESPACE";
  case Action::RefreshCollation: return "REFRESH COLLATION VERSION";
  case Action::Configure: return "CONFIGURE";
  case Action::ForceDrop: return "FORCE";
  }
  return {};
}

PgRoleSetting Parser::postgresStoredSetting() {
  if (nameCompletionProbe_ && cursor_ + 1 < tokens_.size() &&
      tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset)
    nameCompletionProbe_->postgresRoleParameter = true;
  if (at("SET")) {
    if (at("LOCAL", 1) || (at("SESSION", 1) && !at("AUTHORIZATION", 2)))
      fail("PostgreSQL persisted defaults do not accept SET LOCAL or SET SESSION");
    std::size_t offset = 1;
    while (offset < 15 && at(".", offset + 1)) offset += 2;
    if (at("FROM", offset + 1)) {
      expect("SET");
      PgRoleSettingFromCurrent setting;
      do {
        if (setting.parameter.size() >= 8)
          fail("PostgreSQL parameter name exceeds the identifier depth limit", DiagnosticCode::ResourceLimit);
        const auto part = namePart();
        setting.parameter.push_back(canonicalIdentifier(context_.dialect,
            context_.ast.identifier(part.identifier), false));
      } while (eat("."));
      expect("FROM");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"CURRENT"};
      expect("CURRENT");
      return setting;
    }
  }
  if (!at("SET") && !at("RESET")) fail("expected SET or RESET for a PostgreSQL persisted default");
  auto setting = sessionStatement();
  if (setting.postgresSearchPath) return *setting.postgresSearchPath;
  if (setting.postgresRuntimeSetting) return *setting.postgresRuntimeSetting;
  fail("invalid PostgreSQL persisted default");
}

BasicPgRoleReference<NamePart> Parser::postgresNamespaceOwner() {
  using Ref = PgRoleReferenceKind;
  const auto begin = current().range.begin;
  BasicPgRoleReference<NamePart> result;
  if (completionNameAhead()) {
    nameCompletionProbe_->postgresRoleName = true;
    nameCompletionProbe_->keywords = {"CURRENT_ROLE", "CURRENT_USER", "SESSION_USER"};
  }
  if (eat("CURRENT_ROLE")) result.kind = Ref::CurrentRole;
  else if (eat("CURRENT_USER")) result.kind = Ref::CurrentUser;
  else if (eat("SESSION_USER")) result.kind = Ref::SessionUser;
  else if (at("PUBLIC")) fail("a PostgreSQL object owner must be a role other than PUBLIC");
  else result.name = namePart();
  result.origin = {begin, previous().range.end};
  return result;
}

void Parser::postgresDatabaseOptions(PgNamespaceSyntax &ns, bool altering) {
  eat("WITH");
  std::array<bool, databaseOptions.size()> seen{};
  const bool openGauss = context_.options.extension == SqlExtension::OpenGauss;
  const auto major = openGauss ? std::optional<int>{} : context_.options.postgresMajor;
  const auto allowed = [&](const PgDatabaseOptionInfo &option) {
    return (!altering || option.alterable) &&
        (openGauss ? option.openGauss : option.kind != Kind::OpenGaussCompatibility);
  };
  const auto integer = [&] {
    const auto start = current().range.begin;
    auto sign = eat("-") ? std::string("-") : std::string{};
    if (sign.empty()) eat("+");
    if (current().kind != TokenKind::Number) fail("expected an integer PostgreSQL database option");
    auto digits = sign + take().value;
    std::int64_t result = 0;
    const auto *end = digits.data() + digits.size();
    const auto parsed = std::from_chars(digits.data(), end, result);
    if (parsed.ec != std::errc{} || parsed.ptr != end) {
      context_.report(DiagnosticCode::InvalidQueryShape, {start, previous().range.end}, "invalid integer database option");
      throw ParseFailure{};
    }
    return result;
  };
  const auto choices = [&](std::initializer_list<const char *> words) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->keywords.assign(words.begin(), words.end());
    nameCompletionProbe_->keywordPunctuation = true;
  };
  const auto literal = [&]() {
    if (current().kind == TokenKind::String) return take().value;
    const auto part = namePart();
    return canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
  };
  for (;;) {
    checkStop(context_);
    if (completionNameAhead()) {
      for (const auto &candidate : databaseOptions)
        if (allowed(candidate) && (!major || major >= candidate.major) &&
            !seen[static_cast<std::size_t>(candidate.kind)])
          nameCompletionProbe_->keywords.emplace_back(candidate.name);
      nameCompletionProbe_->keywordPunctuation = true;
    }
    if (current().kind == TokenKind::End || at(";")) break;
    const auto info = std::find_if(databaseOptions.begin(), databaseOptions.end(), [&](const auto &candidate) {
      return allowed(candidate) &&
          (candidate.kind == Kind::ConnectionLimit ? at("CONNECTION") : at(candidate.name));
    });
    if (info == databaseOptions.end())
      fail(openGauss ? "expected an openGauss database option" : "expected a PostgreSQL database option");
    if (major && major < info->major)
      fail(std::string(info->name) + " requires PostgreSQL " + std::to_string(info->major) + " or later",
           DiagnosticCode::UnsupportedVersion);
    const auto begin = take().range.begin;
    if (info->kind == Kind::ConnectionLimit) expect("LIMIT");
    const auto optionIndex = static_cast<std::size_t>(info->kind);
    if (seen[optionIndex]) fail("duplicate PostgreSQL database option: " + std::string(info->name));
    seen[optionIndex] = true;
    eat("=");
    PgNamespaceSyntax::Option option{info->kind, {}, {}};
    switch (info->kind) {
    case Kind::OpenGaussCompatibility: {
      choices({"'A'", "'B'", "'C'", "'PG'"});
      if (current().kind != TokenKind::String)
        fail("DBCOMPATIBILITY requires a quoted compatibility mode");
      const auto token = take();
      const auto mode = parseOpenGaussMode(token.value);
      if (!mode) {
        context_.report(DiagnosticCode::InvalidQueryShape, token.range, "DBCOMPATIBILITY accepts A, B, C or PG");
        throw ParseFailure{};
      }
      option.value = *mode;
      break;
    }
    case Kind::Owner:
    case Kind::Template:
    case Kind::Tablespace:
      choices({"DEFAULT"});
      if (completionNameAhead()) {
        if (info->kind == Kind::Owner) nameCompletionProbe_->postgresRoleName = true;
        if (info->kind == Kind::Template) nameCompletionProbe_->postgresRoleDatabase = true;
      }
      if (!eat("DEFAULT")) {
        if (current().kind == TokenKind::String) option.value = take().value;
        else option.value = PgDatabaseNameValue<NamePart>{namePart()};
      }
      break;
    case Kind::ConnectionLimit:
    case Kind::Oid:
      choices({"DEFAULT"});
      if (!eat("DEFAULT")) {
        const auto value = integer();
        if (info->kind == Kind::ConnectionLimit && (value < -1 || value > std::numeric_limits<int>::max()))
          fail("PostgreSQL connection limit must be -1 or a nonnegative 32-bit integer", DiagnosticCode::InvalidQueryShape);
        if (info->kind == Kind::Oid && (value < 0 || value > std::numeric_limits<std::uint32_t>::max()))
          fail("PostgreSQL database OID is outside the 32-bit unsigned range", DiagnosticCode::InvalidQueryShape);
        option.value = value;
      }
      break;
    case Kind::AllowConnections:
    case Kind::IsTemplate:
      choices({"TRUE", "FALSE", "DEFAULT"});
      if (!eat("DEFAULT")) {
        const auto value = asciiUpper(current().value);
        if (value != "TRUE" && value != "FALSE" && value != "ON" && value != "OFF" && value != "0" && value != "1")
          fail(std::string(info->name) + " requires a PostgreSQL Boolean value", DiagnosticCode::InvalidQueryShape);
        take();
        option.value = value == "TRUE" || value == "ON" || value == "1";
      }
      break;
    case Kind::Strategy:
      choices({"WAL_LOG", "FILE_COPY", "DEFAULT"});
      if (!eat("DEFAULT")) {
        auto strategy = literal();
        const auto comparison = asciiUpper(strategy);
        if (comparison != "WAL_LOG" && comparison != "FILE_COPY")
          fail("unknown PostgreSQL database copy strategy", DiagnosticCode::InvalidQueryShape);
        option.value = std::move(strategy);
      }
      break;
    case Kind::LocaleProvider:
      if (context_.options.postgresAtLeast(17)) choices({"LIBC", "ICU", "BUILTIN", "DEFAULT"});
      else choices({"LIBC", "ICU", "DEFAULT"});
      if (!eat("DEFAULT")) {
        auto provider = literal();
        const auto comparison = asciiUpper(provider);
        if (comparison == "BUILTIN" && !context_.options.postgresAtLeast(17))
          fail("the builtin locale provider requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
        if (comparison != "LIBC" && comparison != "ICU" && comparison != "BUILTIN")
          fail("unknown PostgreSQL database locale provider", DiagnosticCode::InvalidQueryShape);
        option.value = std::move(provider);
      }
      break;
    default:
      if (!eat("DEFAULT"))
        option.value = info->kind == Kind::Encoding && current().kind == TokenKind::Number
            ? decltype(option.value){integer()} : decltype(option.value){literal()};
      else if (info->kind == Kind::CollationVersion)
        fail("COLLATION_VERSION requires a version string", DiagnosticCode::InvalidQueryShape);
      break;
    }
    option.origin = {begin, previous().range.end};
    ns.options.push_back(std::move(option));
  }
  const auto present = [&](Kind kind) { return seen[static_cast<std::size_t>(kind)]; };
  if (major && major < 15 && present(Kind::Locale) && (present(Kind::LcCollate) || present(Kind::LcCtype)))
    fail("this PostgreSQL version does not allow LOCALE with LC_COLLATE or LC_CTYPE", DiagnosticCode::InvalidQueryShape);
  const auto provider = std::find_if(ns.options.begin(), ns.options.end(),
      [](const auto &option) { return option.kind == Kind::LocaleProvider; });
  if (provider != ns.options.end())
    if (const auto *name = std::get_if<std::string>(&provider->value)) {
      const auto normalized = asciiUpper(*name);
      if ((present(Kind::IcuLocale) || present(Kind::IcuRules)) && normalized != "ICU")
        fail("ICU locale and rules require the ICU provider", DiagnosticCode::InvalidQueryShape);
      if (present(Kind::BuiltinLocale) && normalized != "BUILTIN")
        fail("BUILTIN_LOCALE requires the builtin provider", DiagnosticCode::InvalidQueryShape);
    }
}

void Parser::postgresCreateNamespace(DdlSyntax &ddl) {
  if (ddl.orReplace || ddl.unique || ddl.temporary || ddl.unlogged)
    fail("invalid PostgreSQL database or schema modifier");
  const bool schema = ddl.object == ObjectKind::Schema;
  if (ddl.ifNotExists && !schema) {
    const auto feature = featureStatus(context_.dialect, context_.options, SqlFeature::OpenGaussDatabaseExistenceGuard);
    if (feature == FeatureStatus::RequiresNewerVersion)
      fail("CREATE DATABASE IF NOT EXISTS requires openGauss 7 or later", DiagnosticCode::UnsupportedVersion);
    if (feature == FeatureStatus::Unavailable) fail("PostgreSQL CREATE DATABASE has no IF NOT EXISTS");
  }
  auto ns = std::make_shared<PgNamespaceSyntax>();
  ns->origin.begin = current().range.begin;
  if (schema && completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("AUTHORIZATION");
  ns->inferredSchemaName = schema && at("AUTHORIZATION");
  if (!ns->inferredSchemaName) ddl.name.push_back(namePart());
  if (schema) {
    if (completionNameAhead() && !ns->inferredSchemaName) nameCompletionProbe_->keywords.emplace_back("AUTHORIZATION");
    if (eat("AUTHORIZATION")) {
      ns->owner = postgresNamespaceOwner();
      if (ns->inferredSchemaName && ns->owner->name) ddl.name = {*ns->owner->name};
    }
    if (!ddl.name.empty()) {
      const auto &part = ddl.name.front();
      const auto name = canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
      if (name.compare(0, 3, "pg_") == 0)
        fail("the PostgreSQL pg_ schema prefix is reserved", DiagnosticCode::InvalidQueryShape);
    }
    postgresSchemaElements(*ns, ddl);
  } else postgresDatabaseOptions(*ns, false);
  ns->origin.end = previous().range.end;
  if (ns->owner || !ns->options.empty() || !ns->elements.empty()) ddl.postgresNamespace = std::move(ns);
}

void Parser::postgresSchemaElements(PgNamespaceSyntax &ns, const DdlSyntax &ddl) {
  const auto schemaName = [&](const NamePart &part) {
    return canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
  };
  const auto checkOwner = [&](const QualifiedName &name) {
    if (name.size() > 1 && !ddl.name.empty() && schemaName(name[name.size() - 2]) != schemaName(ddl.name.front())) {
      context_.report(DiagnosticCode::InvalidQueryShape, name[name.size() - 2].range,
                      "embedded PostgreSQL schema objects must be created in the enclosing schema");
      throw ParseFailure{};
    }
  };
  while (at("CREATE") || at("GRANT")) {
    checkStop(context_);
    if (ddl.ifNotExists) fail("CREATE SCHEMA IF NOT EXISTS cannot include embedded objects");
    if (ns.elements.size() >= std::min<std::size_t>(128, context_.options.limits.statements))
      fail("PostgreSQL schema element count exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
    const auto start = current().range.begin;
    Statement element;
    if (at("GRANT")) {
      element = privilegeStatement();
      if (!element.postgresPrivilege || !element.postgresPrivilege->objectKind)
        fail("a PostgreSQL schema element can grant object privileges only");
    } else {
      std::size_t item = at("OR", 1) && at("REPLACE", 2) ? 3 : 1;
      if (at("TEMP", item) || at("TEMPORARY", item))
        fail("an embedded PostgreSQL schema element cannot create a temporary relation", DiagnosticCode::InvalidQueryShape);
      if (at("UNLOGGED", item) || at("UNIQUE", item) || at("CONSTRAINT", item)) ++item;
      if (!at("TABLE", item) && !at("VIEW", item) && !at("SEQUENCE", item) &&
          !at("INDEX", item) && !at("TRIGGER", item))
        fail("unsupported PostgreSQL schema element", DiagnosticCode::UnsupportedSyntax);
      element = this->ddl();
      if (element.ddl) {
        const auto &definition = *element.ddl;
        if (definition.object == ObjectKind::Table && element.source)
          fail("PostgreSQL CREATE TABLE AS cannot be embedded in CREATE SCHEMA");
        if (definition.postgresIndexConcurrently)
          fail("an embedded PostgreSQL index cannot be created CONCURRENTLY", DiagnosticCode::InvalidQueryShape);
        checkOwner(definition.object == ObjectKind::Index ? definition.indexedTable : definition.name);
      } else if (element.trigger) checkOwner(element.trigger->target);
    }
    element.range = {start, previous().range.end};
    ns.elements.push_back(storeQuery(std::move(element)));
  }
}

void Parser::postgresAlterNamespace(DdlSyntax &ddl) {
  if (ddl.ifExists) fail("PostgreSQL ALTER DATABASE and ALTER SCHEMA do not accept IF EXISTS");
  const bool schema = ddl.object == ObjectKind::Schema;
  const bool openGauss = context_.options.extension == SqlExtension::OpenGauss;
  if (completionNameAhead() && !schema) nameCompletionProbe_->postgresRoleDatabase = true;
  ddl.name = referencedName(schema ? NameCompletionKind::Schema : NameCompletionKind::None);
  if (ddl.name.size() != 1) fail("PostgreSQL database and schema names are unqualified");
  auto ns = std::make_shared<PgNamespaceSyntax>();
  ns->origin.begin = current().range.begin;
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = {"RENAME TO", "OWNER TO"};
    if (!schema) {
      auto &keys = nameCompletionProbe_->keywords;
      keys.insert(keys.end(), {"SET", "SET TABLESPACE", "RESET"});
      if (!openGauss && context_.options.postgresAtLeast(15)) keys.emplace_back("REFRESH COLLATION VERSION");
      if (openGauss) keys.emplace_back("CONNECTION LIMIT");
    }
  }
  if (eat("RENAME")) {
    expect("TO");
    ns->action = Action::Rename;
    ns->newName = namePart();
    if (schema) {
      const auto &part = *ns->newName;
      const auto name = canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
      if (name.compare(0, 3, "pg_") == 0)
        fail("the PostgreSQL pg_ schema prefix is reserved", DiagnosticCode::InvalidQueryShape);
    }
  } else if (eat("OWNER")) {
    expect("TO");
    ns->action = Action::Owner;
    ns->owner = postgresNamespaceOwner();
  } else if (schema) fail("expected RENAME or OWNER for ALTER SCHEMA");
  else if (at("SET") && at("TABLESPACE", 1)) {
    take();
    take();
    ns->action = Action::Tablespace;
    ns->tablespace = namePart();
  } else if (eat("REFRESH")) {
    if (openGauss) fail("REFRESH COLLATION VERSION is unavailable in the openGauss database grammar",
                        DiagnosticCode::UnsupportedSyntax);
    if (!context_.options.postgresAtLeast(15))
      fail("REFRESH COLLATION VERSION requires PostgreSQL 15 or later", DiagnosticCode::UnsupportedVersion);
    expect("COLLATION");
    expect("VERSION");
    ns->action = Action::RefreshCollation;
  } else if (at("SET") || at("RESET")) {
    ns->action = Action::Configure;
    ns->setting = postgresStoredSetting();
    if (openGauss) {
      const auto *setting = std::get_if<PgRuntimeSetting>(&*ns->setting);
      if (setting && setting->parameter.size() == 1 && setting->parameter.front() == "sql_compatibility")
        fail("openGauss compatibility mode is fixed when the database is created", DiagnosticCode::InvalidQueryShape);
    }
  } else {
    ns->action = Action::Options;
    postgresDatabaseOptions(*ns, true);
    if (ns->options.empty()) fail("expected a database option");
  }
  ns->origin.end = previous().range.end;
  ddl.postgresNamespace = std::move(ns);
}

void Parser::postgresDropDatabase(DdlSyntax &ddl) {
  if (completionNameAhead()) {
    nameCompletionProbe_->postgresRoleDatabase = true;
    if (!ddl.ifExists) nameCompletionProbe_->keywords = {"IF EXISTS"};
  }
  ddl.name.push_back(namePart());
  ddl.names = {ddl.name};
  const auto begin = current().range.begin;
  if (context_.options.extension == SqlExtension::OpenGauss) return;
  if (completionNameAhead() && context_.options.postgresAtLeast(13)) nameCompletionProbe_->keywords = {"WITH (FORCE)"};
  if (!at("WITH") && !at("(")) return;
  if (!context_.options.postgresAtLeast(13))
    fail("DROP DATABASE FORCE requires PostgreSQL 13 or later", DiagnosticCode::UnsupportedVersion);
  eat("WITH");
  expect("(");
  do {
    checkStop(context_);
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"FORCE"};
    expect("FORCE");
  } while (eat(","));
  expect(")");
  auto ns = std::make_shared<PgNamespaceSyntax>();
  ns->action = Action::ForceDrop;
  ns->origin = {begin, previous().range.end};
  ddl.postgresNamespace = std::move(ns);
}

} // namespace navidog::sql::compiler
