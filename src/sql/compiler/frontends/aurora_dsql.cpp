#include "frontends.hpp"

namespace navidog::sql::compiler {

bool AuroraDsqlParser::createDialectNamespace(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Index) return false;
  if (ddl.ifNotExists || ddl.postgresIndexConcurrently)
    fail("Aurora DSQL requires INDEX ASYNC before IF NOT EXISTS or the index name",
         DiagnosticCode::UnsupportedSyntax);
  if (!eat("ASYNC"))
    fail("Aurora DSQL index creation requires ASYNC", DiagnosticCode::UnsupportedSyntax);
  ddl.auroraDsqlAsync = previous().range;
  ifNotExists(ddl);
  return false;
}

void AuroraDsqlParser::lockingRead(SelectStatement &query) {
  PostgreSQLParser::lockingRead(query);
  for (auto &lock : query.rowLocks) {
    if ((lock.strength != RowLockStrength::Update && lock.strength != RowLockStrength::KeyShare) ||
        lock.wait != RowLockWait::Wait) {
      context_.report(DiagnosticCode::UnsupportedSyntax, lock.origin,
                      "Aurora DSQL supports FOR UPDATE and FOR KEY SHARE without a wait modifier");
      throw ParseFailure{};
    }
    lock.checkAtCommit = true;
  }
}

void AuroraDsqlParser::validateDialectStatement(const Statement &statement) {
  const auto reject = [&](std::string message) {
    context_.report(DiagnosticCode::UnsupportedSyntax, statement.range, std::move(message));
    throw ParseFailure{};
  };
  if (statement.kind == StatementKind::Truncate || statement.kind == StatementKind::LockTable || statement.trigger)
    reject("Aurora DSQL does not support this PostgreSQL table operation");
  if (!statement.ddl) return;
  const auto &ddl = *statement.ddl;
  if (ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Type)
    reject("Aurora DSQL does not support DDL for this PostgreSQL object type");
  if (ddl.temporary || ddl.unlogged || ddl.postgresPartition || ddl.postgresPartitionLink || !ddl.tablespace.empty())
    reject("Aurora DSQL manages table storage and does not support temporary, unlogged or partitioned tables or tablespaces");
  if (ddl.auroraDsqlAsync) {
    if (!ddl.indexMethod.empty() || !ddl.postgresIndexStorage.empty())
      reject("Aurora DSQL CREATE INDEX ASYNC does not accept an access method or storage parameters");
    for (const auto &key : ddl.keys)
      if (!key.collation.empty() || !key.operatorClass.empty())
        reject("Aurora DSQL CREATE INDEX ASYNC does not support key collations or operator classes");
  }
}

void validateAuroraDsqlIndexes(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl || !query.ddl->auroraDsqlAsync) continue;
    for (const auto &key : query.ddl->keys) {
      const auto &expression = query.expressions.at(key.expression);
      const auto &type = c.model.types.get(expression.sqlType);
      const auto name = type.opaqueName.empty() ? asciiUpper(type.flavor) : asciiUpper(type.opaqueName.back());
      if (type.arrayDimensions || type.family == TypeFamily::Interval || type.family == TypeFamily::Bytes ||
          (type.family == TypeFamily::Time && type.timeZone == TimeZoneKind::With) ||
          name == "JSON" || name == "JSONB" || name == "INET" || name == "BYTEA")
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                 "type is not supported as an Aurora DSQL index key");
    }
  }
}

} // namespace navidog::sql::compiler
