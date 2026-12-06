#include "frontends.hpp"
#include <algorithm>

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

Statement DerbyParser::triggerStatement() {
  auto trigger = std::make_shared<TriggerSyntax>();
  auto derby = std::make_shared<BasicDerbyTrigger<NamePart>>();
  trigger->derby = derby;
  Statement result;
  result.kind = StatementKind::Trigger;
  result.trigger = trigger;
  trigger->drop = eat("DROP");
  if (!trigger->drop) expect("CREATE");
  expect("TRIGGER");
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead())
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), words.begin(), words.end());
  };
  if (trigger->drop && at("IF") && at("EXISTS", 1))
    fail("Derby DROP TRIGGER does not allow IF EXISTS", DiagnosticCode::ExpectedToken);
  trigger->name = qualifiedName();
  if (trigger->name.size() > 2) fail("Derby trigger names permit at most one schema qualifier");
  if (trigger->drop) return result;
  offer({"AFTER", "NO CASCADE BEFORE"});
  if (eat("AFTER")) trigger->timing = TriggerTiming::After;
  else {
    expect("NO");
    offer({"CASCADE BEFORE"});
    expect("CASCADE");
    offer({"BEFORE"});
    expect("BEFORE");
    trigger->timing = TriggerTiming::Before;
  }
  offer({"INSERT", "UPDATE", "DELETE"});
  if (eat("INSERT")) trigger->event = TriggerEvent::Insert;
  else if (eat("DELETE")) trigger->event = TriggerEvent::Delete;
  else {
    expect("UPDATE");
    trigger->event = TriggerEvent::Update;
    offer({"OF", "ON"});
    if (eat("OF")) do {
      syntaxNode();
      trigger->updateColumns.push_back(namePart());
    } while (eat(","));
  }
  offer({"ON"});
  expect("ON");
  trigger->target = referencedName(NameCompletionKind::Table);
  if (trigger->target.size() > 2) fail("Derby trigger targets permit at most one schema qualifier");
  trigger->targetOrigin = {trigger->target.front().range.begin, trigger->target.back().range.end};
  if (nameCompletionProbe_ &&
      std::any_of(trigger->updateColumns.begin(), trigger->updateColumns.end(),
                  [&](const auto &column) { return column.range.begin == nameCompletionProbe_->offset; })) {
    auto &site = *nameCompletionProbe_;
    site.kind = NameCompletionKind::TableColumn;
    for (const auto &part : trigger->target)
      site.columnTable.push_back(canonicalIdentifier(context_.dialect,
          context_.ast.identifier(part.identifier), part.quoted));
  }
  offer({"REFERENCING", "FOR EACH", "MODE DB2SQL", "WHEN", "VALUES", "INSERT", "UPDATE", "DELETE", "CALL"});
  if (eat("REFERENCING")) {
    offer({"OLD", "NEW", "OLD_TABLE", "NEW_TABLE"});
    do {
      const auto begin = current().range.begin;
      bool table = false, old = false;
      if (eat("OLD")) { old = true; eat("ROW"); }
      else if (eat("NEW")) eat("ROW");
      else if (eat("OLD_TABLE")) table = old = true;
      else if (eat("NEW_TABLE")) table = true;
      else fail("expected a Derby OLD, NEW, OLD_TABLE or NEW_TABLE transition");
      if (derby->transitions.size() == 2) fail("Derby triggers have at most two transitions");
      eat("AS");
      auto name = namePart();
      derby->transitions.push_back({name, old, table, {begin, previous().range.end}});
    } while (at("OLD") || at("NEW") || at("OLD_TABLE") || at("NEW_TABLE"));
  }
  offer({"FOR EACH", "MODE DB2SQL", "WHEN", "VALUES", "INSERT", "UPDATE", "DELETE", "CALL"});
  if (eat("FOR")) {
    expect("EACH");
    offer({"ROW", "STATEMENT"});
    if (eat("ROW")) trigger->explicitRow = true;
    else {
      expect("STATEMENT");
      derby->explicitStatement = true;
    }
  }
  offer({"MODE DB2SQL", "WHEN", "VALUES", "INSERT", "UPDATE", "DELETE", "CALL"});
  if (eat("MODE")) {
    expect("DB2SQL");
    derby->db2SqlMode = true;
  }
  if (nameCompletionProbe_ && nameCompletionProbe_->offset >= current().range.begin) {
    auto &site = nameCompletionProbe_->derbyTrigger.emplace();
    const auto spelling = [&](const NamePart &part) {
      return canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
    };
    for (const auto &part : trigger->target) site.target.push_back(spelling(part));
    for (const auto &transition : derby->transitions) {
      if (transition.table == trigger->explicitRow ||
          (transition.table && trigger->timing == TriggerTiming::Before) ||
          (transition.oldValue && trigger->event == TriggerEvent::Insert) ||
          (!transition.oldValue && trigger->event == TriggerEvent::Delete)) continue;
      (transition.table ? site.tables : site.rows).push_back(spelling(transition.name));
    }
  }
  if (eat("WHEN")) {
    const auto &version = context_.options.nativeProductVersion;
    if (version && !version->couldMeet(10, 11))
      fail("Derby trigger WHEN requires 10.11 or later", DiagnosticCode::UnsupportedVersion);
    expect("(");
    trigger->when = expression();
    requireScalar(trigger->when);
    expect(")");
  }
  offer({"VALUES", "INSERT", "UPDATE", "DELETE", "CALL", "SELECT"});
  if (!at("VALUES") && !at("SELECT") && !at("INSERT") && !at("UPDATE") &&
      !at("DELETE") && !at("MERGE") && !at("CALL"))
    fail("Derby trigger requires a query, DML statement or CALL action");
  auto action = statement();
  trigger->body.push_back(storeQuery(std::move(action)));
  return result;
}

