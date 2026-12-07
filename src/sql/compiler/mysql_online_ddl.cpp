#include "mysql_online_ddl.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "parser.hpp"

#include <algorithm>
#include <utility>

namespace quesail::sql::compiler {
namespace {

using Algorithm = MySqlAlterAlgorithm;
using Lock = MySqlAlterLock;
constexpr std::pair<Algorithm, std::string_view> algorithms[] = {
    {Algorithm::Default, "DEFAULT"}, {Algorithm::Instant, "INSTANT"}, {Algorithm::Inplace, "INPLACE"},
    {Algorithm::Nocopy, "NOCOPY"}, {Algorithm::Copy, "COPY"}};
constexpr std::pair<Lock, std::string_view> locks[] = {
    {Lock::Default, "DEFAULT"}, {Lock::None, "NONE"}, {Lock::Shared, "SHARED"}, {Lock::Exclusive, "EXCLUSIVE"}};

std::optional<Diagnostic> algorithmError(Dialect dialect, const LanguageOptions &language,
                                         Algorithm algorithm, SourceRange origin) {
  if (algorithm == Algorithm::Nocopy && dialect != Dialect::MariaDB)
    return Diagnostic{DiagnosticCode::UnsupportedSyntax, origin, "ALTER TABLE ALGORITHM=NOCOPY requires MariaDB"};
  if ((algorithm == Algorithm::Instant || algorithm == Algorithm::Nocopy) &&
      dialect == Dialect::MariaDB && !language.mariaDbAtLeast(10, 3))
    return Diagnostic{DiagnosticCode::UnsupportedVersion, origin, "this ALTER TABLE algorithm requires MariaDB 10.3 or later"};
  if (algorithm == Algorithm::Instant && dialect == Dialect::MySQL && !language.mySqlAtLeast(8, 0, 12))
    return Diagnostic{DiagnosticCode::UnsupportedVersion, origin, "ALTER TABLE ALGORITHM=INSTANT requires MySQL 8.0.12 or later"};
  return {};
}
std::optional<Diagnostic> lockError(Dialect dialect, const LanguageOptions &language,
                                    Algorithm algorithm, Lock lock, SourceRange origin) {
  if (dialect == Dialect::MySQL && algorithm == Algorithm::Instant && lock != Lock::Default)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "MySQL ALGORITHM=INSTANT permits only LOCK=DEFAULT"};
  if (algorithm == Algorithm::Copy && lock == Lock::None) {
    if (dialect == Dialect::MySQL)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, "MySQL ALGORITHM=COPY does not support LOCK=NONE"};
    if (dialect == Dialect::MariaDB && !language.mariaDbAtLeast(11, 2))
      return Diagnostic{DiagnosticCode::UnsupportedVersion, origin, "ALGORITHM=COPY with LOCK=NONE requires MariaDB 11.2 or later"};
  }
  return {};
}
std::optional<Diagnostic> onlineAlterError(Dialect dialect, const LanguageOptions &language, SourceRange origin) {
  const auto status = featureStatus(dialect, language, SqlFeature::MySqlOnlineDdl);
  if (status == FeatureStatus::Available) return {};
  if (status == FeatureStatus::RequiresNewerVersion)
    return Diagnostic{DiagnosticCode::UnsupportedVersion, origin, "TiDB algorithm assertions require TiDB 3.0 or later"};
  return Diagnostic{DiagnosticCode::UnsupportedSyntax, origin,
                    "online ALTER TABLE options require a native MySQL, MariaDB or TiDB profile"};
}

template<class Action>
bool tiDbIndexBuild(const std::vector<Action> &actions) {
  return std::any_of(actions.begin(), actions.end(), [](const auto &action) {
    return action.kind == AlterKind::AddIndex;
  });
}

template<class Enum, std::size_t N>
std::string_view spelling(Enum value, const std::pair<Enum, std::string_view> (&entries)[N]) {
  for (const auto &[kind, text] : entries)
    if (value == kind) return text;
  return {};
}

} // namespace

