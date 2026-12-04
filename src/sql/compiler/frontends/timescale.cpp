#include "frontends.hpp"

namespace navidog::sql::compiler {
void TimescaleDbParser::materializedViewOptions(DdlSyntax &ddl) {
  if (!at("WITH") || !at("(", 1)) return;
  auto options = std::make_shared<TimescaleContinuousAggregate>();
  options->origin.begin = take().range.begin;
  expect("(");
  bool continuous = false;
  const auto booleanOption = [&] {
    if (!eat("=")) return true;
    const auto &token = current();
    if (token.kind != TokenKind::Word && token.kind != TokenKind::String &&
        token.kind != TokenKind::Number)
      fail("TimescaleDB continuous aggregate option requires a boolean");
    const auto value = asciiUpper(token.value);
    const auto prefixOf = [&](std::string_view spelling) {
      return !value.empty() && spelling.substr(0, value.size()) == value;
    };
    const bool on = value == "1" || prefixOf("TRUE") || prefixOf("YES") || prefixOf("ON");
    const bool off = value == "0" || prefixOf("FALSE") || prefixOf("NO") || prefixOf("OFF");
    if (on == off) fail("TimescaleDB continuous aggregate option requires a boolean");
    take();
    return on;
  };
  do {
    const auto name = qualifiedName();
    const auto spelling = [&](const auto &part) {
      return canonicalIdentifier(context_.dialect, std::string(context_.ast.identifier(part.identifier)), part.quoted);
    };
    if (name.size() != 2 || spelling(name.front()) != "timescaledb")
      fail("expected a timescaledb-qualified continuous aggregate option", DiagnosticCode::UnsupportedSyntax);
    const auto option = spelling(name.back());
    if (option == "continuous") {
      if (continuous || !booleanOption())
        fail("timescaledb.continuous must be enabled exactly once", DiagnosticCode::InvalidQueryShape);
      continuous = true;
    } else if (option == "materialized_only" || option == "create_group_indexes") {
      auto &slot = option == "materialized_only" ? options->materializedOnly : options->createGroupIndexes;
      if (slot) fail("duplicate TimescaleDB continuous aggregate option", DiagnosticCode::InvalidQueryShape);
      slot = booleanOption();
    } else {
      fail("unmodeled TimescaleDB continuous aggregate option: " + option, DiagnosticCode::UnsupportedSyntax);
    }
  } while (eat(","));
  expect(")");
  if (!continuous)
    fail("TimescaleDB options require timescaledb.continuous", DiagnosticCode::InvalidQueryShape);
  options->origin.end = previous().range.end;
  ddl.timescaleContinuousAggregate = std::move(options);
}
} // namespace navidog::sql::compiler
