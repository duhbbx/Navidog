#include "quesail/sql/compiler/compiler.hpp"
#include "quesail/sql/compiler/conversion.hpp"
#include "quesail/sql/compiler/script_context.hpp"
#include <algorithm>
#include <cctype>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <iterator>
#include <map>
#include <sstream>
#include <stdexcept>

namespace fs = std::filesystem;
namespace sql = quesail::sql::compiler;

namespace {
constexpr std::pair<sql::DiagnosticCode, std::string_view> diagnosticNames[] = {
    {sql::DiagnosticCode::InvalidEncoding, "InvalidEncoding"},
    {sql::DiagnosticCode::LexicalError, "LexicalError"},
    {sql::DiagnosticCode::ExpectedToken, "ExpectedToken"},
    {sql::DiagnosticCode::UnsupportedSyntax, "UnsupportedSyntax"},
    {sql::DiagnosticCode::UnsupportedVersion, "UnsupportedVersion"},
    {sql::DiagnosticCode::ResourceLimit, "ResourceLimit"},
    {sql::DiagnosticCode::DuplicateAlias, "DuplicateAlias"},
    {sql::DiagnosticCode::UnknownTable, "UnknownTable"},
    {sql::DiagnosticCode::UnknownParameter, "UnknownParameter"},
    {sql::DiagnosticCode::UnknownColumn, "UnknownColumn"},
    {sql::DiagnosticCode::AmbiguousColumn, "AmbiguousColumn"},
    {sql::DiagnosticCode::InvalidQueryShape, "InvalidQueryShape"},
    {sql::DiagnosticCode::Stopped, "Stopped"},
    {sql::DiagnosticCode::UnknownRoutine, "UnknownRoutine"},
    {sql::DiagnosticCode::RoutineArgumentCount, "RoutineArgumentCount"},
    {sql::DiagnosticCode::RoutineArgumentName, "RoutineArgumentName"},
    {sql::DiagnosticCode::CursorRuntime, "CursorRuntime"},
};

enum class Outcome {
  Valid, SyntaxError, SemanticError, Unsupported, RoutineValid, RoutineError, RoutineRuntime,
  ScriptValid, ScriptError
};

struct Expectation {
  Outcome outcome;
  std::optional<sql::DiagnosticCode> diagnostic;
};

Expectation readExpectation(const std::string &outcome, std::istringstream &entry) {
  if (outcome == "routine-runtime")
    return {Outcome::RoutineRuntime, sql::DiagnosticCode::CursorRuntime};
  if (outcome == "script-valid")
    return {Outcome::ScriptValid, {}};
  if (outcome == "valid" || outcome == "routine-valid" || outcome == "unsupported") {
    if (outcome == "unsupported")
      return {Outcome::Unsupported, sql::DiagnosticCode::UnsupportedSyntax};
    return {outcome == "valid" ? Outcome::Valid : Outcome::RoutineValid, {}};
  }
  if (outcome != "syntax-error" && outcome != "semantic-error" && outcome != "routine-error" &&
      outcome != "script-error")
    throw std::runtime_error("unknown outcome: " + outcome);
  const auto failure = outcome == "syntax-error" ? Outcome::SyntaxError :
                       outcome == "semantic-error" ? Outcome::SemanticError :
                       outcome == "routine-error" ? Outcome::RoutineError : Outcome::ScriptError;
  const auto optionStart = entry.tellg();
  std::string diagnostic;
  if ((entry >> diagnostic) && (diagnostic.compare(0, 2, "<<") == 0 ||
                               diagnostic.compare(0, 8, "catalog=") == 0 ||
                               diagnostic.compare(0, 8, "version=") == 0)) {
    entry.seekg(optionStart);
    return {failure, {}};
  }
  for (const auto &[code, name] : diagnosticNames) {
    if (diagnostic != name)
      continue;
    if (outcome == "syntax-error" && code == sql::DiagnosticCode::UnsupportedSyntax)
      throw std::runtime_error("use 'unsupported' for a known grammar gap");
    return {failure, code};
  }
  throw std::runtime_error("expected a diagnostic code after " + outcome +
                           (diagnostic.empty() ? "" : ": " + diagnostic));
}

bool matches(const Expectation &expected, bool ok, bool syntaxValid,
             const std::vector<sql::Diagnostic> &diagnostics) {
  switch (expected.outcome) {
  case Outcome::Valid:
  case Outcome::RoutineValid:
  case Outcome::ScriptValid:
    return ok;
  case Outcome::SyntaxError:
  case Outcome::Unsupported:
    if (syntaxValid) return false;
    break;
  case Outcome::SemanticError:
    if (!syntaxValid) return false;
    break;
  case Outcome::RoutineError:
  case Outcome::RoutineRuntime:
  case Outcome::ScriptError:
    break;
  }
  return !ok && std::any_of(diagnostics.begin(), diagnostics.end(),
      [&](const auto &entry) {
        if (expected.diagnostic) return entry.code == *expected.diagnostic;
        return entry.code != sql::DiagnosticCode::UnsupportedSyntax &&
               entry.code != sql::DiagnosticCode::ResourceLimit &&
               entry.code != sql::DiagnosticCode::Stopped;
      });
}

std::string_view diagnosticName(sql::DiagnosticCode code) {
  for (const auto &[value, label] : diagnosticNames)
    if (value == code) return label;
  return "unknown diagnostic";
}

void printDiagnostics(std::ostream &output, const sql::SourceBuffer &source,
                      const std::vector<sql::Diagnostic> &diagnostics, std::size_t firstLine) {
  for (const auto &diagnostic : diagnostics) {
    const auto position = source.position(diagnostic.range.begin);
    output << '\n' << "  " << firstLine + position.line - 1 << ':' << position.byteColumn
           << ' ' << diagnosticName(diagnostic.code) << " - " << diagnostic.message;
  }
}

void requireMatch(const Expectation &expected, const sql::SourceBuffer &source,
                  bool ok, bool syntaxValid, const std::vector<sql::Diagnostic> &diagnostics,
                  const std::string &outcome, std::size_t firstLine) {
  if (matches(expected, ok, syntaxValid, diagnostics))
    return;
  std::ostringstream error;
  error << "expected " << outcome;
  if (expected.diagnostic) error << ' ' << diagnosticName(*expected.diagnostic);
  error << ", got " << (ok ? "accepted" : "rejected");
  if (expected.outcome == Outcome::Valid || expected.outcome == Outcome::SyntaxError ||
      expected.outcome == Outcome::Unsupported || expected.outcome == Outcome::SemanticError)
    error << " (syntax " << (syntaxValid ? "valid" : "invalid") << ')';
  printDiagnostics(error, source, diagnostics, firstLine);
  throw std::runtime_error(error.str());
}

struct SqlBlock {
  std::string text;
  std::size_t firstLine;
};

void loadCatalog(sql::Dialect dialect, const sql::LanguageOptions &options, const SqlBlock &block, sql::ScriptContext &context) {
  // Read-only query frontends need a separate declaration dialect to seed
  // fixture catalogs. H2 and PostgreSQL supply the respective identifier rules.
  const auto declarationDialect = dialect == sql::Dialect::Kylin ? sql::Dialect::H2 :
      (dialect == sql::Dialect::InfluxDb3 || dialect == sql::Dialect::Druid || dialect == sql::Dialect::Pinot) ? sql::Dialect::PostgreSQL : dialect;
  auto schema = sql::compile(declarationDialect, block.text, options);
  if (!schema->ok()) {
    std::ostringstream error;
    error << "invalid catalog fixture";
    printDiagnostics(error, schema->source, schema->diagnostics, block.firstLine);
    throw std::runtime_error(error.str());
  }
  if (schema->model.roots.empty()) throw std::runtime_error("empty catalog fixture");
  for (auto root : schema->model.roots) {
    const auto &statement = schema->model.at(root - 1);
    const bool supportedType = dialect == sql::Dialect::SQLServer && statement.ddl &&
        statement.ddl->object == sql::ObjectKind::Type;
    const bool edbPackage = options.extension == sql::SqlExtension::EdbAdvancedServer &&
        statement.package && !statement.package->drop && !statement.package->bodyOnly;
    const bool table = statement.ddl && statement.ddl->object == sql::ObjectKind::Table;
    const bool ctas = table && statement.source;
    const bool hasColumns = statement.kind == sql::StatementKind::Create &&
        (table || supportedType) && (!statement.ddl->definitions.empty() || ctas);
    if (!hasColumns && !edbPackage)
      throw std::runtime_error("catalog fixture requires a table with known columns, a SQL Server table type, or an EDB package specification");
    if (const auto error = context.observe(schema->model, root))
      throw std::runtime_error("invalid catalog fixture: " + error->message);
    if (ctas && statement.ddl->definitions.empty()) {
      const auto inferred = context.findTable(statement.context, statement.ddl->name);
      if (!inferred || !inferred->arityKnown || !inferred->complete || inferred->columns.empty())
        throw std::runtime_error("catalog fixture CTAS requires a complete output schema");
    }
  }
}

sql::LanguageOptions fixtureLanguage(sql::DialectProfile profile, const std::string &version) {
  sql::LanguageOptions options;
  options.extension = profile.extension;
  if (version.empty()) return options;
  const auto parsed = sql::parseEngineVersion(version);
  if (!parsed) throw std::runtime_error("invalid server version: " + version);
  using Dialect = sql::Dialect;
  using Extension = sql::SqlExtension;
  if (profile.dialect == Dialect::OceanBase || profile.extension == Extension::OceanBaseOracle) {
    options.oceanBaseVersion = parsed;
    return options;
  }
  if (profile.extension == Extension::OpenGauss) {
    options.openGaussVersion = parsed;
    return options;
  }
  if (profile.extension == Extension::AlloyDb || profile.extension == Extension::EdbAdvancedServer) {
    options.nativeProductVersion = parsed;
    options.postgresMajor = parsed->major;
    return options;
  }
  if (profile.extension == Extension::HighGo || profile.extension == Extension::Hologres ||
      !sql::usesCoreSqlGrammar(profile.extension)) {
    options.nativeProductVersion = parsed;
    return options;
  }
  switch (profile.dialect) {
  case Dialect::MySQL:
    options.mySqlVersion = sql::parseMySqlVersion(version);
    if (!options.mySqlVersion) throw std::runtime_error("MySQL version requires a minor number");
    break;
  case Dialect::MariaDB:
    if (!parsed->minor || parsed->revision) throw std::runtime_error("invalid MariaDB version");
    options.mariaDbVersion = {parsed->major, *parsed->minor};
    break;
  case Dialect::PostgreSQL: options.postgresMajor = parsed->major; break;
  case Dialect::Firebird:
  case Dialect::H2:
  case Dialect::HsqlDb:
  case Dialect::Derby:
  case Dialect::Trino: options.nativeProductVersion = parsed; break;
  case Dialect::SparkSql:
  case Dialect::Snowflake:
  case Dialect::Impala:
  case Dialect::Dremio:
  case Dialect::Databend:
  case Dialect::Kylin:
  case Dialect::SapHana:
  case Dialect::Phoenix:
  case Dialect::Informix:
  case Dialect::Vertica:
  case Dialect::Teradata:
  case Dialect::Exasol:
  case Dialect::Drill:
  case Dialect::MonetDb:
  case Dialect::QuestDb:
  case Dialect::InfluxDb3:
  case Dialect::CnosDb:
  case Dialect::Tdengine:
  case Dialect::IoTDbTable:
  case Dialect::Cassandra:
  case Dialect::Druid:
  case Dialect::Pinot:
  case Dialect::Cubrid:
  case Dialect::SqlAnywhere:
  case Dialect::KsqlDb:
  case Dialect::VoltDb:
  case Dialect::GoogleSql: options.nativeProductVersion = parsed; break;
  case Dialect::Oracle:
    options.oracleMajor = parsed->major;
    options.oracleReleaseUpdate = parsed->minor;
    break;
  case Dialect::SQLServer: options.sqlServerMajor = parsed->major; break;
  case Dialect::TiDB:
    if (parsed->revision) throw std::runtime_error("invalid TiDB version");
    options.tiDbVersion = parsed;
    break;
  case Dialect::SQLite:
    if (parsed->major > 999 || parsed->minor.value_or(0) > 999 ||
        parsed->patch.value_or(0) > 999 || parsed->revision)
      throw std::runtime_error("invalid SQLite version");
    options.sqliteVersionNumber = parsed->major * 1000000 +
        parsed->minor.value_or(0) * 1000 + parsed->patch.value_or(0);
    break;
  default:
    throw std::runtime_error("server version is not modeled for this fixture dialect");
  }
  return options;
}
void checkFixture(sql::DialectProfile profile, SqlBlock block, const Expectation &expected,
                  const std::string &outcome, const SqlBlock *catalogFixture, const std::string &version) {
  const auto dialect = profile.dialect;
  const auto options = fixtureLanguage(profile, version);
  sql::MemoryCatalog emptyCatalog;
  sql::ScriptContext context(dialect, &emptyCatalog);
  const sql::CatalogSnapshot *catalog = nullptr;
  if (catalogFixture) {
    loadCatalog(dialect, options, *catalogFixture, context);
    catalog = &context;
  }
  if (expected.outcome == Outcome::ScriptValid || expected.outcome == Outcome::ScriptError) {
    const auto script = sql::checkSqlScript(dialect, block.text, options, catalog);
    requireMatch(expected, sql::SourceBuffer(std::move(block.text)), script.ok(), false,
                 script.diagnostics, outcome, block.firstLine);
  } else if (expected.outcome == Outcome::RoutineValid || expected.outcome == Outcome::RoutineError ||
      expected.outcome == Outcome::RoutineRuntime) {
    const auto routine = sql::compileRoutine(dialect, block.text, options, catalog);
    const sql::SourceBuffer original(std::move(block.text));
    if (expected.outcome == Outcome::RoutineRuntime) {
      requireMatch({Outcome::RoutineValid, {}}, original, routine.ok(), false,
                   routine.diagnostics, "a valid routine", block.firstLine);
      if (routine.runtimeDiagnostics.empty())
        throw std::runtime_error("expected a cursor runtime diagnostic");
    } else
      requireMatch(expected, original, routine.ok(), false, routine.diagnostics, outcome, block.firstLine);
  } else {
    const auto statement = sql::compile(dialect, std::move(block.text), options, catalog);
    if (expected.outcome==Outcome::Valid && !statement->ok()) {
      std::vector<sql::Token> significant;
      for (const auto &token:statement->tokens)
        if (token.kind!=sql::TokenKind::Comment) significant.push_back(token);
      constexpr std::string_view delimiter = "DELIMITER";
      const bool clientRoutine = !significant.empty() &&
          significant.front().kind == sql::TokenKind::Word &&
          sql::isMySqlDialect(dialect) &&
          std::equal(significant.front().value.begin(), significant.front().value.end(),
                     delimiter.begin(), delimiter.end(),
                     [](unsigned char input, char expected) { return std::toupper(input) == expected; });
      if (clientRoutine || sql::isRoutineStart(profile,significant)) {
        const auto routine=sql::compileRoutine(dialect,std::string(statement->source.text()),options,catalog);
        requireMatch(expected,statement->source,routine.ok(),false,routine.diagnostics,outcome,block.firstLine);
        return;
      }
    }
    requireMatch(expected, statement->source, statement->ok(), statement->syntaxValid,
                 statement->diagnostics, outcome, block.firstLine);
  }
}

struct Counts { std::size_t passed = 0, failed = 0; };

void runSuite(const fs::path &path, Counts &counts) {
  const auto directory = path.parent_path();
  const auto dialect = sql::parseDialectProfile(directory.filename().string());
  if (!dialect) throw std::runtime_error("unknown dialect directory: " + directory.string());
  std::ifstream file(path, std::ios::binary);
  if (!file) throw std::runtime_error("cannot open " + path.string());
  std::string source{std::istreambuf_iterator<char>(file), std::istreambuf_iterator<char>()};
  std::size_t offset = source.compare(0, 3, "\xEF\xBB\xBF") == 0 ? 3 : 0;
  std::size_t line = 0;
  const auto nextLine = [&]() {
    const auto start = offset;
    const auto newline = source.find('\n', start);
    const auto end = newline == std::string::npos ? source.size() : newline;
    offset = newline == std::string::npos ? end : end + 1;
    ++line;
    auto text = std::string_view(source).substr(start, end - start);
    if (!text.empty() && text.back() == '\r') text.remove_suffix(1);
    return text;
  };

  std::map<std::string, SqlBlock> catalogs;
  const auto label = (directory.filename() / path.filename()).generic_string();
  while (offset < source.size()) {
    const std::string header(nextLine());
    std::istringstream fields(header);
    std::string directive, name, outcome, end;
    if (!(fields >> directive) || directive.front() == '#') continue;
    const auto headerLine = line;
    std::optional<Expectation> expected;
    std::string catalog, version;
    SqlBlock block;
    bool readingBody = false;
    try {
      if (!(fields >> name) || (directive != "case" && directive != "catalog"))
        throw std::runtime_error("expected 'case <name> <outcome> <<SQL' or 'catalog <name> <<SQL'");
      if (directive == "case") {
        if (!(fields >> outcome)) throw std::runtime_error("missing expected outcome");
        expected = readExpectation(outcome, fields);
        while (fields >> end) {
          std::string *option = nullptr;
          if (end.compare(0, 8, "catalog=") == 0) option = &catalog;
          else if (end.compare(0, 8, "version=") == 0) option = &version;
          else break;
          if (!option->empty() || end.size() == 8)
            throw std::runtime_error("duplicate or empty fixture option: " + end);
          *option = end.substr(8);
          end.clear();
        }
      } else {
        fields >> end;
      }
      std::string extra;
      if (end.size() < 3 || end.compare(0, 2, "<<") != 0 || (fields >> extra))
        throw std::runtime_error("expected a final block delimiter like <<SQL");
      end.erase(0, 2);
      readingBody = true;
      const auto begin = offset;
      block.firstLine = line + 1;
      bool closed = false;
      while (offset < source.size()) {
        const auto endOffset = offset;
        if (nextLine() != end) continue;
        block.text = source.substr(begin, endOffset - begin);
        closed = true;
        break;
      }
      if (!closed) throw std::runtime_error("missing closing delimiter " + end);
    } catch (const std::exception &error) {
      ++counts.failed;
      std::cerr << "FAIL " << label << ':' << headerLine << ": " << error.what() << '\n';
      if (!readingBody && (directive == "case" || directive == "catalog")) {
        std::istringstream recovery(header);
        std::string word, last;
        while (recovery >> word) last = word;
        if (last.size() > 2 && last.compare(0, 2, "<<") == 0) {
          last.erase(0, 2);
          while (offset < source.size())
            if (nextLine() == last) break;
          continue;
        }
      }
      return;
    }

    try {
      if (!expected) {
        if (!catalogs.emplace(name, std::move(block)).second)
          throw std::runtime_error("duplicate catalog name: " + name);
        continue;
      }
      const auto fixture = catalogs.find(catalog);
      if (!catalog.empty() && fixture == catalogs.end()) throw std::runtime_error("unknown catalog: " + catalog);
      checkFixture(*dialect, std::move(block), *expected, outcome,
                   fixture != catalogs.end() ? &fixture->second : nullptr, version);
      ++counts.passed;
      std::cout << "PASS " << label << ':' << headerLine << " [" << name << "]\n";
    } catch (const std::exception &error) {
      ++counts.failed;
      std::cerr << "FAIL " << label << ':' << headerLine << " [" << name << "]: " << error.what() << '\n';
    }
  }
}
} // namespace

int main(int argc, char **argv) {
  if (argc != 2) {
    std::cerr << "Usage: quesail-sql-syntax-tests <fixture-directory-or-sqltest-file>\n";
    return 2;
  }
  try {
    const fs::path input = argv[1];
    Counts counts;
    if (fs::is_regular_file(input)) {
      runSuite(input, counts);
    } else {
      std::vector<fs::path> suites;
      for (const auto &dialect : fs::directory_iterator(input)) {
        if (!dialect.is_directory()) continue;
        for (const auto &entry : fs::directory_iterator(dialect.path()))
          if (entry.is_regular_file() && entry.path().extension() == ".sqltest")
            suites.push_back(entry.path());
      }
      std::sort(suites.begin(), suites.end());
      for (const auto &suite : suites) runSuite(suite, counts);
    }
    const auto total = counts.passed + counts.failed;
    if (!total) throw std::runtime_error("no SQL fixtures found in .sqltest files");
    std::cout << counts.passed << '/' << total << " SQL fixtures passed\n";
    return counts.failed ? 1 : 0;
  } catch (const std::exception &error) {
    std::cerr << error.what() << '\n';
    return 2;
  }
}
