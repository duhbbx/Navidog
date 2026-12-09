#include "frontends.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include "../postgresql_keywords.hpp"
#include "../polardb_postgres.hpp"
#include <algorithm>
#include <array>
#include <charconv>
#include <set>
namespace quesail::sql::compiler {
std::optional<Statement> PostgreSQLParser::dialectStatement() {
  if (context_.options.extension != SqlExtension::HighGo || (!at("CREATE") && !at("DROP")))
    return std::nullopt;
  std::size_t object = at("CREATE") && at("OR", 1) && at("REPLACE", 2) ? 3 : 1;
  if (at("CREATE") && (at("EDITIONABLE", object) || at("NONEDITIONABLE", object))) ++object;
  if (at("PACKAGE", object)) return compatiblePackageStatement();
  return std::nullopt;
}
namespace {

std::optional<bool> partitionValidationSwitch(const PgSettingValue &value) {
  const auto text = std::string_view(value.value);
  if (value.kind == PgSettingValueKind::Number && !text.empty()) {
    auto digits = text;
    if (digits.front() == '+') digits.remove_prefix(1);
    int number = 0;
    const auto *end = digits.data() + digits.size();
    const auto parsed = std::from_chars(digits.data(), end, number);
    if (parsed.ec == std::errc{} && parsed.ptr == end && (number == 0 || number == 1)) return number == 1;
  }
  if (value.kind != PgSettingValueKind::Text || text.empty()) return {};
  const auto word = asciiUpper(text);
  const auto prefix = [&](std::string_view choice) { return choice.substr(0, word.size()) == word; };
  if (word == "1" || word == "ON" || prefix("TRUE") || prefix("YES")) return true;
  if (word == "0" || prefix("FALSE") || prefix("NO") || (word.size() > 1 && prefix("OFF"))) return false;
  return {};
}

} // namespace

bool PostgreSQLParser::sessionStatementAhead() const {
  if (!usesCoreSqlGrammar(context_.options.extension)) return false;
  if (at("ALTER") && at("SYSTEM", 1)) return true;
  if (at("LISTEN") || at("NOTIFY") || at("UNLISTEN")) return true;
  if (!at("SET") && !at("SHOW") && !at("RESET"))
    return false;
  if (at("SHOW") || at("RESET")) return true;
  std::size_t offset = at("LOCAL", 1) || (at("SESSION", 1) && !at("AUTHORIZATION", 2)) ? 2 : 1;
  if (context_.dialect == Dialect::MonetDb && at("CURRENT_SCHEMA", offset)) return true;
  if (at("SCHEMA", offset) || at("SEARCH_PATH", offset) || at("NAMES", offset) ||
      at("ROLE", offset) || (at("SESSION", offset) && at("AUTHORIZATION", offset + 1)) ||
      (at("TIME", offset) && at("ZONE", offset + 1))) return true;
  const auto &parameter = tokens_[std::min(cursor_ + offset, tokens_.size() - 1)];
  if (parameter.kind == TokenKind::Identifier && asciiUpper(parameter.value) == "SEARCH_PATH") return true;
  while (at(".", offset + 1) && offset < 15) offset += 2;
  const auto next = cursor_ + offset + 1;
  return at("TO", offset + 1) || at("=", offset + 1) ||
         (nameCompletionProbe_ && next < tokens_.size() && tokens_[next].range.begin == nameCompletionProbe_->offset);
}

Statement PostgreSQLParser::sessionStatement() {
  if (at("LISTEN") || at("NOTIFY") || at("UNLISTEN")) return notificationStatement();
  std::optional<PgRuntimeSetting::SystemOptions> system;
  if (eat("ALTER")) {
    auto &scope = system.emplace();
    scope.origin.begin = previous().range.begin;
    expect("SYSTEM");
    if (!context_.options.postgresAtLeast(9))
      fail("ALTER SYSTEM requires PostgreSQL 9.4 or later", DiagnosticCode::UnsupportedVersion);
    const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::PolarDbAlterSystemOptions);
    const auto offer = [&](std::initializer_list<const char *> candidates) {
      if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), candidates.begin(), candidates.end());
      nameCompletionProbe_->keywordPunctuation = true;
    };
    if (status == FeatureStatus::Available) {
      offer({"FOR CLUSTER"});
      if (eat("FOR")) {
        const auto begin = previous().range.begin;
        offer({"CLUSTER"});
        expect("CLUSTER");
        scope.cluster = SourceRange{begin, previous().range.end};
      }
      offer({"RELOAD"});
      if (eat("RELOAD")) scope.reload = previous().range;
      offer({"FORCE"});
      if (eat("FORCE")) scope.force = previous().range;
    } else if (at("FOR") || at("RELOAD") || at("FORCE")) {
      fail("ALTER SYSTEM FOR CLUSTER, RELOAD and FORCE require PolarDB PostgreSQL 15 or later",
           status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion : DiagnosticCode::UnsupportedSyntax);
    }
    scope.origin.end = previous().range.end;
    offer({"SET", "RESET"});
    if (!at("SET") && !at("RESET")) fail("ALTER SYSTEM requires SET or RESET");
  }
  const bool set = at("SET");
  const std::size_t offset = set && !system && (at("LOCAL", 1) || (at("SESSION", 1) && !at("AUTHORIZATION", 2))) ? 2 : 1;
  const auto &parameter = tokens_[std::min(cursor_ + offset, tokens_.size() - 1)];
  if (context_.dialect == Dialect::MonetDb && !system && set &&
      (at("CURRENT_SCHEMA", offset) || (at("SCHEMA", offset) && !at("=", offset + 1)))) {
    expect("SET");
    if (!eat("SCHEMA")) expect("CURRENT_SCHEMA");
    const auto name = referencedName(NameCompletionKind::Schema);
    if (name.size() != 1 || (current().kind != TokenKind::End && !at(";")))
      fail("MonetDB SET SCHEMA requires one unqualified schema identifier");
    Statement statement;
    statement.kind = StatementKind::UseSchema;
    statement.useSchema = name.front();
    return statement;
  }
  if (!system && !at(".", offset + 1) && (asciiUpper(parameter.value) == "SEARCH_PATH" ||
      (set && at("SCHEMA", offset) && !at("TO", offset + 1) && !at("=", offset + 1))))
    return searchPathStatement();

  Statement statement;
  statement.kind = StatementKind::PostgresRuntimeSetting;
  auto setting = std::make_shared<PgRuntimeSetting>();
  setting->system = std::move(system);
  const bool persistent = setting->system.has_value();
  statement.postgresRuntimeSetting = setting;
  if (eat("SHOW")) setting->action = PgSettingAction::Show;
  else if (eat("RESET")) setting->action = PgSettingAction::Reset;
  else {
    expect("SET");
    if (!persistent && eat("LOCAL")) setting->action = PgSettingAction::SetLocal;
    else if (offset == 2) eat("SESSION");
  }
  if (setting->action == PgSettingAction::Show && at("TABLES"))
    fail("SHOW TABLES is a MySQL statement, not a PostgreSQL run-time setting", DiagnosticCode::UnsupportedSyntax);
  setting->parameterOrigin.begin = current().range.begin;
  if (persistent && completionNameAhead()) nameCompletionProbe_->postgresSystemParameter = true;
  bool namesAlias = false;
  bool principalAlias = false;
  if (!set && eat("ALL")) {
    setting->form = PgSettingForm::All;
  } else if (!persistent && at("TIME") && at("ZONE", 1)) {
    take();
    take();
    setting->form = PgSettingForm::TimeZone;
    setting->parameter = {"timezone"};
  } else if (!persistent && at("SESSION") && at("AUTHORIZATION", 1)) {
    take();
    take();
    principalAlias = true;
    setting->parameter = {"session_authorization"};
  } else if (!persistent && !set && at("TRANSACTION") && at("ISOLATION", 1)) {
    take();
    take();
    expect("LEVEL");
    setting->parameter = {"transaction_isolation"};
  } else if (!persistent && set && at("ROLE") && !at("TO", 1) && !at("=", 1) && !at(".", 1)) {
    take();
    principalAlias = true;
    setting->parameter = {"role"};
  } else if (!persistent && set && at("NAMES") && !at("TO", 1) && !at("=", 1) && !at(".", 1)) {
    take();
    namesAlias = true;
    setting->parameter = {"client_encoding"};
  } else {
    do {
      if (setting->parameter.size() >= 8)
        fail("PostgreSQL parameter name exceeds the identifier depth limit", DiagnosticCode::ResourceLimit);
      const auto part = namePart();
      setting->parameter.push_back(canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), false));
    } while (eat("."));
  }
  setting->parameterOrigin.end = previous().range.end;
  const auto &parameters = setting->parameter;
  if (persistent && parameters.size() == 1) {
    const auto &name = parameters.front();
    if (name == "data_directory" || name == "config_file" || name == "allow_alter_system" ||
        name == "server_encoding" || name == "server_version" || name == "server_version_num" ||
        name == "role" || name == "session_authorization")
      if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
        analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, setting->parameterOrigin,
                                        "this parameter cannot be changed with ALTER SYSTEM"});
  }
  const bool variableConflict = setting->form == PgSettingForm::Parameter &&
      ((parameters.size() == 2 && parameters[0] == "plpgsql" && parameters[1] == "variable_conflict") ||
       (parameters.size() == 1 && parameters.front() == "plpgsql.variable_conflict"));
  if (variableConflict && setting->action != PgSettingAction::Show)
    setting->routineNamePolicy.emplace();
  if (setting->form == PgSettingForm::Parameter && parameters.size() == 1 &&
      parameters.front() == polarSkipPartitionValidationParameter &&
      featureStatus(context_.dialect, context_.options, SqlFeature::PolarDbSkipPartitionConstraintValidation) == FeatureStatus::Available)
    setting->polarPartitionValidation.emplace();
  if (!set) return statement;
  const bool zone = setting->form == PgSettingForm::TimeZone;
  if (!zone && !namesAlias && !principalAlias && !eat("TO") && !eat("=")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
    fail("expected TO or = after the PostgreSQL parameter name");
  }
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = zone ? std::vector<std::string>{"DEFAULT", "LOCAL", "INTERVAL"}
        : namesAlias ? std::vector<std::string>{"DEFAULT"}
        : principalAlias ? std::vector<std::string>{setting->parameter.front() == "role" ? "NONE" : "DEFAULT"}
                         : std::vector<std::string>{"DEFAULT"};
    if (!zone && !namesAlias && !principalAlias && setting->parameter.size() == 1) {
      const auto &parameter = setting->parameter.front();
      if (parameter == "jit" || parameter == "enable_seqscan" || parameter == "standard_conforming_strings" ||
          setting->polarPartitionValidation || context_.options.extension == SqlExtension::Redshift)
        nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), {"ON", "OFF"});
    }
    if (variableConflict)
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(),
                                            {"ERROR", "USE_VARIABLE", "USE_COLUMN"});
  }
  const bool defaultAllowed = !principalAlias || setting->parameter.front() != "role";
  const bool implicitDefault = namesAlias && (at(";") || current().kind == TokenKind::End);
  if (implicitDefault || (defaultAllowed && eat("DEFAULT")) || (zone && eat("LOCAL"))) {
    const auto range = implicitDefault ? SourceRange{setting->parameterOrigin.end, setting->parameterOrigin.end} : previous().range;
    setting->values.push_back({PgSettingValueKind::Default, {}, range});
  } else if (!zone && !namesAlias && !principalAlias && at("NULL")) {
    if (!context_.options.postgresAtLeast(19))
      fail("an empty SET list written as NULL requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
    setting->values.push_back({PgSettingValueKind::EmptyList, {}, take().range});
  } else if (namesAlias) {
    if (current().kind != TokenKind::String) fail("PostgreSQL SET NAMES requires a string literal or DEFAULT");
    const auto value = take();
    setting->values.push_back({PgSettingValueKind::Text, value.value, value.range});
  } else if (principalAlias) {
    const auto &token = current();
    if (token.kind != TokenKind::String && token.kind != TokenKind::Identifier &&
        (token.kind != TokenKind::Word || postgresKeywordClass(asciiUpper(token.value)) == PostgreSqlKeywordClass::Reserved))
      fail("expected a PostgreSQL authorization identifier");
    setting->values.push_back(runtimeSettingValue(false));
  } else {
    do {
      if (setting->values.size() >= 256)
        fail("PostgreSQL setting value count exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
      setting->values.push_back(runtimeSettingValue(zone));
    } while (!zone && eat(","));
  }
  const auto reportPolicy = [&](SourceRange where, const char *message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, where, message});
  };
  if (variableConflict) {
    if (setting->values.size() != 1) {
      reportPolicy(setting->values.at(1).origin, "plpgsql.variable_conflict accepts one value");
    } else {
      const auto &value = setting->values.front();
      const auto name = asciiUpper(value.value);
      if (value.kind == PgSettingValueKind::Text && name == "USE_VARIABLE")
        setting->routineNamePolicy->value = LocalNamePolicy::PreferLocals;
      else if (value.kind == PgSettingValueKind::Text && name == "USE_COLUMN")
        setting->routineNamePolicy->value = LocalNamePolicy::PreferColumns;
      else if (value.kind == PgSettingValueKind::Text && name == "ERROR")
        setting->routineNamePolicy->value = LocalNamePolicy::ErrorOnConflict;
      else if (value.kind != PgSettingValueKind::Default)
        reportPolicy(value.origin, "plpgsql.variable_conflict requires error, use_variable, use_column or DEFAULT");
    }
  }
  if (auto &policy = setting->polarPartitionValidation) {
    if (setting->values.size() != 1) {
      reportPolicy(setting->values.at(1).origin, "PolarDB partition constraint policy accepts one Boolean value");
    } else if (const auto &value = setting->values.front(); value.kind != PgSettingValueKind::Default) {
      policy->skip = partitionValidationSwitch(value);
      if (!policy->skip)
        reportPolicy(value.origin, "PolarDB partition constraint policy requires a Boolean value or DEFAULT");
    }
  }
  if (context_.options.postgresMajor && context_.options.postgresAtLeast(19) &&
      setting->parameter.size() == 1 && setting->parameter.front() == "standard_conforming_strings" &&
      setting->values.size() == 1) {
    const auto &value = setting->values.front();
    const auto text = asciiUpper(value.value);
    if ((text == "OFF" || text == "FALSE" || text == "NO" || text == "0") &&
        analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::UnsupportedVersion, value.origin,
          "PostgreSQL 19 and later require standard_conforming_strings to remain enabled"});
  }
  return statement;
}

