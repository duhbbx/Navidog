#include "postgres_subscription.hpp"
#include "frontends/frontends.hpp"
#include "postgres_maintenance.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <cstdlib>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {
using Action = PgSubscriptionAction;
using Option = PgSubscriptionOption;
enum class Value { Boolean, Slot, SyncCommit, Streaming, Origin, Integer, Duration };
enum OptionUse { Creation = 1, Change = 2, EditPublications = 4, RefreshPublications = 8 };
struct Definition {
  constexpr Definition(Option option, std::string_view name, int since, int uses, Value value = Value::Boolean)
      : option(option), name(name), since(since), uses(uses), value(value) {}
  Option option;
  std::string_view name;
  int since;
  int uses;
  Value value;
};
constexpr std::array options{
    Definition{Option::Connect, "connect", 10, Creation},
    Definition{Option::CreateSlot, "create_slot", 10, Creation},
    Definition{Option::Enabled, "enabled", 10, Creation},
    Definition{Option::CopyData, "copy_data", 10, Creation | EditPublications | RefreshPublications},
    Definition{Option::SlotName, "slot_name", 10, Creation | Change, Value::Slot},
    Definition{Option::SynchronousCommit, "synchronous_commit", 10, Creation | Change, Value::SyncCommit},
    Definition{Option::Binary, "binary", 14, Creation | Change},
    Definition{Option::Streaming, "streaming", 14, Creation | Change, Value::Streaming},
    Definition{Option::TwoPhase, "two_phase", 15, Creation | Change},
    Definition{Option::DisableOnError, "disable_on_error", 15, Creation | Change},
    Definition{Option::PasswordRequired, "password_required", 16, Creation | Change},
    Definition{Option::RunAsOwner, "run_as_owner", 16, Creation | Change},
    Definition{Option::Origin, "origin", 16, Creation | Change, Value::Origin},
    Definition{Option::Failover, "failover", 17, Creation | Change},
    Definition{Option::RetainDeadTuples, "retain_dead_tuples", 19, Creation | Change},
    Definition{Option::MaxRetentionDuration, "max_retention_duration", 19, Creation | Change, Value::Integer},
    Definition{Option::WalReceiverTimeout, "wal_receiver_timeout", 19, Creation | Change, Value::Duration},
    Definition{Option::Refresh, "refresh", 10, EditPublications},
};

int optionUse(Action action) {
  switch (action) {
  case Action::Create: return Creation;
  case Action::SetOptions: return Change;
  case Action::SetPublications: case Action::AddPublications: case Action::DropPublications: return EditPublications;
  case Action::RefreshPublications: return RefreshPublications;
  default: return 0;
  }
}
int optionVersion(const Definition &definition, Action action) {
  return definition.option == Option::TwoPhase && action == Action::SetOptions ? 19 : definition.since;
}
bool validSlotName(std::string_view name) {
  return !name.empty() && name.size() <= 63 &&
      std::all_of(name.begin(), name.end(), [](char c) {
        return (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') || c == '_';
      });
}
bool inheritedTimeout(const std::string &text) {
  char *end = nullptr;
  if (text.find('\0') != std::string::npos || std::strtol(text.c_str(), &end, 0) != -1) return false;
  return std::string_view(end).find_first_not_of(" \t\r\n\v\f") == std::string_view::npos;
}
const PgSubscriptionSetting *setting(const ModelPgSubscription &subscription, Option option) {
  const auto found = std::find_if(subscription.settings.begin(), subscription.settings.end(),
      [&](const auto &value) { return value.option == option; });
  return found == subscription.settings.end() ? nullptr : &*found;
}
} // namespace

