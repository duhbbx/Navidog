#include "parser.hpp"

namespace navidog::sql::compiler {
bool Parser::transactionAhead() const {
  if (context_.dialect == Dialect::Snowflake)
    return at("BEGIN") || (at("START") && at("TRANSACTION", 1)) || at("COMMIT") || at("ROLLBACK");
  const bool mssql = context_.dialect == Dialect::SQLServer;
  const bool pg = context_.dialect == Dialect::PostgreSQL;
  const bool sqlite = context_.dialect == Dialect::SQLite;
  if (context_.dialect == Dialect::TiDB && at("SET")) {
    const std::size_t transaction = at("SESSION", 1) || at("GLOBAL", 1) ? 2 : 1;
    const auto probeAt = [&](std::size_t ahead) {
      return nameCompletionProbe_ && cursor_ + ahead < tokens_.size() &&
             tokens_[cursor_ + ahead].range.begin == nameCompletionProbe_->offset;
    };
    if (at("TRANSACTION", transaction) &&
        (probeAt(transaction + 1) || (at("READ", transaction + 1) &&
         (probeAt(transaction + 2) || (at("ONLY", transaction + 2) &&
          (probeAt(transaction + 3) || at("AS", transaction + 3)))))))
      return true;
  }
  if (context_.dialect == Dialect::Oracle && at("SET") && at("TRANSACTION", 1)) return true;
  if (context_.dialect == Dialect::Informix && at("BEGIN")) return true;
  if (context_.dialect == Dialect::MonetDb &&
      (at("START") || at("BEGIN") || at("RELEASE") ||
       (at("SET") && (at("TRANSACTION", 1) || (at("LOCAL", 1) && at("TRANSACTION", 2))))))
    return true;
  return setTransactionCharacteristicsAhead() || at("COMMIT") || at("ROLLBACK") ||
         (!mssql && at("SAVEPOINT")) || (mssql && at("SAVE")) ||
         ((pg || sqlite || dmlGrammar().mysql) && at("RELEASE")) ||
         ((pg || sqlite) && at("END")) || (pg && at("ABORT")) ||
         ((pg || dmlGrammar().mysql) && at("START")) ||
         (at("BEGIN") && (pg || sqlite || dmlGrammar().mysql || context_.dialect == Dialect::Netezza ||
                        context_.dialect == Dialect::H2 ||
                        (mssql && (at("TRAN", 1) || at("TRANSACTION", 1)))));
}

void Parser::oracleTransactionOptions(TransactionSyntax &control) {
  control.action = TransactionAction::OracleSet;
  control.oracleOptionsRange.begin = current().range.begin;
  const auto note = [&](std::initializer_list<const char *> choices) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->oracleTransactionOptions = true;
    nameCompletionProbe_->keywords.assign(choices.begin(), choices.end());
  };
  note({"READ ONLY", "READ WRITE", "ISOLATION LEVEL", "USE ROLLBACK SEGMENT", "NAME"});
  if (eat("READ")) {
    note({"ONLY", "WRITE"});
    if (eat("ONLY")) control.access = TransactionAccess::ReadOnly;
    else { expect("WRITE"); control.access = TransactionAccess::ReadWrite; }
  } else if (eat("ISOLATION")) {
    note({"LEVEL"});
    expect("LEVEL");
    note({"READ COMMITTED", "SERIALIZABLE"});
    if (eat("SERIALIZABLE")) control.isolation = TransactionIsolation::Serializable;
    else {
      expect("READ");
      note({"COMMITTED"});
      expect("COMMITTED");
      control.isolation = TransactionIsolation::ReadCommitted;
    }
  } else if (eat("USE")) {
    note({"ROLLBACK SEGMENT"});
    expect("ROLLBACK");
    note({"SEGMENT"});
    expect("SEGMENT");
    control.oracleRollbackSegment = namePart();
  } else if (!at("NAME")) {
    fail("Oracle SET TRANSACTION requires READ, ISOLATION LEVEL, USE ROLLBACK SEGMENT or NAME");
  }
  note({"NAME"});
  if (eat("NAME")) {
    if (completionNameAhead()) nameCompletionProbe_->oracleTransactionName = true;
    if (at("N") && cursor_ + 1 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::String &&
        current().range.end == tokens_[cursor_ + 1].range.begin) {
      take();
      control.oracleNationalName = true;
    }
    if (current().kind != TokenKind::String) fail("Oracle transaction name requires a quoted character literal");
    const auto label = take();
    control.oracleTransactionNameRange = label.range;
    control.oracleTransactionName = label.value;
  }
  if (at("READ") || at("ISOLATION") || at("USE") || at("NAME") || at(","))
    fail("Oracle SET TRANSACTION accepts a single option and an optional NAME");
  control.oracleOptionsRange.end = previous().range.end;
}

