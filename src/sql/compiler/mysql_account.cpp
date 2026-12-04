#include "parser.hpp"
#include <algorithm>
#include <charconv>
#include <set>

namespace navidog::sql::compiler {
namespace {
using Action = MySqlAccountAction;
using Method = MySqlAuthenticationMethod;
using Tls = MySqlTlsRequirement;
using Resource = MySqlAccountResource;
using Policy = MySqlPasswordPolicy;
using Value = MySqlPolicyValue;
using FactorAction = MySqlFactorAction;

constexpr std::pair<std::string_view, Resource> resourceOptions[] = {
    {"MAX_QUERIES_PER_HOUR", Resource::QueriesPerHour}, {"MAX_UPDATES_PER_HOUR", Resource::UpdatesPerHour},
    {"MAX_CONNECTIONS_PER_HOUR", Resource::ConnectionsPerHour}, {"MAX_USER_CONNECTIONS", Resource::UserConnections}};
} // namespace

bool Parser::mySqlAccountAhead() const {
  if (context_.dialect != Dialect::MySQL || context_.options.extension != SqlExtension::None) return false;
  if (at("SET")) return at("PASSWORD", 1);
  if (at("CREATE") || at("DROP")) return at("USER", 1) || at("ROLE", 1);
  return (at("ALTER") || at("RENAME")) && at("USER", 1);
}

Statement Parser::mySqlAccountStatement() {
  auto command = std::make_shared<MySqlAccountManagement>();
  Statement result;
  result.kind = StatementKind::MySqlAccount;
  result.mySqlAccount = command;
  command->atomic = context_.options.mySqlAtLeast(8, 0, 11);
  if (nameCompletionProbe_) nameCompletionProbe_->mySqlAccountManagement = true;
  const auto choices = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead())
      for (const auto word : words)
        if (std::find(nameCompletionProbe_->keywords.begin(), nameCompletionProbe_->keywords.end(), word) ==
            nameCompletionProbe_->keywords.end()) nameCompletionProbe_->keywords.emplace_back(word);
  };
  const auto diagnose = [&](DiagnosticCode code, SourceRange range, std::string message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({code, range, std::move(message)});
  };
  const auto version = [&](int patch, const char *message) {
    if (!context_.options.mySqlAtLeast(8, 0, patch))
      diagnose(DiagnosticCode::UnsupportedVersion, previous().range, message);
  };
  const auto limited = [&](std::size_t size) {
    if (size >= std::min<std::size_t>(256, context_.options.limits.columnsPerQuery))
      fail("MySQL account list exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
  };
  const auto string = [&]() {
    if (current().kind != TokenKind::String) fail("expected a quoted MySQL account option value");
    return take().value;
  };
  const auto credential = [&](bool &binary) {
    const auto &token = current();
    if (token.kind == TokenKind::BinaryLiteral && !token.value.empty() &&
        (token.value.front() == 'X' || token.value.front() == 'x' || token.value.rfind("0x", 0) == 0)) {
      binary = true;
      return take().value;
    }
    return string();
  };
  const auto count = [&]() {
    const auto token = current();
    std::uint64_t number = 0;
    const auto end = token.value.data() + token.value.size();
    const auto parsed = std::from_chars(token.value.data(), end, number);
    if (token.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end)
      fail("expected an unsigned MySQL account option number");
    take();
    return number;
  };
  const auto passwordChangeOptions = [&](MySqlAuthentication &auth) {
    if (context_.options.mySqlAtLeast(8, 0, 13)) choices({"REPLACE"});
    if (context_.options.mySqlAtLeast(8, 0, 14)) choices({"RETAIN CURRENT PASSWORD"});
    if (eat("REPLACE")) {
      version(13, "account password verification requires MySQL 8.0.13 or later");
      auth.priorPassword = string();
    }
    if (eat("RETAIN")) {
      version(14, "dual account passwords require MySQL 8.0.14 or later");
      expect("CURRENT");
      expect("PASSWORD");
      auth.retainPassword = true;
    }
  };
  if (eat("SET")) {
    expect("PASSWORD");
    command->action = Action::SetPassword;
    auto &target = command->targets.emplace_back();
    choices({"FOR"});
    if (eat("FOR")) {
      choices({"CURRENT_USER"});
      noteReferencedName(NameCompletionKind::MySqlAccount);
      target.account = mySqlRoleAccount(true);
      command->explicitPasswordAccount = true;
    } else target.account.currentUser = true;
    auto &auth = target.authentication.emplace_back();
    auth.origin.begin = current().range.begin;
    if (context_.options.mySqlAtLeast(8, 0, 18)) choices({"TO RANDOM"});
    if (eat("TO")) {
      expect("RANDOM");
      version(18, "random account passwords require MySQL 8.0.18 or later");
      auth.method = Method::RandomPassword;
    } else {
      expect("=");
      if (eat("PASSWORD")) {
        if (command->atomic)
          diagnose(DiagnosticCode::UnsupportedVersion, previous().range,
                   "PASSWORD() credential hashing is available only with the legacy MySQL 5.7 grammar");
        expect("(");
        auth.method = Method::LegacyPasswordFunction;
        auth.credential = string();
        expect(")");
      } else {
        auth.method = Method::Password;
        auth.credential = string();
      }
    }
    passwordChangeOptions(auth);
    auth.origin.end = previous().range.end;
    return result;
  }
  const bool create = eat("CREATE"), alter = !create && eat("ALTER");
  const bool drop = !create && !alter && eat("DROP");
  if (!create && !alter && !drop) expect("RENAME");
  const bool role = (create || drop) && eat("ROLE");
  if (!role) expect("USER");
  command->action = create ? (role ? Action::CreateRole : Action::CreateUser)
      : alter ? Action::AlterUser : drop ? (role ? Action::DropRole : Action::DropUser) : Action::RenameUser;
  if (role) version(11, "CREATE and DROP ROLE require MySQL 8.0 or later");
  if (command->action != Action::RenameUser) {
    choices(create ? std::initializer_list<const char *>{"IF NOT EXISTS"} :
                     std::initializer_list<const char *>{"IF EXISTS"});
    if (eat("IF")) {
      if (create) expect("NOT");
      expect("EXISTS");
      command->guarded = true;
    }
  }
  const auto authentication = [&](bool modifyPrimary, bool initial) {
    MySqlAuthentication auth;
    auth.origin.begin = current().range.begin;
    expect("IDENTIFIED");
    choices({"BY", "WITH"});
    if (eat("WITH")) {
      choices({"sha256_password"});
      if (context_.options.mySqlAtLeast(8, 0, 11)) choices({"caching_sha2_password"});
      if (context_.options.mySqlVersion && !context_.options.mySqlAtLeast(8, 4)) choices({"mysql_native_password"});
      if (!nameToken() && current().kind != TokenKind::String)
        fail("expected a MySQL authentication plugin name");
      const auto plugin = take();
      if (plugin.kind != TokenKind::String) context_.identifierRanges.push_back(plugin.range);
      auth.plugin = plugin.value;
      auth.pluginOrigin = plugin.range;
      const auto pluginName = asciiUpper(plugin.value);
      if (pluginName == "CACHING_SHA2_PASSWORD")
        version(11, "caching_sha2_password requires MySQL 8.0 or later");
      if (context_.options.mySqlVersion && context_.options.mySqlAtLeast(9, 0) &&
          pluginName == "MYSQL_NATIVE_PASSWORD")
        diagnose(DiagnosticCode::UnsupportedVersion, plugin.range,
                 "mysql_native_password was removed in MySQL 9.0");
      choices(initial ? std::initializer_list<const char *>{"AS"} :
                        std::initializer_list<const char *>{"BY", "AS"});
    }
    if (eat("BY")) {
      if (initial && auth.plugin) fail("initial authentication with a plugin requires AS");
      if (context_.options.mySqlAtLeast(8, 0, 18)) choices({"RANDOM PASSWORD"});
      if (eat("RANDOM")) {
        expect("PASSWORD");
        version(18, "random account passwords require MySQL 8.0.18 or later");
        auth.method = Method::RandomPassword;
      } else if (create && !initial && !auth.plugin && eat("PASSWORD")) {
        if (!context_.options.mySqlVersion || context_.options.mySqlAtLeast(8, 0))
          diagnose(DiagnosticCode::UnsupportedVersion, previous().range,
                   "IDENTIFIED BY PASSWORD is available only with the legacy MySQL 5.7 grammar");
        auth.method = Method::LegacyHash;
        auth.credential = string();
      } else {
        auth.method = Method::Password;
        auth.credential = string();
      }
    } else if (auth.plugin && eat("AS")) {
      auth.method = Method::PluginCredential;
      auth.credential = credential(auth.binaryCredential);
    } else if (!auth.plugin || initial) {
      fail("expected BY for a password or AS for a plugin credential");
    }
    if (modifyPrimary && (auth.method == Method::Password || auth.method == Method::RandomPassword))
      passwordChangeOptions(auth);
    auth.origin.end = previous().range.end;
    return auth;
  };
  const auto factorNumber = [&]() {
    const auto number = count();
    if (number != 2 && number != 3)
      diagnose(DiagnosticCode::InvalidQueryShape, previous().range, "MySQL factor changes apply to factor 2 or 3");
    expect("FACTOR");
    return number == 3 ? 3u : 2u;
  };
  do {
    limited(command->targets.size());
    auto &target = command->targets.emplace_back();
    if (!role) choices({"CURRENT_USER"});
    if (alter && at("USER") && at("(", 1) && at(")", 2)) {
      target.account.range.begin = take().range.begin;
      expect("(");
      expect(")");
      target.account.range.end = previous().range.end;
      target.currentSessionFunction = true;
    } else {
      if (!create) noteReferencedName(NameCompletionKind::MySqlAccount);
      target.account = mySqlRoleAccount(!role);
    }
    if (command->action == Action::RenameUser) {
      choices({"TO"});
      expect("TO");
      choices({"CURRENT_USER"});
      target.renameTo = mySqlRoleAccount(true);
    } else if (!role && (create || alter)) {
      choices(alter ? std::initializer_list<const char *>{"IDENTIFIED", "DISCARD OLD PASSWORD", "DEFAULT ROLE",
                                                        "REQUIRE", "WITH", "PASSWORD", "ACCOUNT"} :
                      std::initializer_list<const char *>{"IDENTIFIED", "DEFAULT ROLE", "REQUIRE", "WITH", "PASSWORD", "ACCOUNT"});
      if (alter && context_.options.mySqlAtLeast(8, 0, 27))
        choices({"ADD 2 FACTOR", "MODIFY 2 FACTOR", "DROP 2 FACTOR", "2 FACTOR", "3 FACTOR"});
      if (at("IDENTIFIED")) {
        target.authentication.push_back(authentication(alter, false));
        while (create && eat("AND")) {
          version(27, "multifactor authentication requires MySQL 8.0.27 or later");
          if (target.authentication.size() >= 3) fail("MySQL permits at most three authentication factors");
          target.authentication.push_back(authentication(false, false));
          if (target.authentication.back().method == Method::LegacyHash)
            fail("additional authentication factors cannot use IDENTIFIED BY PASSWORD");
        }
        if (create && eat("INITIAL")) {
          version(27, "initial authentication requires MySQL 8.0.27 or later");
          if (target.authentication.size() != 1 || target.authentication.front().method != Method::Plugin)
            fail("initial authentication requires one primary authentication plugin");
          expect("AUTHENTICATION");
          target.initialAuthentication = authentication(false, true);
        }
      } else if (alter && eat("DISCARD")) {
        version(14, "dual account passwords require MySQL 8.0.14 or later");
        const auto begin = previous().range.begin;
        expect("OLD");
        expect("PASSWORD");
        auto &auth = target.authentication.emplace_back();
        auth.method = Method::DiscardOldPassword;
        auth.origin = {begin, previous().range.end};
      } else if (alter && current().kind == TokenKind::Number) {
        const auto factor = factorNumber();
        version(27, "authentication registration requires MySQL 8.0.27 or later");
        choices({"INITIATE REGISTRATION", "FINISH REGISTRATION", "UNREGISTER"});
        MySqlFactorChange registration{FactorAction::Unregister, factor, {}, {}};
        if (eat("INITIATE")) {
          expect("REGISTRATION");
          registration.action = FactorAction::InitiateRegistration;
        } else if (eat("FINISH")) {
          expect("REGISTRATION");
          expect("SET");
          expect("CHALLENGE_RESPONSE");
          expect("AS");
          registration.action = FactorAction::FinishRegistration;
          registration.challengeResponse = credential(registration.binaryChallenge);
        } else expect("UNREGISTER");
        if (command->targets.size() != 1) fail("authentication registration requires a single MySQL account");
        target.factorChanges.push_back(std::move(registration));
        return result;
      } else if (alter && (at("ADD") || at("MODIFY") || at("DROP"))) {
        const auto operation = asciiUpper(take().value);
        version(27, "multifactor account changes require MySQL 8.0.27 or later");
        const auto action = operation == "ADD" ? FactorAction::Add :
                            operation == "MODIFY" ? FactorAction::Modify : FactorAction::Drop;
        do {
          if (target.factorChanges.size() >= 2) fail("MySQL permits at most two changes to secondary factors");
          MySqlFactorChange change{action, factorNumber(), {}, {}};
          if (action != FactorAction::Drop) change.authentication = authentication(false, false);
          target.factorChanges.push_back(std::move(change));
        } while (eat(operation));
      }
    }
    if (target.currentSessionFunction) {
      if (command->targets.size() != 1 || target.authentication.size() != 1)
        fail("ALTER USER USER() requires one password operation");
      const auto &auth = target.authentication.front();
      if (auth.plugin || (auth.method != Method::Password && auth.method != Method::RandomPassword &&
                          auth.method != Method::DiscardOldPassword))
        fail("ALTER USER USER() accepts a password change or DISCARD OLD PASSWORD");
      return result;
    }
  } while (eat(","));
  if (role || drop || command->action == Action::RenameUser) return result;

  if (eat("DEFAULT")) {
    expect("ROLE");
    version(11, "default roles require MySQL 8.0 or later");
    if (alter && (command->targets.size() != 1 || !command->targets.front().authentication.empty() ||
                  !command->targets.front().factorChanges.empty()))
      fail("ALTER USER DEFAULT ROLE accepts one account and no authentication clause");
    if (alter && eat("NONE")) command->defaultRoleMode = RoleMode::None;
    else if (alter && eat("ALL")) command->defaultRoleMode = RoleMode::All;
    else {
      command->defaultRoleMode = RoleMode::Named;
      do {
        limited(command->defaultRoles.size());
        noteReferencedName(NameCompletionKind::MySqlAccount);
        command->defaultRoles.push_back(mySqlRoleAccount());
      } while (eat(","));
    }
    if (alter) return result;
  }
  if (eat("REQUIRE")) {
    choices({"NONE", "SSL", "X509", "CIPHER", "ISSUER", "SUBJECT"});
    if (eat("NONE")) command->tls.push_back({Tls::None, {}});
    else if (eat("SSL")) command->tls.push_back({Tls::Ssl, {}});
    else if (eat("X509")) command->tls.push_back({Tls::X509, {}});
    else {
      std::set<Tls> seen;
      for (;;) {
        const auto origin = current().range;
        Tls value;
        if (eat("CIPHER")) value = Tls::Cipher;
        else if (eat("ISSUER")) value = Tls::Issuer;
        else if (eat("SUBJECT")) value = Tls::Subject;
        else fail("expected a MySQL TLS certificate requirement");
        command->tls.push_back({value, string()});
        if (!seen.insert(value).second)
          diagnose(DiagnosticCode::InvalidQueryShape, origin, "duplicate MySQL TLS certificate requirement");
        if (!eat("AND") && !at("CIPHER") && !at("ISSUER") && !at("SUBJECT")) break;
      }
    }
  }
  if (eat("WITH")) {
    do {
      limited(command->resources.size());
      choices({"MAX_QUERIES_PER_HOUR", "MAX_UPDATES_PER_HOUR", "MAX_CONNECTIONS_PER_HOUR", "MAX_USER_CONNECTIONS"});
      const auto found = std::find_if(std::begin(resourceOptions), std::end(resourceOptions),
                                     [&](const auto &entry) { return at(entry.first); });
      if (found == std::end(resourceOptions)) {
        if (command->resources.empty()) fail("expected a MySQL account resource limit after WITH");
        break;
      }
      take();
      command->resources.push_back({found->second, count()});
    } while (true);
  }
  while (at("PASSWORD") || at("FAILED_LOGIN_ATTEMPTS") || at("PASSWORD_LOCK_TIME") || at("ACCOUNT")) {
    limited(command->passwordPolicy.size());
    auto &rule = command->passwordPolicy.emplace_back();
    const auto numeric = [&] {
      if (eat("DEFAULT")) rule.value = Value::Default;
      else {
        rule.value = Value::Count;
        rule.count = count();
      }
    };
    if (eat("ACCOUNT")) {
      rule.kind = Policy::AccountLock;
      choices({"LOCK", "UNLOCK"});
      if (eat("LOCK")) rule.value = Value::Lock;
      else {
        expect("UNLOCK");
        rule.value = Value::Unlock;
      }
    } else if (eat("FAILED_LOGIN_ATTEMPTS")) {
      version(19, "failed-login tracking requires MySQL 8.0.19 or later");
      rule = {Policy::FailedLoginAttempts, Value::Count, count()};
      if (rule.count > 32767)
        diagnose(DiagnosticCode::InvalidQueryShape, previous().range, "FAILED_LOGIN_ATTEMPTS must be between 0 and 32767");
    } else if (eat("PASSWORD_LOCK_TIME")) {
      version(19, "failed-login locking requires MySQL 8.0.19 or later");
      rule.kind = Policy::LockTime;
      if (eat("UNBOUNDED")) rule.value = Value::Unbounded;
      else {
        rule.value = Value::Count;
        rule.count = count();
        if (rule.count > 32767)
          diagnose(DiagnosticCode::InvalidQueryShape, previous().range, "PASSWORD_LOCK_TIME must be between 0 and 32767");
      }
    } else {
      expect("PASSWORD");
      choices({"EXPIRE", "HISTORY", "REUSE INTERVAL", "REQUIRE CURRENT"});
      if (eat("EXPIRE")) {
        rule.kind = Policy::Expire;
        if (eat("NEVER")) rule.value = Value::Never;
        else if (eat("DEFAULT")) rule.value = Value::Default;
        else if (eat("INTERVAL")) {
          rule.value = Value::Count;
          rule.count = count();
          if (rule.count == 0 || rule.count > 65535)
            diagnose(DiagnosticCode::InvalidQueryShape, previous().range,
                     "password expiration interval must be between 1 and 65535 days");
          expect("DAY");
        }
      } else if (eat("HISTORY")) {
        version(11, "password history requires MySQL 8.0 or later");
        rule.kind = Policy::History;
        numeric();
      } else if (eat("REUSE")) {
        version(11, "password reuse policy requires MySQL 8.0 or later");
        expect("INTERVAL");
        rule.kind = Policy::ReuseInterval;
        numeric();
        if (rule.value == Value::Count) expect("DAY");
      } else {
        expect("REQUIRE");
        expect("CURRENT");
        version(13, "requiring an existing password needs MySQL 8.0.13 or later");
        rule.kind = Policy::RequireCurrent;
        if (eat("DEFAULT")) rule.value = Value::Default;
        else if (eat("OPTIONAL")) rule.value = Value::Optional;
      }
    }
  }
  choices({"COMMENT", "ATTRIBUTE"});
  if (eat("COMMENT")) {
    version(21, "account comments require MySQL 8.0.21 or later");
    command->comment = string();
  } else if (eat("ATTRIBUTE")) {
    version(21, "account attributes require MySQL 8.0.21 or later");
    command->attribute = string();
    const auto first = command->attribute->find_first_not_of(" \t\r\n");
    if (first == std::string::npos || command->attribute->at(first) != '{' || !possibleJsonLiteral(*command->attribute))
      diagnose(DiagnosticCode::InvalidQueryShape, previous().range, "MySQL account ATTRIBUTE must be a JSON object");
  }
  return result;
}
} // namespace navidog::sql::compiler
