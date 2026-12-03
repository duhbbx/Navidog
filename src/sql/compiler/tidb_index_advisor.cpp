#include "navidog/sql/compiler/dialect_features.hpp"
#include "parser.hpp"
#include <array>
#include <charconv>

namespace navidog::sql::compiler {
namespace {
using Option = TiDbAdvisorOptionKind;
constexpr std::array optionNames{
    std::pair{Option::MaxIndexCount, std::string_view("max_num_index")},
    std::pair{Option::MaxIndexColumns, std::string_view("max_index_columns")},
    std::pair{Option::MaxQueryCount, std::string_view("max_num_query")},
    std::pair{Option::Timeout, std::string_view("timeout")},
};

bool durationLiteral(std::string_view text) {
  const bool negative = !text.empty() && text.front() == '-';
  if (!text.empty() && (text.front() == '+' || text.front() == '-')) text.remove_prefix(1);
  if (text == "0") return true;
  if (text.empty()) return false;
  using Unit = std::pair<std::string_view, std::uint64_t>;
  constexpr std::array<Unit, 8> units{{{"ns", 1}, {"us", 1000}, {"µs", 1000}, {"μs", 1000},
      {"ms", 1000000}, {"s", 1000000000}, {"m", 60000000000}, {"h", 3600000000000}}};
  const auto digits = [&] {
    const auto end = text.find_first_not_of("0123456789");
    const auto part = text.substr(0, end);
    text.remove_prefix(part.size());
    return part;
  };
  constexpr std::uint64_t maxDuration = INT64_MAX;
  std::uint64_t total = 0;
  while (!text.empty()) {
    const auto whole = digits();
    std::string_view fractional;
    if (!text.empty() && text.front() == '.') {
      text.remove_prefix(1);
      fractional = digits();
    }
    if (whole.empty() && fractional.empty()) return false;
    auto unit = units.begin();
    for (; unit != units.end() && text.compare(0, unit->first.size(), unit->first) != 0; ++unit) {}
    if (unit == units.end()) return false;
    text.remove_prefix(unit->first.size());
    const auto scale = unit->second;
    std::uint64_t wholeUnits = 0;
    if (!whole.empty() && std::from_chars(whole.data(), whole.data() + whole.size(), wholeUnits).ec != std::errc{})
      return false;
    // Accumulate subsecond digits without rounding a large floating point value.
    std::uint64_t fraction = 0;
    for (auto digit = fractional.rbegin(); digit != fractional.rend(); ++digit)
      fraction = (static_cast<unsigned>(*digit - '0') * scale + fraction) / 10;
    const auto remaining = maxDuration - total;
    if (fraction > remaining || wholeUnits > (remaining - fraction) / scale) return false;
    total += wholeUnits * scale + fraction;
  }
  return !negative || total == 0;
}
}

std::string_view tiDbAdvisorActionName(TiDbAdvisorAction action) {
  switch (action) {
  case TiDbAdvisorAction::Run: return "RUN";
  case TiDbAdvisorAction::Show: return "SHOW";
  case TiDbAdvisorAction::Set: return "SET";
  }
  return {};
}

std::string_view tiDbAdvisorOptionName(TiDbAdvisorOptionKind kind) {
  for (const auto &[option, name] : optionNames)
    if (kind == option) return name;
  return {};
}

Statement Parser::tiDbIndexAdvisor() {
  const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::TiDbIndexAdvisor);
  if (status != FeatureStatus::Available)
    fail("RECOMMEND INDEX requires TiDB 8.5 or newer",
         status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion : DiagnosticCode::UnsupportedSyntax);
  using Site = TiDbAdvisorCompletion;
  const auto offer = [&](Site site, std::initializer_list<const char *> words = {}) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->tiDbAdvisor = site;
    nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  expect("RECOMMEND");
  offer(Site::Keywords, {"INDEX"});
  expect("INDEX");
  offer(Site::Keywords, {"RUN", "SHOW", "SET"});

  Statement result;
  result.kind = StatementKind::TiDbIndexAdvisor;
  auto advisor = std::make_shared<TiDbIndexAdvisor>();
  result.tiDbIndexAdvisor = advisor;
  if (eat("SHOW")) {
    advisor->action = TiDbAdvisorAction::Show;
    return result;
  }
  if (eat("RUN")) {
    offer(Site::Keywords, {"FOR", "WITH"});
    if (eat("FOR")) {
      offer(Site::QueryText);
      if (current().kind != TokenKind::String) fail("TiDB index advisor FOR requires quoted SQL text");
      advisor->queryText = primary();
      offer(Site::Keywords, {"WITH"});
    }
    if (!eat("WITH")) return result;
  } else if (eat("SET")) {
    advisor->action = TiDbAdvisorAction::Set;
  } else if (at("APPLY") || at("IGNORE")) {
    fail("the TiDB index advisor does not implement this action on the server", DiagnosticCode::UnsupportedSyntax);
  } else {
    fail("RECOMMEND INDEX expects RUN, SHOW or SET");
  }

  do {
    syntaxNode();
    offer(Site::Option);
    const auto token = current();
    if (token.kind != TokenKind::Word && token.kind != TokenKind::Identifier)
      fail("expected a TiDB index advisor option");
    auto option = optionNames.begin();
    for (; option != optionNames.end() && token.value != option->second; ++option) {}
    if (option == optionNames.end())
      fail("unknown case-sensitive index advisor option: " + token.value, DiagnosticCode::InvalidQueryShape);
    take();
    offer(Site::Keywords, {"="});
    expect("=");
    TiDbAdvisorOption entry{option->first, std::uint64_t{}, token.range};
    const auto value = current();
    if (entry.kind == Option::Timeout) {
      offer(Site::Timeout);
      if (value.kind != TokenKind::String || !durationLiteral(value.value))
        fail("timeout requires a quoted nonnegative duration such as '30s' or '1m30s'", DiagnosticCode::InvalidQueryShape);
      entry.value = value.value;
    } else {
      offer(Site::Integer);
      std::int64_t number = 0;
      const auto *end = value.value.data() + value.value.size();
      const auto parsed = std::from_chars(value.value.data(), end, number);
      if (value.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end || number < 1)
        fail("index advisor option requires a positive signed 64-bit integer", DiagnosticCode::InvalidQueryShape);
      entry.value = static_cast<std::uint64_t>(number);
    }
    entry.origin.end = take().range.end;
    advisor->options.push_back(std::move(entry));
  } while (eat(","));
  return result;
}
} // namespace navidog::sql::compiler