void Parser::transactionCharacteristics(TransactionSyntax &control, bool start) {
  const bool pg = context_.dialect == Dialect::PostgreSQL;
  const bool monetDb = context_.dialect == Dialect::MonetDb;
  const bool mysql = dmlGrammar().mysql;
  bool comma = false;
  while (true) {
    noteTransactionOptions(control);
    if (eat("READ")) {
      if (control.access != TransactionAccess::Default)
        fail("transaction access mode specified more than once");
      if (eat("ONLY")) {
        control.access = TransactionAccess::ReadOnly;
        if (context_.dialect == Dialect::TiDB && start) {
          if (completionNameAhead()) tiDbSnapshotNote(TiDbSnapshotCompletion::OptionalClause, {"AS OF TIMESTAMP"});
          if (at("AS")) {
            if (comma || control.consistentSnapshot)
              fail("TiDB historical transaction clauses cannot be combined with other transaction characteristics");
            control.tiDbSnapshot = tiDbSnapshotClause();
            return;
          }
        }
      } else { expect("WRITE"); control.access = TransactionAccess::ReadWrite; }
    } else if ((pg || monetDb) && eat("ISOLATION")) {
      if (control.isolation != TransactionIsolation::Default)
        fail("transaction isolation level specified more than once");
      expect("LEVEL");
      if (eat("SERIALIZABLE")) control.isolation = TransactionIsolation::Serializable;
      else if (monetDb && eat("SNAPSHOT")) control.isolation = TransactionIsolation::Snapshot;
      else if (eat("REPEATABLE")) {
        expect("READ");
        control.isolation = TransactionIsolation::RepeatableRead;
      } else {
        expect("READ");
        if (eat("COMMITTED")) control.isolation = TransactionIsolation::ReadCommitted;
        else { expect("UNCOMMITTED"); control.isolation = TransactionIsolation::ReadUncommitted; }
      }
    } else if (pg && (at("NOT") || at("DEFERRABLE"))) {
      if (control.deferrable) fail("transaction deferrability specified more than once");
      control.deferrable = !eat("NOT");
      expect("DEFERRABLE");
    } else if (mysql && eat("WITH")) {
      if (control.consistentSnapshot) fail("consistent snapshot specified more than once");
      expect("CONSISTENT");
      expect("SNAPSHOT");
      control.consistentSnapshot = true;
    } else if (!dialectTransactionCharacteristic(control)) {
      if (comma) fail("expected transaction characteristic after comma");
      break;
    }
    comma = eat(",");
    if (!comma && !pg) break;
  }
  if (control.cockroachTimestamp && control.access == TransactionAccess::ReadWrite)
    context_.report(DiagnosticCode::InvalidQueryShape, control.cockroachSnapshotOrigin,
                    "AS OF SYSTEM TIME cannot be combined with READ WRITE");
}