std::string_view mysqlAlterAlgorithmName(MySqlAlterAlgorithm algorithm) {
  return spelling(algorithm, algorithms);
}
std::string_view mysqlAlterLockName(MySqlAlterLock lock) {
  return spelling(lock, locks);
}
std::optional<Diagnostic> mysqlAlterDirectiveError(Dialect dialect, const LanguageOptions &language,
    const std::vector<MySqlAlterDirective> &directives) {
  if (directives.empty()) return {};
  if (auto issue = onlineAlterError(dialect, language, directives.front().origin)) return issue;
  auto algorithm = Algorithm::Default;
  auto lock = Lock::Default;
  SourceRange lockOrigin;
  for (const auto &directive : directives) {
    if (const auto *value = std::get_if<Algorithm>(&directive.value)) {
      if (auto error = algorithmError(dialect, language, *value, directive.origin)) return error;
      algorithm = *value;
    } else {
      lock = std::get<Lock>(directive.value);
      lockOrigin = directive.origin;
    }
  }
  return lockError(dialect, language, algorithm, lock, lockOrigin);
}

std::optional<Diagnostic> tiDbIndexAlgorithmError(const ModelDdl &ddl) {
  if (!tiDbIndexBuild(ddl.actions)) return {};
  for (auto i = ddl.mysqlAlterDirectives.rbegin(); i != ddl.mysqlAlterDirectives.rend(); ++i) {
    const auto *algorithm = std::get_if<Algorithm>(&i->value);
    if (!algorithm) continue;
    if (*algorithm == Algorithm::Instant)
      return Diagnostic{DiagnosticCode::InvalidQueryShape, i->origin,
                        "TiDB ADD INDEX needs index backfill; use ALGORITHM=INPLACE or DEFAULT"};
    break;
  }
  return {};
}

bool Parser::mysqlAlterDirective(DdlSyntax &ddl) {
  const bool algorithm = at("ALGORITHM");
  if (!algorithm && !at("LOCK")) return false;
  const auto dialect = context_.dialect;
  const auto &language = context_.options;
  if (const auto issue = onlineAlterError(dialect, language, current().range))
    fail(issue->message, issue->code);
  const auto begin = take().range.begin;
  eat("=");
  const auto value = current().kind == TokenKind::Word ? asciiUpper(current().value) : std::string{};
  MySqlAlterDirective out;
  if (algorithm) {
    if (completionNameAhead()) {
      const bool buildsIndex = dialect == Dialect::TiDB && tiDbIndexBuild(ddl.actions);
      for (const auto &[kind, text] : algorithms)
        if (!algorithmError(dialect, language, kind, {}) && (!buildsIndex || kind != Algorithm::Instant))
          nameCompletionProbe_->keywords.emplace_back(text);
    }
    const auto found = std::find_if(std::begin(algorithms), std::end(algorithms),
                                    [&](auto choice) { return choice.second == value; });
    if (found == std::end(algorithms))
      fail("expected a valid ALTER TABLE ALGORITHM value", DiagnosticCode::InvalidQueryShape);
    if (const auto error = algorithmError(dialect, language, found->first, current().range))
      fail(error->message, error->code);
    out.value = found->first;
  } else {
    if (completionNameAhead()) {
      auto effective = Algorithm::Default;
      for (auto it = ddl.mysqlAlterDirectives.rbegin(); it != ddl.mysqlAlterDirectives.rend(); ++it)
        if (const auto *prior = std::get_if<Algorithm>(&it->value)) {
          effective = *prior;
          break;
        }
      for (const auto &[kind, text] : locks)
        if (!lockError(dialect, language, effective, kind, {})) nameCompletionProbe_->keywords.emplace_back(text);
    }
    const auto found = std::find_if(std::begin(locks), std::end(locks),
                                    [&](auto choice) { return choice.second == value; });
    if (found == std::end(locks)) fail("expected a valid ALTER TABLE LOCK value", DiagnosticCode::InvalidQueryShape);
    out.value = found->first;
  }
  out.origin = {begin, take().range.end};
  ddl.mysqlAlterDirectives.push_back(std::move(out));
  return true;
}

} // namespace quesail::sql::compiler
