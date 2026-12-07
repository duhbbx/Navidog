#include "frontends.hpp"

namespace quesail::sql::compiler {

void KylinParser::pagination(SelectStatement &query) {
  const bool limit = at("LIMIT");
  limitOffset(query, false, true);
  if (limit && query.limit.offset && !eat("ROW")) eat("ROWS");
  if (!at("FETCH")) return;
  if (limit)
    fail("Kylin LIMIT and FETCH are alternative row counts", DiagnosticCode::InvalidQueryShape);
  offsetFetch(query, false);
  if (query.limit.withTies)
    fail("Kylin FETCH supports ONLY", DiagnosticCode::UnsupportedSyntax);
}

void KylinParser::validateDialectStatement(const Statement &statement) {
  if (statement.kind != StatementKind::Select)
    fail("Kylin's SQL query frontend accepts query statements", DiagnosticCode::UnsupportedSyntax);
}

Parser::DmlGrammar HanaParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  grammar.multiValues = false;
  return grammar;
}

void HanaParser::selectPrefix(SelectStatement &query) {
  if (!eat("TOP")) return;
  if (current().kind != TokenKind::Number) fail("SAP HANA TOP requires an integer literal");
  query.limit.count = limitValue();
  query.limit.syntax = LimitSyntax::Top;
}

void HanaParser::pagination(SelectStatement &query) {
  if (query.limit.syntax == LimitSyntax::Top && at("LIMIT"))
    fail("SAP HANA TOP and LIMIT cannot share a SELECT", DiagnosticCode::InvalidQueryShape);
  limitOffset(query, false, false);
}

void HanaParser::tableStorePrefix(DdlSyntax &ddl) {
  if (!at("TABLE", 1)) return;
  if (eat("ROW")) ddl.hanaStorage.emplace().store = HanaTableStore::Row;
  else if (eat("COLUMN")) ddl.hanaStorage.emplace().store = HanaTableStore::Column;
}

bool HanaParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("LOADABLE", 1)) return false;
  const auto unit = at("PAGE") ? std::optional{HanaLoadUnit::Page}
      : at("COLUMN") ? std::optional{HanaLoadUnit::Column}
      : at("DEFAULT") ? std::optional{HanaLoadUnit::Default} : std::nullopt;
  if (!unit) return false;
  if (!ddl.hanaStorage) ddl.hanaStorage.emplace();
  if (ddl.hanaStorage->loadUnit)
    fail("duplicate SAP HANA table load unit");
  if (ddl.hanaStorage->store == HanaTableStore::Row)
    fail("SAP HANA load units apply to column-store tables", DiagnosticCode::InvalidQueryShape);
  take();
  expect("LOADABLE");
  ddl.hanaStorage->loadUnit = *unit;
  return true;
}

std::optional<NativeUpsertMode> HanaParser::nativeUpsertMode() const {
  if (at("UPSERT") || at("REPLACE")) return NativeUpsertMode::Hana;
  return {};
}

void HanaParser::nativeUpsertTail(Statement &statement) {
  if (statement.insertSource == InsertSource::Values && eat("WITH")) {
    expect("PRIMARY");
    expect("KEY");
    statement.nativeUpsert->mode = NativeUpsertMode::HanaPrimaryKey;
  } else if (statement.insertSource == InsertSource::Values && eat("WHERE")) {
    statement.where = expression();
    requireScalar(statement.where);
    statement.nativeUpsert->mode = NativeUpsertMode::HanaPredicate;
  }
  statement.nativeUpsert->origin.end = previous().range.end;
}

Parser::DmlGrammar PhoenixParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  grammar.multiValues = false;
  return grammar;
}

void PhoenixParser::pagination(SelectStatement &query) {
  limitOffset(query, false, false);
  if (eat("OFFSET")) {
    if (query.limit.offset) fail("duplicate Phoenix OFFSET");
    query.limit.offset = limitValue();
    query.limit.syntax = LimitSyntax::LimitOffset;
  }
  if (query.limit.offset && !eat("ROW")) eat("ROWS");
  if (eat("FETCH")) {
    if (!eat("FIRST")) expect("NEXT");
    if (!at("ROW") && !at("ROWS")) query.limit.count = limitValue();
    else if (!query.limit.count) query.limit.count = node({ExprKind::Number, current().range, "1", {}, {}});
    if (!eat("ROW")) expect("ROWS");
    expect("ONLY");
    query.limit.syntax = LimitSyntax::Fetch;
  }
}

