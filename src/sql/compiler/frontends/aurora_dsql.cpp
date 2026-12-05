#include "frontends.hpp"

#include <array>
#include <charconv>
#include <limits>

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

void AuroraDsqlParser::parseSequenceOptions(BasicAuroraDsqlSequence<QualifiedName> &sequence,
                                           SequenceOptions &options, bool alter, bool identity) {
  using Kind = SequenceOptionKind;
  struct Option {
    std::string_view keyword, connector;
    Kind kind, group;
    bool value;
  };
  static constexpr Option specs[]{
      {"START", "WITH", Kind::Start, Kind::Start, true},
      {"INCREMENT", "BY", Kind::Increment, Kind::Increment, true},
      {"MINVALUE", {}, Kind::Minimum, Kind::Minimum, true},
      {"MAXVALUE", {}, Kind::Maximum, Kind::Maximum, true},
      {"CACHE", {}, Kind::Cache, Kind::Cache, true},
      {"CYCLE", {}, Kind::Cycle, Kind::Cycle, false},
      {"MINVALUE", {}, Kind::NoMinimum, Kind::Minimum, false},
      {"MAXVALUE", {}, Kind::NoMaximum, Kind::Maximum, false},
      {"CYCLE", {}, Kind::NoCycle, Kind::Cycle, false},
      {"RESTART", "WITH", Kind::Restart, Kind::Restart, true},
  };
  std::array<bool, static_cast<std::size_t>(Kind::Restart) + 1> used{};
  while (true) {
    if (completionNameAhead()) {
      auto &choices = nameCompletionProbe_->keywords;
      for (const auto &item : specs) {
        if (used[static_cast<std::size_t>(item.group)] || (item.kind == Kind::Restart && !alter)) continue;
        if (item.kind == item.group) choices.emplace_back(item.keyword);
        else choices.emplace_back("NO " + std::string(item.keyword));
      }
      if (!alter && !identity && !sequence.explicitBigint) choices.emplace_back("AS BIGINT");
      if (!identity && !sequence.ownedBy) choices.emplace_back("OWNED BY");
      if (identity && sequence.identitySequenceName.empty()) choices.emplace_back("SEQUENCE NAME");
    }
    if (eat("AS")) {
      if (alter || identity || sequence.explicitBigint) fail("unexpected AS type in sequence options");
      const auto type = typeSpec();
      if (type.name.size() != 1 || type.name.front().quoted || type.arrayDimensions ||
          !type.modifiers.empty() || !type.arguments.empty())
        fail("Aurora DSQL sequence type must be BIGINT");
      const auto base = asciiUpper(context_.ast.identifier(type.name.front().identifier));
      if (base != "BIGINT" && base != "INT8") fail("Aurora DSQL sequence type must be BIGINT");
      sequence.explicitBigint = type.origin;
      continue;
    }
    if (eat("OWNED")) {
      if (identity || sequence.ownedBy) fail("unexpected OWNED BY in sequence options");
      expect("BY");
      sequence.ownedBy.emplace();
      if (!eat("NONE")) {
        *sequence.ownedBy = qualifiedName();
        if (sequence.ownedBy->size() < 2 || sequence.ownedBy->size() > 3)
          fail("OWNED BY requires a table column with an optional schema qualifier");
      }
      continue;
    }
    if (identity && eat("SEQUENCE")) {
      if (!sequence.identitySequenceName.empty()) fail("duplicate identity sequence name");
      expect("NAME");
      sequence.identitySequenceName = qualifiedName();
      if (sequence.identitySequenceName.size() > 2)
        fail("identity sequence names allow at most one schema qualifier");
      continue;
    }
    const bool negated = eat("NO");
    const auto option = std::find_if(std::begin(specs), std::end(specs), [&](const auto &item) {
      return negated == (item.kind != item.group) && at(item.keyword);
    });
    if (option == std::end(specs)) {
      if (negated) fail("expected MINVALUE, MAXVALUE or CYCLE after NO");
      break;
    }
    if (option->kind == Kind::Restart && !alter) fail("RESTART requires ALTER SEQUENCE");
    take();
    auto &seen = used[static_cast<std::size_t>(option->group)];
    if (seen) fail("duplicate sequence option");
    seen = true;
    const bool connector = !option->connector.empty() && eat(option->connector);
    const bool explicitValue = option->value && (option->kind != Kind::Restart || connector ||
        current().kind == TokenKind::Number || at("+") || at("-"));
    options.emplace_back(option->kind, explicitValue ? sequenceIntegerLiteral(true) : 0);
  }
  if (!alter && !used[static_cast<std::size_t>(Kind::Cache)] && !completionNameAhead())
    fail("Aurora DSQL requires an explicit sequence CACHE");
  if (alter && options.empty() && !sequence.ownedBy && !completionNameAhead())
    fail("ALTER SEQUENCE requires an option");
}

