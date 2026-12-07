#include "frontends.hpp"

#include <algorithm>
#include <charconv>
#include <limits>

namespace quesail::sql::compiler {
namespace {
using Action = SnowflakeDynamicAction;

std::string_view trimBlanks(std::string_view text) {
  constexpr std::string_view whitespace = " \t\n\r";
  const auto begin = text.find_first_not_of(whitespace);
  return begin == text.npos ? std::string_view{} : text.substr(begin, text.find_last_not_of(whitespace) - begin + 1);
}

std::optional<std::uint64_t> lagInSeconds(std::string_view value) {
  value = trimBlanks(value);
  if (value.empty()) return {};
  std::uint64_t count = 0;
  const auto parsed = std::from_chars(value.data(), value.data() + value.size(), count);
  if (parsed.ec != std::errc() || parsed.ptr == value.data() + value.size() ||
      std::string_view(" \t\n\r").find(*parsed.ptr) == value.npos) return {};
  const auto unit = asciiUpper(trimBlanks(value.substr(static_cast<std::size_t>(parsed.ptr - value.data()))));
  std::uint64_t factor = 1;
  if (unit == "MINUTE" || unit == "MINUTES") factor = 60;
  else if (unit == "HOUR" || unit == "HOURS") factor = 3600;
  else if (unit == "DAY" || unit == "DAYS") factor = 86400;
  else if (unit != "SECOND" && unit != "SECONDS") return {};
  if (count > std::numeric_limits<std::uint64_t>::max() / factor) return {};
  return count * factor;
}
} // namespace

void SnowflakeParser::dynamicTableOptions(DdlSyntax &ddl, BasicSnowflakeDynamicTable<NamePart> &table, bool create) {
  bool requireOption = !create;
  do {
    if (completionNameAhead()) {
      auto &choices = nameCompletionProbe_->keywords;
      if (!table.lag) choices.emplace_back("TARGET_LAG");
      if (!table.schedulerEnabled) choices.emplace_back("SCHEDULER");
      if (!table.warehouse) choices.emplace_back("WAREHOUSE");
      if (!table.initializationWarehouse) choices.emplace_back("INITIALIZATION_WAREHOUSE");
      if (!table.retentionDays) choices.emplace_back("DATA_RETENTION_TIME_IN_DAYS");
      if (!table.extensionDays) choices.emplace_back("MAX_DATA_EXTENSION_TIME_IN_DAYS");
      if (!ddl.tableComment) choices.emplace_back("COMMENT");
      if (create) {
        if (!table.refresh) choices.emplace_back("REFRESH_MODE");
        if (!table.initialize) choices.emplace_back("INITIALIZE");
        if (table.warehouse && (table.lag || table.schedulerEnabled == false)) choices.emplace_back("AS");
      }
    }
    const auto duplicate = [&](bool present, const char *option) {
      if (present) fail(std::string("duplicate Snowflake dynamic table option: ") + option);
    };
    if (eat("TARGET_LAG")) {
      duplicate(table.lag.has_value(), "TARGET_LAG");
      expect("=");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"DOWNSTREAM"};
      const auto origin = current().range;
      std::optional<std::uint64_t> seconds;
      if (!eat("DOWNSTREAM")) {
        if (current().kind != TokenKind::String)
          fail("Snowflake TARGET_LAG needs a duration such as '5 minutes' or DOWNSTREAM");
        seconds = lagInSeconds(current().value);
        if (!seconds || *seconds < 60)
          fail("Snowflake TARGET_LAG must be a valid duration of at least 60 seconds", DiagnosticCode::InvalidQueryShape);
        take();
      }
      table.lag = SnowflakeDynamicLag{seconds, origin};
    } else if (eat("SCHEDULER")) {
      duplicate(table.schedulerEnabled.has_value(), "SCHEDULER");
      expect("=");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"ENABLE", "DISABLE"};
      if (eat("ENABLE")) table.schedulerEnabled = true;
      else {
        expect("DISABLE");
        table.schedulerEnabled = false;
      }
    } else if (at("WAREHOUSE") || at("INITIALIZATION_WAREHOUSE")) {
      const bool initialization = at("INITIALIZATION_WAREHOUSE");
      const auto option = take();
      auto &warehouse = initialization ? table.initializationWarehouse : table.warehouse;
      duplicate(warehouse.has_value(), option.value.c_str());
      expect("=");
      warehouse = namePart();
    } else if (at("DATA_RETENTION_TIME_IN_DAYS") || at("MAX_DATA_EXTENSION_TIME_IN_DAYS")) {
      const bool retention = at("DATA_RETENTION_TIME_IN_DAYS");
      const auto option = take();
      auto &days = retention ? table.retentionDays : table.extensionDays;
      duplicate(days.has_value(), option.value.c_str());
      expect("=");
      days = ddlUnsignedInteger();
    } else if (create && eat("REFRESH_MODE")) {
      duplicate(table.refresh.has_value(), "REFRESH_MODE");
      expect("=");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"AUTO", "FULL", "INCREMENTAL", "ADAPTIVE"};
      if (eat("AUTO")) table.refresh = SnowflakeDynamicRefresh::Auto;
      else if (eat("FULL")) table.refresh = SnowflakeDynamicRefresh::Full;
      else if (eat("INCREMENTAL")) table.refresh = SnowflakeDynamicRefresh::Incremental;
      else if (eat("ADAPTIVE")) table.refresh = SnowflakeDynamicRefresh::Adaptive;
      else if (at("CUSTOM_INCREMENTAL"))
        fail("Snowflake custom incremental refresh requires a REFRESH USING definition", DiagnosticCode::UnsupportedSyntax);
      else fail("expected a Snowflake dynamic table refresh mode");
    } else if (create && eat("INITIALIZE")) {
      duplicate(table.initialize.has_value(), "INITIALIZE");
      expect("=");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"ON_CREATE", "ON_SCHEDULE"};
      if (eat("ON_CREATE")) table.initialize = SnowflakeDynamicInitialize::OnCreate;
      else {
        expect("ON_SCHEDULE");
        table.initialize = SnowflakeDynamicInitialize::OnSchedule;
      }
    } else if (eat("COMMENT")) {
      duplicate(ddl.tableComment.has_value(), "COMMENT");
      expect("=");
      if (current().kind != TokenKind::String) fail("dynamic table COMMENT requires a text literal");
      const auto comment = take();
      ddl.tableComment = comment.value;
      ddl.tableCommentOrigin = comment.range;
    } else {
      if (requireOption)
        fail("expected a Snowflake dynamic table option");
      break;
    }
    syntaxNode();
    requireOption = !create && eat(",");
  } while (true);
  if (table.retentionDays && *table.retentionDays > (table.transient ? 1u : 90u))
    fail("Snowflake dynamic table retention exceeds the limits for its table type", DiagnosticCode::InvalidQueryShape);
  if (table.schedulerEnabled == false && table.lag)
    fail("Snowflake SCHEDULER = DISABLE cannot be combined with TARGET_LAG", DiagnosticCode::InvalidQueryShape);
}