Statement PostgreSQLParser::notificationStatement() {
  Statement statement;
  auto notification = std::make_shared<BasicPgNotification<NamePart>>();
  if (eat("LISTEN")) statement.kind = StatementKind::PostgresListen;
  else if (eat("NOTIFY")) statement.kind = StatementKind::PostgresNotify;
  else {
    expect("UNLISTEN");
    statement.kind = StatementKind::PostgresUnlisten;
  }
  if (statement.kind != StatementKind::PostgresUnlisten || !eat("*"))
    notification->channel = namePart();
  if (statement.kind == StatementKind::PostgresNotify && eat(",")) {
    if (current().kind != TokenKind::String)
      fail("NOTIFY requires a string literal payload");
    auto payload = take();
    notification->payloadOrigin = payload.range;
    notification->payload = std::move(payload.value);
  }
  statement.postgresNotification = std::move(notification);
  return statement;
}

PgSettingValue PostgreSQLParser::runtimeSettingValue(bool zone) {
  PgSettingValue value;
  value.origin.begin = current().range.begin;
  if (zone && eat("INTERVAL")) {
    value.kind = PgSettingValueKind::Interval;
    if (eat("(")) {
      int precision = 0;
      const auto &token = current();
      const auto *end = token.value.data() + token.value.size();
      const auto result = std::from_chars(token.value.data(), end, precision);
      if (token.kind != TokenKind::Number || result.ec != std::errc{} || result.ptr != end)
        fail("expected an integer time zone interval precision");
      value.intervalPrecision = precision;
      take();
      expect(")");
    }
    if (current().kind != TokenKind::String) fail("expected a time zone interval string literal");
    value.value = take().value;
    if (!value.intervalPrecision && eat("HOUR")) {
      value.intervalFields = PgSettingIntervalFields::Hour;
      if (eat("TO")) {
        expect("MINUTE");
        value.intervalFields = PgSettingIntervalFields::HourToMinute;
      }
    }
  } else if (current().kind == TokenKind::Number || at("+") || at("-")) {
    value.kind = PgSettingValueKind::Number;
    if (at("+") || at("-")) value.value = take().value;
    if (current().kind != TokenKind::Number) fail("expected a numeric PostgreSQL setting value");
    value.value += take().value;
  } else if (current().kind == TokenKind::String) {
    value.value = take().value;
  } else {
    const auto &token = current();
    const bool bare = token.kind == TokenKind::Word && postgresKeywordClass(asciiUpper(token.value)) != PostgreSqlKeywordClass::Reserved;
    if (token.kind != TokenKind::Identifier && !bare && (zone || (!at("TRUE") && !at("FALSE") && !at("ON"))))
      fail("expected a PostgreSQL setting value");
    const auto part = take();
    value.value = canonicalIdentifier(context_.dialect, part.value, part.kind == TokenKind::Identifier);
  }
  value.origin.end = previous().range.end;
  return value;
}

