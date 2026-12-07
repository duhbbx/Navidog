#include "frontends.hpp"

namespace quesail::sql::compiler {

std::optional<Statement> OscarParser::dialectStatement() {
  if (!at("CREATE") || !at("TABLESPACE", 1)) return {};
  const auto begin = take().range.begin;
  expect("TABLESPACE");
  auto storage = std::make_shared<OracleStorageSyntax>();
  storage->name = namePart();
  expect("DATAFILE");
  if (current().kind != TokenKind::String || current().value.empty())
    fail("OSCAR DATAFILE requires a nonempty file name");
  OracleStorageFile file;
  file.name = take().value;
  expect("SIZE");
  file.size = oracleStorageSize();
  if (at("AUTOEXTEND")) file.autoextend = oracleFileAutoextend();
  storage->files.push_back(std::move(file));
  storage->origin = {begin, previous().range.end};
  Statement statement;
  statement.kind = StatementKind::OracleStorage;
  statement.oracleStorage = std::move(storage);
  return statement;
}

void validateOscarIndexNames(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (query.kind != StatementKind::Create || !query.ddl || query.ddl->object != ObjectKind::Index) continue;
    const auto &index = query.ddl->name;
    const auto &table = query.ddl->indexedTable;
    if (index.empty() || table.empty() || index.back() != table.back()) continue;
    const auto schema = [&](const auto &name) -> const std::string & {
      return name.size() < 2 ? query.context.schema : name[name.size() - 2];
    };
    if (schema(index) == schema(table))
      c.report(DiagnosticCode::DuplicateAlias, query.origin,
               "an OSCAR index and its table cannot share a name in the same schema");
  }
}
} // namespace quesail::sql::compiler
