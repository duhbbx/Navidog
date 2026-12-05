#include "frontends.hpp"

#include <charconv>

namespace navidog::sql::compiler {

bool SapAseParser::nameToken() const {
  if ((at("AT") && at("ISOLATION", 1)) || (at("ROWS") && (at("LIMIT", 1) || at("OFFSET", 1))))
    return false;
  return SQLServerParser::nameToken();
}

ExprId SapAseParser::unsignedCount(std::string_view clause) {
  if (current().kind != TokenKind::Number)
    fail("SAP ASE " + std::string(clause) + " requires an unsigned integer");
  const auto &text = current().value;
  std::uint32_t count = 0;
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, count);
  if (result.ec != std::errc{} || result.ptr != end)
    fail("SAP ASE " + std::string(clause) + " requires an unsigned 32-bit integer");
  return primary();
}

void SapAseParser::selectPrefix(SelectStatement &query) {
  if (!eat("TOP")) return;
  query.limit.count = unsignedCount("TOP");
  query.limit.syntax = LimitSyntax::Top;
  if (at("PERCENT") || (at("WITH") && at("TIES", 1)))
    fail("SAP ASE TOP accepts only a row count");
}

void SapAseParser::dmlTop(Statement &statement) {
  if (!eat("TOP")) return;
  if (statement.kind != StatementKind::Update && statement.kind != StatementKind::Delete)
    fail("SAP ASE allows TOP on SELECT, UPDATE and DELETE");
  statement.limit.count = unsignedCount("TOP");
  statement.limit.syntax = LimitSyntax::Top;
}

ExprId SapAseParser::pageCount() {
  if (current().kind == TokenKind::Parameter) return primary();
  return unsignedCount("ROWS pagination");
}

void SapAseParser::pagination(SelectStatement &query) {
  if (!at("ROWS") || (!at("LIMIT", 1) && !at("OFFSET", 1))) return;
  const auto &version = context_.options.nativeProductVersion;
  if (version && !version->couldMeet(16, 0, 2, 5))
    fail("SAP ASE ROWS pagination requires version 16.0 SP02 PL05 or later", DiagnosticCode::UnsupportedVersion);
  if (query.limit.count || query.limit.offset)
    fail("SAP ASE ROWS pagination requires a separate query level from an existing row bound");
  expect("ROWS");
  if (eat("LIMIT")) {
    query.limit.count = pageCount();
    if (eat("OFFSET")) query.limit.offset = pageCount();
  } else {
    expect("OFFSET");
    query.limit.offset = pageCount();
    if (eat("LIMIT")) query.limit.count = pageCount();
  }
  query.limit.syntax = LimitSyntax::SapAseRows;
}

void SapAseParser::queryTail(SelectStatement &query) {
  pagination(query);
  if (eat("AT")) {
    auto &isolation = query.sapAseIsolation.emplace();
    isolation.origin.begin = previous().range.begin;
    expect("ISOLATION");
    if (current().kind == TokenKind::Number) {
      const auto level = current().value;
      if (level.size() != 1 || level.front() < '0' || level.front() > '3')
        fail("SAP ASE AT ISOLATION level must be between 0 and 3");
      isolation.level = static_cast<std::uint8_t>(level.front() - '0');
      isolation.numeric = true;
      take();
    } else if (eat("READ")) {
      if (eat("COMMITTED")) isolation.level = 1;
      else expect("UNCOMMITTED");
    } else if (eat("REPEATABLE")) {
      expect("READ");
      isolation.level = 2;
    } else {
      expect("SERIALIZABLE");
      isolation.level = 3;
    }
    isolation.origin.end = previous().range.end;
    if (at("UNION") || at("INTERSECT") || at("EXCEPT")) fail("SAP ASE AT ISOLATION must follow the final SELECT in a set query");
  }
  if (eat("FOR")) {
    const auto begin = previous().range.begin;
    expect("BROWSE");
    auto &output = query.sqlServerOutput.emplace();
    output.mode = SqlServerOutputMode::Browse;
    output.origin = {begin, previous().range.end};
  }
}

bool SapAseParser::customTableOption(DdlSyntax &ddl) {
  if (!eat("LOCK")) return false;
  if (ddl.sapAseTableLock) fail("duplicate SAP ASE table locking scheme");
  const auto begin = previous().range.begin;
  auto scheme = SapAseLockScheme::AllPages;
  if (eat("DATAPAGES")) scheme = SapAseLockScheme::DataPages;
  else if (eat("DATAROWS")) scheme = SapAseLockScheme::DataRows;
  else expect("ALLPAGES");
  ddl.sapAseTableLock = SapAseTableLock{scheme, {begin, previous().range.end}};
  return true;
}

bool SapAseParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  return ddl.object == ObjectKind::Table && customTableOption(ddl);
}

void SapAseParser::validateDialectStatement(const Statement &statement) {
  if (!statement.returning.empty() || statement.outputInto)
    fail("SAP ASE write statements do not take an OUTPUT clause");
}

} // namespace navidog::sql::compiler
