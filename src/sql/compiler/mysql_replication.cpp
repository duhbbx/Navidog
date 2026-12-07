#include "mysql_replication.hpp"
#include "parser.hpp"
#include <algorithm>
#include <charconv>
#include <limits>

namespace quesail::sql::compiler {
namespace {
using Action = MySqlReplicationAction;
using Until = MySqlReplicationStopAt;
enum class ValueKind { Text, NullableText, Number, Toggle, Decimal, Account, ServerIds, PrimaryKeyMode, AnonymousGtid };
struct Option {
  std::string_view current, legacy;
  ValueKind kind;
  int sincePatch = 0;
  std::uint64_t maximum = std::numeric_limits<std::uint64_t>::max();
};
constexpr Option sourceOptions[] = {
    {"SOURCE_BIND", "MASTER_BIND", ValueKind::Text},
    {"SOURCE_HOST", "MASTER_HOST", ValueKind::Text},
    {"SOURCE_USER", "MASTER_USER", ValueKind::Text},
    {"SOURCE_PASSWORD", "MASTER_PASSWORD", ValueKind::Text},
    {"SOURCE_PORT", "MASTER_PORT", ValueKind::Number},
    {"PRIVILEGE_CHECKS_USER", {}, ValueKind::Account, 18},
    {"REQUIRE_ROW_FORMAT", {}, ValueKind::Toggle, 19},
    {"REQUIRE_TABLE_PRIMARY_KEY_CHECK", {}, ValueKind::PrimaryKeyMode, 20},
    {"ASSIGN_GTIDS_TO_ANONYMOUS_TRANSACTIONS", {}, ValueKind::AnonymousGtid, 23},
    {"SOURCE_LOG_FILE", "MASTER_LOG_FILE", ValueKind::Text},
    {"SOURCE_LOG_POS", "MASTER_LOG_POS", ValueKind::Number},
    {"SOURCE_AUTO_POSITION", "MASTER_AUTO_POSITION", ValueKind::Number},
    {"RELAY_LOG_FILE", {}, ValueKind::Text},
    {"RELAY_LOG_POS", {}, ValueKind::Number},
    {"SOURCE_HEARTBEAT_PERIOD", "MASTER_HEARTBEAT_PERIOD", ValueKind::Decimal},
    {"SOURCE_CONNECT_RETRY", "MASTER_CONNECT_RETRY", ValueKind::Number},
    {"SOURCE_RETRY_COUNT", "MASTER_RETRY_COUNT", ValueKind::Number},
    {"SOURCE_CONNECTION_AUTO_FAILOVER", {}, ValueKind::Toggle, 22},
    {"SOURCE_DELAY", "MASTER_DELAY", ValueKind::Number, 0, 2147483647},
    {"SOURCE_COMPRESSION_ALGORITHMS", "MASTER_COMPRESSION_ALGORITHMS", ValueKind::Text, 18},
    {"SOURCE_ZSTD_COMPRESSION_LEVEL", "MASTER_ZSTD_COMPRESSION_LEVEL", ValueKind::Number, 18, 22},
    {"SOURCE_SSL", "MASTER_SSL", ValueKind::Number},
    {"SOURCE_SSL_CA", "MASTER_SSL_CA", ValueKind::Text},
    {"SOURCE_SSL_CAPATH", "MASTER_SSL_CAPATH", ValueKind::Text},
    {"SOURCE_SSL_CERT", "MASTER_SSL_CERT", ValueKind::Text},
    {"SOURCE_SSL_CRL", "MASTER_SSL_CRL", ValueKind::Text},
    {"SOURCE_SSL_CRLPATH", "MASTER_SSL_CRLPATH", ValueKind::Text},
    {"SOURCE_SSL_KEY", "MASTER_SSL_KEY", ValueKind::Text},
    {"SOURCE_SSL_CIPHER", "MASTER_SSL_CIPHER", ValueKind::Text},
    {"SOURCE_SSL_VERIFY_SERVER_CERT", "MASTER_SSL_VERIFY_SERVER_CERT", ValueKind::Number},
    {"SOURCE_TLS_VERSION", "MASTER_TLS_VERSION", ValueKind::Text},
    {"SOURCE_TLS_CIPHERSUITES", "MASTER_TLS_CIPHERSUITES", ValueKind::NullableText, 19},
    {"SOURCE_PUBLIC_KEY_PATH", "MASTER_PUBLIC_KEY_PATH", ValueKind::Text, 11},
    {"GET_SOURCE_PUBLIC_KEY", "GET_MASTER_PUBLIC_KEY", ValueKind::Number, 11},
    {"NETWORK_NAMESPACE", {}, ValueKind::Text, 22},
    {"IGNORE_SERVER_IDS", {}, ValueKind::ServerIds},
    {"GTID_ONLY", {}, ValueKind::Toggle, 27}};
constexpr Option connectionOptions[] = {{"USER", {}, ValueKind::Text}, {"PASSWORD", {}, ValueKind::Text},
    {"DEFAULT_AUTH", {}, ValueKind::Text}, {"PLUGIN_DIR", {}, ValueKind::Text}};

const Option *sourceOption(std::string_view name) {
  for (const auto &option : sourceOptions)
    if (option.current == name || (!option.legacy.empty() && option.legacy == name)) return &option;
  return nullptr;
}

bool isLogCoordinate(std::string_view option) {
  return option == "SOURCE_LOG_FILE" || option == "SOURCE_LOG_POS" ||
         option == "RELAY_LOG_FILE" || option == "RELAY_LOG_POS";
}
} // namespace

std::string_view mySqlReplicationOptionSpelling(const MySqlReplicationOption &value) {
  if (const auto *option = sourceOption(value.name)) return value.legacy && !option->legacy.empty() ? option->legacy : option->current;
  for (const auto &option : connectionOptions)
    if (option.current == value.name) return option.current;
  return {};
}
std::string_view mySqlReplicationHead(const MySqlReplication &replication) {
  switch (replication.action) {
  case Action::Start: return replication.legacy ? "START SLAVE" : "START REPLICA";
  case Action::Stop: return replication.legacy ? "STOP SLAVE" : "STOP REPLICA";
  case Action::Reset: return "RESET";
  case Action::PurgeBinaryLogs: return replication.legacy ? "PURGE MASTER LOGS" : "PURGE BINARY LOGS";
  case Action::ChangeSource: return replication.legacy ? "CHANGE MASTER TO" : "CHANGE REPLICATION SOURCE TO";
  case Action::FlushPrivileges: return replication.local ? "FLUSH LOCAL PRIVILEGES" : "FLUSH PRIVILEGES";
  }
  return {};
}
std::string_view mySqlReplicationResetSpelling(const MySqlReplication::Reset &reset) {
  if (reset.binaryLogs) return reset.legacy ? "MASTER" : "BINARY LOGS AND GTIDS";
  return reset.legacy ? "SLAVE" : "REPLICA";
}
bool mySqlReplicationOptionSecret(const MySqlReplicationOption &value) {
  return value.name == "SOURCE_PASSWORD" || value.name == "PASSWORD";
}
void selectMySqlReplicationTerminology(MySqlReplication &replication, const LanguageOptions &target) {
  if (!target.mySqlVersion) return;
  const auto select = [&](bool &legacy, int major, int minor, int patch) {
    if (target.mySqlAtLeast(8, 4)) legacy = false;
    else if (!target.mySqlAtLeast(major, minor, patch)) legacy = true;
  };
  if (replication.action == Action::Start || replication.action == Action::Stop) select(replication.legacy, 8, 0, 22);
  else if (replication.action == Action::ChangeSource) select(replication.legacy, 8, 0, 23);
  else if (replication.action == Action::PurgeBinaryLogs && target.mySqlAtLeast(8, 4)) replication.legacy = false;
  for (auto &entry : replication.resets) {
    if (entry.binaryLogs) select(entry.legacy, 8, 2, 0);
    else select(entry.legacy, 8, 0, 22);
  }
  for (auto &option : replication.options)
    if (const auto *definition = sourceOption(option.name); definition && !definition->legacy.empty())
      select(option.legacy, 8, 0, 23);
}

bool Parser::mySqlReplicationAhead() const {
  if (context_.dialect != Dialect::MySQL || context_.options.extension != SqlExtension::None) return false;
  if (at("START") || at("STOP")) return at("REPLICA", 1) || at("SLAVE", 1);
  if (at("RESET")) return at("REPLICA", 1) || at("SLAVE", 1) || at("BINARY", 1) || at("MASTER", 1);
  if (at("CHANGE")) return at("REPLICATION", 1) || at("MASTER", 1);
  if (at("PURGE")) return at("BINARY", 1) || at("MASTER", 1);
  return at("FLUSH") && (at("PRIVILEGES", 1) ||
      ((at("LOCAL", 1) || at("NO_WRITE_TO_BINLOG", 1)) && at("PRIVILEGES", 2)));
}

Statement Parser::mySqlReplicationStatement() {
  Statement result;
  result.kind = StatementKind::MySqlReplication;
  auto command = std::make_shared<MySqlReplication>();
  result.mySqlReplication = command;
  if (nameCompletionProbe_) nameCompletionProbe_->mySqlReplication = true;
  const auto choices = [&](std::initializer_list<std::string_view> words) {
    if (completionNameAhead())
      for (auto word : words)
        if (!word.empty() && std::find(nameCompletionProbe_->keywords.begin(), nameCompletionProbe_->keywords.end(), word) ==
            nameCompletionProbe_->keywords.end()) nameCompletionProbe_->keywords.emplace_back(word);
  };
  const auto diagnose = [&](DiagnosticCode code, SourceRange range, const char *message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({code, range, message});
  };
  const auto modernOnly = context_.options.mySqlVersion && context_.options.mySqlAtLeast(8, 4);
  const auto warnVersion = [&](bool legacy, int minor, int patch, SourceRange range) {
    if (legacy && modernOnly)
      diagnose(DiagnosticCode::UnsupportedVersion, range, "this legacy replication spelling was removed in MySQL 8.4");
    else if (!legacy && !context_.options.mySqlAtLeast(8, minor, patch))
      diagnose(DiagnosticCode::UnsupportedVersion, range, "this replication spelling requires a newer MySQL version");
  };
  const auto string = [&]() {
    if (current().kind != TokenKind::String) fail("expected a quoted MySQL replication value");
    return take().value;
  };
  const auto number = [&]() {
    const auto &token = current();
    std::uint64_t value = 0;
    const auto end = token.value.data() + token.value.size();
    const auto parsed = std::from_chars(token.value.data(), end, value);
    if (token.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end)
      fail("expected an unsigned replication value");
    take();
    return value;
  };
  const auto channel = [&]() -> std::optional<std::string> {
    choices({"FOR CHANNEL"});
    if (!eat("FOR")) return {};
    choices({"CHANNEL"});
    expect("CHANNEL");
    return string();
  };
  const auto readOption = [&](const Option &definition, bool legacy) {
    MySqlReplicationOption option;
    option.name = definition.current;
    option.legacy = legacy;
    option.origin.begin = take().range.begin;
    if (!definition.legacy.empty()) warnVersion(legacy, 0, 23, previous().range);
    if (definition.sincePatch && !context_.options.mySqlAtLeast(8, 0, definition.sincePatch))
      diagnose(DiagnosticCode::UnsupportedVersion, previous().range, "this replication option requires a newer MySQL version");
    expect("=");
    switch (definition.kind) {
    case ValueKind::NullableText:
      if (eat("NULL")) break;
      [[fallthrough]];
    case ValueKind::Text:
      option.quotedValue = true;
      option.value = string();
      if (command->action == Action::ChangeSource && std::get<std::string>(option.value).find('\n') != std::string::npos)
        diagnose(DiagnosticCode::InvalidQueryShape, previous().range, "MySQL replication options cannot contain a line feed");
      break;
    case ValueKind::Toggle:
    case ValueKind::Number: {
      const auto value = number();
      if (value > definition.maximum || (definition.kind == ValueKind::Toggle && value > 1))
        diagnose(DiagnosticCode::InvalidQueryShape, previous().range, "MySQL replication option is outside its allowed range");
      option.value = value;
      break;
    }
    case ValueKind::Decimal: {
      if (current().kind != TokenKind::Number) fail("expected a numeric replication interval");
      option.value = take().value;
      break;
    }
    case ValueKind::Account:
      if (!eat("NULL")) {
        auto account = mySqlRoleAccount();
        if (account.name.empty()) diagnose(DiagnosticCode::InvalidQueryShape, account.range, "replication privilege checks require a named account");
        option.value = std::move(account);
      }
      break;
    case ValueKind::ServerIds: {
      std::vector<std::uint64_t> ids;
      expect("(");
      if (!eat(")")) {
        do {
          if (ids.size() >= 256) fail("replication server ID list exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
          const auto id = number();
          if (id > std::numeric_limits<std::uint32_t>::max())
            diagnose(DiagnosticCode::InvalidQueryShape, previous().range, "replication server ID exceeds the unsigned 32-bit range");
          ids.push_back(id);
        } while (eat(","));
        expect(")");
      }
      option.value = std::move(ids);
      break;
    }
    case ValueKind::PrimaryKeyMode:
      choices({"STREAM", "ON", "OFF", "GENERATE"});
      if (!at("STREAM") && !at("ON") && !at("OFF") && !at("GENERATE")) fail("expected a replication primary-key checking mode");
      option.value = asciiUpper(take().value);
      break;
    case ValueKind::AnonymousGtid:
      choices({"OFF", "LOCAL"});
      if (at("OFF") || at("LOCAL")) option.value = asciiUpper(take().value);
      else { option.quotedValue = true; option.value = string(); }
      break;
    }
    option.origin.end = previous().range.end;
    return option;
  };
  if (eat("FLUSH")) {
    command->action = Action::FlushPrivileges;
    command->local = eat("LOCAL") || eat("NO_WRITE_TO_BINLOG");
    expect("PRIVILEGES");
    return result;
  }
  if (eat("RESET")) {
    command->action = Action::Reset;
    do {
      if (command->resets.size() >= 16) fail("replication reset list exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
      auto &reset = command->resets.emplace_back();
      if (context_.options.mySqlAtLeast(8, 2)) choices({"BINARY LOGS AND GTIDS"});
      if (context_.options.mySqlAtLeast(8, 0, 22)) choices({"REPLICA"});
      if (!modernOnly) choices({"MASTER", "SLAVE"});
      reset.binaryLogs = at("BINARY") || at("MASTER");
      if (reset.binaryLogs) {
        reset.legacy = eat("MASTER");
        if (!reset.legacy) {
          expect("BINARY"); expect("LOGS"); expect("AND"); expect("GTIDS");
        }
        warnVersion(reset.legacy, 2, 0, previous().range);
        choices({"TO"});
        if (eat("TO")) {
          reset.nextLogIndex = number();
          if (*reset.nextLogIndex < 1 || *reset.nextLogIndex > 2000000000)
            diagnose(DiagnosticCode::InvalidQueryShape, previous().range, "binary log index must be between 1 and 2000000000");
        }
      } else {
        reset.legacy = eat("SLAVE");
        if (!reset.legacy) expect("REPLICA");
        warnVersion(reset.legacy, 0, 22, previous().range);
        choices({"ALL"});
        reset.all = eat("ALL");
        reset.channel = channel();
      }
    } while (eat(","));
    return result;
  }
  if (eat("PURGE")) {
    command->action = Action::PurgeBinaryLogs;
    command->legacy = eat("MASTER");
    if (!command->legacy) expect("BINARY");
    if (command->legacy) warnVersion(true, 0, 0, previous().range);
    expect("LOGS");
    choices({"TO", "BEFORE"});
    if (eat("TO")) command->logFile = string();
    else {
      expect("BEFORE");
      const auto date = expression();
      requireScalar(date);
      result.arguments.push_back(date);
    }
    return result;
  }
  if (eat("CHANGE")) {
    command->action = Action::ChangeSource;
    command->legacy = eat("MASTER");
    if (!command->legacy) { expect("REPLICATION"); expect("SOURCE"); }
    warnVersion(command->legacy, 0, 23, previous().range);
    expect("TO");
    do {
      if (command->options.size() >= 64) fail("replication option list exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
      if (completionNameAhead())
        for (const auto &option : sourceOptions)
          if (!option.sincePatch || context_.options.mySqlAtLeast(8, 0, option.sincePatch))
            choices({!option.legacy.empty() && !context_.options.mySqlAtLeast(8, 0, 23) ? option.legacy : option.current});
      const auto spelling = asciiUpper(current().value);
      const auto *definition = current().kind == TokenKind::Word ? sourceOption(spelling) : nullptr;
      if (!definition) fail("unsupported or invalid MySQL replication source option", DiagnosticCode::UnsupportedSyntax);
      command->options.push_back(readOption(*definition, spelling == definition->legacy));
    } while (eat(","));
    command->channel = channel();
    const auto enabled = [&](std::string_view name) {
      const auto found = std::find_if(command->options.rbegin(), command->options.rend(), [&](const auto &option) { return option.name == name; });
      return found != command->options.rend() && std::get<std::uint64_t>(found->value) != 0;
    };
    if (enabled("SOURCE_AUTO_POSITION"))
      for (const auto &option : command->options)
        if (isLogCoordinate(option.name))
          diagnose(DiagnosticCode::InvalidQueryShape, option.origin, "GTID auto-position cannot be mixed with replication file coordinates");
    return result;
  }
  if (eat("START")) command->action = Action::Start;
  else { expect("STOP"); command->action = Action::Stop; }
  command->legacy = eat("SLAVE");
  if (!command->legacy) expect("REPLICA");
  warnVersion(command->legacy, 0, 22, previous().range);
  choices({"IO_THREAD", "SQL_THREAD"});
  if (at("IO_THREAD") || at("SQL_THREAD")) {
    do {
      choices({"IO_THREAD", "SQL_THREAD"});
      if (eat("IO_THREAD")) command->ioThread = true;
      else { expect("SQL_THREAD"); command->sqlThread = true; }
    } while (eat(","));
  }
  if (command->action == Action::Start) {
    choices({"UNTIL"});
    if (eat("UNTIL")) {
      choices({"SQL_BEFORE_GTIDS", "SQL_AFTER_GTIDS", "SQL_AFTER_MTS_GAPS", "RELAY_LOG_FILE", "RELAY_LOG_POS"});
      if (context_.options.mySqlAtLeast(8, 0, 23)) choices({"SOURCE_LOG_FILE", "SOURCE_LOG_POS"});
      if (!modernOnly) choices({"MASTER_LOG_FILE", "MASTER_LOG_POS"});
      if (eat("SQL_AFTER_MTS_GAPS")) command->until = Until::AfterParallelGaps;
      else if (at("SQL_BEFORE_GTIDS") || at("SQL_AFTER_GTIDS")) {
        command->until = eat("SQL_BEFORE_GTIDS") ? Until::BeforeGtid : Until::AfterGtid;
        if (command->until == Until::AfterGtid) expect("SQL_AFTER_GTIDS");
        expect("=");
        command->gtidSet = string();
      } else {
        for (std::size_t i = 0; i < 2; ++i) {
          if (i) {
            expect(",");
            const auto &first = command->options.front().name;
            if (first == "RELAY_LOG_FILE") choices({"RELAY_LOG_POS"});
            else if (first == "RELAY_LOG_POS") choices({"RELAY_LOG_FILE"});
            else if (first == "SOURCE_LOG_FILE") {
              if (context_.options.mySqlAtLeast(8, 0, 23)) choices({"SOURCE_LOG_POS"});
              if (!modernOnly) choices({"MASTER_LOG_POS"});
            } else {
              if (context_.options.mySqlAtLeast(8, 0, 23)) choices({"SOURCE_LOG_FILE"});
              if (!modernOnly) choices({"MASTER_LOG_FILE"});
            }
          }
          const auto spelling = asciiUpper(current().value);
          const auto *definition = current().kind == TokenKind::Word ? sourceOption(spelling) : nullptr;
          if (!definition || !isLogCoordinate(definition->current)) fail("expected replication log coordinates");
          command->options.push_back(readOption(*definition, spelling == definition->legacy));
        }
        const auto &first = command->options[0].name, &second = command->options[1].name;
        if ((first == "SOURCE_LOG_FILE" && second == "SOURCE_LOG_POS") ||
            (second == "SOURCE_LOG_FILE" && first == "SOURCE_LOG_POS")) command->until = Until::SourcePosition;
        else if ((first == "RELAY_LOG_FILE" && second == "RELAY_LOG_POS") ||
                 (second == "RELAY_LOG_FILE" && first == "RELAY_LOG_POS")) command->until = Until::RelayPosition;
        else fail("replication UNTIL requires the file name and position for the same log");
      }
    }
    for (const auto &option : connectionOptions) {
      choices({option.current});
      if (at(option.current)) {
        command->options.push_back(readOption(option, false));
        if (command->sqlThread && !command->ioThread)
          diagnose(DiagnosticCode::InvalidQueryShape, command->options.back().origin,
                   "replication connection options require the receiver thread");
      }
    }
  }
  command->channel = channel();
  return result;
}
} // namespace quesail::sql::compiler