std::optional<Statement> SnowflakeParser::dialectStatement() {
  const bool create = at("CREATE"), alter = at("ALTER");
  if (!create && !alter && !at("DROP")) return {};
  const bool replace = create && at("OR", 1) && at("REPLACE", 2);
  std::size_t offset = replace ? 3 : 1;
  const bool transient = create && at("TRANSIENT", offset);
  if (transient) ++offset;
  if (!at("DYNAMIC", offset) || !at("TABLE", offset + 1)) return {};

  const auto start = take().range.begin;
  for (std::size_t index = 0; index < offset; ++index) take();
  expect("TABLE");
  Statement statement;
  statement.kind = create ? StatementKind::Create : alter ? StatementKind::Alter : StatementKind::Drop;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  ddl.orReplace = replace;
  if (create) ifNotExists(ddl);
  else ifExists(ddl);
  ddl.name = referencedName(NameCompletionKind::Table);
  if (ddl.name.size() > 3) fail("Snowflake dynamic tables allow at most three name parts");
  auto table = std::make_shared<BasicSnowflakeDynamicTable<NamePart>>();
  table->transient = transient;
  if (create) {
    if (eat("(")) {
      std::optional<bool> typed;
      do {
        syntaxNode();
        const auto name = namePart();
        const bool hasType = !at("COMMENT") && !at(",") && !at(")");
        if (typed && *typed != hasType) fail("dynamic table declarations must consistently include or omit column types");
        typed = hasType;
        std::optional<BasicTypeSpec<QualifiedName>> type;
        if (hasType) type = typeSpec();
        std::optional<std::string> comment;
        if (eat("COMMENT")) {
          if (current().kind != TokenKind::String) fail("column COMMENT requires a text literal");
          comment = take().value;
        }
        if (type) {
          BasicColumnSpec<NamePart, QualifiedName> column;
          column.name = name;
          column.type = std::move(*type);
          column.comment = comment;
          column.origin = {name.range.begin, previous().range.end};
          ddl.definitions.push_back(std::move(column));
        }
        ddl.columns.push_back(name);
        table->columnComments.push_back(std::move(comment));
      } while (eat(","));
      expect(")");
    }
    dynamicTableOptions(ddl, *table, true);
    if (!table->warehouse) fail("Snowflake dynamic table definition requires WAREHOUSE", DiagnosticCode::InvalidQueryShape);
    if (!table->lag && table->schedulerEnabled != false)
      fail("Snowflake dynamic table definition requires TARGET_LAG unless scheduling is disabled", DiagnosticCode::InvalidQueryShape);
    expect("AS");
    statement.source = storeQuery(select(false, true));
  } else if (alter) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"REFRESH", "RESUME", "SUSPEND", "RENAME TO", "SET"};
    if (at(",") || at("REFRESH")) {
      table->action = Action::Refresh;
      ddl.names.push_back(ddl.name);
      while (eat(",")) {
        syntaxNode();
        auto target = referencedName(NameCompletionKind::Table);
        if (target.size() > 3) fail("Snowflake dynamic tables allow at most three name parts");
        ddl.names.push_back(std::move(target));
      }
      expect("REFRESH");
      if (eat("COPY")) {
        expect("SESSION");
        table->copySession = true;
      }
    } else if (eat("SUSPEND")) table->action = Action::Suspend;
    else if (eat("RESUME")) table->action = Action::Resume;
    else if (eat("RENAME")) {
      table->action = Action::Rename;
      expect("TO");
      auto target = referencedName(NameCompletionKind::Table);
      if (target.size() > 3) fail("Snowflake dynamic tables allow at most three name parts");
      ddl.renames.emplace_back(ddl.name, std::move(target));
    } else if (eat("SET")) {
      table->action = Action::Set;
      dynamicTableOptions(ddl, *table, false);
    } else fail("unsupported Snowflake ALTER DYNAMIC TABLE action", DiagnosticCode::UnsupportedSyntax);
  } else {
    table->action = Action::Drop;
    ddl.names.push_back(ddl.name);
  }
  table->origin = {start, previous().range.end};
  ddl.snowflakeDynamicTable = std::move(table);
  return statement;
}
} // namespace quesail::sql::compiler
