#include "cockroach_explain.hpp"
#include "frontends/frontends.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"

namespace navidog::sql::compiler {
namespace {
using Mode = CockroachExplainMode;
using Flag = CockroachExplainFlag;
constexpr std::pair<std::string_view, Mode> modes[] = {
    {"PLAN", Mode::Plan}, {"DISTSQL", Mode::DistSql}, {"OPT", Mode::Optimizer},
    {"VEC", Mode::Vectorized}, {"DEBUG", Mode::Debug}, {"DDL", Mode::Ddl}, {"GIST", Mode::Gist},
    {"FINGERPRINT", Mode::Fingerprint}};
constexpr std::pair<std::string_view, Flag> flags[] = {
    {"VERBOSE", Flag::Verbose}, {"TYPES", Flag::Types}, {"ENV", Flag::Environment},
    {"CATALOG", Flag::Catalog}, {"JSON", Flag::Json}, {"MEMO", Flag::Memo}, {"SHAPE", Flag::Shape},
    {"VIZ", Flag::Visualize}, {"REDACT", Flag::Redact}};
constexpr bool plan(Mode mode) { return mode == Mode::Default || mode == Mode::Plan; }
}

std::string_view cockroachExplainModeName(CockroachExplainMode mode) {
  for (const auto &[name, item] : modes)
    if (item == mode) return name;
  return {};
}
std::vector<std::string_view> cockroachExplainFlagNames(const CockroachExplain &explain) {
  std::vector<std::string_view> selected;
  for (const auto &[name, flag] : flags)
    if (explain.has(flag)) selected.push_back(name);
  return selected;
}
std::string_view cockroachExplainError(const CockroachExplain &explain) {
  const auto mode = explain.mode;
  if (explain.has(Flag::Json) && (mode != Mode::DistSql || explain.analyze))
    return "JSON requires non-executing EXPLAIN (DISTSQL)";
  if (explain.has(Flag::Environment) && mode != Mode::Optimizer)
    return "ENV requires EXPLAIN (OPT)";
  if (explain.has(Flag::Redact) &&
      ((!plan(mode) && mode != Mode::Optimizer && mode != Mode::Vectorized && mode != Mode::Debug) ||
       explain.has(Flag::Environment)))
    return "REDACT is unavailable with this CockroachDB plan mode";
  if (explain.analyze && !plan(mode) && mode != Mode::DistSql && mode != Mode::Debug)
    return "EXPLAIN ANALYZE requires PLAN, DISTSQL or DEBUG";
  if (!explain.analyze && mode == Mode::Debug)
    return "DEBUG requires EXPLAIN ANALYZE";
  if (mode == Mode::Fingerprint && explain.flags)
    return "EXPLAIN (FINGERPRINT) does not accept plan flags";
  return {};
}

bool CockroachParser::dialectExplainAhead() const {
  return at("EXPLAIN") && hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::CockroachExplain);
}
Statement CockroachParser::dialectExplain() {
  expect("EXPLAIN");
  Statement result;
  result.kind = StatementKind::Explain;
  auto &explain = result.cockroachExplain.emplace();
  const bool fingerprint = featureStatus(context_.dialect, context_.options, SqlFeature::CockroachExplainFingerprint) ==
                           FeatureStatus::Available;
  const auto offer = [&] {
    if (!completionNameAhead()) return;
    auto &completion = *nameCompletionProbe_;
    completion.keywordPunctuation = true;
    for (const auto &[name, mode] : modes) {
      auto candidate = explain;
      candidate.mode = mode;
      if (explain.mode == Mode::Default && (mode != Mode::Fingerprint || fingerprint) &&
          cockroachExplainError(candidate).empty())
        completion.keywords.emplace_back(name);
    }
    for (const auto &[name, flag] : flags) {
      auto candidate = explain;
      candidate.flags |= static_cast<std::uint16_t>(flag);
      if (!explain.has(flag) && cockroachExplainError(candidate).empty())
        completion.keywords.emplace_back(name);
    }
  };
  if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("ANALYZE");
  explain.analyze = eat("ANALYZE") || eat("ANALYSE");
  // A parenthesized query is a valid EXPLAIN target. Its first token
  // distinguishes it from the parenthesized list of mode and flags.
  if (at("(") && !at("SELECT", 1) && !at("WITH", 1) && !at("VALUES", 1) &&
      !at("TABLE", 1) && !at("(", 1)) {
    const auto options = take().range.begin;
    do {
      checkStop(context_);
      offer();
      const auto token = current();
      if (token.kind != TokenKind::Word && token.kind != TokenKind::Identifier)
        fail("expected a CockroachDB EXPLAIN option");
      const auto word = asciiUpper(token.value);
      // A quoted ANALYZE option executes the source statement on CockroachDB.
      if (token.kind == TokenKind::Identifier && word == "ANALYZE") {
        explain.analyze = true;
        take();
        continue;
      }
      auto mode = Mode::Default;
      for (const auto &[name, candidate] : modes)
        if (word == name) mode = candidate;
      if (mode != Mode::Default) {
        if (explain.mode != Mode::Default) fail("EXPLAIN accepts at most one plan mode");
        if (mode == Mode::Fingerprint && !fingerprint)
          context_.report(DiagnosticCode::UnsupportedVersion, token.range,
                          "EXPLAIN (FINGERPRINT) requires CockroachDB 26.1 or later");
        explain.mode = mode;
      } else {
        bool matched = false;
        for (const auto &[name, flag] : flags) {
          if (word != name) continue;
          explain.flags |= static_cast<std::uint16_t>(flag);
          matched = true;
          break;
        }
        if (!matched) fail("unrecognized CockroachDB EXPLAIN option: " + token.value);
      }
      take();
    } while (eat(","));
    expect(")");
    if (const auto error = cockroachExplainError(explain); !error.empty())
      context_.report(DiagnosticCode::InvalidQueryShape, {options, previous().range.end}, std::string(error));
  }
  auto source = statement(true);
  switch (source.kind) {
  case StatementKind::Select:
  case StatementKind::Insert:
  case StatementKind::Update:
  case StatementKind::Delete:
  case StatementKind::Create:
  case StatementKind::Alter:
  case StatementKind::Drop:
    break;
  default:
    fail("EXPLAIN requires a query, write or supported DDL statement", DiagnosticCode::UnsupportedSyntax);
  }
  if (explain.mode == Mode::Ddl && !source.ddl)
    context_.report(DiagnosticCode::InvalidQueryShape, source.range,
                    "EXPLAIN (DDL) requires a declarative schema change");
  if (explain.mode == Mode::Fingerprint)
    explain.fingerprintSource = std::make_shared<const std::string>(context_.source.slice(source.range));
  result.source = context_.ast.addQuery(std::move(source));
  return result;
}
} // namespace navidog::sql::compiler
