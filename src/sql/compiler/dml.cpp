#include "quesail/sql/compiler/dialect_features.hpp"
#include "parser.hpp"
#include <algorithm>
#include <unordered_set>
#include <utility>

namespace quesail::sql::compiler {
bool sqlServerImplicitStatementStart(const Token &token) {
  if (token.kind != TokenKind::Word) return false;
  static const std::unordered_set<std::string> boundaries = {
      "SELECT", "INSERT", "UPDATE", "DELETE", "MERGE", "CREATE", "ALTER", "DROP", "TRUNCATE",
      "DECLARE", "SET", "EXECUTE", "EXEC", "BEGIN", "COMMIT", "ROLLBACK", "SAVE", "USE",
      "GRANT", "DENY", "REVOKE", "OPEN", "CLOSE", "FETCH", "DEALLOCATE"};
  return boundaries.count(asciiUpper(token.value)) != 0;
}
void Parser::endStatement(bool nested) {
  if (at("=>")) fail("named argument association is available only inside a routine call");
  if (!nested && context_.dialect == Dialect::SQLServer && current().kind == TokenKind::Word) {
    if (sqlServerImplicitStatementStart(current())) return;
    if (at("WITH")) fail("a SQL Server CTE must begin the batch or follow a semicolon");
  }
  if (current().kind != TokenKind::End && !at(";") && !(nested && at(")")))
    fail("unsupported or misplaced clause: " + current().value,
         current().kind == TokenKind::Number || current().kind == TokenKind::String
             ? DiagnosticCode::ExpectedToken : DiagnosticCode::UnsupportedSyntax);
}
std::vector<CommonTableExpression> Parser::withClause(bool &recursive, std::size_t mySqlCteBase) {
  std::vector<CommonTableExpression> result;
  if (!eat("WITH"))
    return result;
  if (mySqlCteBase != std::string::npos)
    completionCtes_.resize(mySqlCteBase);
  recursive = eat("RECURSIVE");
  if (recursive && context_.dialect != Dialect::PostgreSQL &&
      context_.dialect != Dialect::SQLite && context_.dialect != Dialect::MySQL &&
      context_.dialect != Dialect::MariaDB && context_.dialect != Dialect::TiDB)
    fail("this dialect has no WITH RECURSIVE support in the local grammar",
         DiagnosticCode::UnsupportedSyntax);
  do {
    CommonTableExpression cte;
    cte.range.begin = current().range.begin;
    cte.name = namePart();
    if (eat("(")) {
      do {
        cte.columns.push_back(namePart());
      } while (eat(","));
      expect(")");
    }
    expect("AS");
    if (context_.dialect == Dialect::PostgreSQL || context_.dialect == Dialect::SQLite) {
      if (eat("MATERIALIZED")) cte.materialization = CteMaterialization::Materialized;
      else if (eat("NOT")) {
        expect("MATERIALIZED");
        cte.materialization = CteMaterialization::NotMaterialized;
      }
    }
    expect("(");
    cte.query = nestedCteBody();
    expect(")");
    postgresCteTraversal(cte);
    cte.range.end = previous().range.end;
    if (nameCompletionProbe_ && cte.range.end <= nameCompletionProbe_->offset)
      completionCtes_.push_back(canonicalIdentifier(context_.dialect,
          context_.ast.identifier(cte.name.identifier), cte.name.quoted));
    result.push_back(std::move(cte));
  } while (eat(","));
  return result;
}
Statement Parser::dialectExplain() {
  fail("EXPLAIN is unavailable in this dialect", DiagnosticCode::UnsupportedSyntax);
}
Statement Parser::statement(bool nested) {
  const auto begin = current().range.begin;
  bool recursive = false;
  CompletionCteScope completionCtes(completionCtes_);
  auto ctes = withClause(recursive);
  Statement s;
  if (queryAhead()) {
    if (!ctes.empty() && context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None) {
      s = select(nested, false, false, false, completionCtes.size,
                 SelectWith{begin, std::exchange(recursive, false), std::exchange(ctes, {})});
    } else {
      s = select(nested);
    }
  } else {
    if (!ctes.empty() && !dmlGrammar().leadingWith) {
      if (context_.dialect == Dialect::H2)
        fail("H2 accepts WITH before a query, including a source query after the write target");
      fail("this dialect does not accept a leading WITH on DML",
           DiagnosticCode::UnsupportedSyntax);
    }
    if (auto native = dialectStatement()) {
      if (!ctes.empty() || nested) fail("this dialect command requires a standalone statement");
      s = std::move(*native);
    } else if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
        (at("CREATE") || at("ALTER") || at("DROP")) && at("EXTENSION", 1)) {
      if (!ctes.empty() || nested) fail("PostgreSQL extension changes require a standalone statement");
      s = postgresExtensionStatement();
    } else if (sessionStatementAhead()) {
      if (!ctes.empty() || nested) fail("session settings require a standalone statement");
      s = sessionStatement();
    } else if (privilegeStatementAhead()) {
      if (!ctes.empty() || nested) fail("privilege changes require a standalone statement");
      s = privilegeStatement();
    } else if (mySqlReplicationAhead()) {
      if (!ctes.empty() || nested) fail("MySQL replication controls require a standalone statement");
      s = mySqlReplicationStatement();
    } else if (transactionAhead()) {
      if (!ctes.empty()) fail("WITH cannot precede a transaction statement");
      s = transactionStatement();
    } else if (at("DO") &&
               hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::MySqlDo)) {
      if (!ctes.empty() || nested) fail("DO requires a standalone statement");
      expect("DO");
      s.kind = StatementKind::MySqlDo;
      if (context_.dialect == Dialect::MySQL) {
        // MySQL's DO uses the select item list, including aliases.
        projections(s.projections, true);
      } else {
        do {
          const auto value = expression();
          requireScalar(value);
          s.projections.push_back({value, {}});
        } while (eat(","));
      }
      if (!at(";") && current().kind != TokenKind::End)
        fail("DO accepts an expression list without query clauses");
    } else if (dmlGrammar().mysql && (at("PREPARE") || at("EXECUTE") || at("DEALLOCATE") ||
                                     (at("DROP") && at("PREPARE", 1)))) {
      if (!ctes.empty()) fail("WITH cannot precede a prepared statement control");
      s = preparedStatement();
    } else if (dialectPreparedAhead()) {
      if (!ctes.empty()) fail("WITH cannot precede a prepared statement control");
      s = dialectPrepared();
    } else if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
               (at("PREPARE") || at("EXECUTE") || at("DEALLOCATE"))) {
      if (!ctes.empty()) fail("WITH cannot precede a prepared statement control");
      s = postgresPrepared();
    } else if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
               (at("DECLARE") || at("FETCH") || at("MOVE") || at("CLOSE"))) {
      if (!ctes.empty()) fail("WITH cannot precede cursor control");
      s = postgresCursor();
    } else if (sqlServerTableDeclarationAhead()) {
      if (!ctes.empty()) fail("WITH cannot precede a table variable declaration");
      s = sqlServerTableDeclaration();
    } else if (sqlServerCursorAhead()) {
      if (!ctes.empty()) fail("WITH cannot precede a cursor statement");
      s = sqlServerCursor();
    } else if (sqlServerScalarStatementAhead()) {
      if (!ctes.empty() || nested) fail("local scalar variables require a standalone SQL Server statement");
      s = sqlServerScalarStatement();
    } else if (postgresEventTriggerAhead()) {
      if (!ctes.empty() || nested) fail("PostgreSQL event trigger commands require a standalone statement");
      s = postgresEventTriggerStatement();
    } else if (postgresForeignDataAhead()) {
      if (!ctes.empty() || nested) fail("PostgreSQL foreign-data commands require a standalone statement");
      s = postgresForeignDataStatement();
    } else if (postgresRoleAhead()) {
      if (!ctes.empty() || nested) fail("PostgreSQL role changes require a standalone statement");
      s = postgresRoleStatement();
    } else if (oracleSynonymAhead()) {
      if (!ctes.empty() || nested) fail("Oracle synonym changes require a standalone statement");
      s = oracleSynonymStatement();
    } else if (oracleDatabaseLinkAhead()) {
      if (!ctes.empty() || nested) fail("Oracle database links require a standalone statement");
      s = oracleDatabaseLinkStatement();
    } else if (oracleStorageAhead()) {
      if (!ctes.empty() || nested) fail("Oracle storage changes require a standalone statement");
      s = oracleStorageStatement();
    } else if (mySqlAccountAhead()) {
      if (!ctes.empty() || nested) fail("MySQL account changes require a standalone statement");
      s = mySqlAccountStatement();
    } else if (context_.dialect == Dialect::SQLServer && at("UPDATE") && at("STATISTICS", 1)) {
      if (!ctes.empty()) fail("WITH cannot precede UPDATE STATISTICS");
      s = sqlServerUpdateStatistics();
    } else if (context_.dialect == Dialect::SQLServer && at("STATISTICS", 1) &&
               (at("CREATE") || at("DROP"))) {
      if (!ctes.empty()) fail("WITH cannot precede statistics DDL");
      s = at("CREATE") ? sqlServerCreateStatistics() : sqlServerDropStatistics();
    } else if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
               (at("CREATE") || at("ALTER") || at("DROP")) && (at("PUBLICATION", 1) || at("SUBSCRIPTION", 1))) {
      if (!ctes.empty() || nested) fail("PostgreSQL replication commands require a standalone statement");
      s = at("PUBLICATION", 1) ? postgresPublicationStatement() : postgresSubscriptionStatement();
    } else if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
               (at("CREATE") || at("ALTER") || at("DROP")) && at("STATISTICS", 1)) {
      if (!ctes.empty()) fail("WITH cannot precede PostgreSQL statistics commands");
      s = postgresStatisticsStatement();
    } else if (context_.dialect == Dialect::MySQL && at("SET") &&
               (at("ROLE", 1) || (at("DEFAULT", 1) && at("ROLE", 2)))) {
      if (!ctes.empty()) fail("WITH cannot precede a role statement");
      s = roleStatement();
    } else if ((context_.dialect == Dialect::MySQL || context_.dialect == Dialect::MariaDB) &&
               (at("SIGNAL") || at("RESIGNAL"))) {
      if (!ctes.empty() || nested) fail("MySQL SIGNAL requires a standalone statement or a stored program");
      s = mysqlSignalStatement();
    } else if (dmlGrammar().mysql && mysqlSetVariablesAhead()) {
      if (!ctes.empty() || nested) fail("MySQL variable assignment requires a standalone statement");
      s = mysqlSetVariables();
    } else if (context_.dialect == Dialect::MySQL && at("LOAD") && at("DATA", 1)) {
      if (!ctes.empty() || nested) fail("LOAD DATA requires a standalone MySQL statement");
      s = mysqlLoadStatement();
    } else if (context_.dialect == Dialect::Oracle && at("ALTER") && at("SESSION", 1)) {
      if (!ctes.empty() || nested) fail("ALTER SESSION is a standalone Oracle statement");
      s = oracleSessionStatement();
    } else if (at("PRAGMA")) {
      if (!ctes.empty()) fail("WITH cannot precede a PRAGMA statement");
      s = pragmaStatement();
    } else if (context_.dialect == Dialect::SQLite && (at("VACUUM") || at("ANALYZE") || at("REINDEX"))) {
      if (!ctes.empty()) fail("WITH cannot precede a SQLite maintenance statement");
      s = sqliteMaintenanceStatement();
    } else if (at("REFRESH") &&
               ((context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension)) ||
                hasFeatureGrammar(context_.model.sourceProfile(), SqlFeature::TrinoMaterializedViews))) {
      if (!ctes.empty() || nested) fail("REFRESH MATERIALIZED VIEW requires a standalone statement");
      s = refreshMaterializedView();
    } else if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
               (at("REPACK") || at("REINDEX") || at("WAIT"))) {
      if (!ctes.empty() || nested) fail("PostgreSQL maintenance commands require a standalone statement");
      s = postgresMaintenanceStatement();
    } else if (at("VACUUM")) {
      if (!ctes.empty()) fail("WITH cannot precede a VACUUM statement");
      s = vacuumStatement();
    } else if ((at("LOCK") || at("UNLOCK")) && !at("INSTANCE", 1) &&
               (context_.dialect == Dialect::MySQL || context_.dialect == Dialect::MariaDB) &&
               context_.options.extension == SqlExtension::None) {
      if (!ctes.empty()) fail("WITH cannot precede a session table lock statement");
      s = mysqlSessionLocks();
    } else if (at("HANDLER") && (context_.dialect == Dialect::MySQL || context_.dialect == Dialect::MariaDB) &&
               context_.options.extension == SqlExtension::None) {
      if (!ctes.empty() || nested) fail("HANDLER is a standalone session command");
      s = mysqlHandler();
    } else if (at("LOCK") && (context_.dialect == Dialect::Oracle || context_.dialect == Dialect::Db2 ||
                            (context_.dialect == Dialect::PostgreSQL &&
                             usesCoreSqlGrammar(context_.options.extension)))) {
      if (!ctes.empty()) fail("WITH cannot precede a table lock statement");
      s = tableLockStatement();
    } else if (at("COPY")) {
      if (!ctes.empty()) fail("WITH cannot precede a COPY statement");
      s = copyStatement();
    } else if (dialectExplainAhead()) {
      if (!ctes.empty() || nested) fail("EXPLAIN requires a standalone statement");
      s = dialectExplain();
    } else if (context_.dialect == Dialect::H2 && at("EXPLAIN")) {
      if (!ctes.empty() || nested) fail("EXPLAIN is a standalone H2 statement");
      s = h2Explain();
    } else if (context_.dialect == Dialect::PostgreSQL && at("EXPLAIN") &&
               usesCoreSqlGrammar(context_.options.extension)) {
      if (!ctes.empty()) fail("WITH cannot precede EXPLAIN");
      s = postgresExplain();
    } else if (mysqlExplainAhead()) {
      if (!ctes.empty() || nested) fail("EXPLAIN is a standalone MySQL statement");
      s = mysqlExplain();
    } else if (tiDbExplainAhead()) {
      if (!ctes.empty() || nested) fail("EXPLAIN is a standalone TiDB statement");
      s = tiDbExplain();
    } else if (context_.dialect == Dialect::TiDB && at("RECOMMEND")) {
      if (!ctes.empty() || nested) fail("RECOMMEND INDEX is a standalone TiDB statement");
      s = tiDbIndexAdvisor();
    } else if (context_.dialect == Dialect::TiDB && (at("RECOVER") || at("FLASHBACK"))) {
      if (!ctes.empty() || nested) fail("TiDB recovery is a standalone statement");
      s = tiDbRecovery();
    } else if (at("SHOW") || at("DESCRIBE") || at("DESC") ||
               (dmlGrammar().mysql && at("EXPLAIN")) ||
               (context_.dialect == Dialect::TiDB && at("ADMIN"))) {
      if (!ctes.empty()) fail("WITH cannot precede an inspection statement");
      s = inspectionStatement();
    } else if (context_.dialect == Dialect::SQLServer && (at("EXEC") || at("EXECUTE"))) {
      if (!ctes.empty()) fail("WITH cannot precede an EXECUTE statement");
      s = sqlServerExecuteStatement();
    } else if (context_.dialect == Dialect::H2 && at("CALL") &&
               at("(", 2) && (at("TABLE", 1) || at("TABLE_DISTINCT", 1))) {
      s = h2CallTable();
    } else if (callAhead()) {
      if (context_.dialect == Dialect::Firebird && !ctes.empty())
        fail("Firebird EXECUTE PROCEDURE is a standalone statement");
      s = callStatement();
    } else if (at("MERGE")) {
      if (context_.dialect == Dialect::Derby && !ctes.empty())
        fail("Derby MERGE does not accept a leading WITH clause");
      s = context_.dialect == Dialect::H2 && !h2MergeUsingAhead() ? h2MergeInto() : merge();
    } else if (at("INSERT"))
      s = insert();
    else if (nativeUpsertMode())
      s = insert(InsertVerb::NativeUpsert);
    else if (at("UPSERT")) {
      if (!dmlGrammar().cockroachUpsert)
        fail("UPSERT is unavailable in this dialect profile", DiagnosticCode::UnsupportedSyntax);
      s = insert(InsertVerb::CockroachUpsert);
    } else if ((dmlGrammar().mysql || context_.dialect == Dialect::SQLite) && at("REPLACE"))
      s = insert(InsertVerb::Replace);
    else if (at("UPDATE"))
      s = update();
    else if (at("DELETE"))
      s = deleteStatement();
    else if (context_.dialect == Dialect::PostgreSQL &&
             usesCoreSqlGrammar(context_.options.extension) && at("POLICY", 1) &&
             (at("CREATE") || at("ALTER") || at("DROP"))) {
      if (!ctes.empty()) fail("WITH cannot precede a row policy statement");
      s = rowPolicyStatement();
    } else if (at("CREATE") || at("ALTER") || at("DROP") || at("TRUNCATE") ||
             at("RENAME") || at("COMMENT")) {
      if (!ctes.empty())
        fail("WITH is not accepted before this DDL statement");
      s = ddl();
    } else {
      // Recognized statement families outside this frontend stay informational
      // in the editor. An arbitrary word/typo is a syntax error, not a promise
      // of a future grammar extension.
      static const std::unordered_set<std::string> otherStatements = {
          "SHOW",     "DESCRIBE",  "DESC",       "EXPLAIN",  "USE",
          "SET",      "CALL",      "BEGIN",      "START",    "COMMIT",
          "ROLLBACK", "SAVEPOINT", "RELEASE",    "END",      "ABORT",
          "DO",       "MERGE",     "GRANT",      "REVOKE",   "ANALYZE",
          "VACUUM",   "REINDEX",   "CLUSTER",    "COPY",     "IMPORT",
          "EXPORT",   "LOAD",      "UNLOAD",     "LOCK",     "UNLOCK",
          "AUDIT",    "NOAUDIT",   "FLASHBACK",  "PURGE",    "PREPARE",
          "EXECUTE",  "EXEC",      "DEALLOCATE", "DISCARD",  "LISTEN",
          "NOTIFY",   "UNLISTEN",  "DECLARE",    "FETCH",    "CLOSE",
          "MOVE",     "OPEN",      "RESET",      "REASSIGN", "REFRESH",
          "REPAIR",   "OPTIMIZE",  "CHECK",      "CHECKSUM", "FLUSH",
          "KILL",     "INSTALL",   "UNINSTALL",  "BACKUP",   "RESTORE",
          "DBCC",     "PRINT",     "RAISERROR",  "THROW",    "WAITFOR",
          "DENY",     "ENABLE",    "DISABLE",    "SHUTDOWN", "HELP",
          "HANDLER",  "DELIMITER", "SIGNAL",     "RESIGNAL", "GET",
          "IF",       "WHILE",     "LOOP",       "REPEAT",   "RETURN",
          "VALUES",   "TABLE",     "CHECKPOINT", "SECURITY", "BULK",
          "REPLACE",  "GO"};
      if (current().kind == TokenKind::Word &&
          otherStatements.count(asciiUpper(current().value)))
        fail("statement family is not supported by the local parser: " +
                 current().value,
             DiagnosticCode::UnsupportedSyntax);
      fail("unrecognized SQL statement start: " + current().value);
    }
  }
  if (!ctes.empty() && s.vitessSequence)
    fail("Vitess SELECT NEXT cannot follow WITH");
  if (!ctes.empty() && s.kind == StatementKind::Insert && dmlGrammar().mysql)
    fail("MySQL INSERT places WITH before its source SELECT",
         DiagnosticCode::UnsupportedSyntax);
  if (!ctes.empty() && dmlGrammar().openGaussDuplicateKey &&
      std::any_of(s.conflicts.begin(), s.conflicts.end(),
                  [](const auto &arm) { return isDuplicateKeyAction(arm.action); })) {
    context_.report(DiagnosticCode::InvalidQueryShape, s.conflicts.front().origin,
                    "openGauss ON DUPLICATE KEY UPDATE cannot be combined with WITH");
    throw ParseFailure{};
  }
  if (s.kind == StatementKind::Insert || s.kind == StatementKind::Update ||
      s.kind == StatementKind::Delete)
    writeStatementTail(s);
  if (recursive && s.kind == StatementKind::Merge && context_.dialect == Dialect::PostgreSQL)
    fail("PostgreSQL MERGE does not allow WITH RECURSIVE", DiagnosticCode::InvalidQueryShape);
  if (!ctes.empty()) {
    if (!s.ctes.empty())
      fail("nested WITH scopes require a separate wrapper",
           DiagnosticCode::UnsupportedSyntax);
    s.ctes = std::move(ctes);
    s.recursiveWith = recursive;
  }
  s.range = {begin, previous().range.end};
  validateDialectStatement(s);
  endStatement(nested);
  finishDialectStatement(s);
  return s;
}
Statement Parser::dialectPrepared() {
  fail("prepared statement control is unavailable in this dialect", DiagnosticCode::UnsupportedSyntax);
}
Statement Parser::sessionStatement() {
  fail("this dialect does not support the requested session setting", DiagnosticCode::UnsupportedSyntax);
}
RoleAccount Parser::mySqlRoleAccount(bool allowCurrentUser) {
  RoleAccount account;
  account.range.begin = current().range.begin;
  const auto part = [&] {
    if (at("CURRENT_USER") || (!nameToken() && current().kind != TokenKind::String))
      fail("expected a MySQL account name or a quoted account part");
    auto token = take();
    if (token.kind != TokenKind::String) context_.identifierRanges.push_back(token.range);
    return token.value;
  };
  if (allowCurrentUser && eat("CURRENT_USER")) {
    account.currentUser = true;
    if (eat("(")) expect(")");
  } else {
    account.name = part();
    if (eat("@")) account.host = part();
  }
  account.range.end = previous().range.end;
  return account;
}
Statement Parser::roleStatement() {
  Statement result;
  result.kind = StatementKind::Role;
  auto &command = result.role.emplace();
  expect("SET");
  const bool accountDefault = eat("DEFAULT");
  if (accountDefault) command.scope = RoleScope::AccountDefault;
  expect("ROLE");
  const auto accounts = [&](std::vector<RoleAccount> &list) {
    do list.push_back(mySqlRoleAccount()); while (eat(","));
  };
  if (!accountDefault && eat("DEFAULT")) {
    command.mode = RoleMode::Default;
  } else if (eat("NONE")) {
    command.mode = RoleMode::None;
  } else if (eat("ALL")) {
    command.mode = RoleMode::All;
    if (!accountDefault && eat("EXCEPT")) {
      command.mode = RoleMode::AllExcept;
      accounts(command.roles);
    }
  } else {
    accounts(command.roles);
  }
  if (accountDefault) {
    expect("TO");
    accounts(command.recipients);
  }
  return result;
}
Statement Parser::callStatement() {
  if (context_.dialect == Dialect::TiDB)
    fail("TiDB does not support stored procedure CALL", DiagnosticCode::UnsupportedSyntax);
  if (context_.dialect == Dialect::SQLite ||
      context_.dialect == Dialect::SQLServer)
    fail("CALL is not available in this dialect baseline",
         DiagnosticCode::UnsupportedSyntax);
  Statement s;
  s.kind = StatementKind::Call;
  expect("CALL");
  s.routine = referencedName(NameCompletionKind::Procedure);
  expect("(");
  if (!eat(")")) {
    std::unordered_set<std::string> namedArguments;
    do {
      s.arguments.push_back(callArgument(s.routine, s.arguments.size(), namedArguments, true));
    } while (eat(","));
    expect(")");
  }
  return s;
}
QueryId Parser::storeQuery(Statement s) {
  if (syntaxNodes_ + context_.ast.size() + context_.ast.queryCount() >=
          context_.options.limits.nodes ||
      context_.ast.queryCount() >= context_.options.limits.queries)
    fail("AST query limit exceeded", DiagnosticCode::ResourceLimit);
  return context_.ast.addQuery(std::move(s));
}
void Parser::projections(std::vector<Projection> &out, bool selectList) {
  const bool oracleReturning = !selectList && context_.dialect == Dialect::Oracle &&
      context_.options.extension == SqlExtension::None;
  do {
    const auto projectionBegin = current().range.begin;
    std::optional<NamePart> assignedAlias;
    auto scalarAssignment = selectList && sqlServerLocalVariableAhead() && sqlServerScalarOperatorAhead(1)
        ? sqlServerScalarAssignment() : nullptr;
    if (!scalarAssignment && selectList && context_.dialect==Dialect::SQLServer && at("=",1)) {
      if (current().kind==TokenKind::String) {
        const auto token=take();
        if (token.value.empty()) fail("empty projection aliases cannot be represented by this output model",DiagnosticCode::UnsupportedSyntax);
        assignedAlias=NamePart{context_.ast.intern(token.value),true,token.range};
      } else if (nameToken()) assignedAlias=namePart();
      if (assignedAlias) {
        if (context_.ast.identifier(assignedAlias->identifier).empty())
          fail("empty projection aliases cannot be represented by this output model",DiagnosticCode::UnsupportedSyntax);
        expect("=");
      }
    }
    ExprId e;
    {
      struct RestoreDepth {
        std::size_t &target;
        std::size_t saved;
        ~RestoreDepth() {target=saved;}
      } restore{projectionExpressionDepth_,projectionExpressionDepth_};
      projectionExpressionDepth_=depth_+1;
      e = expression();
    }
    if (assignedAlias && (at("AS") || nameToken() || current().kind==TokenKind::String))
      fail("a T-SQL projection cannot declare both assignment and trailing aliases");
    Projection projection;
    projection.expression = e;
    if (scalarAssignment) requireScalar(e);
    projection.sqlServerAssignment = std::move(scalarAssignment);
    if (selectList && customWildcardProjection(projection, projectionBegin)) {
      out.push_back(std::move(projection));
      continue;
    }
    const auto extension = context_.options.extension;
    const bool star = context_.ast.expression(e).kind == ExprKind::Star;
    const bool starRocks = extension == SqlExtension::StarRocks;
    const bool doris = isDorisGrammar(extension);
    const bool duckDb = extension == SqlExtension::DuckDb;
    if (selectList && star && duckDb) duckDbWildcardModifiers(projection);
    while (selectList && star && !duckDb) {
      const bool exclude = starRocks && at("EXCLUDE");
      const bool except = (extension == SqlExtension::ClickHouse || starRocks || doris) && at("EXCEPT") &&
          !at("ALL", 1) && !at("DISTINCT", 1) && !queryAhead(1);
      if (exclude || except) {
        if (projection.exclusionKeyword.end) fail("wildcard exclusion may appear only once");
        projection.exclusionKeyword = take().range;
        const bool list = at("(") || starRocks || doris;
        if (list) expect("(");
        do {
          syntaxNode();
          auto column = doris ? qualifiedName() : QualifiedName{namePart()};
          if (at("."))
            fail("qualified wildcard exclusions are not yet supported", DiagnosticCode::UnsupportedSyntax);
          projection.excludedColumns.push_back(std::move(column));
        } while (list && eat(","));
        if (list) expect(")");
      } else if (doris && at("REPLACE")) {
        if (projection.replacementKeyword.end) fail("wildcard REPLACE may appear only once");
        projection.replacementKeyword = take().range;
        expect("(");
        do {
          syntaxNode();
          const auto value = expression();
          requireScalar(value);
          const auto target = alias(false);
          if (!target) fail("a wildcard replacement expression requires its target column alias");
          projection.replacements.push_back({value, *target, target->range});
        } while (eat(","));
        expect(")");
      } else {
        break;
      }
      if (!doris) break;
    }
    if (duckDb && at("AS") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String) {
      take();
      const auto literal = take();
      projection.alias = NamePart{context_.ast.intern(literal.value), true, literal.range};
    } else {
      if (selectList && context_.names.oracleBulkSelect && completionNameAhead() &&
          current().range.begin == nameCompletionProbe_->offset && context_.ast.expression(e).range.end < current().range.begin)
        nameCompletionProbe_->expressionKeywords.emplace_back("BULK COLLECT INTO");
      if (!oracleReturning && !oracleBulkSelectAhead())
        projection.alias = assignedAlias ? assignedAlias : alias(false);
    }
    if (projection.alias && star) fail("wildcard cannot have an alias");
    if (projection.sqlServerAssignment && (projection.alias || star))
      fail("a SQL Server SELECT assignment requires a scalar value without a projection alias");
    if (!out.empty() && bool(projection.sqlServerAssignment) != bool(out.front().sqlServerAssignment))
      fail("SQL Server SELECT variable assignments cannot be combined with a result projection");
    out.push_back(std::move(projection));
  } while (eat(","));
}
bool Parser::oracleBulkSelectAhead() const {
  return context_.dialect == Dialect::Oracle && context_.options.extension == SqlExtension::None &&
      context_.names.oracleBulkSelect && at("BULK") &&
      (at("COLLECT", 1) ||
       (nameCompletionProbe_ && tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1)).range.begin ==
                                    nameCompletionProbe_->offset));
}
void Parser::oracleOutputTargets(std::vector<ExprId> &targets, bool collect) {
  if (collect) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"COLLECT INTO"};
    expect("COLLECT");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"INTO"};
  }
  expect("INTO");
  do {
    if (targets.size() >= context_.options.limits.columnsPerQuery)
      fail("PL/SQL output target count exceeds the column limit", DiagnosticCode::ResourceLimit);
    if (completionNameAhead()) nameCompletionProbe_->oracleOutputDestination = collect;
    targets.push_back(expression());
  } while (eat(","));
}
ExprId Parser::assignmentValue() {
  if (at("DEFAULT") && !at("(", 1)) {
    if (!dmlGrammar().defaultExpression)
      fail("DEFAULT expressions are not available in this dialect",
           DiagnosticCode::UnsupportedSyntax);
    take();
    return node({ExprKind::Default, previous().range, "", {}, {}});
  }
  auto value = expression();
  requireScalar(value);
  return value;
}
void Parser::assignments(std::vector<Assignment> &out, bool qualified, const TableSource *target,
                         bool allowSqlServerCapture) {
  do {
    Assignment assignment;
    if (sqlServerLocalVariableAhead()) {
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
        nameCompletionProbe_->sqlServerWriteVariable = true;
      const auto output = sqlServerScalarAssignment();
      assignment.sqlServerVariable = node({ExprKind::Parameter, output->variable.origin, output->variable.name, {}, {}});
      assignment.sqlServerOperation = output->operation;
      auto offset = std::size_t{1};
      while (at(".", offset) && offset < 7) offset += 2;
      const bool capture = nameToken() && sqlServerScalarOperatorAhead(offset).has_value();
      if (!capture) {
        assignment.value = expression();
        requireScalar(assignment.value);
        out.push_back(std::move(assignment));
        continue;
      }
      if (!allowSqlServerCapture || output->operation != SqlServerScalarOperator::Assign)
        fail("assigning a column value to a variable requires UPDATE SET @variable = column operator expression");
    }
    if (sqlServerXmlModifyAhead()) {
      if (assignment.sqlServerVariable)
        fail("XML modify cannot be combined with SQL Server variable assignment");
      if (target) noteTableColumn(*target);
      const auto column = namePart();
      assignment.targets.push_back(node({ExprKind::Name, column.range, {}, {column}, {}}));
      assignment.sqlServerOperation = SqlServerScalarOperator::XmlModify;
      assignment.value = sqlServerXmlModifyArgument(column.range);
      out.push_back(std::move(assignment));
      continue;
    }
    const bool tuple = eat("(");
    do {
      const auto begin = current().range.begin;
      if (target && !target->oracleDatabaseLink) noteTableColumn(*target);
      auto name = qualifiedName();
      if (!qualified && name.size() != 1)
        fail("assignment target must be an unqualified column");
      const auto base=node({ExprKind::Name,{begin,previous().range.end},{},std::move(name),{}});
      auto target=base;
      if (context_.dialect==Dialect::PostgreSQL && at("[")) {
        target=postfix(target);
        const auto &subscript=context_.ast.expression(target);
        if (subscript.kind!=ExprKind::Subscript || subscript.operands.front()!=base)
          fail("assignment target cannot contain a type cast");
      }
      assignment.targets.push_back(target);
    } while (tuple && eat(","));
    if (tuple)
      expect(")");
    const auto operation = context_.dialect == Dialect::SQLServer ? sqlServerScalarOperatorAhead(0) : std::nullopt;
    if (operation) {
      assignment.sqlServerOperation = *operation;
      take();
      if (*operation != SqlServerScalarOperator::Assign && at("DEFAULT"))
        fail("DEFAULT is unavailable for a compound SQL Server assignment");
    } else {
      expect("=");
    }
    if (tuple && at("(") && !at("SELECT", 1) && !at("WITH", 1)) {
      const auto begin = take().range.begin;
      std::vector<ExprId> values;
      do {
        values.push_back(assignmentValue());
      } while (eat(","));
      expect(")");
      if (values.size() != assignment.targets.size())
        fail("row assignment column/value counts differ");
      assignment.value = node({ExprKind::Row,
                               {begin, previous().range.end},
                               "",
                               {},
                               std::move(values)});
    } else
      assignment.value = assignmentValue();
    if (tuple &&
        context_.ast.expression(assignment.value).kind != ExprKind::Row &&
        context_.ast.expression(assignment.value).kind != ExprKind::Subquery)
      fail("row assignment requires a row or SELECT subquery");
    if (tuple && (dmlGrammar().mysql || dmlGrammar().output))
      fail("row assignment is not supported by this dialect",
           DiagnosticCode::UnsupportedSyntax);
    out.push_back(std::move(assignment));
  } while (eat(","));
}
void Parser::dmlTop(Statement &s) {
  if (!dmlGrammar().output || !at("TOP"))
    return;
  expect("TOP");
  expect("(");
  s.limit.count = limitValue();
  expect(")");
  s.limit.syntax = LimitSyntax::Top;
}
void Parser::returning(Statement &s) {
  const auto g = dmlGrammar();
  const bool mariaDb = context_.dialect == Dialect::MariaDB;
  const bool multiTable = (s.kind == StatementKind::Update && s.tables.size() > 1) ||
                          (s.kind == StatementKind::Delete && !s.deleteTargets.empty());
  const bool modernWrite = (s.kind != StatementKind::Update || context_.options.mariaDbAtLeast(13)) &&
                           (s.kind != StatementKind::Insert || context_.options.mariaDbAtLeast(10, 5));
  if (mariaDb && !multiTable && modernWrite && nameCompletionProbe_) {
    const auto offset = nameCompletionProbe_->offset;
    bool atContinuation = current().range.begin == offset;
    // A bare word after the target (or INSERT's source query) can parse as a
    // table/projection alias. Offer the clause while typing that partial word.
    if (!atContinuation && cursor_ >= 2 && previous().range.begin == offset &&
        asciiUpper(tokens_[cursor_ - 2].value) != "AS") {
      const auto aliasAtCursor = [offset](const std::optional<NamePart> &alias) {
        return alias && alias->range.begin == offset;
      };
      if (s.kind == StatementKind::Delete && s.target)
        atContinuation = aliasAtCursor(s.target->alias);
      if (s.insertSource == InsertSource::Query) {
        const auto &query = context_.ast.query(s.source);
        atContinuation = (!query.tables.empty() && !query.tables.back().query &&
                          aliasAtCursor(query.tables.back().alias)) ||
                         (!query.projections.empty() && aliasAtCursor(query.projections.back().alias));
      }
    }
    if (atContinuation) nameCompletionProbe_->keywords.emplace_back("RETURNING");
  }
  const bool nativeOracle = context_.dialect == Dialect::Oracle && context_.options.extension == SqlExtension::None;
  if (eat(g.output ? "OUTPUT" : "RETURNING") || (nativeOracle && eat("RETURN"))) {
    if (g.returningNothing && at("NOTHING")) {
      s.cockroachReturningNothing = SourceRange{previous().range.begin, take().range.end};
      return;
    }
    struct RestoreOutputScope {
      bool &merge;
      bool oldMerge;
      bool &postgres;
      bool oldPostgres;
      bool &oracle;
      bool oldOracle;
      ~RestoreOutputScope() { merge=oldMerge; postgres=oldPostgres; oracle=oldOracle; }
    } restore{mergeOutput_,mergeOutput_,postgresReturning_,postgresReturning_,oracleReturning_,oracleReturning_};
    postgresReturning_ = context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension);
    mergeOutput_=(g.output || (postgresReturning_ && context_.options.postgresAtLeast(17))) && s.kind==StatementKind::Merge;
    const auto start=previous().range.begin;
    if (!g.output && !g.returning)
      fail("RETURNING is not available in this dialect",
           DiagnosticCode::UnsupportedSyntax);
    if (mariaDb) {
      const auto returningOrigin = previous().range;
      const auto versionError = [&](const char *message) {
        context_.report(DiagnosticCode::UnsupportedVersion, returningOrigin, message);
        throw ParseFailure{};
      };
      if (s.kind == StatementKind::Update && !context_.options.mariaDbAtLeast(13))
        versionError("UPDATE RETURNING requires MariaDB 13.0 or later");
      if (s.kind == StatementKind::Insert && !context_.options.mariaDbAtLeast(10, 5))
        versionError("INSERT or REPLACE RETURNING requires MariaDB 10.5 or later");
      if (multiTable) {
        context_.report(DiagnosticCode::ExpectedToken, returningOrigin,
                        "MariaDB RETURNING is available only for single-table UPDATE or DELETE");
        throw ParseFailure{};
      }
    }
    if (postgresReturning_ && !context_.options.postgresAtLeast(18) && at("WITH"))
      fail("RETURNING WITH requires PostgreSQL 18 or later", DiagnosticCode::UnsupportedVersion);
    if (postgresReturning_) {
      auto &output = s.postgresReturning.emplace();
      output.origin.begin = start;
      if (eat("WITH")) {
        expect("(");
        do {
          syntaxNode();
          const auto aliasStart = current().range.begin;
          const bool old = eat("OLD");
          if (!old) expect("NEW");
          expect("AS");
          auto alias = namePart();
          output.aliases.push_back({old ? DmlRowVersion::Old : DmlRowVersion::New,
                                    alias, {aliasStart, alias.range.end}});
        } while (eat(","));
        expect(")");
      }
    }
    oracleReturning_ = nativeOracle;
    projections(s.returning);
    oracleReturning_ = restore.oldOracle;
    if (mariaDb && at("INTO")) fail("MariaDB RETURNING does not accept INTO");
    if (s.postgresReturning) s.postgresReturning->origin.end = previous().range.end;
    if (context_.dialect == Dialect::Firebird && (s.kind == StatementKind::Update || s.firebirdUpsert))
      s.firebirdReturning = SourceRange{start, previous().range.end};
    if (g.output && eat("INTO")) {
      auto &sink=s.outputInto.emplace();
      sink.origin.begin=start;
      sink.projections.swap(s.returning);
      sink.tableOrigin.begin=current().range.begin;
      if (sqlServerLocalVariableAhead()) {
        if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset) {
          nameCompletionProbe_->sqlServerTableVariable = true;
          nameCompletionProbe_->kind = NameCompletionKind::Relation;
        }
        sink.tableVariable = take().value;
      } else {
        sink.table=referencedName(NameCompletionKind::Relation);
        if (sink.table.size()>3)
          fail("OUTPUT INTO requires a local table");
      }
      sink.tableOrigin.end=previous().range.end;
      if (at("(")) {
        columnList(sink.columns);
        if (nameCompletionProbe_ &&
            std::any_of(sink.columns.begin(), sink.columns.end(), [&](const auto &column) {
              return column.range.begin == nameCompletionProbe_->offset;
            })) {
          auto &site = *nameCompletionProbe_;
          site.sqlServerOutputIntoColumn = true;
          site.sqlServerOutputIntoLocal = !sink.tableVariable.empty();
          if (site.sqlServerOutputIntoLocal) site.columnTable = {sink.tableVariable};
          else for (const auto &part : sink.table)
            site.columnTable.push_back(canonicalIdentifier(context_.dialect,
                context_.ast.identifier(part.identifier), part.quoted));
        }
      }
      sink.origin.end=previous().range.end;
      if (eat("OUTPUT")) projections(s.returning);
    }
    if (g.returningInto) {
      const bool plSql = nativeOracle && context_.names.oraclePlSql;
      if (plSql && completionNameAhead())
        nameCompletionProbe_->keywords = {"INTO", "BULK COLLECT INTO"};
      s.oracleBulkReturning = plSql && eat("BULK");
      if (plSql) {
        oracleOutputTargets(s.returningInto, s.oracleBulkReturning);
      } else {
        expect("INTO");
        do {
          if (s.returningInto.size() >= context_.options.limits.columnsPerQuery)
            fail("RETURNING INTO target count exceeds the column limit", DiagnosticCode::ResourceLimit);
          if (current().kind != TokenKind::Parameter) fail("RETURNING INTO requires bind variables");
          s.returningInto.push_back(primary());
        } while (eat(","));
        if (s.returningInto.size() != s.returning.size())
          fail("RETURNING/INTO counts differ");
      }
    }
  }
}
OrderItem Parser::orderItem() {
  OrderItem order;
  order.expression = expression();
  requireScalar(order.expression);
  const bool clickHouse = context_.options.extension == SqlExtension::ClickHouse;
  order.descending = eat("DESC") || (clickHouse && eat("DESCENDING"));
  if (!order.descending) order.explicitAscending = eat("ASC") || (clickHouse && eat("ASCENDING"));
  if (eat("NULLS")) {
    if (!nullOrdering() && !clickHouse)
      fail("NULLS FIRST/LAST is not available in this frontend", DiagnosticCode::UnsupportedSyntax);
    if (eat("FIRST")) order.nulls = "FIRST";
    else {
      expect("LAST");
      order.nulls = "LAST";
    }
  }
  return order;
}
void Parser::orderBy(Statement &s) {
  if (eat("ORDER")) {
    const auto begin = previous().range.begin;
    const bool edb = context_.options.extension == SqlExtension::EdbAdvancedServer;
    const bool siblings = (context_.dialect == Dialect::Oracle || edb) && eat("SIBLINGS");
    if (edb && s.hierarchy && s.hierarchy->orderSiblingsRange.end)
      fail("EDB hierarchy has already specified ORDER SIBLINGS BY");
    const bool clickHouse = context_.options.extension == SqlExtension::ClickHouse && s.kind == StatementKind::Select;
    expect("BY");
    if (context_.options.extension == SqlExtension::FabricWarehouse && s.kind == StatementKind::Select) {
      if (completionNameAhead()) nameCompletionProbe_->keywords.push_back("ALL");
      if (eat("ALL")) {
        auto &all = s.fabricWarehouseOrderAll.emplace();
        if (eat("ASC")) all.descending = false;
        else if (eat("DESC")) all.descending = true;
        all.origin = {begin, previous().range.end};
        if (at(",")) fail("Fabric Warehouse ORDER BY ALL cannot include explicit sort keys");
        return;
      }
    }
    do {
      auto item = orderItem();
      if (clickHouse) clickHouseOrderFill(item);
      s.orderBy.push_back(std::move(item));
    } while (eat(","));
    if (clickHouse) clickHouseInterpolate(s);
    if (siblings) {
      if (!s.hierarchy) s.hierarchy.emplace();
      s.hierarchy->orderSiblingsRange = {begin, previous().range.end};
    }
  }
}
void Parser::dmlTail(Statement &s, bool allowLimit) {
  if (eat("WHERE")) {
    const auto dialect = context_.dialect;
    const bool positioned = dialect == Dialect::Oracle || dialect == Dialect::SQLServer || dialect == Dialect::Firebird ||
        dialect == Dialect::Derby || (dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension));
    if (positioned && at("CURRENT") && (at("OF", 1) ||
        (nameCompletionProbe_ && tokens_[cursor_ + 1].range.begin == nameCompletionProbe_->offset))) {
      const auto begin = take().range.begin;
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
        nameCompletionProbe_->keywords = {"OF"};
      expect("OF");
      auto &clause = s.currentOf.emplace();
      using Kind = CursorReferenceKind;
      if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset) {
        nameCompletionProbe_->cursorName = true;
        if (dialect == Dialect::SQLServer) nameCompletionProbe_->keywords = {"GLOBAL"};
      }
      if (dialect == Dialect::SQLServer && eat("GLOBAL")) {
        clause.kind = Kind::Global;
        if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset)
          nameCompletionProbe_->cursorName = true;
      }
      clause.nameOrigin = current().range;
      if (dialect == Dialect::SQLServer && current().kind == TokenKind::Parameter &&
          !current().value.empty() && current().value.front() == '@') {
        if (clause.kind == Kind::Global)
          fail("GLOBAL requires a cursor name, not a cursor variable");
        const auto variable = take();
        clause.kind = Kind::Variable;
        clause.name = {context_.ast.intern(variable.value), false, variable.range};
      } else {
        clause.name = namePart();
      }
      clause.origin = {begin, previous().range.end};
      if (at("AND") || at("OR"))
        fail("WHERE CURRENT OF cannot be combined with another predicate");
    } else {
      s.where = expression();
      requireScalar(s.where);
    }
  }
  rowPreferenceClause(s);
  if (dmlGrammar().mysql && allowLimit) {
    orderBy(s);
    if (eat("LIMIT")) {
      s.limit.count = limitValue();
      s.limit.syntax = LimitSyntax::LimitOffset;
    }
  }
  beforeWriteReturning(s);
  if (!dmlGrammar().output)
    returning(s);
}
void Parser::conflict(Statement &s) {
  if (h2MySqlFamilyMode(context_.options.extension)) {
    const auto offer = [&](std::string_view keyword) {
      if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back(keyword);
    };
    offer("ON DUPLICATE KEY UPDATE");
    if (!eat("ON")) return;
    const auto begin = previous().range.begin;
    offer("DUPLICATE KEY UPDATE");
    expect("DUPLICATE");
    offer("KEY UPDATE");
    expect("KEY");
    offer("UPDATE");
    expect("UPDATE");
    auto &arm = s.conflicts.emplace_back();
    arm.action = ConflictClause::Action::DuplicateKey;
    arm.actionRange.begin = previous().range.begin;
    struct RestoreTarget {
      const TableSource *&target;
      const TableSource *previous;
      ~RestoreTarget() { target = previous; }
    } restore{h2DuplicateKeyTarget_, h2DuplicateKeyTarget_};
    h2DuplicateKeyTarget_ = &*s.target;
    do {
      syntaxNode();
      noteTableColumn(*s.target);
      const auto name = qualifiedName();
      if (name.size() > 3) fail("H2 duplicate-key update accepts up to three column name parts");
      Assignment assignment;
      assignment.targets.push_back(node({ExprKind::Name, {name.front().range.begin, name.back().range.end}, {}, name, {}}));
      expect("=");
      assignment.value = assignmentValue();
      arm.assignments.push_back(std::move(assignment));
    } while (eat(","));
    arm.actionRange.end = previous().range.end;
    arm.origin = {begin, arm.actionRange.end};
    return;
  }
  if (context_.options.extension == SqlExtension::H2Postgres) {
    const auto offer = [&](std::string_view keyword) {
      if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back(keyword);
    };
    offer("ON CONFLICT DO NOTHING");
    if (!eat("ON")) return;
    const auto begin = previous().range.begin;
    offer("CONFLICT DO NOTHING");
    expect("CONFLICT");
    offer("DO NOTHING");
    expect("DO");
    offer("NOTHING");
    expect("NOTHING");
    syntaxNode();
    auto &arm = s.conflicts.emplace_back();
    arm.action = ConflictClause::Action::Nothing;
    arm.origin = {begin, previous().range.end};
    return;
  }
  if (!at("ON")) return;
  const bool sqlite = context_.dialect == Dialect::SQLite;
  if (sqlite && s.insertSource == InsertSource::DefaultValues)
    fail("SQLite DEFAULT VALUES cannot have an UPSERT clause");
  if (sqlite && s.source) {
    const auto &source = context_.ast.query(s.source);
    const auto *query = &source;
    while (query->setOperation) query = &context_.ast.query(query->setOperation->right);
    if (query->from && !query->where && query->groupBy.empty() && !query->having &&
        source.orderBy.empty() && query->orderBy.empty() && !source.limit.count &&
        !query->limit.count && query->namedWindows.empty()) {
      const auto &lastRelation = query->relations.at(query->from - 1);
      if (!lastRelation.condition && lastRelation.usingColumns.empty())
        fail("ambiguous SQLite INSERT SELECT before ON CONFLICT; add a WHERE clause to the SELECT");
    }
  }
  const auto grammar = dmlGrammar();
  const bool openGauss = grammar.openGaussDuplicateKey && at("DUPLICATE", 1);
  if (grammar.mysql || openGauss) {
    if (s.conflicts.empty()) s.conflicts.emplace_back();
    auto &arm = s.conflicts.back();
    arm.origin.begin = take().range.begin;
    if (at("CONFLICT"))
      fail("ON CONFLICT / EXCLUDED is PostgreSQL syntax; MySQL requires ON "
           "DUPLICATE KEY UPDATE");
    expect("DUPLICATE");
    expect("KEY");
    expect("UPDATE");
    arm.actionRange.begin = previous().range.begin;
    arm.action = ConflictClause::Action::DuplicateKey;
    if (openGauss && eat("NOTHING")) {
      arm.action = ConflictClause::Action::DuplicateKeyNothing;
    } else {
      OpenGaussConflictScope incoming{*s.target, {}};
      struct RestoreConflictScope {
        OpenGaussConflictScope *&active;
        OpenGaussConflictScope *previous;
        ~RestoreConflictScope() { active = previous; }
      } scope{openGaussConflict_, openGaussConflict_};
      if (openGauss) openGaussConflict_ = &incoming;
      assignments(arm.assignments, true);
      if (openGauss && eat("WHERE")) {
        arm.where = expression();
        requireScalar(arm.where);
      }
      const auto mode = context_.options.openGaussMode;
      if (!incoming.values.empty() && mode && mode != OpenGaussMode::MySql) {
        std::unordered_set<ExprId> assigned;
        for (const auto &assignment : arm.assignments) assigned.insert(assignment.value);
        for (const auto id : incoming.values) {
          checkStop(context_);
          if (assigned.count(id)) continue;
          const auto &value = context_.ast.expression(id);
          context_.report(DiagnosticCode::InvalidQueryShape, value.range,
                          "VALUES(column) must stand alone in this openGauss compatibility mode");
          throw ParseFailure{};
        }
      }
    }
    if (openGauss && at("RETURNING"))
      fail("openGauss ON DUPLICATE KEY UPDATE does not accept RETURNING");
    arm.actionRange.end = arm.origin.end = previous().range.end;
    return;
  }
  if (grammar.openGaussDuplicateKey && at("CONFLICT", 1) && !grammar.conflict)
    fail("ON CONFLICT requires openGauss 7 or later; this release supports ON DUPLICATE KEY UPDATE",
         DiagnosticCode::UnsupportedVersion);
  if (!grammar.conflict)
    fail("ON CONFLICT is not available in this dialect",
         DiagnosticCode::UnsupportedSyntax);
  do {
    syntaxNode();
    auto &arm = s.conflicts.emplace_back();
    conflictArm(arm);
    if (!at("ON")) return;
    if (!sqlite) fail("only SQLite supports multiple ON CONFLICT clauses");
    if (arm.targets.empty()) fail("only the final SQLite ON CONFLICT clause may omit its target");
  } while (true);
}
void Parser::conflictArm(ConflictClause &arm) {
  expect("ON");
  arm.origin.begin = previous().range.begin;
  expect("CONFLICT");
  if (eat("(")) {
    do {
      syntaxNode();
      auto &target = arm.targets.emplace_back();
      const bool pg = context_.dialect == Dialect::PostgreSQL;
      target.parenthesized = pg && at("(");
      target.expression = expression(0, false, true);
      requireScalar(target.expression);
      if (pg) {
        const auto &key = context_.ast.expression(target.expression);
        if (!target.parenthesized && !(key.kind == ExprKind::Call || key.kind == ExprKind::Cast ||
              key.kind == ExprKind::Extract || (key.kind == ExprKind::Name && key.name.size() == 1)))
          fail("PostgreSQL conflict target expressions require parentheses");
        if (eat("COLLATE")) target.collation = collationName();
        if (nameToken()) {
          target.operatorClass = qualifiedName();
          if (at("(")) target.operatorClassOptions = postgresIndexOptions(false);
        }
        if (at("ASC") || at("DESC") || at("NULLS")) fail("ordering is not allowed on a PostgreSQL conflict target");
      } else if (context_.dialect == Dialect::SQLite) {
        if (eat("COLLATE")) target.collation = collationName();
        if (eat("ASC")) target.sort = ConflictSort::Ascending;
        else if (eat("DESC")) target.sort = ConflictSort::Descending;
        if (at("NULLS")) fail("NULLS FIRST/LAST is not supported on a SQLite conflict target");
      }
    } while (eat(","));
    expect(")");
    if (eat("WHERE")) {
      arm.targetWhere = expression();
      requireScalar(arm.targetWhere);
    }
  } else if (eat("ON")) {
    if (context_.dialect != Dialect::PostgreSQL)
      fail("ON CONSTRAINT is PostgreSQL-specific");
    expect("CONSTRAINT");
    arm.constraint = namePart();
  }
  expect("DO");
  if (eat("NOTHING"))
    arm.action = ConflictClause::Action::Nothing;
  else {
    const auto selectStatus = featureStatus(context_.dialect, context_.options, SqlFeature::PostgresConflictSelect);
    if (at("SELECT") && selectStatus != FeatureStatus::Unavailable) {
      if (selectStatus == FeatureStatus::RequiresNewerVersion)
        fail("ON CONFLICT DO SELECT requires PostgreSQL 19 or later", DiagnosticCode::UnsupportedVersion);
      arm.action = ConflictClause::Action::Select;
      arm.actionRange.begin = take().range.begin;
      if (eat("FOR")) arm.selectLock = postgresRowLockStrength();
    } else {
      expect("UPDATE");
      arm.actionRange.begin = previous().range.begin;
      expect("SET");
      arm.action = ConflictClause::Action::Update;
      if (context_.dialect == Dialect::PostgreSQL && arm.targets.empty() && !arm.constraint)
        fail("PostgreSQL DO UPDATE requires a conflict target");
      assignments(arm.assignments, false);
    }
    if (eat("WHERE")) {
      arm.where = expression();
      requireScalar(arm.where);
    }
    arm.actionRange.end = previous().range.end;
  }
  arm.origin.end = previous().range.end;
}
RowLockStrength Parser::postgresRowLockStrength() {
  if (eat("NO")) {
    expect("KEY");
    expect("UPDATE");
    return RowLockStrength::NoKeyUpdate;
  }
  if (eat("KEY")) {
    expect("SHARE");
    return RowLockStrength::KeyShare;
  }
  if (eat("SHARE")) return RowLockStrength::Share;
  expect("UPDATE");
  return RowLockStrength::Update;
}
IdentityOverride Parser::identityOverrideClause() {
  if (!at("OVERRIDING") || !usesCoreSqlGrammar(context_.options.extension) ||
      (context_.dialect != Dialect::PostgreSQL && context_.dialect != Dialect::Firebird &&
       context_.dialect != Dialect::HsqlDb))
    return IdentityOverride::None;
  if (context_.dialect == Dialect::PostgreSQL && !context_.options.postgresAtLeast(10))
    fail("OVERRIDING requires PostgreSQL 10 or later", DiagnosticCode::UnsupportedVersion);
  take();
  const bool system = eat("SYSTEM");
  if (!system) expect("USER");
  expect("VALUE");
  if (context_.dialect == Dialect::HsqlDb && !at("VALUES"))
    fail("HyperSQL OVERRIDING requires an INSERT VALUES source");
  if (at("DEFAULT")) fail("OVERRIDING requires VALUES or an INSERT source query");
  return system ? IdentityOverride::System : IdentityOverride::User;
}
bool Parser::mysqlInsertRowQueryAhead() const {
  // A query suffix makes VALUES ROW a table source. The direct insert form
  // instead permits row defaults and empty tuples.
  std::size_t depth = 0;
  for (std::size_t i = cursor_ + 2; i < tokens_.size(); ++i) {
    if ((i & 255) == 0) checkStop(context_);
    const auto &token = tokens_[i];
    if (token.kind == TokenKind::Symbol) {
      if (token.value == "(") ++depth;
      else if (token.value == ")") {
        if (!depth) return false;
        --depth;
      } else if (token.value == ";") return false;
    } else if (!depth && token.kind == TokenKind::Word) {
      const auto keyword = asciiUpper(token.value);
      if (keyword == "ORDER" || keyword == "LIMIT" || keyword == "UNION" ||
          keyword == "INTERSECT" || keyword == "EXCEPT") return true;
      if (keyword != "ROW") return false;
    }
  }
  return false;
}
Statement Parser::insert(InsertVerb verb) {
  Statement s;
  s.kind = StatementKind::Insert;
  const bool sqlite = context_.dialect == Dialect::SQLite;
  const bool replaceExisting = verb == InsertVerb::Replace;
  const bool cockroachUpsert = verb == InsertVerb::CockroachUpsert;
  s.replaceExisting = replaceExisting && !sqlite;
  if (verb == InsertVerb::NativeUpsert) {
    const auto mode = *nativeUpsertMode();
    s.nativeUpsert = NativeUpsert{mode, take().range, {}};
    if (mode == NativeUpsertMode::YdbReplace) s.replaceExisting = true;
  } else {
    expect(cockroachUpsert ? "UPSERT" : replaceExisting ? "REPLACE" : "INSERT");
  }
  if (cockroachUpsert) s.cockroachUpsert = previous().range;
  if (context_.dialect == Dialect::Oracle && (at("ALL") || at("FIRST") || at("WHEN")))
    return oracleMultiInsert();
  const auto g = dmlGrammar();
  if (g.mysql) {
    if (context_.dialect == Dialect::MySQL && context_.options.extension == SqlExtension::None &&
        eat("DELAYED"))
      s.mySqlDelayed = previous().range;
    else if (eat("LOW_PRIORITY"))
      s.modifiers.push_back("LOW_PRIORITY");
    else if (!replaceExisting && eat("HIGH_PRIORITY"))
      s.modifiers.push_back("HIGH_PRIORITY");
    if (!replaceExisting && eat("IGNORE"))
      s.modifiers.push_back("IGNORE");
  }
  if (h2MySqlFamilyMode(context_.options.extension) && eat("IGNORE"))
    s.modifiers.push_back("IGNORE");
  if (sqlite && replaceExisting) s.modifiers.push_back("OR REPLACE");
  if (sqlite && !replaceExisting && eat("OR")) {
    if (!at("ROLLBACK") && !at("ABORT") && !at("REPLACE") && !at("FAIL") &&
        !at("IGNORE"))
      fail("expected SQLite conflict algorithm");
    s.modifiers.push_back("OR " + asciiUpper(take().value));
  }
  dmlTop(s);
  if (cockroachUpsert && completionNameAhead())
    nameCompletionProbe_->keywords = {"INTO"};
  if (!s.nativeUpsert || s.nativeUpsert->mode != NativeUpsertMode::Hana) {
    if (!g.mysql && !g.output)
      expect("INTO");
    else
      eat("INTO");
  }
  TableSource target;
  target.range.begin = current().range.begin;
  if (!sqlServerTableVariableName(target, NameCompletionKind::Relation))
    namedTableReference(target, false, NameCompletionKind::Relation);
  oracleDatabaseLinkReference(target);
  mysqlPartitionSelection(target);
  if ((g.insertTargetAlias || context_.dialect == Dialect::Oracle) && at("AS")) {
    if (!tableAliasWithAS())
      fail("AS is not allowed for Oracle table aliases");
    take();
    target.alias = namePart();
  } else if (context_.dialect == Dialect::Oracle &&
             nameToken())
    target.alias = namePart();
  sqlServerTableHints(target, SqlServerHintSite::Insert);
  target.range.end = previous().range.end;
  s.target = target;
  if (context_.dialect == Dialect::SapHana && s.nativeUpsert && eat("PARTITION")) {
    expect("(");
    s.nativeUpsert->partition = ddlUnsignedInteger();
    expect(")");
  }
  bool explicitColumns = false;
  if (at("(") && !((g.mysql || context_.dialect == Dialect::H2) && queryAhead(1))) {
    explicitColumns = true;
    take();
    if (!g.mysql || !eat(")")) {
      do {
        if (s.target->informixLocation) noteTableColumn(*s.target);
        s.columns.push_back(namePart());
      } while (eat(","));
      expect(")");
    }
  }
  if (g.output)
    returning(s);
  if (cockroachUpsert && at("OVERRIDING"))
    fail("CockroachDB UPSERT does not accept an identity override");
  s.identityOverride = identityOverrideClause();
  const auto rowFeature = featureStatus(context_.dialect, context_.options, SqlFeature::MySqlValuesRow);
  const bool explicitRowAvailable = rowFeature == FeatureStatus::Available;
  const bool explicitRow = rowFeature != FeatureStatus::Unavailable && at("VALUES") && at("ROW", 1);
  if (explicitRow && !explicitRowAvailable)
    fail("VALUES ROW requires MySQL 8.0.19 or later", DiagnosticCode::UnsupportedVersion);
  if (eat("DEFAULT")) {
    if (!g.defaultValues)
      fail("DEFAULT VALUES is not available in this dialect",
           DiagnosticCode::UnsupportedSyntax);
    expect("VALUES");
    s.insertSource = InsertSource::DefaultValues;
  } else if (explicitRow && mysqlInsertRowQueryAhead()) {
    s.insertSource = InsertSource::Query;
    s.source = storeQuery(select(false, true));
  } else if (at("VALUES") || (g.mysql && at("VALUE"))) {
    const bool offerRow = explicitRowAvailable && at("VALUES");
    take();
    if (offerRow && completionNameAhead()) {
      nameCompletionProbe_->keywords = {"ROW", "("};
      nameCompletionProbe_->keywordPunctuation = true;
    }
    if (!dialectInsertValues(s)) writeValues(s, g.mysql, g.multiValues, explicitRow);
  } else if ((g.mysql || context_.dialect == Dialect::H2) && eat("SET")) {
    if (explicitColumns) fail("INSERT SET cannot be combined with an explicit column list");
    s.insertSource = InsertSource::Assignments;
    if (context_.dialect == Dialect::H2) {
      do {
        syntaxNode();
        noteTableColumn(*s.target);
        const auto column = namePart();
        Assignment assignment;
        assignment.targets.push_back(node({ExprKind::Name, column.range, {}, {column}, {}}));
        expect("=");
        assignment.value = assignmentValue();
        s.assignments.push_back(std::move(assignment));
      } while (eat(","));
    } else {
      assignments(s.assignments, false);
    }
  } else if (queryAhead()) {
    s.insertSource = InsertSource::Query;
    const bool parens = context_.dialect != Dialect::MySQL && eat("(");
    s.source = storeQuery(select(parens, true));
    if (parens)
      expect(")");
  } else
    fail("expected VALUES, a query, or DEFAULT VALUES");
  if (g.mysql && !replaceExisting &&
      (s.insertSource == InsertSource::Values || s.insertSource == InsertSource::Assignments) &&
      eat("AS")) {
    if (explicitRow) fail("MySQL row aliases use VALUES (...) or SET");
    if (context_.dialect != Dialect::MySQL)
      fail("VALUES/SET row aliases require the MySQL dialect", DiagnosticCode::UnsupportedSyntax);
    auto &incoming = s.conflicts.emplace_back();
    incoming.rowAlias = namePart();
    if (eat("(")) {
      do {
        if (incoming.columnAliases.size() >= context_.options.limits.columnsPerQuery)
          fail("inserted row column-alias budget exceeded", DiagnosticCode::ResourceLimit);
        incoming.columnAliases.push_back(namePart());
      } while (eat(","));
      expect(")");
      const auto width = s.insertSource == InsertSource::Values
                             ? s.rows.front().size() : s.assignments.size();
      if (incoming.columnAliases.size() != width)
        fail("inserted row column aliases must match the number of inserted values");
    }
  }
  if (s.replaceExisting && at("ON"))
    fail("REPLACE cannot have an ON DUPLICATE KEY UPDATE clause");
  if (cockroachUpsert && at("ON"))
    fail("CockroachDB UPSERT uses the primary key and cannot specify ON CONFLICT");
  if (s.nativeUpsert)
    nativeUpsertTail(s);
  else if (!s.replaceExisting && !cockroachUpsert)
    conflict(s);
  if (!g.output)
    returning(s);
  return s;
}
void Parser::writeValues(Statement &statement, bool allowEmpty, bool multiple, bool explicitRow) {
  statement.insertSource = InsertSource::Values;
  do {
    if (explicitRow) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"ROW"};
      expect("ROW");
    } else if (context_.dialect == Dialect::H2) {
      eat("ROW");
    }
    expect("(");
    std::vector<ExprId> row;
    if (!eat(")")) {
      do {
        const auto cell = assignmentValue();
        if (explicitRow) requireScalar(cell);
        row.push_back(cell);
      } while (eat(","));
      expect(")");
    }
    if (row.empty() && !allowEmpty)
      fail("empty VALUES row is only available in MySQL mode");
    statement.rows.push_back(std::move(row));
    if (at(",") && !multiple) {
      if (context_.dialect == Dialect::Firebird)
        fail("Firebird INSERT VALUES requires a single row");
      if (context_.dialect == Dialect::Oracle)
        fail("multi-row VALUES is unavailable in the Oracle 19c baseline", DiagnosticCode::UnsupportedSyntax);
      fail("this VALUES statement requires a single row", DiagnosticCode::UnsupportedSyntax);
    }
  } while (eat(",") || (context_.options.extension == SqlExtension::XuguDb && at("(")));
}
Statement Parser::update() {
  Statement s;
  s.kind = StatementKind::Update;
  expect("UPDATE");
  const auto g = dmlGrammar();
  if (g.mysql) {
    if (eat("LOW_PRIORITY"))
      s.modifiers.push_back("LOW_PRIORITY");
    if (eat("IGNORE"))
      s.modifiers.push_back("IGNORE");
  }
  if (context_.dialect == Dialect::SQLite && eat("OR")) {
    if (!at("ROLLBACK") && !at("ABORT") && !at("REPLACE") && !at("FAIL") &&
        !at("IGNORE"))
      fail("expected SQLite conflict algorithm");
    s.modifiers.push_back("OR " + take().value);
  }
  dmlTop(s);
  if (g.mysql) {
    fromClause(s);
    s.target = s.tables.front();
    s.targetInTables = true;
  } else
    s.target = table(JoinKind::First,true,false,SqlServerHintSite::Update);
  if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
      at("FOR") && at("PORTION", 1)) fail("FOR PORTION OF is unavailable in PostgreSQL UPDATE");
  s.db2BusinessPortion = db2WritePortion();
  expect("SET");
  const bool oracle = context_.dialect == Dialect::Oracle;
  assignments(s.assignments, g.qualifiedAssignment, oracle ? &*s.target : nullptr, g.output);
  if (g.output)
    returning(s);
  if (g.updateFrom && at("FROM")) {
    if (oracle && !context_.options.oracleAtLeast(23))
      fail("UPDATE FROM requires Oracle Database 23ai or later", DiagnosticCode::UnsupportedVersion);
    take();
    fromClause(s);
    if (context_.options.extension == SqlExtension::H2Postgres && s.tables.size() != 1)
      fail("H2 PostgreSQL mode UPDATE FROM supports only one source", DiagnosticCode::UnsupportedSyntax);
  }
  dmlTail(s, s.tables.size() <= 1);
  return s;
}
Statement Parser::deleteStatement() {
  Statement s;
  s.kind = StatementKind::Delete;
  expect("DELETE");
  const auto g = dmlGrammar();
  const bool oracle = context_.dialect == Dialect::Oracle;
  if (g.mysql) {
    bool low=false,quick=false,ignore=false;
    if (context_.dialect==Dialect::TiDB) {
      low=eat("LOW_PRIORITY");
      quick=eat("QUICK");
      ignore=eat("IGNORE");
    } else {
      // MySQL/MariaDB accept these flags in any order, including duplicates.
      // OceanBase places IGNORE before its repeatable QUICK/LOW_PRIORITY list.
      if (context_.dialect==Dialect::OceanBase) ignore=eat("IGNORE");
      while (at("LOW_PRIORITY") || at("QUICK") ||
             (context_.dialect!=Dialect::OceanBase && at("IGNORE"))) {
        if (eat("LOW_PRIORITY")) low=true;
        else if (eat("QUICK")) quick=true;
        else { expect("IGNORE"); ignore=true; }
      }
    }
    if (low) s.modifiers.push_back("LOW_PRIORITY");
    if (quick) s.modifiers.push_back("QUICK");
    if (ignore) s.modifiers.push_back("IGNORE");
  }
  dmlTop(s);
  if (context_.dialect == Dialect::Access && eat("*")) s.modifiers.push_back("ACCESS DELETE STAR");
  if (g.mysql && !at("FROM")) {
    do {
      auto target = qualifiedName(true);
      if (!target.back().quoted &&
          context_.ast.identifier(target.back().identifier) == "*")
        target.pop_back();
      s.deleteTargets.push_back(std::move(target));
    } while (eat(","));
    expect("FROM");
    fromClause(s);
    s.targetInTables = true;
    // Resolve deletion aliases during lowering instead of assuming the first
    // joined table.
    TableSource target;
    target.name = s.deleteTargets.front();
    target.range={target.name.front().range.begin,target.name.back().range.end};
    s.target = target;
  } else {
    if (!g.output && !oracle && !g.deleteFromOptional)
      expect("FROM");
    else
      eat("FROM");
    if (g.mysql && at("(")) fail("DELETE requires a named target table");
    s.target = table(JoinKind::First,false,g.mysql,SqlServerHintSite::Delete);
    if (context_.dialect == Dialect::PostgreSQL && usesCoreSqlGrammar(context_.options.extension) &&
        at("FOR") && at("PORTION", 1)) fail("FOR PORTION OF is unavailable in PostgreSQL DELETE");
    s.db2BusinessPortion = db2WritePortion();
    const auto oracleDirect = featureStatus(context_.dialect, context_.options, SqlFeature::OracleDirectDelete);
    if (oracleDirect == FeatureStatus::Available && nameCompletionProbe_ &&
        (completionNameAhead() || (s.target->alias && s.target->alias->range.begin == nameCompletionProbe_->offset))) {
      nameCompletionProbe_->keywords = {"FROM", "USING", "WHERE", "RETURNING"};
    }
    const bool wildcard=g.mysql && !s.target->name.back().quoted &&
        context_.ast.identifier(s.target->name.back().identifier)=="*";
    if (wildcard) s.target->name.pop_back();
    if (g.mysql && (at(",") || at("USING")) && s.target->alias)
      fail("multi-table DELETE targets name existing aliases; they cannot declare aliases");
    if (g.mysql && (at(",") || at("USING") || wildcard) && !s.target->partitionSelection.empty())
      fail("partition selection belongs to the source table in a multi-table DELETE");
    if (g.mysql && (at(",") || at("USING") || wildcard) && !s.target->indexHints.empty())
      fail("index hints belong to the source table in a multi-table DELETE");
    if (wildcard && !at(",") && !at("USING"))
      fail("a DELETE target wildcard requires a multi-table DELETE form");
    if (g.output)
      returning(s);
    if (g.mysql && at(",")) {
      s.deleteTargets.push_back(s.target->name);
      while (eat(",")) {
        auto target = qualifiedName(true);
        if (!target.back().quoted &&
            context_.ast.identifier(target.back().identifier) == "*")
          target.pop_back();
        s.deleteTargets.push_back(std::move(target));
      }
      expect("USING");
      fromClause(s);
      s.targetInTables = true;
    } else if ((g.output || g.deleteSecondFrom) && eat("FROM"))
      fromClause(s);
    else if (oracle && (at("FROM") || at("USING"))) {
      if (oracleDirect == FeatureStatus::Unavailable)
        fail("direct joined DELETE is unavailable for this Oracle-compatible dialect", DiagnosticCode::UnsupportedSyntax);
      if (oracleDirect != FeatureStatus::Available)
        fail("DELETE with a direct join requires Oracle Database 23ai or later", DiagnosticCode::UnsupportedVersion);
      take();
      fromClause(s);
    }
    else if (g.deleteUsing && eat("USING"))
      fromClause(s);
    else if (g.mysql && eat("USING")) {
      s.deleteTargets.push_back(s.target->name);
      fromClause(s);
      s.targetInTables = true;
    }
    if (context_.dialect == Dialect::MariaDB && s.deleteTargets.empty() && s.target->alias &&
        !context_.options.mariaDbAtLeast(11, 6)) {
      if (nameCompletionProbe_ && s.target->alias->range.begin == nameCompletionProbe_->offset &&
          previous().range.begin == nameCompletionProbe_->offset)
        returning(s);
      fail("single-table DELETE aliases require MariaDB 11.6 or later");
    }
  }
  dmlTail(s, s.deleteTargets.empty());
  return s;
}
} // namespace quesail::sql::compiler
