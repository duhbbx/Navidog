#include "vitess_inspection.hpp"
#include "frontends/frontends.hpp"

#include <algorithm>
#include <initializer_list>
#include <iterator>

namespace navidog::sql::compiler {
namespace {

enum class ShowTarget { None, Route, Table, Migration };
enum class ShowFilter { None, Like, LikeOrIgnoredWhere, LikeOrWhere };
struct ShowForm {
  std::string_view phrase;
  VitessShowKind kind;
  ShowTarget target;
  ShowFilter filter;

  constexpr ShowForm(std::string_view phrase, VitessShowKind kind, ShowTarget target = ShowTarget::None,
                     ShowFilter filter = ShowFilter::None)
      : phrase(phrase), kind(kind), target(target), filter(filter) {}
};

constexpr ShowForm showForms[]{
    {"SHOW KEYSPACES", VitessShowKind::Keyspaces, ShowTarget::None, ShowFilter::LikeOrIgnoredWhere},
    {"SHOW VITESS_KEYSPACES", VitessShowKind::Keyspaces, ShowTarget::None, ShowFilter::LikeOrIgnoredWhere},
    {"SHOW VITESS_SHARDS", VitessShowKind::Shards, ShowTarget::None, ShowFilter::LikeOrIgnoredWhere},
    {"SHOW VITESS_TABLETS", VitessShowKind::Tablets, ShowTarget::None, ShowFilter::LikeOrIgnoredWhere},
    {"SHOW VITESS_TARGET", VitessShowKind::Target},
    {"SHOW VITESS_REPLICATION_STATUS", VitessShowKind::ReplicationStatus, ShowTarget::None, ShowFilter::Like},
    {"SHOW VITESS_METADATA VARIABLES", VitessShowKind::MetadataVariables, ShowTarget::None, ShowFilter::Like},
    {"SHOW VSCHEMA TABLES", VitessShowKind::VSchemaTables},
    {"SHOW VSCHEMA KEYSPACES", VitessShowKind::VSchemaKeyspaces},
    {"SHOW VSCHEMA VINDEXES", VitessShowKind::VSchemaVindexes, ShowTarget::Table},
    {"SHOW VITESS_MIGRATIONS", VitessShowKind::Migrations, ShowTarget::Route, ShowFilter::LikeOrWhere},
    {"SHOW VITESS_MIGRATION", VitessShowKind::MigrationLogs, ShowTarget::Migration},
    {"SHOW VITESS_THROTTLED_APPS", VitessShowKind::ThrottledApps},
    {"SHOW VITESS_THROTTLER STATUS", VitessShowKind::ThrottlerStatus},
    {"SHOW GLOBAL GTID_EXECUTED", VitessShowKind::GlobalGtid, ShowTarget::Route},
    {"SHOW GLOBAL VGTID_EXECUTED", VitessShowKind::GlobalVGtid, ShowTarget::Route},
};

constexpr std::string_view explainModes[]{"PLAN", "QUERIES", "ALL", "TRACE", "KEYS"};
constexpr std::string_view whiteSpace = " \t\r\n\v\f";

void vexplainDirective(VitessExplain &command, std::string_view comment, SourceRange range) {
  if (comment.substr(0, 5) != "/*vt+") return;
  // VTGate splits directive comments on whitespace, skipping the first and last fields.
  auto position = comment.find_first_of(whiteSpace);
  const auto last = comment.find_last_of(whiteSpace);
  if (position == std::string_view::npos) return;
  while ((position = comment.find_first_not_of(whiteSpace, position)) < last) {
    const auto end = comment.find_first_of(whiteSpace, position);
    const auto field = comment.substr(position, end - position);
    const auto equal = field.find('=');
    if (asciiUpper(field.substr(0, equal)) == "EXECUTE_DML_QUERIES") {
      const auto value = equal == std::string_view::npos ? std::string_view("true") : field.substr(equal + 1);
      command.allowDml = value == "1" || value == "t" || value == "T" ||
                         value == "true" || value == "True" || value == "TRUE";
      command.executeDmlDirective = range;
    }
    position = end;
  }
}

void appendColumns(TableDefinition &output, std::initializer_list<std::string_view> fields,
                   ValueType type = ValueType::String) {
  for (const auto field : fields) output.columns.push_back({std::string(field), type});
}

TableDefinition migrationOutput() {
  TableDefinition output;
  output.name = "schema_migrations";
  using T = ValueType;
  // This shape follows the VTTablet sidecar schema for engine 24.0.
  const std::pair<std::string_view, T> columns[]{
      {"id", T::Integer}, {"migration_uuid", T::String}, {"keyspace", T::String}, {"shard", T::String},
      {"mysql_schema", T::String}, {"mysql_table", T::String}, {"migration_statement", T::String},
      {"strategy", T::String}, {"options", T::String}, {"added_timestamp", T::Unknown},
      {"requested_timestamp", T::Unknown}, {"ready_timestamp", T::Unknown}, {"started_timestamp", T::Unknown},
      {"liveness_timestamp", T::Unknown}, {"completed_timestamp", T::Unknown}, {"cleanup_timestamp", T::Unknown},
      {"migration_status", T::String}, {"log_path", T::String}, {"artifacts", T::String},
      {"retries", T::Integer}, {"tablet", T::String}, {"tablet_failure", T::Integer}, {"progress", T::Decimal},
      {"migration_context", T::String}, {"ddl_action", T::String}, {"message", T::String},
      {"message_timestamp", T::Unknown}, {"eta_seconds", T::Integer}, {"rows_copied", T::Integer},
      {"vreplication_lag_seconds", T::Integer}, {"table_rows", T::Integer}, {"added_unique_keys", T::Integer},
      {"removed_unique_keys", T::Integer}, {"log_file", T::String}, {"retain_artifacts_seconds", T::Integer},
      {"postpone_completion", T::Integer}, {"removed_unique_key_names", T::String},
      {"dropped_no_default_column_names", T::String}, {"expanded_column_names", T::String},
      {"revertible_notes", T::String}, {"allow_concurrent", T::Integer}, {"reverted_uuid", T::String},
      {"is_view", T::Integer}, {"ready_to_complete", T::Integer}, {"vitess_liveness_indicator", T::Integer},
      {"user_throttle_ratio", T::Decimal}, {"special_plan", T::String}, {"last_throttled_timestamp", T::Unknown},
      {"component_throttled", T::String}, {"reason_throttled", T::String}, {"cancelled_timestamp", T::Unknown},
      {"postpone_launch", T::Integer}, {"stage", T::String}, {"cutover_attempts", T::Integer},
      {"is_immediate_operation", T::Integer}, {"reviewed_timestamp", T::Unknown},
      {"ready_to_complete_timestamp", T::Unknown}, {"shadow_analyzed_timestamp", T::Unknown},
      {"removed_foreign_key_names", T::String}, {"last_cutover_attempt_timestamp", T::Unknown},
      {"force_cutover", T::Integer}, {"cutover_threshold_seconds", T::Integer},
      {"in_order_completion_pending_count", T::Integer},
  };
  for (const auto &[name, type] : columns) output.columns.push_back({std::string(name), type});
  return output;
}

} // namespace

std::string_view vitessShowName(VitessShowKind kind) {
  const auto form = std::find_if(std::begin(showForms), std::end(showForms),
                                 [&](const auto &entry) { return entry.kind == kind; });
  return form != std::end(showForms) ? form->phrase : std::string_view{};
}

std::string_view vitessExplainName(VitessExplainMode mode) {
  return explainModes[static_cast<std::size_t>(mode)];
}

std::optional<Statement> VitessParser::vitessShow() {
  const auto begin = current().range.begin;
  // Inspect the full phrase before consuming SHOW so MySQL inspection remains available.
  std::size_t length = 0;
  const auto form = std::find_if(std::begin(showForms), std::end(showForms), [&](const auto &entry) {
    length = keywordPhraseLength(entry.phrase);
    return length != 0;
  });
  if (form == std::end(showForms)) return {};
  for (std::size_t index = 0; index < length; ++index) take();

  Statement result;
  result.kind = StatementKind::Inspect;
  auto command = std::make_shared<VitessShowSyntax>();
  command->kind = form->kind;
  if (form->target == ShowTarget::Table && (eat("FROM") || eat("ON"))) {
    command->table = vSchemaObject();
  } else if (form->target == ShowTarget::Route && (eat("FROM") || eat("IN"))) {
    const auto keyspace = namePart();
    auto route = std::make_shared<VitessRoutingTarget>();
    route->written = route->keyspace = context_.ast.identifier(keyspace.identifier);
    route->origin = keyspace.range;
    command->route = std::move(route);
  } else if (form->target == ShowTarget::Migration) {
    if (current().kind != TokenKind::String) fail("SHOW VITESS_MIGRATION requires a quoted migration ID");
    command->migrationId = take().value;
    expect("LOGS");
  }
  if (form->filter != ShowFilter::None && eat("LIKE")) {
    if (current().kind != TokenKind::String) fail("Vitess SHOW LIKE requires a string pattern");
    auto pattern = take();
    Expr value;
    value.kind = ExprKind::String;
    value.range = pattern.range;
    value.value = std::move(pattern.value);
    command->pattern = node(std::move(value));
  } else if ((form->filter == ShowFilter::LikeOrWhere || form->filter == ShowFilter::LikeOrIgnoredWhere) &&
             eat("WHERE")) {
    command->filter = expression();
    requireScalar(command->filter);
    command->filterIgnored = form->filter == ShowFilter::LikeOrIgnoredWhere;
    if (!command->filterIgnored) result.where = command->filter;
  }
  if (current().kind != TokenKind::End && !at(";")) fail("unexpected option in Vitess SHOW");
  command->origin = {begin, previous().range.end};
  result.vitessShow = std::move(command);
  return result;
}

Statement VitessParser::vitessExplain() {
  const auto prefix = take();
  auto command = std::make_shared<VitessExplain>();
  const auto &tokens = context_.tokens;
  const auto first = std::lower_bound(tokens.begin(), tokens.end(), prefix.range.end,
      [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
  for (auto token = first; token != tokens.end() && token->range.begin < current().range.begin; ++token) {
    checkStop(context_);
    if (token->kind == TokenKind::Comment)
      vexplainDirective(*command, context_.source.slice(token->range), token->range);
  }
  if (completionNameAhead())
    nameCompletionProbe_->keywords = {"PLAN", "QUERIES", "ALL", "TRACE", "KEYS",
                                      "SELECT", "WITH", "INSERT", "REPLACE", "UPDATE", "DELETE"};
  for (std::size_t index = 0; index < std::size(explainModes); ++index)
    if (eat(explainModes[index])) {
      command->mode = static_cast<VitessExplainMode>(index);
      break;
    }
  if (!at("SELECT") && !at("(") && !at("WITH") && !at("INSERT") && !at("REPLACE") && !at("UPDATE") && !at("DELETE"))
    fail("VEXPLAIN requires a query or a supported write statement");
  auto statementToExplain = statement(true);
  if (statementToExplain.kind != StatementKind::Select && statementToExplain.kind != StatementKind::Insert &&
      statementToExplain.kind != StatementKind::Update && statementToExplain.kind != StatementKind::Delete)
    fail("VEXPLAIN requires SELECT, INSERT, REPLACE, UPDATE, or DELETE");
  command->origin = {prefix.range.begin, previous().range.end};
  Statement result;
  result.kind = StatementKind::Explain;
  result.source = storeQuery(std::move(statementToExplain));
  result.vitessExplain = std::move(command);
  return result;
}

TableDefinition vitessShowOutput(const ModelVitessShow &show) {
  TableDefinition output;
  output.name = "__inspection_output";
  switch (show.kind) {
  case VitessShowKind::Keyspaces: appendColumns(output, {"Database"}); break;
  case VitessShowKind::Shards: appendColumns(output, {"Shards"}); break;
  case VitessShowKind::Tablets:
    appendColumns(output, {"Cell", "Keyspace", "Shard", "TabletType", "State", "Alias", "Hostname", "PrimaryTermStartTime"});
    break;
  case VitessShowKind::Target: appendColumns(output, {"Target"}); break;
  case VitessShowKind::ReplicationStatus:
    appendColumns(output, {"Keyspace", "Shard", "TabletType", "Alias", "Hostname", "ReplicationSource",
                           "ReplicationHealth", "ReplicationLag", "ThrottlerStatus"});
    break;
  case VitessShowKind::MetadataVariables: appendColumns(output, {"Key", "Value"}); break;
  case VitessShowKind::VSchemaTables: appendColumns(output, {"Tables"}); break;
  case VitessShowKind::VSchemaKeyspaces:
    appendColumns(output, {"Keyspace", "Sharded", "Foreign Key", "Comment"});
    break;
  case VitessShowKind::VSchemaVindexes:
    appendColumns(output, {show.table.empty() ? "Keyspace" : "Columns", "Name", "Type", "Params", "Owner"});
    break;
  case VitessShowKind::Migrations: return migrationOutput();
  case VitessShowKind::MigrationLogs: appendColumns(output, {"migration_log"}); break;
  case VitessShowKind::ThrottledApps:
    appendColumns(output, {"app"});
    appendColumns(output, {"expire_at"}, ValueType::Unknown);
    appendColumns(output, {"ratio"}, ValueType::Decimal);
    break;
  case VitessShowKind::ThrottlerStatus:
    appendColumns(output, {"shard"});
    appendColumns(output, {"enabled"}, ValueType::Integer);
    appendColumns(output, {"threshold"}, ValueType::Decimal);
    appendColumns(output, {"query"});
    break;
  case VitessShowKind::GlobalGtid: appendColumns(output, {"db_name", "gtid_executed", "shard"}); break;
  case VitessShowKind::GlobalVGtid: appendColumns(output, {"global vgtid_executed"}); break;
  }
  return output;
}

TableDefinition vitessExplainOutput(VitessExplainMode mode) {
  TableDefinition output;
  output.name = "__inspection_output";
  switch (mode) {
  case VitessExplainMode::Plan: appendColumns(output, {"JSON"}); break;
  case VitessExplainMode::Keys: appendColumns(output, {"ColumnUsage"}); break;
  case VitessExplainMode::Trace: appendColumns(output, {"Trace"}); break;
  case VitessExplainMode::All: appendColumns(output, {"VExplain"}); break;
  case VitessExplainMode::Queries:
    appendColumns(output, {"#"}, ValueType::Integer);
    appendColumns(output, {"keyspace", "shard", "query"});
    break;
  }
  return output;
}

} // namespace navidog::sql::compiler
