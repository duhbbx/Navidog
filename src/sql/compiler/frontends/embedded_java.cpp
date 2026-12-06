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

std::optional<Statement> DerbyParser::dialectStatement() {
  if (at("DECLARE") && at("CURSOR", 2)) fail("Derby cursor names are assigned by JDBC");
  if (at("SET") && at("SQLID", 1)) fail("Derby SET SQLID requires CURRENT");
  if (at("SET") && (at("SCHEMA", 1) ||
      (at("CURRENT", 1) && (at("SCHEMA", 2) || at("SQLID", 2))))) {
    take();
    if (!eat("CURRENT") || !eat("SQLID")) expect("SCHEMA");
    eat("=");
    Statement statement;
    statement.kind = StatementKind::UseSchema;
    if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("USER");
    if (eat("USER")) {
      const auto origin = previous().range;
      statement.arguments.push_back(node({ExprKind::Call, origin, "KEYWORD",
                                          {{context_.ast.intern("USER"), false, origin}}, {}}));
    } else if (current().kind == TokenKind::Parameter && current().value == "?") {
      statement.arguments.push_back(primary());
    } else if (current().kind == TokenKind::String) {
      const auto schema = take();
      statement.useSchema = NamePart{context_.ast.intern(schema.value), true, schema.range};
    } else {
      const auto schema = referencedName(NameCompletionKind::Schema);
      if (schema.size() != 1) fail("Derby SET SCHEMA expects an unqualified schema name");
      statement.useSchema = schema.front();
    }
    if (statement.useSchema && context_.ast.identifier(statement.useSchema->identifier).empty())
      fail("Derby schema name must be nonempty");
    return statement;
  }
  if (!at("DECLARE") || !at("GLOBAL", 1)) return {};
  const auto begin = take().range.begin;
  expect("GLOBAL");
  expect("TEMPORARY");
  expect("TABLE");
  Statement statement;
  statement.kind = StatementKind::Create;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  ddl.temporary = ddl.globalTemporary = ddl.unlogged = true;
  auto &temporary = ddl.derbyTemporaryTable.emplace();
  ddl.name = qualifiedName();
  expect("(");
  do {
    syntaxNode();
    if (constraintStart()) ddl.constraints.push_back(constraintSpec());
    else ddl.definitions.push_back(columnSpec());
  } while (eat(","));
  expect(")");
  bool notLogged = false;
  for (;;) {
    if (completionNameAhead()) {
      auto &keywords = nameCompletionProbe_->keywords;
      if (!notLogged) keywords.emplace_back("NOT LOGGED");
      if (!temporary.preserveRowsOnCommit) keywords.emplace_back("ON COMMIT");
      if (!temporary.explicitRollback) keywords.emplace_back("ON ROLLBACK DELETE ROWS");
    }
    if (eat("NOT")) {
      if (notLogged) fail("duplicate Derby temporary table NOT LOGGED clause");
      expect("LOGGED");
      notLogged = true;
    } else if (eat("ON")) {
      if (eat("COMMIT")) {
        if (temporary.preserveRowsOnCommit) fail("duplicate Derby temporary table ON COMMIT clause");
        temporary.preserveRowsOnCommit = eat("PRESERVE");
        if (!*temporary.preserveRowsOnCommit) expect("DELETE");
      } else {
        expect("ROLLBACK");
        if (temporary.explicitRollback) fail("duplicate Derby temporary table ON ROLLBACK clause");
        expect("DELETE");
        temporary.explicitRollback = true;
      }
      expect("ROWS");
    } else {
      break;
    }
  }
  if (!notLogged) fail("Derby temporary table declarations require NOT LOGGED");
  temporary.origin = {begin, previous().range.end};
  return statement;
}

void DerbyParser::validateDialectStatement(const Statement &statement) {
  if (statement.ddl && (statement.ddl->ifExists || statement.ddl->ifNotExists))
    fail("Derby DDL does not support IF EXISTS or IF NOT EXISTS", DiagnosticCode::UnsupportedSyntax);
}

void DerbyParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  const auto base = asciiUpper(context_.ast.identifier(type.name.front().identifier));
  const bool longCharacter = type.name.size() == 1 && base == "LONG" && eat("VARCHAR");
  if (longCharacter) type.modifiers.emplace_back("VARCHAR");
  if (!at("FOR") || !at("BIT", 1)) return;
  if (type.name.size() != 1 ||
      (!longCharacter && base != "VARCHAR" && base != "CHAR" && base != "CHARACTER"))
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

void DerbyParser::queryTail(SelectStatement &query) {
  pagination(query);
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  BasicDerbyCursorClause<NamePart> cursor;
  cursor.origin.begin = current().range.begin;
  if (eat("FOR")) {
    offer({"UPDATE", "READ ONLY", "FETCH ONLY"});
    if (eat("UPDATE")) {
      cursor.mode = DerbyCursorMode::Update;
      offer({"OF", "WITH"});
      if (eat("OF")) {
        do {
          syntaxNode();
          if (query.tables.size() == 1) noteTableColumn(query.tables.front().name);
          cursor.columns.push_back(namePart());
          if (at(".")) fail("Derby FOR UPDATE OF requires unqualified column names");
        } while (eat(","));
      }
    } else {
      cursor.mode = eat("READ") ? DerbyCursorMode::ReadOnly : DerbyCursorMode::FetchOnly;
      if (*cursor.mode == DerbyCursorMode::FetchOnly) expect("FETCH");
      offer({"ONLY"});
      expect("ONLY");
    }
  }
  constexpr std::array levels{Db2Isolation::UncommittedRead, Db2Isolation::CursorStability,
                              Db2Isolation::ReadStability, Db2Isolation::RepeatableRead};
  if (at("WITH") && !at("NO", 1) && !at("DATA", 1) && !at("CHECK", 1)) {
    take();
    offer({"UR", "CS", "RS", "RR"});
    const auto level = std::find_if(levels.begin(), levels.end(), [&](auto candidate) {
      return at(db2IsolationName(candidate));
    });
    if (level == levels.end()) fail("Derby WITH isolation requires UR, CS, RS or RR");
    cursor.isolation = *level;
    take();
  }
  if (cursor.mode == DerbyCursorMode::Update && (at("NOWAIT") || at("SKIP") || at("WAIT")))
    fail("Derby FOR UPDATE has no lock-wait modifier");
  if (cursor.mode || cursor.isolation) {
    if (at("FOR")) fail("Derby allows one cursor mode before WITH isolation");
    if (cursor.isolation && at("WITH")) fail("duplicate Derby isolation clause");
    cursor.origin.end = previous().range.end;
    query.derbyCursor = std::move(cursor);
  }
}

std::pair<std::string, int> DerbyParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 65};
  return Parser::binaryOperator();
}
} // namespace navidog::sql::compiler
