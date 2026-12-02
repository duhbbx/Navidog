#include "parser.hpp"
#include <algorithm>
#include <charconv>
#include <set>

namespace navidog::sql::compiler {
std::optional<std::size_t> postgresParameterOrdinal(std::string_view marker) {
  if (marker.size() < 2 || marker.front() != '$') return {};
  std::size_t number = 0;
  const auto end = marker.data() + marker.size();
  const auto result = std::from_chars(marker.data() + 1, end, number);
  if (result.ec != std::errc{} || result.ptr != end || !number || number > 65535) return {};
  return number;
}

Statement Parser::postgresPrepared() {
  Statement result;
  result.kind = StatementKind::Prepared;
  auto &command = result.prepared.emplace();
  const auto completion = [&] {
    return nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset;
  };
  if (eat("PREPARE")) {
    command.action = PreparedAction::Prepare;
    command.name = namePart();
    if (eat("(")) {
      do {
        checkStop(context_);
        if (command.parameterTypes.size() >= context_.options.limits.columnsPerQuery)
          fail("PREPARE parameter type list exceeds the column limit", DiagnosticCode::ResourceLimit);
        if (completion()) nameCompletionProbe_->typeName = true;
        command.parameterTypes.push_back(typeSpec());
      } while (eat(","));
      expect(")");
    }
    expect("AS");
    if (completion())
      nameCompletionProbe_->keywords = {"SELECT", "WITH", "TABLE", "VALUES", "INSERT", "UPDATE", "DELETE", "MERGE"};
    if (!queryAhead() && !at("WITH") && !at("INSERT") && !at("UPDATE") && !at("DELETE") && !at("MERGE"))
      fail("PREPARE requires a SELECT, VALUES or data-changing statement");
    const auto first = cursor_;
    auto body = statement();
    if (body.kind != StatementKind::Select && body.kind != StatementKind::Insert &&
        body.kind != StatementKind::Update && body.kind != StatementKind::Delete && body.kind != StatementKind::Merge)
      fail("invalid prepared statement body", DiagnosticCode::InvalidQueryShape);
    std::set<std::size_t> used;
    const auto declared = command.parameterTypes.size();
    auto count = declared;
    for (auto index = first; index < cursor_; ++index) {
      checkStop(context_);
      const auto &token = tokens_[index];
      if (token.kind != TokenKind::Parameter) continue;
      const auto position = postgresParameterOrdinal(token.value);
      if (!position)
        context_.report(DiagnosticCode::InvalidQueryShape, token.range,
                        "prepared statement parameter must be between $1 and $65535");
      else {
        used.insert(*position);
        count = std::max(count, *position);
      }
    }
    for (std::size_t index = 1; index <= count; ++index) {
      checkStop(context_);
      if (used.count(index)) continue;
      const bool needsType = index > declared || [&] {
        const auto &type = command.parameterTypes[index - 1].name;
        return !type.empty() && canonicalIdentifier(context_.dialect,
            context_.ast.identifier(type.back().identifier), type.back().quoted) == "unknown";
      }();
      if (needsType)
        context_.report(DiagnosticCode::InvalidQueryShape, command.name.range,
                        "cannot infer the type of unused prepared parameter $" + std::to_string(index));
      if (context_.diagnostics.size() >= std::max<std::size_t>(1, context_.options.limits.diagnostics)) break;
    }
    command.parameterCount = count;
    result.source = context_.ast.addQuery(std::move(body));
  } else if (eat("EXECUTE")) {
    command.action = PreparedAction::Execute;
    if (completion()) nameCompletionProbe_->preparedName = true;
    command.name = namePart();
    if (eat("(")) {
      do {
        if (command.arguments.size() >= context_.options.limits.columnsPerQuery)
          fail("EXECUTE argument count exceeds the column limit", DiagnosticCode::ResourceLimit);
        command.arguments.push_back(expression());
      } while (eat(","));
      expect(")");
    }
  } else {
    expect("DEALLOCATE");
    eat("PREPARE");
    command.action = PreparedAction::Deallocate;
    if (completion()) {
      nameCompletionProbe_->preparedName = true;
      nameCompletionProbe_->keywords = {"ALL"};
    }
    command.all = eat("ALL");
    if (!command.all) command.name = namePart();
  }
  return result;
}
}
