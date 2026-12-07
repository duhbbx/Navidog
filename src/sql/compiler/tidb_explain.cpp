#include "parser.hpp"
#include <algorithm>
#include <array>

namespace quesail::sql::compiler {
namespace {
constexpr auto formats = std::array<std::string_view, 9>{
    "row", "brief", "traditional", "verbose", "cost_trace", "dot", "hint", "binary", "tidb_json"};
}
std::string_view tiDbExplainFormatName(TiDbExplainFormat format) {
  const auto index = std::size_t(format);
  return index < formats.size() ? formats[index] : std::string_view{};
}
bool Parser::tiDbExplainAhead() const {
  if (context_.dialect != Dialect::TiDB || (!at("EXPLAIN") && !at("DESC") && !at("DESCRIBE")))
    return false;
  return at("ANALYZE", 1) || at("FORMAT", 1) || at("FOR", 1) || at("WITH", 1) ||
         at("INSERT", 1) || at("REPLACE", 1) || at("UPDATE", 1) || at("DELETE", 1) ||
         queryAhead(1);
}
Statement Parser::tiDbExplain() {
  Statement result;
  result.kind = StatementKind::Explain;
  auto &command = result.tiDbExplain.emplace();
  command.origin.begin = take().range.begin;
  command.analyze = eat("ANALYZE");
  using Site = TiDbExplainCompletion;
  const auto offer = [&](Site site, std::initializer_list<const char *> words = {}) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->tiDbExplain = site;
    nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  if (eat("FORMAT")) {
    offer(Site::Body, {"="});
    expect("=");
    offer(Site::Format);
    const auto token = current();
    const auto key = asciiUpper(token.value);
    const auto match = std::find_if(formats.begin(), formats.end(), [&](const auto name) {
      return asciiUpper(name) == key;
    });
    const bool allowedKeyword = key == "ROW" || key == "BRIEF" || key == "TRADITIONAL" ||
        key == "VERBOSE" || key == "DOT" || key == "TIDB_JSON" || key == "JSON";
    if (token.kind != TokenKind::String && !(token.kind == TokenKind::Word && allowedKeyword))
      fail("TiDB EXPLAIN format must be a format keyword or a quoted string");
    if (match == formats.end()) {
      fail(key == "JSON" ? "TiDB uses TIDB_JSON as the JSON plan format" : "unknown TiDB EXPLAIN format",
           DiagnosticCode::InvalidQueryShape);
    }
    command.format = static_cast<TiDbExplainFormat>(std::distance(formats.begin(), match));
    take();
  }

  if (!command.analyze && eat("FOR")) {
    offer(Site::Connection, {"CONNECTION"});
    expect("CONNECTION");
    command.connection = ddlUnsignedInteger();
  } else {
    if (command.analyze && !command.format)
      offer(Site::Body, {"FORMAT", "SELECT", "WITH", "INSERT", "REPLACE", "UPDATE", "DELETE"});
    else if (command.analyze)
      offer(Site::Body, {"SELECT", "WITH", "INSERT", "REPLACE", "UPDATE", "DELETE"});
    else
      offer(Site::Body, {"SELECT", "WITH", "INSERT", "REPLACE", "UPDATE", "DELETE", "FOR CONNECTION"});
    if (!queryAhead() && !at("WITH") && !at("INSERT") && !at("REPLACE") && !at("UPDATE") && !at("DELETE"))
      fail("expected a query or supported DML after TiDB EXPLAIN");
    auto explained = statement();
    if (explained.kind != StatementKind::Select && explained.kind != StatementKind::Insert &&
        explained.kind != StatementKind::Update && explained.kind != StatementKind::Delete)
      fail("expected a query or supported DML after TiDB EXPLAIN");
    result.source = storeQuery(std::move(explained));
  }
  command.origin.end = previous().range.end;
  return result;
}
} // namespace quesail::sql::compiler
