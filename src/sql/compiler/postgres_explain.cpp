#include "parser.hpp"
#include "postgres_explain.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
#include <algorithm>

namespace navidog::sql::compiler {
namespace {
std::optional<bool> booleanOption(std::string_view value) {
  const auto word = asciiUpper(value);
  if (word == "1") return true;
  if (word == "0") return false;
  if (word.empty()) return {};
  for (auto affirmative : {std::string_view("TRUE"), std::string_view("YES")})
    if (affirmative.substr(0, word.size()) == word) return true;
  for (auto negative : {std::string_view("FALSE"), std::string_view("NO")})
    if (negative.substr(0, word.size()) == word) return false;
  if (word == "ON") return true;
  if (word == "OFF" || word == "OF") return false;
  return {};
}
constexpr std::string_view formats[] = {"TEXT", "XML", "JSON", "YAML"};
constexpr std::string_view serializations[] = {"NONE", "TEXT", "BINARY"};
}
std::string_view pgExplainOptionName(PgExplainOptionKind kind) {
  for (const auto &option : pgExplainOptions)
    if (option.kind == kind) return option.spelling;
  return {};
}
std::string_view pgExplainFormatName(PgExplainFormat format) {
  const auto index = static_cast<unsigned>(format);
  return index < sizeof(formats) / sizeof(*formats) ? formats[index] : std::string_view{};
}
std::string_view pgExplainSerializeName(PgExplainSerialize serialization) {
  const auto index = static_cast<unsigned>(serialization);
  return index < sizeof(serializations) / sizeof(*serializations) ? serializations[index] : std::string_view{};
}
bool PostgresExplain::enabled(PgExplainOptionKind kind) const {
  for (auto option = options.rbegin(); option != options.rend(); ++option)
    if (option->kind == kind) {
      const auto *value = std::get_if<bool>(&option->value);
      return value && *value;
    }
  return false;
}

Statement Parser::postgresExplain() {
  expect("EXPLAIN");
  Statement result;
  result.kind = StatementKind::Explain;
  PostgresExplain explain;
  const auto offer = [&](std::initializer_list<std::string_view> words) {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    for (auto spelling : words) nameCompletionProbe_->keywords.emplace_back(spelling);
  };
  using Option = PgExplainOptionKind;
  using Profile = PgExplainOptionProfile;
  const bool yugabyte = hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::YugabyteExplain);
  auto wireMajor = context_.options.postgresMajor;
  if (yugabyte && !wireMajor) {
    if (const auto &release = context_.options.nativeProductVersion) {
      const auto minor = release->minor.value_or(0);
      wireMajor = release->major == 2 ? (minor >= 25 ? 15 : 11) :
                  ((release->major > 2025 || (release->major == 2025 && minor >= 1)) ? 15 : 11);
    }
  }
  const auto wireAtLeast = [&](unsigned required) {
    return !wireMajor || *wireMajor >= static_cast<int>(required);
  };
  const auto availability = [&](const PgExplainOptionSpec &option) {
    if (yugabyte) {
      if (option.profile == Profile::PostgreSql) return FeatureStatus::Unavailable;
      if (option.profile == Profile::YugabytePlanIds)
        return featureStatus(context_.dialect, context_.options, SqlFeature::YugabyteExplainPlanIds);
    }
    if (option.profile == Profile::Yugabyte || option.profile == Profile::YugabytePlanIds)
      return yugabyte ? FeatureStatus::Available : FeatureStatus::Unavailable;
    return wireAtLeast(option.since) ? FeatureStatus::Available : FeatureStatus::RequiresNewerVersion;
  };
  if (eat("(")) {
    do {
      checkStop(context_);
      if (explain.options.size() >= context_.options.limits.columnsPerQuery)
        fail("EXPLAIN option limit exceeded", DiagnosticCode::ResourceLimit);
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset) {
        nameCompletionProbe_->keywordPunctuation = true;
        for (const auto &option : pgExplainOptions)
          if (availability(option) == FeatureStatus::Available)
            nameCompletionProbe_->keywords.emplace_back(option.spelling);
      }
      const auto key = current();
      if (key.kind != TokenKind::Word && key.kind != TokenKind::Identifier)
        fail("expected an EXPLAIN option name");
      auto spelling = asciiUpper(key.value);
      if (key.kind == TokenKind::Word && spelling == "ANALYSE") spelling = "ANALYZE";
      const auto spec = std::find_if(std::begin(pgExplainOptions), std::end(pgExplainOptions),
          [&](const auto &option) {
            return option.spelling == spelling &&
                (key.kind == TokenKind::Word ||
                 key.value == canonicalIdentifier(Dialect::PostgreSQL, std::string(option.spelling), false));
          });
      if (spec == std::end(pgExplainOptions) || availability(*spec) == FeatureStatus::Unavailable)
        fail(std::string("unrecognized ") + (yugabyte ? "YugabyteDB" : "PostgreSQL") + " EXPLAIN option: " + key.value);
      if (availability(*spec) == FeatureStatus::RequiresNewerVersion)
        fail("EXPLAIN " + spelling +
             (spec->profile == Profile::YugabytePlanIds ? " requires YugabyteDB 2025.2.3 or later" :
              " requires PostgreSQL " + std::to_string(spec->since) + " or later compatibility"),
             DiagnosticCode::UnsupportedVersion);
      take();
      PgExplainOption option;
      option.kind = spec->kind;
      option.origin.begin = key.range.begin;
      const auto value = current();
      const auto argument = asciiUpper(value.value);
      const auto choice = [&](auto expected) {
        return argument == expected &&
            (value.kind == TokenKind::Word ||
             ((value.kind == TokenKind::String || value.kind == TokenKind::Identifier) &&
              value.value == canonicalIdentifier(Dialect::PostgreSQL, std::string(expected), false)));
      };
      if (option.kind == Option::Format) {
        offer({"TEXT", "XML", "JSON", "YAML"});
        const auto at = std::find_if(std::begin(formats), std::end(formats), choice);
        if (at == std::end(formats)) fail("EXPLAIN FORMAT requires TEXT, XML, JSON or YAML");
        option.value = static_cast<PgExplainFormat>(at - std::begin(formats));
        take();
      } else if (option.kind == Option::Serialize) {
        offer({"NONE", "TEXT", "BINARY"});
        if (at(",") || at(")")) {
          option.value = PgExplainSerialize::Text;
        } else {
          const auto match = std::find_if(std::begin(serializations), std::end(serializations), choice);
          if (match == std::end(serializations)) fail("EXPLAIN SERIALIZE requires NONE, TEXT or BINARY");
          option.value = static_cast<PgExplainSerialize>(match - std::begin(serializations));
          take();
        }
      } else {
        offer({"ON", "OFF"});
        if (!at(",") && !at(")")) {
          const bool signedArgument = at("+") || at("-");
          const bool negative = at("-");
          if (signedArgument) take();
          const auto &boolean = current();
          auto match = signedArgument ? std::optional<bool>{} : booleanOption(boolean.value);
          if (boolean.kind == TokenKind::Number) {
            std::string digits;
            for (const auto ch : boolean.value)
              if (ch != '_') digits.push_back(ch);
            const auto significant = digits.find_first_not_of('0');
            if (!digits.empty() && significant == std::string::npos) match = false;
            else if (significant != std::string::npos && !negative && digits.substr(significant) == "1")
              match = true;
          }
          if (!match) fail("expected a Boolean value for EXPLAIN " + spelling);
          option.value = *match;
          take();
        }
      }
      option.origin.end = previous().range.end;
      explain.options.push_back(option);
    } while (eat(","));
    expect(")");
  } else {
    offer({"ANALYZE", "VERBOSE"});
    if (eat("ANALYZE") || eat("ANALYSE"))
      explain.options.push_back({Option::Analyze, true, previous().range});
    if (eat("VERBOSE"))
      explain.options.push_back({Option::Verbose, true, previous().range});
  }
  offer({"SELECT", "WITH", "TABLE", "VALUES", "INSERT", "UPDATE", "DELETE", "MERGE", "CREATE", "EXECUTE", "DECLARE"});
  if (!queryAhead() && !at("WITH") && !at("INSERT") && !at("UPDATE") && !at("DELETE") &&
      !at("MERGE") && !at("CREATE") && !at("EXECUTE") && !at("DECLARE"))
    fail("expected a plannable statement after EXPLAIN");
  auto query = statement();
  if (query.kind == StatementKind::Create &&
      (!query.ddl || !query.source ||
       (query.ddl->object != ObjectKind::Table && query.ddl->object != ObjectKind::MaterializedView)))
    fail("EXPLAIN CREATE requires CREATE TABLE AS or CREATE MATERIALIZED VIEW AS",
         DiagnosticCode::InvalidQueryShape);
  if (query.kind != StatementKind::Select && query.kind != StatementKind::Create &&
      query.kind != StatementKind::Insert && query.kind != StatementKind::Update &&
      query.kind != StatementKind::Delete && query.kind != StatementKind::Merge &&
      !(query.prepared && query.prepared->action == PreparedAction::Execute) &&
      !(query.postgresCursor && query.postgresCursor->action == PgCursorAction::Declare))
    fail("cannot explain this statement", DiagnosticCode::InvalidQueryShape);
  const auto effective = [&](Option kind) -> const PgExplainOption * {
    for (auto option = explain.options.rbegin(); option != explain.options.rend(); ++option)
      if (option->kind == kind) return &*option;
    return nullptr;
  };
  const auto check = [&](Option kind, bool requiresAnalyze) {
    if (const auto *option = effective(kind); option && explain.analyze() != requiresAnalyze) {
      const auto *enabled = std::get_if<bool>(&option->value);
      const bool active = enabled ? *enabled : std::get<PgExplainSerialize>(option->value) != PgExplainSerialize::None;
      if (active)
        context_.report(DiagnosticCode::InvalidQueryShape, option->origin,
            "EXPLAIN " + std::string(pgExplainOptionName(kind)) +
            (requiresAnalyze ? " requires ANALYZE" : " cannot be combined with ANALYZE"));
    }
  };
  check(Option::GenericPlan, false);
  check(Option::Wal, true);
  check(Option::Io, true);
  check(Option::Timing, true);
  check(Option::Serialize, true);
  if (yugabyte) check(Option::Dist, true);
  if (!wireAtLeast(13)) check(Option::Buffers, true);
  if (yugabyte && (explain.enabled(Option::QueryIdentifier) || explain.enabled(Option::PlanIdentifier)))
    explain.sourceForIdentifiers = std::make_shared<const std::string>(context_.source.slice(query.range));
  result.source = context_.ast.addQuery(std::move(query));
  result.postgresExplain = std::make_shared<const PostgresExplain>(std::move(explain));
  return result;
}
}
