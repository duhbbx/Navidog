#include "frontends.hpp"
#include <algorithm>
#include <iterator>
#include <stdexcept>

namespace navidog::sql::compiler {
namespace {

template<class Frontend>
std::unique_ptr<Parser> makeParser(Compilation &compilation) {
  return std::make_unique<Frontend>(compilation);
}

struct FrontendRegistration {
  Dialect dialect;
  const char *name;
  std::unique_ptr<Parser> (*create)(Compilation &);
};

constexpr FrontendRegistration frontends[] = {
    {Dialect::MySQL, "mysql", makeParser<MySQLParser>},
    {Dialect::PostgreSQL, "postgresql", makeParser<PostgreSQLParser>},
    {Dialect::Oracle, "oracle", makeParser<OracleParser>},
    {Dialect::SQLite, "sqlite", makeParser<SQLiteParser>},
    {Dialect::SQLServer, "sqlserver", makeParser<SQLServerParser>},
    {Dialect::MariaDB, "mariadb", makeParser<MariaDBParser>},
    {Dialect::OceanBase, "oceanbase", makeParser<OceanBaseParser>},
    {Dialect::TiDB, "tidb", makeParser<TiDBParser>},
    {Dialect::H2, "h2", makeParser<H2Parser>},
    {Dialect::Db2, "db2", makeParser<Db2Parser>}
};

struct NamedProfile {
  std::string_view name;
  DialectProfile profile;
};

constexpr NamedProfile compatibleProfiles[] = {
    {"duckdb", {Dialect::PostgreSQL, SqlExtension::DuckDb}},
    {"clickhouse", {Dialect::MySQL, SqlExtension::ClickHouse}},
    {"cockroachdb", {Dialect::PostgreSQL, SqlExtension::CockroachDb}},
    {"doris", {Dialect::MySQL, SqlExtension::Doris}},
    {"starrocks", {Dialect::MySQL, SqlExtension::StarRocks}},
    {"yugabytedb", {Dialect::PostgreSQL, SqlExtension::YugabyteDb}},
    {"oceanbase-mysql", {Dialect::OceanBase}},
    {"oceanbase-oracle", {Dialect::Oracle, SqlExtension::OceanBaseOracle}},
    {"opengauss", {Dialect::PostgreSQL}},
    {"gaussdb", {Dialect::PostgreSQL}},
    {"kingbase", {Dialect::PostgreSQL}},
    {"uxdb", {Dialect::PostgreSQL}},
    {"polardb-postgres", {Dialect::PostgreSQL}},
    {"polardb-mysql", {Dialect::MySQL}}
};

const FrontendRegistration *findFrontend(Dialect dialect) {
  const auto found = std::find_if(std::begin(frontends), std::end(frontends),
      [dialect](const auto &entry) { return dialect == entry.dialect; });
  return found == std::end(frontends) ? nullptr : found;
}

bool matchesKey(std::string_view input, std::string_view key) {
  return std::equal(input.begin(), input.end(), key.begin(), key.end(), [](char actual, char expected) {
    if (actual >= 'A' && actual <= 'Z') actual += 'a' - 'A';
    return actual == expected;
  });
}
} // namespace

std::unique_ptr<Parser> createParser(Compilation &compilation) {
  if (const auto *frontend = findFrontend(compilation.dialect)) return frontend->create(compilation);
  throw std::invalid_argument("unregistered SQL dialect");
}

const char *dialectName(Dialect dialect) {
  if (const auto *frontend = findFrontend(dialect)) return frontend->name;
  return "unknown";
}

std::optional<Dialect> parseDialect(std::string_view name) {
  // Older connection profiles use the key "postgres".
  if (matchesKey(name, "postgres")) return Dialect::PostgreSQL;
  for (const auto &entry : frontends)
    if (matchesKey(name, entry.name)) return entry.dialect;
  return {};
}

std::optional<DialectProfile> parseDialectProfile(std::string_view name) {
  for (const auto &entry : compatibleProfiles)
    if (matchesKey(name, entry.name)) return entry.profile;
  if (const auto dialect = parseDialect(name)) return DialectProfile{*dialect};
  return {};
}

} // namespace navidog::sql::compiler