std::string_view pgSubscriptionOptionName(PgSubscriptionOption option) {
  const auto found = std::find_if(options.begin(), options.end(),
      [&](const auto &value) { return value.option == option; });
  return found == options.end() ? std::string_view{} : found->name;
}
std::string_view pgSubscriptionActionName(PgSubscriptionAction action) {
  switch (action) {
  case Action::Create: return "CREATE";
  case Action::Drop: return "DROP";
  case Action::Connection: return "CONNECTION";
  case Action::Server: return "SERVER";
  case Action::SetPublications: return "SET PUBLICATION";
  case Action::AddPublications: return "ADD PUBLICATION";
  case Action::DropPublications: return "DROP PUBLICATION";
  case Action::RefreshPublications: return "REFRESH PUBLICATION";
  case Action::RefreshSequences: return "REFRESH SEQUENCES";
  case Action::SetOptions: return "SET";
  case Action::Enable: return "ENABLE";
  case Action::Disable: return "DISABLE";
  case Action::Skip: return "SKIP";
  case Action::Owner: return "OWNER TO";
  case Action::Rename: return "RENAME TO";
  }
  return {};
}

std::optional<bool> pgSubscriptionBoolean(const ModelPgSubscription &subscription, PgSubscriptionOption option) {
  if (const auto *entry = setting(subscription, option))
    if (const auto *value = std::get_if<bool>(&entry->value)) return *value;
  return {};
}
std::optional<std::string_view> pgSubscriptionText(const ModelPgSubscription &subscription, PgSubscriptionOption option) {
  if (const auto *entry = setting(subscription, option))
    if (const auto *value = std::get_if<std::string>(&entry->value)) return *value;
  return {};
}
bool pgSubscriptionRefreshes(const ModelPgSubscription &subscription) {
  return subscription.action == Action::RefreshPublications ||
      (optionUse(subscription.action) == EditPublications && pgSubscriptionBoolean(subscription, Option::Refresh).value_or(true));
}
TransactionEffect pgSubscriptionEffect(const ModelPgSubscription &subscription) {
  const auto flag = [&](Option option) { return pgSubscriptionBoolean(subscription, option); };
  const auto action = subscription.action;
  const bool slotCreation = action == Action::Create && flag(Option::Connect) != false && flag(Option::CreateSlot) != false;
  const bool externalOptionChange = action == Action::SetOptions &&
      (flag(Option::Failover).has_value() || flag(Option::TwoPhase) == false);
  return slotCreation || pgSubscriptionRefreshes(subscription) || externalOptionChange
      ? TransactionEffect::ForbiddenInTransaction : TransactionEffect::TransactionalDdl;
}

Statement Parser::postgresSubscriptionStatement() {
  fail("subscription DDL requires the native PostgreSQL frontend", DiagnosticCode::UnsupportedSyntax);
}

