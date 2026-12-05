#include "frontends.hpp"
#include "../mysql_ndb.hpp"

#include <algorithm>
#include <array>
#include <charconv>

namespace navidog::sql::compiler {
namespace {
template<class ReadOption>
bool ndbCommentOptions(std::string_view comment, std::string_view introducer, ReadOption readOption) {
  const auto storage = asciiUpper(comment);
  const auto start = storage.find(introducer);
  if (start == std::string::npos) return true;
  auto options = std::string_view(storage).substr(start + introducer.size());
  options = options.substr(0, options.find(' '));
  if (options.empty()) return false;
  std::vector<std::string_view> seen;
  while (!options.empty()) {
    const auto comma = options.find(',');
    const auto option = options.substr(0, comma);
    const auto equals = option.find('=');
    const auto name = option.substr(0, equals);
    const auto value = equals == std::string_view::npos ? std::nullopt : std::optional{option.substr(equals + 1)};
    if (name.empty() || (value && value->empty()) ||
        std::find(seen.begin(), seen.end(), name) != seen.end() || !readOption(name, value)) return false;
    seen.push_back(name);
    if (comma == std::string_view::npos) break;
    options.remove_prefix(comma + 1);
  }
  return true;
}

bool ndbBoolean(std::optional<std::string_view> value, std::optional<bool> &result) {
  if (!value || *value == "1") result = true;
  else if (*value == "0") result = false;
  else return false;
  return true;
}

std::optional<MySqlNdbPartitionBalance> partitionBalance(std::string_view value) {
  using Balance = MySqlNdbPartitionBalance;
  constexpr std::array<std::pair<std::string_view, Balance>, 7> balances{{
      {"FOR_RP_BY_NODE", Balance::PrimaryByNode}, {"FOR_RA_BY_NODE", Balance::AnyByNode},
      {"FOR_RP_BY_LDM", Balance::PrimaryByLdm}, {"FOR_RA_BY_LDM", Balance::AnyByLdm},
      {"FOR_RA_BY_LDM_X_2", Balance::AnyByLdm2}, {"FOR_RA_BY_LDM_X_3", Balance::AnyByLdm3},
      {"FOR_RA_BY_LDM_X_4", Balance::AnyByLdm4}}};
  for (const auto &[name, strategy] : balances) if (name == value) return strategy;
  return {};
}

bool hasBlobParts(std::string_view type) {
  return type == "BLOB" || type == "MEDIUMBLOB" || type == "LONGBLOB" ||
         type == "TEXT" || type == "MEDIUMTEXT" || type == "LONGTEXT" || type == "JSON";
}
} // namespace

void MySqlNdbParser::finishDialectStatement(Statement &statement) {
  if (!statement.ddl || statement.kind != StatementKind::Create || statement.ddl->object != ObjectKind::Table ||
      !mysqlNdbEngine(statement.ddl->engine)) return;
  auto &ddl = *statement.ddl;
  auto table = std::make_shared<MySqlNdbTableOptions>();
  table->deprecatedPartitioning = ddl.partition && ddl.partition->method != PartitionMethod::Key;
  ddl.mysqlNdbTable = table;
  const auto diagnose = [&](SourceRange origin, std::string message) {
    if (analysisDiagnostics_.size() < std::max<std::size_t>(1, context_.options.limits.diagnostics))
      analysisDiagnostics_.push_back({DiagnosticCode::InvalidQueryShape, origin, std::move(message)});
  };
  if (ddl.tableComment) {
    table->origin = ddl.tableCommentOrigin;
    const auto valid = ndbCommentOptions(*ddl.tableComment, "NDB_TABLE=", [&](auto name, auto value) {
      if (name == "NOLOGGING") return ndbBoolean(value, table->noLogging);
      if (name == "READ_BACKUP") return ndbBoolean(value, table->readBackup);
      if (name == "FULLY_REPLICATED") return ndbBoolean(value, table->fullyReplicated);
      if (name != "PARTITION_BALANCE" || !value) return false;
      // The engine issues a warning and uses its native default for an unknown strategy.
      table->partitionBalance = partitionBalance(*value);
      return true;
    });
    if (!valid) diagnose(table->origin, "invalid NDB_TABLE options in table COMMENT");
    else if (table->fullyReplicated == true && table->readBackup == false)
      diagnose(table->origin, "fully replicated NDB tables require READ_BACKUP to be enabled");
  }
  for (auto &column : ddl.definitions) {
    checkStop(context_);
    if (!column.comment || column.type.name.empty()) continue;
    const auto type = asciiUpper(context_.ast.identifier(column.type.name.back().identifier));
    auto blob = std::make_shared<MySqlNdbBlobOptions>();
    blob->origin = column.commentOrigin;
    const auto valid = ndbCommentOptions(*column.comment, "NDB_COLUMN=", [&](auto name, auto value) {
      if (name == "MAX_BLOB_PART_SIZE") return ndbBoolean(value, blob->maximumPartSize);
      if (name != "BLOB_INLINE_SIZE" || !value) return false;
      std::uint32_t bytes = 0;
      const auto end = value->data() + value->size();
      const auto parsed = std::from_chars(value->data(), end, bytes);
      if (!hasBlobParts(type) || parsed.ec != std::errc{} || parsed.ptr != end) bytes = 0;
      if (bytes > 29980) return false;
      blob->inlineBytes = bytes;
      return true;
    });
    if (!valid) diagnose(blob->origin, "invalid NDB_COLUMN options in column COMMENT");
    else if (hasBlobParts(type) && (blob->inlineBytes || (blob->maximumPartSize && type != "JSON"))) {
      if (type == "JSON") blob->maximumPartSize.reset();
      column.mysqlNdbBlob = std::move(blob);
    }
  }
}
} // namespace navidog::sql::compiler