Statement Parser::transactionStatement() {
  Statement statement;
  statement.kind = StatementKind::Transaction;
  auto &control = statement.transaction.emplace();
  if (context_.dialect == Dialect::Snowflake) {
    if (at("BEGIN") || at("START")) {
      if (eat("START")) expect("TRANSACTION");
      else {
        expect("BEGIN");
        if (!eat("WORK")) eat("TRANSACTION");
      }
      control.action = TransactionAction::Begin;
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"NAME"};
      if (eat("NAME")) control.name = namePart();
    } else {
      const bool commit = eat("COMMIT");
      if (!commit) expect("ROLLBACK");
      control.action = commit ? TransactionAction::Commit : TransactionAction::Rollback;
      eat("WORK");
    }
    return statement;
  }
  const bool mssql = context_.dialect == Dialect::SQLServer;
  const bool pg = context_.dialect == Dialect::PostgreSQL;
  const bool sqlite = context_.dialect == Dialect::SQLite;
  const bool mysql = dmlGrammar().mysql;
  const bool monetDb = context_.dialect == Dialect::MonetDb;
  const auto transactionKeyword = [&] {
    if (!eat("TRAN")) expect("TRANSACTION");
  };
  if (context_.dialect == Dialect::Oracle && eat("SET")) {
    expect("TRANSACTION");
    oracleTransactionOptions(control);
    return statement;
  }
  if (context_.dialect == Dialect::TiDB && eat("SET")) {
    using Site = TiDbSnapshotCompletion;
    if (at("GLOBAL")) fail("TiDB historical transaction timestamps are session-scoped");
    control.tiDbExplicitSession = eat("SESSION");
    expect("TRANSACTION");
    if (completionNameAhead()) tiDbSnapshotNote(Site::RequiredKeyword, {"READ ONLY AS OF TIMESTAMP"});
    expect("READ");
    if (completionNameAhead()) tiDbSnapshotNote(Site::RequiredKeyword, {"ONLY AS OF TIMESTAMP"});
    expect("ONLY");
    control.action = TransactionAction::SetSnapshot;
    control.access = TransactionAccess::ReadOnly;
    control.tiDbSnapshot = tiDbSnapshotClause();
    return statement;
  }
  if (monetDb && eat("SET")) {
    eat("LOCAL");
    expect("TRANSACTION");
    control.action = TransactionAction::Begin;
    transactionCharacteristics(control, true);
    return statement;
  }
  if (setTransactionCharacteristicsAhead()) {
    take();
    expect("TRANSACTION");
    control.action = TransactionAction::SetCharacteristics;
    const auto begin = cursor_;
    transactionCharacteristics(control, false);
    if (cursor_ == begin) fail("SET TRANSACTION requires a transaction characteristic");
    return statement;
  }
  if (at("BEGIN") || at("START")) {
    const bool start = eat("START");
    if (!start) expect("BEGIN");
    control.action = TransactionAction::Begin;
    if (mssql) {
      transactionKeyword();
      if (nameToken()) control.name = namePart();
    } else if (start || monetDb) {
      expect("TRANSACTION");
    } else if (sqlite) {
      if (eat("DEFERRED")) control.mode = TransactionStartMode::Deferred;
      else if (eat("IMMEDIATE")) control.mode = TransactionStartMode::Immediate;
      else if (eat("EXCLUSIVE")) control.mode = TransactionStartMode::Exclusive;
      eat("TRANSACTION");
    } else if (context_.dialect == Dialect::Informix) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"WORK"};
      expect("WORK");
    } else if (!eat("WORK") && (pg || context_.dialect == Dialect::H2)) {
      eat("TRANSACTION");
    }

    if (pg || monetDb || (mysql && start)) transactionCharacteristics(control, start);
    return statement;
  }

  if (at("SAVEPOINT") || (mssql && at("SAVE"))) {
    take();
    if (mssql) transactionKeyword();
    control.action = TransactionAction::Savepoint;
    control.name = namePart();
    return statement;
  }
  if (eat("RELEASE")) {
    if (mysql || monetDb) expect("SAVEPOINT");
    else eat("SAVEPOINT");
    control.action = TransactionAction::Release;
    control.name = namePart();
    return statement;
  }

  const bool commit = eat("COMMIT") || eat("END");
  if (!commit && !eat("ABORT")) expect("ROLLBACK");
  control.action = commit ? TransactionAction::Commit : TransactionAction::Rollback;
  if (mssql && (at("TRAN") || at("TRANSACTION"))) {
    transactionKeyword();
    if (nameToken()) {
      control.name = namePart();
      if (!commit) control.action = TransactionAction::NamedRollback;
    }
  } else if (sqlite) {
    eat("TRANSACTION");
  } else if (!mssql && !eat("WORK") && pg) {
    eat("TRANSACTION");
  }
  if (monetDb && eat("AND")) {
    control.chain = eat("NO") ? TransactionEndOption::No : TransactionEndOption::Yes;
    expect("CHAIN");
  }
  if (!commit && !mssql && eat("TO")) {
    if (monetDb) expect("SAVEPOINT");
    else eat("SAVEPOINT");
    control.action = TransactionAction::RollbackTo;
    control.name = namePart();
  } else {
    if ((pg || mysql) && eat("AND")) {
      control.chain = eat("NO") ? TransactionEndOption::No : TransactionEndOption::Yes;
      expect("CHAIN");
    }
    if (mysql && (at("NO") || at("RELEASE"))) {
      control.release = eat("NO") ? TransactionEndOption::No : TransactionEndOption::Yes;
      expect("RELEASE");
      if (control.chain==TransactionEndOption::Yes && control.release==TransactionEndOption::Yes)
        fail("AND CHAIN cannot be combined with RELEASE");
    }
  }
  if (context_.options.extension == SqlExtension::CockroachDb &&
      control.chain != TransactionEndOption::Default)
    fail("CockroachDB does not support AND CHAIN transaction control");
  return statement;
}
} // namespace navidog::sql::compiler