void validateDerbyPersistentTables(Compilation &c, std::size_t first) {
  for (std::size_t i = first; i < c.model.queries.size(); ++i) {
    const auto &query = c.model.queries[i];
    for (const auto &table : query.tables) {
      checkStop(c);
      if (table.pseudo || table.query || table.name.empty()) continue;
      const auto &schema = table.definition ? table.definition->schema :
          table.name.size() > 1 ? table.name[table.name.size() - 2] : query.context.schema;
      if (schema == "SESSION" || (table.definition && table.definition->sessionTemporary))
        c.report(DiagnosticCode::InvalidQueryShape, table.sourceNameOrigin,
                 "Derby views and triggers cannot reference SESSION schema relations");
    }
  }
}

void validateDerbyTrigger(Compilation &c, const ModelStatement &query, std::size_t first) {
  const auto &trigger = *query.trigger;
  validateDerbyPersistentTables(c, first);
  const auto inspect = [&](const ModelStatement &step) {
    for (const auto &expression : step.expressions) {
      checkStop(c);
      if (expression.kind == ExprKind::Parameter)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "Derby triggers cannot contain dynamic parameters");
      if (!expression.binding && expression.kind == ExprKind::Name && expression.name.size() == 2 &&
          (expression.name.front() == "OLD" || expression.name.front() == "NEW") &&
          std::none_of(trigger.derby->transitions.begin(), trigger.derby->transitions.end(), [&](const auto &transition) {
            return transition.name == expression.name.front();
          }))
        c.report(DiagnosticCode::UnknownColumn, expression.origin, "Derby trigger rows require a declared REFERENCING alias");
      if (trigger.timing != TriggerTiming::Before || !expression.binding || expression.binding->scope != query.id) continue;
      const auto &table = query.tables.at(expression.binding->table);
      if (table.rowVersion == DmlRowVersion::New && table.definition &&
          table.definition->columns.at(expression.binding->column).derbyGeneratedExpression)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "Derby BEFORE triggers cannot read a generated NEW column");
    }
  };
  inspect(query);
  for (std::size_t i = first; i < c.model.queries.size(); ++i) inspect(c.model.queries[i]);
  for (const auto id : trigger.body) {
    const auto &action = c.model.at(id - 1);
    if (action.target && action.target->pseudo)
      c.report(DiagnosticCode::InvalidQueryShape, action.target->sourceNameOrigin, "Derby transition tables are read-only");
    if (trigger.timing == TriggerTiming::Before &&
        (action.kind == StatementKind::Insert || action.kind == StatementKind::Update ||
         action.kind == StatementKind::Delete || action.kind == StatementKind::Merge))
      c.report(DiagnosticCode::InvalidQueryShape, action.origin, "Derby BEFORE triggers cannot perform DML");
  }
}

std::optional<Statement> DerbyParser::dialectStatement() {
  if ((at("CREATE") || at("DROP")) && at("TRIGGER", 1)) return triggerStatement();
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
