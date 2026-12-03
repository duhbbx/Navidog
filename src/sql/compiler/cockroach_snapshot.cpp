#include "parser.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"

#include <unordered_set>

namespace navidog::sql::compiler {
std::optional<std::string> fixedCockroachTimestamp(const ModelExpression &value) {
  if (value.kind != ExprKind::Number || value.value.size() > 128 ||
      value.value.find_first_not_of("0123456789.") != std::string::npos)
    return {};
  const auto decimal = value.value.find('.');
  const auto whole = value.value.substr(0, decimal);
  const auto first = whole.find_first_not_of('0');
  auto result = first == std::string::npos ? std::string("0") : whole.substr(first);
  if (decimal != std::string::npos) {
    const auto last = value.value.find_last_not_of('0');
    if (last > decimal) result += value.value.substr(decimal, last - decimal + 1);
  }
  return result;
}
namespace {
bool isWrite(StatementKind kind) {
  return kind == StatementKind::Insert || kind == StatementKind::Update ||
         kind == StatementKind::Delete || kind == StatementKind::Merge;
}
bool boundedStalenessCall(const ModelExpression &value) {
  if (value.kind != ExprKind::Call || value.name.empty() || value.name.size() > 2 ||
      (value.name.size() == 2 && value.name.front() != "pg_catalog")) return false;
  return value.name.back() == "with_min_timestamp" || value.name.back() == "with_max_staleness";
}
} // namespace

std::optional<Diagnostic> validateCockroachTimestampSyntax(Compilation &c, const ModelStatement &query, ExprId root,
                                                            bool transaction) {
  const auto issue = [](SourceRange range, const char *message) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, range, message};
  };
  std::vector<ExprId> work{root};
  std::unordered_set<ExprId> visited;
  while (!work.empty()) {
    checkStop(c);
    const auto id = work.back();
    work.pop_back();
    if (!id || !visited.insert(id).second) continue;
    const auto &part = query.expressions.at(id);
    if (part.query || part.kind == ExprKind::Parameter || part.kind == ExprKind::Name)
      return issue(part.origin, "AS OF SYSTEM TIME cannot use bind parameters, column references or subqueries");
    if (transaction && boundedStalenessCall(part))
      return issue(part.origin, "CockroachDB historical transactions require exact staleness; use a timestamp or follower_read_timestamp()");
    work.insert(work.end(), part.operands.begin(), part.operands.end());
  }
  const auto &value = query.expressions.at(root);
  if (value.kind == ExprKind::Boolean || value.kind == ExprKind::Null || value.kind == ExprKind::Row)
    return issue(value.origin, "AS OF SYSTEM TIME requires a timestamp, interval, string or numeric value");
  return {};
}

void validateCockroachHistoricalReads(Compilation &c) {
  if (!hasFeatureGrammar(c.model.sourceProfile(), SqlFeature::CockroachHistoricalRead)) return;
  for (std::size_t index = 0; index < c.model.roots.size(); ++index) {
    const auto id = c.model.roots[index];
    const auto end = index + 1 < c.model.roots.size() ? c.model.roots[index + 1] - 1 : c.model.queries.size();
    const auto &root = c.model.at(id - 1);
    if (root.transaction && root.transaction->cockroachTimestamp) {
      const auto &value = root.expressions.at(root.transaction->cockroachTimestamp);
      const auto &type = c.model.types.get(value.sqlType);
      if (type.arrayDimensions || (value.kind != ExprKind::Boolean && type.family == TypeFamily::Boolean))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "AS OF SYSTEM TIME requires a timestamp, interval, string or numeric value");
    }
    if (root.kind != StatementKind::Select && root.kind != StatementKind::Explain && !isWrite(root.kind)) continue;
    const auto &anchor = root.kind == StatementKind::Explain && root.source ? c.model.at(root.source - 1) : root;
    const bool stamped = anchor.kind == StatementKind::Select && anchor.systemTime;
    const auto queryTimestamp = stamped ? fixedCockroachTimestamp(anchor.expressions.at(anchor.systemTime)) : std::nullopt;
    const auto &transactionTimestamp = root.context.cockroachTransactionTimestamp;
    for (std::size_t next = id - 1; next < end; ++next) {
      checkStop(c);
      const auto &query = c.model.at(next);
      if (stamped || transactionTimestamp) {
        if (isWrite(query.kind))
          c.report(DiagnosticCode::InvalidQueryShape, query.origin, "a CockroachDB historical read cannot modify data");
        if (!query.rowLocks.empty())
          c.report(DiagnosticCode::InvalidQueryShape, query.rowLocks.front().origin,
                   "a CockroachDB historical read cannot lock rows");
      }
      if (!query.systemTime) continue;
      const auto &value = query.expressions.at(query.systemTime);
      if (!stamped) {
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "AS OF SYSTEM TIME requires an enclosing top-level historical read");
        continue;
      }
      const auto current = fixedCockroachTimestamp(value);
      if (current && query.id != anchor.id && queryTimestamp && current != queryTimestamp)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "nested AS OF SYSTEM TIME clauses must select the same timestamp");
      else if (current && transactionTimestamp && !transactionTimestamp->empty() && *current != *transactionTimestamp)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "AS OF SYSTEM TIME must match the active CockroachDB transaction timestamp");
      if (const auto error = validateCockroachTimestampSyntax(c, query, query.systemTime, false)) {
        c.report(error->code, error->range, error->message);
        continue;
      }
      const auto &type = c.model.types.get(value.sqlType);
      if (type.arrayDimensions || type.family == TypeFamily::Boolean || type.family == TypeFamily::Null)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "AS OF SYSTEM TIME requires a timestamp, interval, string or numeric value");
    }
  }
}
} // namespace navidog::sql::compiler
