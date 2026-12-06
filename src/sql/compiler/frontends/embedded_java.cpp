#include "frontends.hpp"

namespace navidog::sql::compiler {
bool EmbeddedJavaParser::customIdentityOptions(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!eat("(")) return true;
  do {
    if (eat("START")) {
      if (column.identityStart) fail("duplicate identity START WITH option");
      expect("WITH");
      column.identityStart = sequenceIntegerLiteral(true);
    } else if (eat("INCREMENT")) {
      if (column.identityIncrement) fail("duplicate identity INCREMENT BY option");
      expect("BY");
      column.identityIncrement = sequenceIntegerLiteral(true);
    } else {
      if (column.identityCycle) fail("duplicate identity cycling option");
      const bool disable = eat("NO");
      expect("CYCLE");
      column.identityCycle = !disable;
    }
  } while (eat(",") || at("START") || at("INCREMENT") || at("CYCLE") || at("NO"));
  expect(")");
  return true;
}

bool EmbeddedJavaParser::ctasColumnListAhead() const {
  if (!at("(")) return false;
  std::size_t ahead = 1;
  while (cursor_ + ahead < tokens_.size()) {
    if ((ahead & 255u) == 1) checkStop(context_);
    const auto kind = tokens_[cursor_ + ahead].kind;
    if (kind != TokenKind::Word && kind != TokenKind::Identifier) return false;
    ++ahead;
    if (!at(",", ahead)) return at(")", ahead) && at("AS", ahead + 1);
    ++ahead;
  }
  return false;
}

bool EmbeddedJavaParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || (!at("AS") && !ctasColumnListAhead())) return false;
  if (at("(")) columnList(ddl.columns);
  expect("AS");
  const bool derby = context_.dialect == Dialect::Derby;
  if (!derby && !at("(")) fail("HyperSQL requires parentheses around the CREATE TABLE AS query");
  statement.source = storeQuery(select(false, true));
  expect("WITH");
  ddl.withNoData = eat("NO");
  if (derby && !ddl.withNoData) fail("Derby CREATE TABLE AS requires WITH NO DATA");
  expect("DATA");
  return true;
}

Statement HsqlDbParser::dialectExplain() {
  return h2Explain();
}

void HsqlDbParser::tableStorePrefix(DdlSyntax &ddl) {
  if (!at("TABLE", 1)) return;
  if (eat("MEMORY")) ddl.hsqlTableStorage = HsqlTableStorage::Memory;
  else if (eat("CACHED")) ddl.hsqlTableStorage = HsqlTableStorage::Cached;
  else if (eat("TEXT")) ddl.hsqlTableStorage = HsqlTableStorage::Text;
}

void HsqlDbParser::selectPrefix(SelectStatement &query) {
  if (eat("TOP")) {
    query.limit.count = limitValue();
    query.limit.syntax = LimitSyntax::Top;
  } else if (eat("LIMIT")) {
    query.limit.offset = limitValue();
    query.limit.count = limitValue();
    query.limit.syntax = LimitSyntax::HsqlPrefix;
  }
}

void HsqlDbParser::pagination(SelectStatement &query) {
  if (query.limit.syntax != LimitSyntax::None && (at("LIMIT") || at("OFFSET") || at("FETCH")))
    fail("HyperSQL SELECT can have only one row limit", DiagnosticCode::InvalidQueryShape);
  if (at("LIMIT")) {
    limitOffset(query, true, false);
    return;
  }
  if (eat("OFFSET")) {
    query.limit.offset = limitValue();
    query.limit.syntax = LimitSyntax::Fetch;
    if (!eat("ROW")) eat("ROWS");
  }
  offsetFetch(query, false);
  if (query.limit.withTies) fail("HyperSQL FETCH requires ONLY", DiagnosticCode::InvalidQueryShape);
}

std::pair<std::string, int> HsqlDbParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 65};
  return Parser::binaryOperator();
}

void DerbyParser::validateDialectStatement(const Statement &statement) {
  if (statement.ddl && (statement.ddl->ifExists || statement.ddl->ifNotExists))
    fail("Derby DDL does not support IF EXISTS or IF NOT EXISTS", DiagnosticCode::UnsupportedSyntax);
}

void DerbyParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  if (!at("FOR") || !at("BIT", 1)) return;
  if (type.name.size() != 1 ||
      (asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "VARCHAR" &&
       asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "CHAR" &&
       asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "CHARACTER"))
    fail("Derby FOR BIT DATA requires a character string type");
  take();
  expect("BIT");
  expect("DATA");
  type.modifiers.emplace_back("FOR BIT DATA");
}

void DerbyParser::pagination(SelectStatement &query) {
  offsetFetch(query, false);
  if (query.limit.withTies) fail("Derby FETCH requires ONLY", DiagnosticCode::InvalidQueryShape);
}

std::pair<std::string, int> DerbyParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 65};
  return Parser::binaryOperator();
}
} // namespace navidog::sql::compiler