Statement PostgreSQLParser::postgresSubscriptionStatement() {
  const auto begin = current().range.begin;
  if (!context_.options.postgresAtLeast(10))
    fail("logical replication subscriptions require PostgreSQL 10 or later", DiagnosticCode::UnsupportedVersion);
  const bool create = eat("CREATE");
  const bool drop = !create && eat("DROP");
  if (!create && !drop) expect("ALTER");
  expect("SUBSCRIPTION");
  Statement statement;
  statement.kind = StatementKind::PostgresSubscription;
  auto subscription = std::make_shared<PgSubscriptionSyntax>();
  statement.postgresSubscription = subscription;
  const auto suggest = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  if (drop) {
    suggest({"IF EXISTS"});
    if (eat("IF")) {
      expect("EXISTS");
      subscription->ifExists = true;
    }
  }
  if (!create && completionNameAhead()) nameCompletionProbe_->postgresReplicationObject = CatalogObjectKind::Subscription;
  subscription->name = namePart();
  subscription->nameOrigin = subscription->name.range;
  const auto connection = [&] {
    expect("CONNECTION");
    if (current().kind != TokenKind::String) fail("expected a quoted PostgreSQL subscription connection string");
    auto value = take();
    subscription->connectionOrigin = value.range;
    subscription->connection = std::move(value.value);
  };
  const auto server = [&] {
    if (!context_.options.postgresAtLeast(19))
      fail("subscription SERVER requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
    expect("SERVER");
    subscription->server = namePart();
  };
  if (create) {
    suggest({"CONNECTION"});
    if (completionNameAhead() && context_.options.postgresAtLeast(19)) nameCompletionProbe_->keywords.emplace_back("SERVER");
    if (at("SERVER")) server();
    else connection();
    suggest({"PUBLICATION"});
    subscriptionPublications(*subscription);
  } else if (drop) {
    subscription->action = Action::Drop;
    suggest({"CASCADE", "RESTRICT"});
    if (eat("CASCADE")) subscription->dropBehavior = DropBehavior::Cascade;
    else if (eat("RESTRICT")) subscription->dropBehavior = DropBehavior::Restrict;
  } else {
    suggest({"CONNECTION", "SET PUBLICATION", "SET", "REFRESH PUBLICATION", "ENABLE", "DISABLE", "OWNER TO", "RENAME TO"});
    if (completionNameAhead()) {
      auto &words = nameCompletionProbe_->keywords;
      if (context_.options.postgresAtLeast(14)) words.insert(words.end(), {"ADD PUBLICATION", "DROP PUBLICATION"});
      if (context_.options.postgresAtLeast(15)) words.emplace_back("SKIP");
      if (context_.options.postgresAtLeast(19)) words.insert(words.end(), {"SERVER", "REFRESH SEQUENCES"});
    }
    if (at("CONNECTION")) {
      subscription->action = Action::Connection;
      connection();
    } else if (at("SERVER")) {
      subscription->action = Action::Server;
      server();
    } else if (eat("SET")) {
      suggest({"PUBLICATION"});
      if (at("(")) {
        subscription->action = Action::SetOptions;
        subscriptionSettings(*subscription);
      } else {
        subscription->action = Action::SetPublications;
        subscriptionPublications(*subscription);
      }
    } else if (at("ADD") || at("DROP")) {
      if (!context_.options.postgresAtLeast(14))
        fail("adding or dropping subscribed publications requires PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
      subscription->action = eat("ADD") ? Action::AddPublications : Action::DropPublications;
      if (subscription->action == Action::DropPublications) expect("DROP");
      suggest({"PUBLICATION"});
      subscriptionPublications(*subscription);
    } else if (eat("REFRESH")) {
      suggest({"PUBLICATION"});
      if (completionNameAhead() && context_.options.postgresAtLeast(19)) nameCompletionProbe_->keywords.emplace_back("SEQUENCES");
      if (at("SEQUENCES")) {
        if (!context_.options.postgresAtLeast(19))
          fail("subscription REFRESH SEQUENCES requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
        take();
        subscription->action = Action::RefreshSequences;
      } else {
        expect("PUBLICATION");
        subscription->action = Action::RefreshPublications;
      }
    } else if (eat("ENABLE")) subscription->action = Action::Enable;
    else if (eat("DISABLE")) subscription->action = Action::Disable;
    else if (at("SKIP")) {
      if (!context_.options.postgresAtLeast(15))
        fail("subscription SKIP requires PostgreSQL 15 or later", DiagnosticCode::UnsupportedVersion);
      take();
      subscription->action = Action::Skip;
      expect("(");
      suggest({"LSN"});
      expect("LSN");
      expect("=");
      suggest({"NONE"});
      const auto value = maintenanceValue();
      const bool clear = value.value == "none" || (value.kind == TokenKind::Word && asciiUpper(value.value) == "NONE");
      if (!clear) {
        subscription->skipLsn = parsePgWalPosition(value.value);
        if (!subscription->skipLsn.value_or(0)) maintenanceError(value.range, "expected a nonzero PostgreSQL WAL position or NONE");
      }
      expect(")");
    } else if (eat("OWNER")) {
      subscription->action = Action::Owner;
      subscription->owner = replicationOwner();
    } else if (eat("RENAME")) {
      subscription->action = Action::Rename;
      expect("TO");
      subscription->rename = namePart();
    } else fail("expected a PostgreSQL ALTER SUBSCRIPTION operation");
  }
  const auto use = optionUse(subscription->action);
  if (use == Creation || use == EditPublications || use == RefreshPublications) {
    suggest({"WITH"});
    if (eat("WITH")) subscriptionSettings(*subscription);
  }
  subscription->origin = {begin, previous().range.end};
  return statement;
}

void PostgreSQLParser::subscriptionPublications(PgSubscriptionSyntax &subscription) {
  expect("PUBLICATION");
  do {
    if (subscription.publications.size() >= context_.options.limits.columnsPerQuery)
      fail("subscribed-publication list exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
    syntaxNode();
    if (subscription.action == Action::DropPublications && completionNameAhead())
      nameCompletionProbe_->postgresSubscribedPublications = canonicalIdentifier(
          context_.dialect, context_.ast.identifier(subscription.name.identifier), subscription.name.quoted);
    const auto name = namePart();
    subscription.publications.push_back(name);
    subscription.publicationOrigins.push_back(name.range);
  } while (eat(","));
}

void PostgreSQLParser::subscriptionSettings(PgSubscriptionSyntax &subscription) {
  const auto use = optionUse(subscription.action);
  std::unordered_set<Option> seen;
  expect("(");
  do {
    syntaxNode();
    if (completionNameAhead()) {
      auto &words = nameCompletionProbe_->keywords;
      words.clear();
      for (const auto &definition : options)
        if ((definition.uses & use) && context_.options.postgresAtLeast(optionVersion(definition, subscription.action)) &&
            !seen.count(definition.option))
          words.push_back(asciiUpper(definition.name));
    }
    const auto name = maintenanceOptionName();
    const auto origin = previous().range;
    const auto definition = std::find_if(options.begin(), options.end(), [&](const auto &entry) { return entry.name == name; });
    if (definition == options.end() || !(definition->uses & use))
      fail("this PostgreSQL subscription clause does not accept that option");
    if (!context_.options.postgresAtLeast(optionVersion(*definition, subscription.action)))
      fail("subscription option requires PostgreSQL " + std::to_string(optionVersion(*definition, subscription.action)) +
           " or later", DiagnosticCode::UnsupportedVersion);
    const auto kind = definition->option;
    if (!seen.insert(kind).second) maintenanceError(origin, "duplicate PostgreSQL subscription option");
    PgSubscriptionSetting setting{kind, false, origin};
    const auto hasValue = eat("=");
    const auto optional = definition->value == Value::Boolean || definition->value == Value::Streaming;
    if (!hasValue && !optional) fail("this PostgreSQL subscription option requires a value");
    if (hasValue && (at(",") || at(")"))) fail("expected a PostgreSQL subscription option value");
    if (!hasValue) setting.value = true;
    else if (definition->value == Value::Boolean) setting.value = maintenanceBoolean();
    else {
      if (completionNameAhead()) {
        auto &words = nameCompletionProbe_->keywords;
        if (definition->value == Value::Slot) words = {"NONE"};
        else if (definition->value == Value::Origin) words = {"ANY", "NONE"};
        else if (definition->value == Value::Streaming) {
          words = {"ON", "OFF", "TRUE", "FALSE"};
          if (context_.options.postgresAtLeast(16)) words.emplace_back("PARALLEL");
        } else if (definition->value == Value::SyncCommit) words = {"OFF", "LOCAL", "REMOTE_WRITE", "ON", "REMOTE_APPLY"};
      }
      const auto value = definition->value == Value::Origin && at("ANY") ? take() : maintenanceValue();
      const auto folded = asciiUpper(value.value);
      switch (definition->value) {
      case Value::Boolean:
        break;
      case Value::Slot: {
        const auto slot = value.kind == TokenKind::Word
            ? canonicalIdentifier(context_.dialect, value.value, false) : value.value;
        if (!validSlotName(slot)) maintenanceError(value.range, "invalid PostgreSQL replication slot name");
        setting.value = slot;
        break;
      }
      case Value::Origin:
        if (folded != "ANY" && folded != "NONE") maintenanceError(value.range, "subscription origin must be ANY or NONE");
        setting.value = value.kind == TokenKind::Word
            ? canonicalIdentifier(context_.dialect, value.value, false) : value.value;
        break;
      case Value::SyncCommit: {
        constexpr std::string_view modes[]{"OFF", "LOCAL", "REMOTE_WRITE", "ON", "REMOTE_APPLY",
            "TRUE", "FALSE", "YES", "NO", "1", "0"};
        if (std::find(std::begin(modes), std::end(modes), folded) == std::end(modes))
          maintenanceError(value.range, "invalid PostgreSQL subscription synchronous_commit mode");
        setting.value = value.kind == TokenKind::Word
            ? canonicalIdentifier(context_.dialect, value.value, false) : value.value;
        break;
      }
      case Value::Streaming:
        if (folded == "PARALLEL") {
          if (!context_.options.postgresAtLeast(16))
            fail("parallel subscription streaming requires PostgreSQL 16 or later", DiagnosticCode::UnsupportedVersion);
          setting.value = std::string("parallel");
        } else if (folded == "ON" || folded == "TRUE" || (value.kind == TokenKind::Number && folded == "1")) {
          setting.value = true;
        } else if (folded == "OFF" || folded == "FALSE" || (value.kind == TokenKind::Number && folded == "0")) {
          setting.value = false;
        } else maintenanceError(value.range, "streaming requires ON, OFF or PARALLEL");
        break;
      case Value::Integer: {
        std::int32_t number = 0;
        const auto end = value.value.data() + value.value.size();
        const auto parsed = std::from_chars(value.value.data(), end, number);
        if (value.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end || number < 0)
          maintenanceError(value.range, "max_retention_duration requires a nonnegative integer in milliseconds");
        setting.value = number;
        break;
      }
      case Value::Duration:
        if (inheritedTimeout(value.value)) setting.value = PgSubscriptionDuration{value.value, -1};
        else if (const auto duration = parsePgDurationMilliseconds(value.value))
          setting.value = PgSubscriptionDuration{value.value, std::int32_t(*duration)};
        else maintenanceError(value.range, "invalid wal_receiver_timeout duration");
        break;
      }
    }
    setting.origin.end = previous().range.end;
    subscription.settings.push_back(std::move(setting));
  } while (eat(","));
  expect(")");
}

std::shared_ptr<const ModelPgSubscription> lowerPgSubscription(Compilation &c, const PgSubscriptionSyntax &source) {
  auto model = std::make_shared<ModelPgSubscription>();
  model->action = source.action;
  model->origin = source.origin;
  model->nameOrigin = source.nameOrigin;
  model->connectionOrigin = source.connectionOrigin;
  model->connection = source.connection;
  model->ifExists = source.ifExists;
  model->dropBehavior = source.dropBehavior;
  model->skipLsn = source.skipLsn;
  model->settings = source.settings;
  model->publicationOrigins = source.publicationOrigins;
  const auto name = [&](const NamePart &part) {
    return canonicalIdentifier(c.dialect, c.ast.identifier(part.identifier), part.quoted);
  };
  model->name = name(source.name);
  if (source.server) model->server = name(*source.server);
  if (source.rename) model->rename = name(*source.rename);
  if (source.owner)
    model->owner = BasicPgRoleReference<std::string>{
        source.owner->kind, source.owner->name ? std::optional<std::string>{name(*source.owner->name)} : std::nullopt,
        source.owner->origin};
  std::unordered_set<std::string_view> seen;
  model->publications.reserve(source.publications.size());
  for (const auto &publication : source.publications) {
    checkStop(c);
    model->publications.push_back(name(publication));
    if (!seen.insert(model->publications.back()).second)
      c.report(DiagnosticCode::InvalidQueryShape, publication.range, "duplicate publication in a PostgreSQL subscription");
  }
  if (model->connection && model->connection->find('\0') != std::string::npos)
    c.report(DiagnosticCode::InvalidQueryShape, model->connectionOrigin, "subscription connection strings cannot contain NUL");
  if (model->action != Action::Create) return model;
  const auto flag = [&](Option option) { return pgSubscriptionBoolean(*model, option); };
  const auto connect = flag(Option::Connect).value_or(true);
  if (!connect) {
    for (const auto option : {Option::CreateSlot, Option::Enabled, Option::CopyData})
      if (flag(option) == true)
        c.report(DiagnosticCode::InvalidQueryShape, setting(*model, option)->origin,
                 "connect = false conflicts with subscription option " + std::string(pgSubscriptionOptionName(option)));
  }
  const auto slot = pgSubscriptionText(*model, Option::SlotName);
  if (slot == "none" && ((connect && flag(Option::CreateSlot).value_or(true)) ||
                         (connect && flag(Option::Enabled).value_or(true))))
    c.report(DiagnosticCode::InvalidQueryShape, setting(*model, Option::SlotName)->origin,
             "slot_name = NONE requires a disabled subscription with no slot creation");
  return model;
}
} // namespace quesail::sql::compiler
