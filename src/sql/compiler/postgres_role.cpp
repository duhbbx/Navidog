#include "postgres_role.hpp"
#include "parser.hpp"
#include <algorithm>
#include <charconv>

namespace navidog::sql::compiler {
bool Parser::postgresRoleAhead() const {
  return context_.dialect == Dialect::PostgreSQL && context_.options.extension == SqlExtension::None &&
         (at("CREATE") || at("ALTER") || at("DROP")) &&
         (at("ROLE", 1) || at("GROUP", 1) ||
          (at("USER", 1) && !(at("MAPPING", 2) && at("FOR", 3))));
}

Statement Parser::postgresRoleStatement() {
  using Action = PgRoleAction;
  using Kind = PgRoleReferenceKind;
  using Membership = PgRoleMembership;
  Statement result;
  result.kind = StatementKind::PostgresRole;
  auto role = std::make_shared<PgRoleSyntax>();
  result.postgresRole = role;
  const auto start = current().range.begin;
  if (eat("CREATE")) role->action = Action::Create;
  else if (eat("DROP")) role->action = Action::Drop;
  else {
    expect("ALTER");
    role->action = Action::Alter;
  }
  if (eat("USER")) role->spelling = PgRoleSpelling::User;
  else if (eat("GROUP")) role->spelling = PgRoleSpelling::Group;
  else expect("ROLE");

  const auto diagnose = [&](SourceRange range, const char *message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, range, message});
  };
  const auto choices = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto principal = [&](bool suggestions, bool special) {
    const auto origin = current().range.begin;
    BasicPgRoleReference<NamePart> ref;
    if (completionNameAhead()) {
      nameCompletionProbe_->postgresRoleName = suggestions;
      if (special) choices({"CURRENT_ROLE", "CURRENT_USER", "SESSION_USER"});
    }
    if (eat("PUBLIC")) ref.kind = Kind::Public;
    else if (eat("CURRENT_ROLE")) ref.kind = Kind::CurrentRole;
    else if (eat("CURRENT_USER")) ref.kind = Kind::CurrentUser;
    else if (eat("SESSION_USER")) ref.kind = Kind::SessionUser;
    else ref.name = namePart();
    ref.origin = {origin, previous().range.end};
    if (ref.kind == Kind::Public || (!special && ref.kind != Kind::Named))
      diagnose(ref.origin, "this PostgreSQL role operation requires a named role");
    return ref;
  };
  const auto list = [&](auto &roles, bool special) {
    do {
      if (roles.size() >= std::min<std::size_t>(256, context_.options.limits.columnsPerQuery))
        fail("PostgreSQL role list exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
      roles.push_back(principal(true, special));
    } while (eat(","));
  };
  const auto integer = [&] {
    const bool negative = eat("-");
    if (!negative) eat("+");
    if (current().kind != TokenKind::Number) fail("expected an integer role option");
    const auto &digits = current().value;
    std::int32_t value = 0;
    const auto parsed = std::from_chars(digits.data(), digits.data() + digits.size(), value);
    if (parsed.ec != std::errc{} || parsed.ptr != digits.data() + digits.size())
      fail("expected a 32-bit integer role option");
    take();
    return negative ? -value : value;
  };
  const auto string = [&](const char *clause) {
    if (current().kind != TokenKind::String)
      fail(std::string(clause) + " requires a PostgreSQL string literal");
    return take().value;
  };
  const auto roleSetting = [&]() -> PgRoleSetting {
    if (nameCompletionProbe_ && cursor_ + 1 < tokens_.size() &&
        tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset)
      nameCompletionProbe_->postgresRoleParameter = true;
    if (at("SET")) {
      if (at("LOCAL", 1) || (at("SESSION", 1) && !at("AUTHORIZATION", 2)))
        fail("ALTER ROLE stores defaults and does not accept SET LOCAL or SET SESSION");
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
        expect("CURRENT");
        return setting;
      }
    }
    if (!at("SET") && !at("RESET")) fail("expected SET or RESET for a PostgreSQL role default");
    auto setting = sessionStatement();
    if (setting.postgresSearchPath) return *setting.postgresSearchPath;
    return *setting.postgresRuntimeSetting;
  };

  if (role->action == Action::Drop) {
    choices({"IF EXISTS"});
    role->ifExists = eat("IF");
    if (role->ifExists) expect("EXISTS");
    list(role->targets, false);
  } else {
    const bool create = role->action == Action::Create;
    const bool group = role->spelling == PgRoleSpelling::Group;
    role->all = !create && !group && eat("ALL");
    if (!role->all) role->targets.push_back(principal(!create, !create && !group));
    if (!create && !role->all && eat("RENAME")) {
      if (role->targets.front().kind != Kind::Named)
        diagnose(role->targets.front().origin, "RENAME requires the written name of a PostgreSQL role");
      expect("TO");
      role->newName = namePart();
      role->action = Action::Rename;
    } else if (!create && group) {
      if (eat("ADD")) role->action = Action::AddMembers;
      else if (eat("DROP")) role->action = Action::DropMembers;
      else fail("expected ADD USER, DROP USER or RENAME for ALTER GROUP");
      expect("USER");
      list(role->members, true);
    } else if (!create && (role->all || at("IN") || at("SET") || at("RESET"))) {
      role->action = Action::Configure;
      if (eat("IN")) {
        expect("DATABASE");
        if (completionNameAhead()) nameCompletionProbe_->postgresRoleDatabase = true;
        role->database = namePart();
      }
      role->setting = roleSetting();
    } else {
      eat("WITH");
      while (!at(";") && current().kind != TokenKind::End) {
        if (completionNameAhead()) {
          auto &keywords = nameCompletionProbe_->keywords;
          keywords = {"CONNECTION LIMIT", "PASSWORD", "ENCRYPTED PASSWORD", "VALID UNTIL"};
          for (const auto &flag : postgresRoleFlags) {
            keywords.emplace_back(flag.enabled);
            keywords.emplace_back(flag.disabled);
          }
          if (create) keywords.insert(keywords.end(), {"IN ROLE", "ROLE", "ADMIN", "SYSID"});
          else keywords.insert(keywords.end(), {"RENAME TO", "IN DATABASE", "SET", "RESET"});
        }
        const auto flag = std::find_if(postgresRoleFlags.begin(), postgresRoleFlags.end(),
            [&](const auto &entry) { return at(entry.enabled) || at(entry.disabled); });
        if (flag != postgresRoleFlags.end()) {
          if (std::any_of(role->flags.begin(), role->flags.end(),
              [&](const auto &previous) { return previous.first == flag->kind; }))
            fail("conflicting or redundant PostgreSQL role attribute");
          role->flags.emplace_back(flag->kind, at(flag->enabled));
          take();
        } else if (eat("CONNECTION")) {
          if (role->connectionLimit) fail("duplicate PostgreSQL connection limit");
          expect("LIMIT");
          const auto origin = current().range.begin;
          role->connectionLimit = integer();
          if (*role->connectionLimit < -1)
            diagnose({origin, previous().range.end}, "PostgreSQL role connection limit must be -1 or nonnegative");
        } else if (at("PASSWORD") || at("ENCRYPTED") || at("UNENCRYPTED")) {
          if (role->password) fail("duplicate PostgreSQL password option");
          if (at("UNENCRYPTED")) fail("PostgreSQL does not support UNENCRYPTED PASSWORD", DiagnosticCode::UnsupportedSyntax);
          auto &password = role->password.emplace();
          password.encrypted = eat("ENCRYPTED");
          expect("PASSWORD");
          if (password.encrypted || !eat("NULL")) password.value = string("PASSWORD");
        } else if (eat("VALID")) {
          if (role->validUntil) fail("duplicate PostgreSQL role expiry");
          expect("UNTIL");
          role->validUntil = string("VALID UNTIL");
        } else if (create && eat("SYSID")) {
          if (role->sysid) fail("duplicate PostgreSQL SYSID option");
          role->sysid = integer();
        } else if (create && (at("IN") || at("ROLE") || at("ADMIN"))) {
          Membership kind;
          if (eat("IN")) {
            if (!eat("GROUP")) expect("ROLE");
            kind = Membership::InRole;
          } else {
            kind = eat("ADMIN") ? Membership::Administrators : Membership::Members;
            if (kind == Membership::Members) expect("ROLE");
          }
          if (std::any_of(role->membership.begin(), role->membership.end(),
              [&](const auto &entry) { return entry.kind == kind; }))
            fail("conflicting or redundant PostgreSQL role membership option");
          auto &entry = role->membership.emplace_back();
          entry.kind = kind;
          list(entry.roles, true);
        } else {
          fail("expected a PostgreSQL role attribute");
        }
      }
    }
  }
  role->origin = {start, previous().range.end};
  return result;
}

