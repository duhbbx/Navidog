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

void AuroraDsqlParser::columnTypeOptions(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("STORAGE");
  if (!eat("STORAGE")) return;
  const auto start = previous().range.begin;
  using Mode = AuroraDsqlStorageMode;
  static constexpr std::pair<std::string_view, Mode> modes[]{
      {"PLAIN", Mode::Plain}, {"EXTERNAL", Mode::External}, {"EXTENDED", Mode::Extended},
      {"MAIN", Mode::Main}, {"DEFAULT", Mode::Default}};
  for (const auto &[keyword, mode] : modes) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back(keyword);
    if (eat(keyword)) {
      column.auroraDsqlStorage = AuroraDsqlColumnStorage{mode, {start, previous().range.end}};
      return;
    }
  }
  fail("expected PLAIN, EXTERNAL, EXTENDED, MAIN or DEFAULT storage mode");
}

namespace {

std::string typeName(const SqlType &type) {
  return asciiUpper(type.opaqueName.empty() ? type.flavor : type.opaqueName.back());
}

bool onlyRuntimeStorage(const SqlType &type) {
  return type.arrayDimensions || (type.opaqueName.size() <= 1 && typeName(type) == "INET") ||
      (type.opaqueName.size() == 2 && type.opaqueName.front() == "pg_catalog" && typeName(type) == "INET");
}

bool fixedLengthStorage(const SqlType &type) {
  switch (type.family) {
  case TypeFamily::Integer:
  case TypeFamily::Floating:
  case TypeFamily::Boolean:
  case TypeFamily::Date:
  case TypeFamily::Time:
  case TypeFamily::Timestamp:
  case TypeFamily::Interval:
    return true;
  default:
    return typeName(type) == "UUID";
  }
}

bool supportsIndexKey(const SqlType &type) {
  const auto name = typeName(type);
  return !onlyRuntimeStorage(type) && type.family != TypeFamily::Interval && type.family != TypeFamily::Bytes &&
      !(type.family == TypeFamily::Time && type.timeZone == TimeZoneKind::With) &&
      name != "JSON" && name != "JSONB" && name != "BYTEA";
}

} // namespace

void validateAuroraDsqlStorage(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl) continue;
    const auto &ddl = *query.ddl;
    if (ddl.object == ObjectKind::Index && ddl.auroraDsqlAsync)
      for (const auto &key : ddl.keys) {
        const auto &expression = query.expressions.at(key.expression);
        if (!supportsIndexKey(c.model.types.get(expression.sqlType)))
          c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                   "type is not supported as an Aurora DSQL index key");
      }
    if (ddl.object != ObjectKind::Table || query.kind == StatementKind::Drop) continue;
    const auto validateColumn = [&](const auto &column) {
      const auto resolved = resolveDeclaredType(column.type, c.model.sourceProfile());
      if (!resolved.error.empty()) return;
      const auto &type = resolved.type;
      if (onlyRuntimeStorage(type))
        c.report(DiagnosticCode::InvalidQueryShape, column.type.origin,
                 "Aurora DSQL supports this type at query runtime only; it cannot be stored in a table column");
      if (column.auroraDsqlStorage && fixedLengthStorage(type) && !onlyRuntimeStorage(type)) {
        const auto mode = column.auroraDsqlStorage->mode;
        if (mode != AuroraDsqlStorageMode::Plain && mode != AuroraDsqlStorageMode::Default)
          c.report(DiagnosticCode::InvalidQueryShape, column.auroraDsqlStorage->origin,
                   "Aurora DSQL fixed-length types require PLAIN storage");
      }
    };
    for (const auto &column : ddl.definitions) validateColumn(column);
    for (const auto &action : ddl.actions)
      if (action.column) validateColumn(*action.column);
  }
}

} // namespace navidog::sql::compiler