std::optional<NativeUpsertMode> PhoenixParser::nativeUpsertMode() const {
  if (at("UPSERT")) return NativeUpsertMode::Phoenix;
  return {};
}

void PhoenixParser::nativeUpsertTail(Statement &statement) {
  statement.nativeUpsert->origin.end = previous().range.end;
  if (!at("ON")) return;
  if (statement.insertSource != InsertSource::Values)
    fail("Phoenix ON DUPLICATE KEY requires UPSERT VALUES", DiagnosticCode::InvalidQueryShape);
  if (const auto &version = context_.options.nativeProductVersion;
      version && !version->couldMeet(4, 9))
    fail("Phoenix ON DUPLICATE KEY requires 4.9 or later", DiagnosticCode::UnsupportedVersion);

  auto &arm = statement.conflicts.emplace_back();
  arm.origin.begin = take().range.begin;
  expect("DUPLICATE");
  expect("KEY");
  arm.actionRange.begin = current().range.begin;
  if (eat("IGNORE")) {
    arm.action = ConflictClause::Action::DuplicateKeyNothing;
  } else {
    expect("UPDATE");
    arm.action = ConflictClause::Action::DuplicateKey;
    assignments(arm.assignments, false);
  }
  arm.actionRange.end = arm.origin.end = previous().range.end;
  statement.nativeUpsert->origin.end = arm.origin.end;
}

bool PhoenixParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !(at("SALT_BUCKETS") || at("IMMUTABLE_ROWS") || at("SPLIT")))
    return false;
  if (!ddl.phoenixLayout) {
    ddl.phoenixLayout.emplace();
    ddl.phoenixLayout->origin.begin = current().range.begin;
  }
  auto &layout = *ddl.phoenixLayout;
  if (!at("SPLIT")) {
    do {
      if (eat("SALT_BUCKETS")) {
        if (layout.saltBuckets) fail("duplicate Phoenix SALT_BUCKETS");
        expect("=");
        layout.saltBuckets = ddlUnsignedInteger();
        if (*layout.saltBuckets > 256)
          fail("Phoenix SALT_BUCKETS must be between 0 and 256", DiagnosticCode::InvalidQueryShape);
      } else if (eat("IMMUTABLE_ROWS")) {
        if (layout.immutableRows) fail("duplicate Phoenix IMMUTABLE_ROWS");
        expect("=");
        if (!at("TRUE") && !at("FALSE")) fail("Phoenix IMMUTABLE_ROWS requires a boolean literal");
        layout.immutableRows = eat("TRUE");
        if (!*layout.immutableRows) expect("FALSE");
      } else {
        fail("unsupported Phoenix table property", DiagnosticCode::UnsupportedSyntax);
      }
    } while (eat(","));
  }
  if (eat("SPLIT")) {
    expect("ON");
    expect("(");
    do {
      if (layout.splitPoints.size() >= context_.options.limits.columnsPerQuery)
        fail("split point limit exceeded", DiagnosticCode::ResourceLimit);
      if (current().kind == TokenKind::String || current().kind == TokenKind::Parameter)
        layout.splitPoints.push_back(primary());
      else
        layout.splitPoints.push_back(sequenceIntegerLiteral(true));
    } while (eat(","));
    expect(")");
  }
  layout.origin.end = previous().range.end;
  return true;
}

void PhoenixParser::validateDialectStatement(const Statement &statement) {
  if ((statement.kind == StatementKind::Insert && !statement.nativeUpsert) ||
      statement.kind == StatementKind::Update || statement.kind == StatementKind::Merge)
    fail("Phoenix writes use UPSERT or DELETE", DiagnosticCode::UnsupportedSyntax);
  if (statement.kind == StatementKind::Create && statement.ddl && statement.ddl->object == ObjectKind::Table &&
      statement.source)
    fail("Phoenix creates tables with a column definition list", DiagnosticCode::UnsupportedSyntax);
}

} // namespace quesail::sql::compiler
