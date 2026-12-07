#include "parser.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
bool Parser::tiDbSnapshotAhead() const {
  return context_.dialect == Dialect::TiDB && at("AS") && at("OF", 1);
}
void Parser::tiDbSnapshotNote(TiDbSnapshotCompletion site, std::initializer_list<const char *> keywords) {
  if (!nameCompletionProbe_) return;
  nameCompletionProbe_->tiDbSnapshot = site;
  nameCompletionProbe_->tiDbSnapshotKeywords.assign(keywords.begin(), keywords.end());
}
void Parser::tiDbTableSnapshot(TableSource &source, bool beforeAlias) {
  if (context_.dialect != Dialect::TiDB) return;
  using Site = TiDbSnapshotCompletion;
  if (completionNameAhead()) tiDbSnapshotNote(Site::OptionalClause, {"AS OF TIMESTAMP"});
  if (at("AS") && nameCompletionProbe_ &&
      tokens_.at(std::min(cursor_ + 1, tokens_.size() - 1)).range.begin == nameCompletionProbe_->offset)
    tiDbSnapshotNote(Site::OptionalClause, {"OF TIMESTAMP"});
  if (!beforeAlias && tiDbSnapshotAhead()) {
    source.tiDbSnapshot = tiDbSnapshotClause();
    if (at("AS")) fail("TiDB table aliases must precede AS OF TIMESTAMP");
  }
}
TiDbSnapshot Parser::tiDbSnapshotClause() {
  using Site = TiDbSnapshotCompletion;
  TiDbSnapshot snapshot;
  snapshot.origin.begin = current().range.begin;
  expect("AS");
  if (completionNameAhead()) tiDbSnapshotNote(Site::RequiredKeyword, {"OF TIMESTAMP"});
  expect("OF");
  if (completionNameAhead()) tiDbSnapshotNote(Site::RequiredKeyword, {"TIMESTAMP"});
  expect("TIMESTAMP");
  if (at(";") || at(")") || at(",") || current().kind == TokenKind::End)
    fail("expected a timestamp expression");
  struct Restore {
    bool &active;
    bool previous;
    ~Restore() { active = previous; }
  } restore{tiDbSnapshotExpression_, tiDbSnapshotExpression_};
  tiDbSnapshotExpression_ = true;
  snapshot.timestamp = expression();
  requireScalar(snapshot.timestamp);
  snapshot.origin.end = previous().range.end;
  return snapshot;
}
namespace {
std::optional<std::string> simpleTimestamp(const ModelExpression &expression) {
  if (expression.kind != ExprKind::String || expression.value.size() < 19 || expression.value.size() > 23)
    return {};
  auto stamp = expression.value;
  for (std::size_t i = 0; i < stamp.size(); ++i) {
    switch (i) {
    case 4: case 7: if (stamp[i] != '-') return {}; break;
    case 10: if (stamp[i] != ' ') return {}; break;
    case 13: case 16: if (stamp[i] != ':') return {}; break;
    case 19: if (stamp[i] != '.' || stamp.size() == 20) return {}; break;
    default: if (stamp[i] < '0' || stamp[i] > '9') return {};
    }
  }
  if (stamp.size() == 19) stamp += '.';
  stamp.resize(23, '0');
  return stamp;
}
bool isDataWrite(StatementKind kind) {
  return kind == StatementKind::Insert || kind == StatementKind::Update ||
         kind == StatementKind::Delete || kind == StatementKind::Merge;
}
} // namespace
void validateTiDbTimestamp(Compilation &c, const ModelStatement &query, ExprId root) {
  std::vector<ExprId> pending{root};
  while (!pending.empty()) {
    checkStop(c);
    const auto id = pending.back();
    pending.pop_back();
    const auto &part = query.expressions.at(id);
    const auto kind = callKind(part, Dialect::TiDB);
    if (kind == RoutineKind::Aggregate || kind == RoutineKind::Window || part.kind == ExprKind::Window ||
        part.kind == ExprKind::AggregateFilter) {
      c.report(DiagnosticCode::InvalidQueryShape, part.origin,
               "TiDB snapshot timestamps cannot use an aggregate or a window at this level");
      return;
    }
    pending.insert(pending.end(), part.operands.begin(), part.operands.end());
  }
  const auto &value = query.expressions.at(root);
  if (value.kind == ExprKind::Null || value.kind == ExprKind::Boolean ||
      (value.kind == ExprKind::Unary && value.value == "-" &&
       query.expressions.at(value.operands.front()).kind == ExprKind::Number)) {
    c.report(DiagnosticCode::InvalidQueryShape, value.origin, "TiDB requires a valid historical timestamp");
  }
}
std::optional<Diagnostic> observeTiDbSnapshotContext(TiDbReadContext &state, const ModelProgram &program, QueryId id) {
  using State = TiDbReadContext;
  using Action = TransactionAction;
  const auto &query = program.queries.at(id - 1);
  const auto issue = [&](SourceRange range, const char *message) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, range, message};
  };
  if (query.transaction) {
    const auto &transaction = *query.transaction;
    switch (transaction.action) {
    case Action::SetSnapshot:
      if (state == State::InTransaction || state == State::HistoricalTransaction)
        return issue(query.origin, "TiDB cannot set a new snapshot while a transaction is in progress");
      state = State::NextSnapshot;
      break;
    case Action::Begin:
      if (transaction.tiDbSnapshot && state == State::NextSnapshot)
        return issue(transaction.tiDbSnapshot->origin, "TiDB cannot combine a pending snapshot with a second historical START");
      state = transaction.tiDbSnapshot || state == State::NextSnapshot
          ? State::HistoricalTransaction : State::InTransaction;
      break;
    case Action::Commit:
    case Action::Rollback:
      if (state != State::NextSnapshot)
        state = transaction.chain == TransactionEndOption::Yes ? State::InTransaction : State::Current;
      break;
    case Action::Savepoint:
      if (state == State::HistoricalTransaction) state = State::InTransaction;
      break;
    case Action::RollbackTo:
    case Action::Release:
    case Action::NamedRollback:
    case Action::OracleSet:
    case Action::SetCharacteristics:
      break;
    }
    return {};
  }
  if (query.transactionEffect == TransactionEffect::ImplicitCommit) {
    if (state != State::NextSnapshot) state = State::Current;
    return {};
  }
  if (state == State::Current) return {};
  const auto following = std::upper_bound(program.roots.begin(), program.roots.end(), id);
  const auto end = following == program.roots.end() ? program.queries.size() : *following - 1;
  const auto &command = query.tiDbExplain && query.source ? program.queries.at(query.source - 1) : query;
  if (tiDbHistoricalRead(state) && isDataWrite(command.kind))
    return issue(command.origin, "TiDB historical transaction mode does not support this write or write plan");
  bool readsRows = false;
  for (auto i = id - 1; i < end; ++i) {
    const auto &body = program.queries[i];
    if (tiDbHistoricalRead(state) && !body.rowLocks.empty())
      return issue(body.rowLocks.front().origin, "TiDB historical transaction mode does not support row locks");
    for (const auto &table : body.tables) {
      if (table.tiDbSnapshot)
        return issue(table.tiDbSnapshot->origin, "TiDB table AS OF TIMESTAMP requires a standalone snapshot read");
      readsRows |= !table.pseudo && !table.query && !table.name.empty();
    }
  }
  if (state == State::NextSnapshot && readsRows &&
      (query.kind == StatementKind::Select || (query.tiDbExplain && query.source)))
    state = State::Current;
  return {};
}
void validateTiDbSnapshots(Compilation &c) {
  for (std::size_t i = 0; i < c.model.roots.size(); ++i) {
    const auto begin = c.model.roots[i] - 1;
    const auto end = i + 1 == c.model.roots.size() ? c.model.queries.size() : c.model.roots[i + 1] - 1;
    const auto &root = c.model.queries.at(begin);
    const auto &statement = root.kind == StatementKind::Explain && root.source
        ? c.model.queries.at(root.source - 1) : root;
    const TiDbSnapshot *first = nullptr;
    SourceRange latestTable;
    SourceRange locking;
    std::optional<std::string> literal;
    for (std::size_t j = begin; j < end; ++j) {
      checkStop(c);
      const auto &query = c.model.queries.at(j);
      for (const auto &expr : query.expressions) {
        checkStop(c);
        if (expr.kind == ExprKind::Call && expr.name.size() == 1 &&
            asciiUpper(expr.name.front()) == "TIDB_BOUNDED_STALENESS" && expr.argumentCount() != 2)
          c.report(DiagnosticCode::RoutineArgumentCount, expr.origin,
                   "TIDB_BOUNDED_STALENESS requires a lower and an upper timestamp");
      }
      if (!query.rowLocks.empty() && !locking.end) locking = query.rowLocks.front().origin;
      for (const auto &table : query.tables) {
        checkStop(c);
        if (table.pseudo || table.name.empty() || table.query) continue;
        if (!table.tiDbSnapshot) {
          if (!latestTable.end) latestTable = table.sourceNameOrigin;
          continue;
        }
        const auto &snapshot = *table.tiDbSnapshot;
        if (!first) first = &snapshot;
        validateTiDbTimestamp(c, query, snapshot.timestamp);
        const auto candidate = simpleTimestamp(query.expressions.at(snapshot.timestamp));
        if (!candidate) continue;
        if (!literal) literal = candidate;
        else if (*literal != *candidate)
          c.report(DiagnosticCode::InvalidQueryShape, snapshot.origin,
                   "TiDB reads one snapshot per statement; these literal timestamps are different");
      }
    }
    if (!first) continue;
    if (isDataWrite(statement.kind)) {
      c.report(DiagnosticCode::InvalidQueryShape, first->origin,
               "TiDB can ignore or reject AS OF TIMESTAMP in writes; use a separate historical SELECT");
      continue;
    }
    if (locking.end)
      c.report(DiagnosticCode::InvalidQueryShape, locking, "locking reads are unavailable on a TiDB historical snapshot");
    if (latestTable.end)
      c.report(DiagnosticCode::InvalidQueryShape, latestTable,
               "TiDB historical reads require the same AS OF TIMESTAMP on every base-table reference");
  }
}
} // namespace quesail::sql::compiler