ModelPgRole lowerPostgresRole(Compilation &c, const PgRoleSyntax &syntax) {
  using Action = PgRoleAction;
  ModelPgRole role;
  role.action = syntax.action;
  role.spelling = syntax.spelling;
  role.flags = syntax.flags;
  role.connectionLimit = syntax.connectionLimit;
  role.sysid = syntax.sysid;
  role.password = syntax.password;
  role.validUntil = syntax.validUntil;
  role.setting = syntax.setting;
  role.ifExists = syntax.ifExists;
  role.all = syntax.all;
  role.origin = syntax.origin;
  const auto name = [&](const NamePart &part) {
    return canonicalIdentifier(c.dialect, c.ast.identifier(part.identifier), part.quoted);
  };
  const auto newRoleName = [&](const NamePart &part) {
    auto spelling = name(part);
    if (spelling == "public" || spelling.rfind("pg_", 0) == 0)
      c.report(DiagnosticCode::InvalidQueryShape, part.range, "reserved PostgreSQL role name: " + spelling);
    return spelling;
  };
  const auto references = [&](const auto &source, auto &target) {
    for (const auto &reference : source) {
      checkStop(c);
      target.push_back({reference.kind, reference.name ? std::optional<std::string>(name(*reference.name))
                                                        : std::nullopt, reference.origin});
    }
  };
  references(syntax.targets, role.targets);
  references(syntax.members, role.members);
  if (role.action == Action::Create && !syntax.targets.empty() && syntax.targets.front().name)
    role.targets.front().name = newRoleName(*syntax.targets.front().name);
  if (syntax.newName) role.newName = newRoleName(*syntax.newName);
  if (syntax.database) role.database = name(*syntax.database);
  for (const auto &membership : syntax.membership) {
    auto &target = role.membership.emplace_back();
    target.kind = membership.kind;
    references(membership.roles, target.roles);
    for (const auto &member : target.roles)
      if (!role.targets.empty() && member.name && member.name == role.targets.front().name)
        c.report(DiagnosticCode::InvalidQueryShape, member.origin, "a PostgreSQL role cannot be a member of itself");
  }
  return role;
}
} // namespace navidog::sql::compiler