void AuroraDsqlParser::sequenceOptions(DdlSyntax &ddl, bool alter) {
  if (ddl.name.size() > 2) fail("sequence names allow at most one schema qualifier");
  auto sequence = std::make_shared<BasicAuroraDsqlSequence<QualifiedName>>();
  sequence->origin.begin = current().range.begin;
  parseSequenceOptions(*sequence, ddl.sequenceOptions, alter, false);
  sequence->origin.end = previous().range.end;
  ddl.auroraDsqlSequence = std::move(sequence);
}

bool AuroraDsqlParser::customIdentityOptions(BasicColumnSpec<NamePart, QualifiedName> &column) {
  auto sequence = std::make_shared<BasicAuroraDsqlSequence<QualifiedName>>();
  sequence->origin.begin = current().range.begin;
  expect("(");
  parseSequenceOptions(*sequence, sequence->identityOptions, false, true);
  expect(")");
  sequence->origin.end = previous().range.end;
  for (const auto &[kind, id] : sequence->identityOptions) {
    using Kind = SequenceOptionKind;
    if (kind == Kind::Start) column.identityStart = id;
    if (kind == Kind::Increment) column.identityIncrement = id;
    if (kind == Kind::Cycle || kind == Kind::NoCycle) column.identityCycle = kind == Kind::Cycle;
  }
  column.auroraDsqlIdentity = std::move(sequence);
  return true;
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

void validateSequenceOptions(Compilation &c, const ModelStatement &query, const SequenceOptions &options,
                             bool altering) {
  using Kind = SequenceOptionKind;
  struct Bound {
    std::int64_t value;
    SourceRange origin;
  };
  std::optional<Bound> minimum, maximum, start, restart;
  std::int64_t increment = 1;
  bool validBounds = true;
  const auto reject = [&](SourceRange origin, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  for (const auto &[kind, id] : options) {
    if (!id) continue;
    const auto &expression = query.expressions.at(id);
    const auto &literal = expression.kind == ExprKind::Unary
        ? query.expressions.at(expression.operands.front()) : expression;
    const auto text = expression.kind == ExprKind::Unary && expression.value == "-"
        ? "-" + literal.value : literal.value;
    std::int64_t value;
    const auto end = text.data() + text.size();
    const auto result = std::from_chars(text.data(), end, value);
    if (result.ec != std::errc{} || result.ptr != end) {
      reject(expression.origin, "Aurora DSQL sequence option is outside the signed BIGINT range");
      validBounds = false;
      continue;
    }
    const Bound bound{value, expression.origin};
    switch (kind) {
    case Kind::Minimum: minimum = bound; break;
    case Kind::Maximum: maximum = bound; break;
    case Kind::Start: start = bound; break;
    case Kind::Restart: restart = bound; break;
    case Kind::Increment:
      increment = value;
      if (!value) {
        reject(expression.origin, "sequence increment must not be zero");
        validBounds = false;
      }
      break;
    case Kind::Cache:
      if (value != 1 && value < 65536)
        reject(expression.origin, "Aurora DSQL sequence CACHE must be 1 or at least 65536");
      break;
    default: break;
    }
  }
  if (!validBounds) return;
  const auto min = minimum ? minimum->value : altering || increment < 0
      ? std::numeric_limits<std::int64_t>::min() : 1;
  const auto max = maximum ? maximum->value : !altering && increment < 0
      ? -1 : std::numeric_limits<std::int64_t>::max();
  if (min >= max) {
    const auto origin = maximum ? maximum->origin : minimum ? minimum->origin : query.origin;
    reject(origin, "sequence MAXVALUE must be greater than MINVALUE");
    return;
  }
  for (const auto &endpoint : {start, restart})
    if (endpoint && (endpoint->value < min || endpoint->value > max))
      reject(endpoint->origin, "sequence start or restart must be within its bounds");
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
    if (ddl.auroraDsqlSequence)
      validateSequenceOptions(c, query, ddl.sequenceOptions, query.kind == StatementKind::Alter);
    if (ddl.object != ObjectKind::Table || query.kind == StatementKind::Drop) continue;
    const auto validateColumn = [&](const auto &column) {
      const auto resolved = resolveDeclaredType(column.type, c.model.sourceProfile());
      if (!resolved.error.empty()) return;
      const auto &type = resolved.type;
      if (column.auroraDsqlIdentity) {
        if (type.family != TypeFamily::Integer || type.bits != 64 || type.arrayDimensions)
          c.report(DiagnosticCode::InvalidQueryShape, column.type.origin,
                   "Aurora DSQL identity columns require BIGINT");
        if (column.nullable == true || column.defaultValue)
          c.report(DiagnosticCode::InvalidQueryShape, column.origin,
                   "Aurora DSQL identity columns are NOT NULL and cannot have an independent DEFAULT");
        validateSequenceOptions(c, query, column.auroraDsqlIdentity->identityOptions, false);
      }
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