Statement PostgreSQLParser::searchPathStatement() {
  Statement statement;
  statement.kind = StatementKind::PostgresSearchPath;
  auto setting = std::make_shared<PgSearchPath>();
  statement.postgresSearchPath = setting;
  if (eat("SHOW")) setting->action = PgSearchPathAction::Show;
  else if (eat("RESET")) setting->action = PgSearchPathAction::Reset;
  else {
    expect("SET");
    if (eat("LOCAL")) setting->action = PgSearchPathAction::SetLocal;
    else eat("SESSION");
  }
  if (eat("SCHEMA")) {
    if (current().kind != TokenKind::String)
      fail("PostgreSQL SET SCHEMA requires a string literal");
    setting->schemas.push_back({take().value});
    return statement;
  }
  take(); // SEARCH_PATH, as recognized by sessionStatementAhead().
  if (setting->action == PgSearchPathAction::Show || setting->action == PgSearchPathAction::Reset)
    return statement;
  if (!eat("TO") && !eat("=")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
    fail("expected TO or = after search_path");
  }
  if (eat("DEFAULT")) {
    setting->useDefault = true;
    return statement;
  }
  if (at("NULL")) {
    if (!context_.options.postgresAtLeast(19))
      fail("an empty SET list written as NULL requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
    take();
    return statement;
  }
  do {
    if (setting->schemas.size() >= 64)
      fail("search_path schema count exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
    if (completionNameAhead()) nameCompletionProbe_->postgresSearchPathSchema = true;
    if (current().kind == TokenKind::Number || at("+") || at("-")) {
      const auto sign = at("+") || at("-") ? take().value : "";
      if (current().kind != TokenKind::Number) fail("expected a numeric search_path value");
      setting->schemas.push_back({sign + take().value, true});
    } else if (current().kind == TokenKind::String) {
      setting->schemas.push_back({take().value});
    } else {
      const auto part = namePart(at("TRUE") || at("FALSE") || at("ON"));
      setting->schemas.push_back({canonicalIdentifier(context_.dialect,
          context_.ast.identifier(part.identifier), part.quoted)});
    }
  } while (eat(","));
  return statement;
}

Statement PostgreSQLParser::triggerStatement() {
  Statement result;
  result.kind = StatementKind::Trigger;
  auto trigger = std::make_shared<TriggerSyntax>();
  auto native = std::make_shared<BasicPostgresTrigger<NamePart, QualifiedName>>();
  const auto keywords = [&](std::initializer_list<const char *> choices) {
    if (nameCompletionProbe_ && nameCompletionProbe_->offset == current().range.begin)
      nameCompletionProbe_->keywords.assign(choices.begin(), choices.end());
  };
  const auto invalid = [&](const char *message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, previous().range, message});
  };
  const auto relation = [&](QualifiedName &target, SourceRange &origin) {
    origin.begin = current().range.begin;
    target = referencedName(NameCompletionKind::Table);
    origin.end = previous().range.end;
  };
  trigger->drop = eat("DROP");
  if (!trigger->drop) {
    expect("CREATE");
    if (eat("OR")) {
      expect("REPLACE");
      native->replace = true;
      if (!context_.options.postgresAtLeast(14))
        fail("CREATE OR REPLACE TRIGGER requires PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
    }
    native->constraint = eat("CONSTRAINT");
    if (native->constraint && native->replace)
      invalid("CREATE OR REPLACE CONSTRAINT TRIGGER is unavailable");
  }
  expect("TRIGGER");
  if (trigger->drop && eat("IF")) {
    expect("EXISTS");
    trigger->ifGuard = true;
  }
  trigger->name = {namePart()};
  if (trigger->drop) {
    expect("ON");
    relation(trigger->target, trigger->targetOrigin);
    if (eat("CASCADE")) native->cascade = true;
    else if (eat("RESTRICT")) native->cascade = false;
    trigger->postgres = std::move(native);
    result.trigger = std::move(trigger);
    return result;
  }
  keywords(native->constraint ? std::initializer_list<const char *>{"AFTER"}
                              : std::initializer_list<const char *>{"BEFORE", "AFTER", "INSTEAD OF"});
  if (eat("BEFORE")) trigger->timing = TriggerTiming::Before;
  else if (eat("AFTER")) trigger->timing = TriggerTiming::After;
  else {
    expect("INSTEAD");
    expect("OF");
    trigger->timing = TriggerTiming::InsteadOf;
  }
  do {
    keywords({"INSERT", "UPDATE", "DELETE", "TRUNCATE"});
    TriggerEvent event;
    if (eat("INSERT")) event = TriggerEvent::Insert;
    else if (eat("DELETE")) event = TriggerEvent::Delete;
    else if (eat("TRUNCATE")) event = TriggerEvent::Truncate;
    else {
      expect("UPDATE");
      event = TriggerEvent::Update;
    }
    if (std::find(native->events.begin(), native->events.end(), event) != native->events.end())
      invalid("duplicate trigger event");
    else
      native->events.push_back(event);
    if (event == TriggerEvent::Update && eat("OF")) {
      do {
        if (trigger->updateColumns.size() >= context_.options.limits.columnsPerQuery)
          fail("trigger column limit exceeded", DiagnosticCode::ResourceLimit);
        trigger->updateColumns.push_back(namePart());
      } while (eat(","));
    }
  } while (eat("OR"));
  trigger->event = native->events.front();
  expect("ON");
  relation(trigger->target, trigger->targetOrigin);
  if (nameCompletionProbe_ &&
      std::any_of(trigger->updateColumns.begin(), trigger->updateColumns.end(), [&](const auto &column) {
        return column.range.begin == nameCompletionProbe_->offset;
      })) {
    auto &site = *nameCompletionProbe_;
    site.kind = NameCompletionKind::TableColumn;
    for (const auto &part : trigger->target)
      site.columnTable.push_back(canonicalIdentifier(context_.dialect,
          context_.ast.identifier(part.identifier), part.quoted));
    site.columnAlias = site.columnTable.back();
  }
  if (native->constraint) {
    if (eat("FROM")) relation(native->referencedTable, native->referencedTableOrigin);
    if (eat("NOT")) {
      expect("DEFERRABLE");
      native->deferrable = false;
    } else if (eat("DEFERRABLE")) native->deferrable = true;
    if (eat("INITIALLY")) {
      if (eat("DEFERRED")) native->initiallyDeferred = true;
      else {
        expect("IMMEDIATE");
        native->initiallyDeferred = false;
      }
      if (native->initiallyDeferred.value() && !native->deferrable.value_or(true))
        invalid("INITIALLY DEFERRED requires a deferrable constraint trigger");
    }
  }
  const auto hasEvent = [&](TriggerEvent event) {
    return std::find(native->events.begin(), native->events.end(), event) != native->events.end();
  };
  if (eat("REFERENCING")) {
    if (native->constraint || trigger->timing != TriggerTiming::After ||
        native->events.size() != 1 || hasEvent(TriggerEvent::Truncate) ||
        !trigger->updateColumns.empty())
      invalid("transition tables require a single AFTER event without an UPDATE OF list or constraint");
    do {
      const bool oldRow = eat("OLD");
      if (!oldRow) expect("NEW");
      expect("TABLE");
      eat("AS");
      auto alias = namePart();
      if ((oldRow && hasEvent(TriggerEvent::Insert)) || (!oldRow && hasEvent(TriggerEvent::Delete)) ||
          std::any_of(native->transitionTables.begin(), native->transitionTables.end(),
              [&](const auto &entry) {
                return entry.oldRow == oldRow ||
                    canonicalIdentifier(context_.dialect, context_.ast.identifier(entry.name.identifier), entry.name.quoted) ==
                    canonicalIdentifier(context_.dialect, context_.ast.identifier(alias.identifier), alias.quoted);
              }))
        invalid("invalid or duplicate transition table for this trigger event");
      native->transitionTables.push_back({oldRow, std::move(alias)});
    } while (at("OLD") || at("NEW"));
  }
  if (eat("FOR")) {
    eat("EACH");
    keywords({"ROW", "STATEMENT"});
    trigger->explicitRow = eat("ROW");
    if (!trigger->explicitRow) expect("STATEMENT");
  }
  if (native->constraint && (!trigger->explicitRow || trigger->timing != TriggerTiming::After))
    invalid("constraint triggers require AFTER ... FOR EACH ROW");
  if (trigger->timing == TriggerTiming::InsteadOf &&
      (!trigger->explicitRow || !trigger->updateColumns.empty() || hasEvent(TriggerEvent::Truncate)))
    invalid("INSTEAD OF triggers require row events without an UPDATE OF list");
  if (trigger->explicitRow && hasEvent(TriggerEvent::Truncate))
    invalid("TRUNCATE triggers must be statement-level");
  if (eat("WHEN")) {
    if (trigger->timing == TriggerTiming::InsteadOf)
      invalid("INSTEAD OF triggers cannot include a WHEN condition");
    expect("(");
    const auto conditionStart = current().range.begin;
    const auto noteWhenScope = [&] {
      if (!nameCompletionProbe_ || nameCompletionProbe_->offset < conditionStart ||
          nameCompletionProbe_->offset > current().range.begin) return;
      auto &site = nameCompletionProbe_->postgresTriggerWhen.emplace();
      for (const auto &part : trigger->target)
        site.table.push_back(canonicalIdentifier(context_.dialect,
            context_.ast.identifier(part.identifier), part.quoted));
      site.oldRow = trigger->explicitRow && !hasEvent(TriggerEvent::Insert);
      site.newRow = trigger->explicitRow && !hasEvent(TriggerEvent::Delete);
    };
    struct PredicateContext {
      bool &active;
      explicit PredicateContext(bool &flag) : active(flag) { active = true; }
      ~PredicateContext() { active = false; }
    } predicate(postgresTriggerPredicate_);
    try {
      trigger->when = expression();
    } catch (const ParseFailure &) {
      noteWhenScope();
      throw;
    }
    noteWhenScope();
    requireScalar(trigger->when);
    expect(")");
  }
  expect("EXECUTE");
  if (context_.options.postgresAtLeast(11))
    keywords({"FUNCTION", "PROCEDURE"});
  else
    keywords({"PROCEDURE"});
  native->useProcedureKeyword = eat("PROCEDURE");
  if (!native->useProcedureKeyword) {
    expect("FUNCTION");
    if (!context_.options.postgresAtLeast(11))
      fail("EXECUTE FUNCTION requires PostgreSQL 11 or later", DiagnosticCode::UnsupportedVersion);
  }
  native->functionOrigin.begin = current().range.begin;
  native->function = referencedName(NameCompletionKind::TriggerFunction);
  native->functionOrigin.end = previous().range.end;
  expect("(");
  if (!eat(")")) {
    do {
      if (native->arguments.size() >= context_.options.limits.columnsPerQuery)
        fail("trigger argument limit exceeded", DiagnosticCode::ResourceLimit);
      const auto kind = current().kind;
      if (kind == TokenKind::String || kind == TokenKind::Number || kind == TokenKind::Identifier ||
          (kind == TokenKind::Word && nameToken())) {
        auto argument = take();
        native->arguments.push_back(argument.kind == TokenKind::Word
            ? canonicalIdentifier(context_.dialect, argument.value, false) : std::move(argument.value));
      } else {
        fail("trigger arguments must be literal strings, numbers or identifiers");
      }
    } while (eat(","));
    expect(")");
  }
  trigger->postgres = std::move(native);
  result.trigger = std::move(trigger);
  return result;
}
int PostgreSQLParser::optionInteger(int max) {
  const bool negative = eat("-");
  if (!negative) eat("+");
  const auto &token = current();
  if (token.kind != TokenKind::Number) fail("expected an integer PostgreSQL option value");
  const auto *end = token.value.data() + token.value.size();
  int value = 0;
  const auto parsed = std::from_chars(token.value.data(), end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end || value > max || (negative && value != 0))
    fail("PostgreSQL option integer is outside its accepted range", DiagnosticCode::InvalidQueryShape);
  take();
  return value;
}
bool PostgreSQLParser::optionBoolean() {
  if (at(",") || at(")")) return true;
  if (current().kind == TokenKind::Number || at("+") || at("-")) return optionInteger(1) != 0;
  const auto word = asciiUpper(current().value);
  if ((current().kind != TokenKind::Word && current().kind != TokenKind::String &&
       current().kind != TokenKind::Identifier) ||
      (word != "TRUE" && word != "ON" && word != "FALSE" && word != "OFF"))
    fail("expected TRUE, FALSE, ON, OFF, 0, or 1 for this PostgreSQL option");
  take();
  return word == "TRUE" || word == "ON";
}
Statement Parser::copyStatement() {
  fail("COPY requires the PostgreSQL frontend", DiagnosticCode::UnsupportedSyntax);
}
Statement PostgreSQLParser::copyStatement() {
  expect("COPY");
  Statement result;
  result.kind = StatementKind::Copy;
  auto copy = std::make_shared<CopySyntax>();
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto jsonStatus = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresCopyJson);
  const auto requireJsonOptions = [&] {
    if (jsonStatus == FeatureStatus::RequiresNewerVersion)
      fail("COPY FORMAT JSON and FORCE_ARRAY require PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
    if (jsonStatus == FeatureStatus::Unavailable)
      fail("COPY JSON options are unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
  };
  const auto columns = [&] {
    std::vector<NamePart> list;
    do {
      syntaxNode();
      if (result.target) noteTableColumn(result.target->name);
      list.push_back(namePart());
    } while (eat(","));
    expect(")");
    return list;
  };
  if (eat("(")) {
    result.source = nestedQuery();
    expect(")");
  } else {
    TableSource target;
    target.range.begin = current().range.begin;
    target.name = referencedName(NameCompletionKind::Relation);
    target.range.end = previous().range.end;
    if (target.name.size() > 3) fail("COPY table name has too many qualifiers");
    result.target = std::move(target);
    if (eat("(")) copy->columns = columns();
  }
  if (result.source) offer({"TO"});
  else offer({"FROM", "TO"});
  if (eat("FROM")) {
    if (result.source) fail("COPY FROM requires a table destination");
  } else {
    expect("TO");
    copy->direction = CopyDirection::To;
  }
  if (current().kind == TokenKind::String || at("PROGRAM"))
    fail("COPY syntax support covers client STDIN and STDOUT transfers", DiagnosticCode::UnsupportedSyntax);
  const bool from = copy->direction == CopyDirection::From;
  offer({from ? "STDIN" : "STDOUT"});
  expect(from ? "STDIN" : "STDOUT");
  if (from) offer({"WITH", "WHERE"});
  else offer({"WITH"});
  const bool with = eat("WITH");
  if (with || at("(")) {
    expect("(");
    std::set<std::string> seen;
    const auto text = [&](bool nameAllowed, bool format = false) {
      const auto &arg = current();
      if (arg.kind != TokenKind::String && (!nameAllowed || (arg.kind != TokenKind::Word && arg.kind != TokenKind::Identifier)))
        fail("expected a COPY option value");
      auto value = arg.kind == TokenKind::Word ? canonicalIdentifier(Dialect::PostgreSQL, arg.value, false) : arg.value;
      if (format && value == "json") requireJsonOptions();
      take();
      return value;
    };
    do {
      syntaxNode();
      if (completionNameAhead()) {
        const auto add = [&](std::string_view name) {
          if (!seen.count(std::string(name))) nameCompletionProbe_->keywords.emplace_back(name);
        };
        const auto format = copy->format;
        const bool json = format == CopyFormat::Json;
        add("FORMAT");
        add("ENCODING");
        if (!json && format != CopyFormat::Binary) {
          add("HEADER");
          add("DELIMITER");
          add("NULL");
        }
        if (!format || format == CopyFormat::Csv) {
          add("QUOTE");
          add("ESCAPE");
          if (from) {
            add("FORCE_NULL");
            add("FORCE_NOT_NULL");
          } else add("FORCE_QUOTE");
        }
        if (from) add("FREEZE");
        else if (jsonStatus == FeatureStatus::Available && (!format || json)) add("FORCE_ARRAY");
      }
      if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier)
        fail("expected a COPY option");
      if (current().kind == TokenKind::Identifier &&
          current().value != canonicalIdentifier(Dialect::PostgreSQL, current().value, false))
        fail("unrecognized PostgreSQL COPY option", DiagnosticCode::InvalidQueryShape);
      const auto name = asciiUpper(current().value);
      if (!seen.insert(name).second) fail("COPY option appears more than once", DiagnosticCode::InvalidQueryShape);
      if (name == "FORCE_ARRAY") requireJsonOptions();
      const auto optionRange = take().range;
      if (name == "FORMAT") {
        if (!from && jsonStatus == FeatureStatus::Available) offer({"TEXT", "CSV", "BINARY", "JSON"});
        else offer({"TEXT", "CSV", "BINARY"});
        copy->formatOrigin = current().range;
        const auto format = text(true, true);
        if (format == "text") copy->format = CopyFormat::Text;
        else if (format == "csv") copy->format = CopyFormat::Csv;
        else if (format == "binary") copy->format = CopyFormat::Binary;
        else if (format == "json") copy->format = CopyFormat::Json;
        else fail("unknown PostgreSQL COPY format", DiagnosticCode::InvalidQueryShape);
      } else if (name == "FORCE_ARRAY") {
        offer({"TRUE", "FALSE"});
        copy->forceArray = optionBoolean();
        copy->forceArrayOrigin = {optionRange.begin, previous().range.end};
      } else if (name == "FREEZE") copy->freeze = optionBoolean();
      else if (name == "HEADER") {
        if (at("MATCH")) { take(); copy->header = CopyHeader::Match; }
        else copy->header = optionBoolean() ? CopyHeader::Enabled : CopyHeader::Disabled;
      } else if (name == "DELIMITER") copy->delimiter = text(false);
      else if (name == "NULL") copy->nullMarker = text(false);
      else if (name == "QUOTE") copy->quote = text(false);
      else if (name == "ESCAPE") copy->escape = text(false);
      else if (name == "ENCODING") copy->encoding = text(true);
      else if (name == "FORCE_QUOTE" || name == "FORCE_NOT_NULL" || name == "FORCE_NULL") {
        if (name == "FORCE_QUOTE" && eat("*")) copy->forceQuoteAll = true;
        else {
          expect("(");
          auto names = columns();
          if (name == "FORCE_QUOTE") copy->forceQuote = std::move(names);
          else if (name == "FORCE_NOT_NULL") copy->forceNotNull = std::move(names);
          else copy->forceNull = std::move(names);
        }
      } else fail("COPY option is not supported by the PostgreSQL frontend", DiagnosticCode::UnsupportedSyntax);
    } while (eat(","));
    expect(")");
  }
  if (eat("WHERE")) {
    if (copy->direction == CopyDirection::To) fail("COPY WHERE requires COPY FROM");
    result.where = expression();
    requireScalar(result.where);
  }
  result.copy = std::move(copy);
  return result;
}
std::optional<Diagnostic> copyOptionError(const ModelCopy &options, SourceRange origin) {
  const bool csv = options.format == CopyFormat::Csv, binary = options.format == CopyFormat::Binary;
  const bool json = options.format == CopyFormat::Json;
  const bool from = options.direction == CopyDirection::From;
  const bool forceQuote = options.forceQuoteAll || !options.forceQuote.empty();
  const bool forceInput = !options.forceNotNull.empty() || !options.forceNull.empty();
  const auto invalid = [&](const char *message, SourceRange option = {}) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, option.end ? option : origin, message};
  };
  if (options.header == CopyHeader::Match && !from) return invalid("COPY HEADER MATCH requires COPY FROM");
  if (json && from) return invalid("COPY FORMAT JSON requires COPY TO", options.formatOrigin);
  if (options.forceArray.value_or(false) && !json)
    return invalid("COPY FORCE_ARRAY requires FORMAT JSON", options.forceArrayOrigin);
  if (options.freeze.value_or(false) && !from) return invalid("COPY FREEZE requires COPY FROM");
  if ((binary || json) && (options.delimiter || options.nullMarker ||
      (options.header && options.header != CopyHeader::Disabled)))
    return invalid(json ? "JSON COPY does not allow DELIMITER, NULL, or an enabled HEADER"
                        : "binary COPY does not allow DELIMITER, NULL, or an enabled HEADER",
                   options.formatOrigin);
  if (!csv && (options.quote || options.escape || forceQuote || forceInput))
    return invalid("COPY QUOTE, ESCAPE and FORCE options require CSV format");
  if (forceQuote && from) return invalid("COPY FORCE_QUOTE requires COPY TO");
  if (forceInput && !from) return invalid("COPY FORCE_NULL and FORCE_NOT_NULL require COPY FROM");
  const auto delimiter = options.delimiter.value_or(csv ? "," : "\t");
  const auto quote = options.quote.value_or("\"");
  const auto oneCharacter = [](const std::string &value) {
    return std::count_if(value.begin(), value.end(), [](unsigned char byte) { return (byte & 0xc0) != 0x80; }) == 1;
  };
  const auto endOfLine = [](const auto &value) { return value.find_first_of("\r\n") != std::string::npos; };
  if (!oneCharacter(delimiter) || endOfLine(delimiter))
    return invalid("COPY delimiter must be one character other than a line break");
  if (!csv && delimiter.size() == 1 && std::string_view("\\.abcdefghijklmnopqrstuvwxyz0123456789").find(delimiter[0]) != std::string_view::npos)
    return invalid("COPY text delimiter conflicts with backslash escaping");
  if (csv && (!oneCharacter(quote) || !oneCharacter(options.escape.value_or(quote)) || delimiter == quote))
    return invalid("COPY CSV quote and escape must each be one character, and quote must differ from delimiter");
  if (options.nullMarker && (endOfLine(*options.nullMarker) || options.nullMarker->find(delimiter) != std::string::npos ||
      (csv && options.nullMarker->find(quote) != std::string::npos)))
    return invalid("COPY NULL marker cannot contain a delimiter, quote, or line break");
  return {};
}
Statement Parser::vacuumStatement() {
  fail("VACUUM syntax is only modeled for PostgreSQL", DiagnosticCode::UnsupportedSyntax);
}
Statement PostgreSQLParser::vacuumStatement() {
  expect("VACUUM");
  Statement statement;
  statement.kind = StatementKind::Vacuum;
  auto vacuum = std::make_shared<VacuumSyntax>();
  using Kind = VacuumOptionKind;
  if (eat("(")) {
    do {
      syntaxNode();
      if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier)
        fail("expected a VACUUM option");
      const auto begin = current().range.begin;
      if (current().kind == TokenKind::Identifier &&
          current().value != canonicalIdentifier(Dialect::PostgreSQL, current().value, false))
        fail("unrecognized PostgreSQL VACUUM option", DiagnosticCode::InvalidQueryShape);
      const auto option = asciiUpper(current().value);
      constexpr std::array kinds{Kind::Full, Kind::Freeze, Kind::Verbose, Kind::Analyze,
          Kind::DisablePageSkipping, Kind::SkipLocked, Kind::IndexCleanup, Kind::ProcessToast,
          Kind::Truncate, Kind::Parallel};
      const auto kind = std::find_if(kinds.begin(), kinds.end(), [&](auto k) {
        return option == vacuumOptionName(k);
      });
      if (kind == kinds.end()) {
        const bool newer = option == "PROCESS_MAIN" || option == "BUFFER_USAGE_LIMIT" ||
            option == "SKIP_DATABASE_STATS" || option == "ONLY_DATABASE_STATS";
        fail("unrecognized PostgreSQL 15 VACUUM option", newer ? DiagnosticCode::UnsupportedSyntax
                                                               : DiagnosticCode::InvalidQueryShape);
      }
      take();
      VacuumOption out{*kind, {}, {begin, 0}};
      if (*kind == Kind::Parallel) {
        out.argument = optionInteger(1024);
      } else if (!at(",") && !at(")")) {
        const auto value = asciiUpper(current().value);
        if (*kind == Kind::IndexCleanup && value == "AUTO" &&
            (current().kind == TokenKind::Word || current().kind == TokenKind::String ||
             current().kind == TokenKind::Identifier)) {
          take();
          out.argument = VacuumIndexCleanup::Auto;
        } else {
          const auto enabled = optionBoolean();
          if (*kind == Kind::IndexCleanup)
            out.argument = enabled ? VacuumIndexCleanup::Enabled : VacuumIndexCleanup::Disabled;
          else out.argument = enabled;
        }
      }
      out.origin.end = previous().range.end;
      vacuum->options.push_back(out);
    } while (eat(","));
    expect(")");
  } else {
    for (auto kind : {Kind::Full, Kind::Freeze, Kind::Verbose, Kind::Analyze}) {
      if (eat(vacuumOptionName(kind)) || (kind == Kind::Analyze && eat("ANALYSE")))
        vacuum->options.push_back({kind, {}, previous().range});
    }
  }
  if (!at(";") && current().kind != TokenKind::End) {
    do {
      syntaxNode();
      const auto begin = current().range.begin;
      if (at("ONLY")) fail("VACUUM ONLY requires PostgreSQL syntax newer than version 15", DiagnosticCode::UnsupportedSyntax);
      auto &target = vacuum->targets.emplace_back();
      target.name = referencedName(NameCompletionKind::Table);
      if (at("*")) fail("explicit VACUUM inheritance requires PostgreSQL syntax newer than version 15", DiagnosticCode::UnsupportedSyntax);
      if (target.name.size() > 3) fail("VACUUM table name has too many qualifiers");
      if (eat("(")) {
        do {
          syntaxNode();
          noteTableColumn(target.name);
          target.columns.push_back(namePart());
        } while (eat(","));
        expect(")");
      }
      target.origin = {begin, previous().range.end};
    } while (eat(","));
  }
  statement.vacuum = std::move(vacuum);
  return statement;
}
bool PostgreSQLParser::nameToken() const {
  if (current().kind==TokenKind::Identifier) return true;
  if (current().kind!=TokenKind::Word) return false;
  const auto kind=postgresKeywordClass(asciiUpper(current().value));
  return kind==PostgreSqlKeywordClass::Ordinary || kind==PostgreSqlKeywordClass::ColumnName;
}
bool PostgreSQLParser::functionNameToken() const {
  if (current().kind==TokenKind::Identifier) return true;
  if (current().kind!=TokenKind::Word) return false;
  const auto kind=postgresKeywordClass(asciiUpper(current().value));
  return kind==PostgreSqlKeywordClass::Ordinary || kind==PostgreSqlKeywordClass::TypeFunction;
}
bool PostgreSQLParser::typeNameToken() const {
  if (functionNameToken()) return true;
  if (current().kind!=TokenKind::Word) return false;
  static const std::set<std::string> systemTypes={
      "BIGINT","BIT","BOOLEAN","CHAR","CHARACTER","DEC","DECIMAL","FLOAT","INT",
      "INTEGER","INTERVAL","JSON","NCHAR","NUMERIC","REAL","SMALLINT","TIME","TIMESTAMP","VARCHAR"};
  return systemTypes.count(asciiUpper(current().value));
}
bool PostgreSQLParser::bareProjectionAliasToken() const {
  if (current().kind==TokenKind::Identifier) return true;
  if (current().kind!=TokenKind::Word) return false;
  // PostgreSQL kwlist.h labels these AS_LABEL. Other words, including many
  // reserved expression keywords, are legal BareColLabel after a projection.
  return !postgresAliasNeedsAs(asciiUpper(current().value));
}
Parser::DdlGrammar PostgreSQLParser::ddlGrammar() const {
  DdlGrammar g;
  g.postgres = true;
  return g;
}
Parser::DmlGrammar PostgreSQLParser::dmlGrammar() const {
  DmlGrammar g;
  g.updateFrom = true;
  g.deleteUsing = true;
  g.conflict = true;
  g.insertTargetAlias = true;
  g.returning = true;
  return g;
}
ExprId PostgreSQLParser::postfix(ExprId base) {
  for (;;) {
    const auto &input=context_.ast.expression(base);
    const auto begin=input.range.begin;
    if (eat("::")) {
      base=castType(base,begin);
      continue;
    }
    if (at(".") && previous().range.end >= input.range.end &&
        (input.kind == ExprKind::PostgresCompositeField || input.kind == ExprKind::Subquery ||
         input.kind == ExprKind::Subscript || input.kind == ExprKind::Parameter ||
         (previous().kind == TokenKind::Symbol && previous().value == ")" &&
          previous().range.end > input.range.end)) &&
        hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::PostgresCompositeFields)) {
      take();
      if (eat("*"))
        return node({ExprKind::PostgresCompositeWildcard, {begin, previous().range.end}, {}, {}, {base}});
      auto field = namePart(true);
      base = node({ExprKind::PostgresCompositeField, {begin, field.range.end}, {}, {field}, {base}});
      continue;
    }
    if (!at("[")) return base;
    if (context_.options.extension != SqlExtension::DuckDb && context_.options.extension != SqlExtension::CrateDb &&
        input.kind!=ExprKind::Name &&
        input.kind!=ExprKind::Parameter && input.kind!=ExprKind::Subquery &&
        input.kind!=ExprKind::PostgresCompositeField && previous().range.end<=input.range.end)
      fail("a PostgreSQL subscript on this expression requires parentheses");
    Expr access{ExprKind::Subscript,{begin,begin},{},{},{base}};
    while (eat("[")) {
      if (access.value.size()>=context_.options.limits.nesting)
        fail("subscript nesting limit exceeded",DiagnosticCode::ResourceLimit);
      const bool lower=!at(":");
      if (lower) access.operands.push_back(expression());
      auto axis=SubscriptKind::Index;
      if (eat(":")) {
        const bool upper=!at("]");
        if (upper) access.operands.push_back(expression());
        axis=lower?(upper?SubscriptKind::Range:SubscriptKind::Lower):
                   (upper?SubscriptKind::Upper:SubscriptKind::Full);
      }
      access.value.push_back(static_cast<char>(axis));
      expect("]");
    }
    access.range.end=previous().range.end;
    base=node(std::move(access));
  }
}
bool PostgreSQLParser::paginationPrimary(std::size_t begin,ExprId id) const {
  const auto symbol=[&](std::size_t i,std::string_view value) {
    return i<cursor_ && tokens_[i].kind==TokenKind::Symbol && tokens_[i].value==value;
  };
  std::size_t parentheses=0,brackets=0;
  bool enclosed=false,outerClosed=false;
  for (auto i=begin;i<cursor_;++i) {
    if (symbol(i,"(")) ++parentheses;
    else if (symbol(i,")")) {
      if (parentheses) --parentheses;
      if (!parentheses && symbol(begin,"(") && !outerClosed) {
        enclosed=i==cursor_-1;
        outerClosed=true;
      }
    } else if (symbol(i,"[")) ++brackets;
    else if (symbol(i,"]") && brackets) --brackets;
    else if (!parentheses && !brackets && symbol(i,"::")) return false;
  }
  if (enclosed) return true;
  const auto &e=context_.ast.expression(id);
  switch (e.kind) {
  case ExprKind::Binary:case ExprKind::LikeEscape:case ExprKind::Between:
  case ExprKind::In:case ExprKind::IsNull:case ExprKind::TruthTest:case ExprKind::Quantified:
  case ExprKind::Collate:
    return false;
  case ExprKind::Unary:
    return cursor_==begin+2 && (symbol(begin,"+") || symbol(begin,"-")) &&
        tokens_[begin+1].kind==TokenKind::Number;
  case ExprKind::Cast:
    return tokens_[begin].kind==TokenKind::Word && asciiUpper(tokens_[begin].value)=="CAST";
  default:return true;
  }
}
ExprId PostgreSQLParser::paginationValue(bool restricted) {
  const auto begin=cursor_;
  const auto value=expression();
  requireScalar(value);
  if (at(",")) fail("PostgreSQL pagination uses OFFSET rather than a comma-separated count");
  if (restricted && !paginationPrimary(begin,value))
    fail("FETCH and OFFSET ROWS require a primary expression, parentheses or a signed numeric literal");
  return value;
}
void PostgreSQLParser::selectPrefix(SelectStatement &s) {
  if (s.distinct && at("ON") && !usesCoreSqlGrammar(context_.options.extension))
    fail("DISTINCT ON requires dialect-specific row selection rules", DiagnosticCode::UnsupportedSyntax);
  distinctOnClause(s);
}
void PostgreSQLParser::pagination(SelectStatement &s) {
  const auto limit = [&] {
    if (!eat("LIMIT")) return false;
    if (!eat("ALL")) s.limit.count = paginationValue();
    s.limit.syntax = LimitSyntax::LimitOffset;
    return true;
  };
  const auto offset = [&] {
    if (!eat("OFFSET")) return;
    const auto begin=cursor_;
    s.limit.offset = paginationValue();
    if ((at("ROW") || at("ROWS")) && !paginationPrimary(begin,s.limit.offset))
      fail("OFFSET ROWS requires a primary or parenthesized expression");
    if (!eat("ROW")) eat("ROWS");
    if (s.limit.syntax == LimitSyntax::None) s.limit.syntax = LimitSyntax::LimitOffset;
  };
  if (limit()) {
    offset();
    return;
  }
  offset();
  if (limit()) return;
  if (eat("FETCH")) {
    if (!eat("FIRST")) expect("NEXT");
    const bool omitted=(at("ROW") || at("ROWS")) && (at("ONLY",1) || at("WITH",1));
    s.limit.count=omitted?node({ExprKind::Number,current().range,"1",{}, {}}):paginationValue(true);
    if (!eat("ROW")) expect("ROWS");
    if (eat("WITH")) {expect("TIES");s.limit.withTies=true;}
    else expect("ONLY");
    s.limit.syntax=LimitSyntax::Fetch;
    if (!s.limit.offset) offset();
  }
}
void PostgreSQLParser::queryTail(SelectStatement &s) {
  if (at("FOR") && rowLockGrammar(context_.dialect, context_.options).keyStrengths) {
    lockingRead(s);
    pagination(s);
    if (at("FOR")) fail("locking clauses must appear together on one side of pagination");
  } else {
    Parser::queryTail(s);
  }
}
void PostgreSQLParser::lockingRead(SelectStatement &s) {
  const auto grammar = rowLockGrammar(context_.dialect, context_.options);
  if (!grammar.keyStrengths) return;
  if (at("FOR") && at("READ", 1)) {
    take();
    take();
    expect("ONLY");
    if (at("FOR")) fail("FOR READ ONLY cannot be combined with a locking clause here");
    return;
  }
  while (at("FOR")) {
    syntaxNode();
    RowLockSyntax lock;
    lock.origin.begin = take().range.begin;
    lock.strength = postgresRowLockStrength();
    if (eat("OF")) {
      do {
        syntaxNode();
        lock.targets.push_back(qualifiedName());
      } while (eat(","));
    }
    if (eat("NOWAIT")) lock.wait = RowLockWait::NoWait;
    else if (eat("SKIP")) {
      expect("LOCKED");
      lock.wait = RowLockWait::SkipLocked;
    } else if (at("WAIT")) {
      if (grammar.update != RowLockWaitGrammar::Integer)
        fail("row locking supports NOWAIT or SKIP LOCKED in this dialect");
      take();
      lock.waitSeconds = std::to_string(ddlUnsignedInteger());
    }
    lock.origin.end = previous().range.end;
    s.rowLocks.push_back(std::move(lock));
  }
}
std::pair<std::string, int> PostgreSQLParser::binaryOperator() const {
  if (usesCoreSqlGrammar(context_.options.extension)) {
    if (current().kind == TokenKind::Symbol &&
        (postgresRegexMatchOperator(current().value) || postgresOverlapOrRangeOperator(current().value)))
      return {current().value, 70};
    if (at("SIMILAR") && (depth_ != postgresSubstringInputDepth_ || at("TO", 1)))
      return {"SIMILAR TO", 60};
  }
  if (current().kind == TokenKind::Symbol &&
      hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::PostgresJsonOperators)) {
    if (const auto op = postgresJsonOperator(current().value)) {
      if (op->right == PostgresOperatorOperand::JsonPath && current().value == "@?" &&
          featureStatus(context_.dialect, context_.options, SqlFeature::PostgresJsonPathOperators) == FeatureStatus::RequiresNewerVersion)
        fail("JSON path operator @? requires PostgreSQL 12 or later", DiagnosticCode::UnsupportedVersion);
      // PostgreSQL's general operator class binds below + and - and above LIKE.
      return {current().value, 70};
    }
  }
  if (at("ILIKE"))
    return {"ILIKE", 60};
  if (at("||"))
    return {"CONCAT", 70};
  if (at("%"))
    return {"%", 90};
  return Parser::binaryOperator();
}
int PostgreSQLParser::precedence(std::string_view op) const {
  if (op == "BETWEEN" || op == "IN" || op == "LIKE" || op == "ILIKE")
    return 60;
  return Parser::precedence(op);
}
} // namespace quesail::sql::compiler
