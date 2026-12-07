#include "frontends.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <map>
#include <set>

namespace quesail::sql::compiler {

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
  if (statement.transaction) {
    const auto &control = *statement.transaction;
    using Action = TransactionAction;
    if (control.action == Action::Savepoint || control.action == Action::RollbackTo ||
        control.action == Action::Release || control.action == Action::SetSnapshot)
      reject("Aurora DSQL does not support savepoints or imported transaction snapshots");
    if (control.chain == TransactionEndOption::Yes || control.deferrable)
      reject("Aurora DSQL does not support AND CHAIN or transaction deferrability");
    if (control.isolation != TransactionIsolation::Default && control.isolation != TransactionIsolation::RepeatableRead)
      reject("Aurora DSQL uses REPEATABLE READ transaction isolation");
  }
  if (statement.kind == StatementKind::Truncate || statement.kind == StatementKind::LockTable || statement.trigger)
    reject("Aurora DSQL does not support this PostgreSQL table operation");
  if (!statement.ddl) return;
  const auto &ddl = *statement.ddl;
  if (ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Type)
    reject("Aurora DSQL does not support DDL for this PostgreSQL object type");
  if (ddl.temporary || ddl.unlogged || ddl.postgresPartition || ddl.postgresPartitionLink || !ddl.tablespace.empty())
    reject("Aurora DSQL manages table storage and does not support temporary, unlogged or partitioned tables or tablespaces");
  if (ddl.object == ObjectKind::Index && ddl.auroraDsqlAsync) {
    if (!ddl.indexMethod.empty() || !ddl.postgresIndexStorage.empty())
      reject("Aurora DSQL CREATE INDEX ASYNC does not accept an access method or storage parameters");
    for (const auto &key : ddl.keys)
      if (!key.collation.empty() || !key.operatorClass.empty())
        reject("Aurora DSQL CREATE INDEX ASYNC does not support key collations or operator classes");
  }
  const auto validateConstraint = [&](const auto &constraint, bool adding) {
    const bool notValid = constraint.auroraDsql && constraint.auroraDsql->notValid;
    const bool usingIndex = constraint.auroraDsql && constraint.auroraDsql->usingIndex;
    const bool deferredValidation = constraint.kind == ConstraintKind::Check || constraint.kind == ConstraintKind::ForeignKey;
    if (notValid != (adding && deferredValidation))
      reject(adding ? "Aurora DSQL requires NOT VALID when adding a CHECK or FOREIGN KEY constraint"
                    : "NOT VALID is available only when adding a CHECK or FOREIGN KEY constraint");
    if (adding && !deferredValidation && !usingIndex)
      reject("Aurora DSQL can add UNIQUE using an existing index and CHECK or FOREIGN KEY with NOT VALID");
    if (!adding && usingIndex)
      reject("UNIQUE USING INDEX requires ALTER TABLE");
    if (constraint.postgres && constraint.postgres->temporal())
      reject("Aurora DSQL does not support temporal constraints");
  };
  if (ddl.object == ObjectKind::Table) {
    const bool validating = ddl.actions.size() == 1 && ddl.actions.front().kind == AlterKind::ValidateConstraint;
    if (bool(ddl.auroraDsqlAsync) != validating || (!validating &&
        std::any_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
          return action.kind == AlterKind::ValidateConstraint;
        })))
      reject("Aurora DSQL requires ALTER TABLE ASYNC for a single VALIDATE CONSTRAINT action");
    for (const auto &constraint : ddl.constraints) validateConstraint(constraint, false);
    for (const auto &column : ddl.definitions)
      for (const auto &constraint : column.constraints)
        validateConstraint(constraint, false);
    for (const auto &action : ddl.actions) {
      if (action.constraint) validateConstraint(*action.constraint, true);
      if (action.column)
        for (const auto &constraint : action.column->constraints)
          validateConstraint(constraint, false);
    }
  }
}

std::optional<Statement> AuroraDsqlParser::dialectStatement() {
  if (!at("SET") || !at("CONSTRAINTS", 1)) return PostgreSQLParser::dialectStatement();
  take();
  take();
  Statement statement;
  statement.kind = StatementKind::Transaction;
  auto &control = statement.transaction.emplace();
  control.action = TransactionAction::SetConstraintTiming;
  if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("ALL");
  if (!eat("ALL")) {
    do {
      syntaxNode();
      auto name = qualifiedName();
      if (name.size() > 2) fail("constraint names allow at most one schema qualifier");
      control.constraintNames.push_back(std::move(name));
    } while (eat(","));
  }
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"DEFERRED", "IMMEDIATE"};
  control.constraintsDeferred = eat("DEFERRED");
  if (!*control.constraintsDeferred) expect("IMMEDIATE");
  return statement;
}

void AuroraDsqlParser::finishDialectStatement(Statement &statement) {
  if (statement.transaction && statement.transaction->action == TransactionAction::Begin)
    statement.transaction->snapshotAtBegin = true;
}

void AuroraDsqlParser::alterDialectPrefix(DdlSyntax &ddl) {
  if (ddl.object == ObjectKind::Table && eat("ASYNC")) ddl.auroraDsqlAsync = previous().range;
}

bool AuroraDsqlParser::alterDialectTableAction(const DdlSyntax &, BasicAlterAction<NamePart, QualifiedName> &action) {
  if (eat("VALIDATE")) {
    expect("CONSTRAINT");
    action.kind = AlterKind::ValidateConstraint;
    action.name = namePart();
    return true;
  }
  if (at("RENAME") && at("CONSTRAINT", 1)) {
    take();
    take();
    action.kind = AlterKind::RenameConstraint;
    action.name = namePart();
    expect("TO");
    action.newName = namePart();
    return true;
  }
  if (at("ALTER") && at("CONSTRAINT", 1)) {
    take();
    take();
    action.kind = AlterKind::SetConstraintTiming;
    action.name = namePart();
    if (at("DEFERRABLE") || (at("NOT") && at("DEFERRABLE", 1))) {
      action.auroraDsqlDeferrable = !eat("NOT");
      expect("DEFERRABLE");
    }
    if (eat("INITIALLY")) {
      action.auroraDsqlInitiallyDeferred = eat("DEFERRED");
      if (!*action.auroraDsqlInitiallyDeferred) expect("IMMEDIATE");
    }
    if (!action.auroraDsqlDeferrable && !action.auroraDsqlInitiallyDeferred)
      fail("ALTER CONSTRAINT requires a deferrability or initial timing clause");
    if (action.auroraDsqlDeferrable == false && action.auroraDsqlInitiallyDeferred == true)
      fail("a NOT DEFERRABLE constraint cannot be INITIALLY DEFERRED");
    return true;
  }
  return false;
}

bool AuroraDsqlParser::alterColumnTypeOption(BasicAlterAction<NamePart, QualifiedName> &action) {
  if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("STORAGE");
  if (!eat("STORAGE")) return false;
  action.kind = AlterKind::SetColumnStorage;
  action.auroraDsqlStorage = columnStorageMode();
  return true;
}

bool AuroraDsqlParser::customConstraintColumns(BasicConstraint<NamePart, QualifiedName> &constraint) {
  if (constraint.kind != ConstraintKind::Unique || !eat("USING")) return false;
  expect("INDEX");
  auto options = std::make_shared<BasicAuroraDsqlConstraint<NamePart>>();
  options->usingIndex = namePart();
  constraint.auroraDsql = std::move(options);
  return true;
}

void AuroraDsqlParser::customConstraintTail(BasicConstraint<NamePart, QualifiedName> &constraint) {
  if (!at("NOT") || !at("VALID", 1)) return;
  const auto begin = take().range.begin;
  take();
  auto options = constraint.auroraDsql
      ? std::make_shared<BasicAuroraDsqlConstraint<NamePart>>(*constraint.auroraDsql)
      : std::make_shared<BasicAuroraDsqlConstraint<NamePart>>();
  options->notValid = SourceRange{begin, previous().range.end};
  constraint.auroraDsql = std::move(options);
}


void AuroraDsqlParser::columnTypeOptions(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back("STORAGE");
  if (eat("STORAGE")) column.auroraDsqlStorage = columnStorageMode();
}

AuroraDsqlColumnStorage AuroraDsqlParser::columnStorageMode() {
  const auto start = previous().range.begin;
  using Mode = AuroraDsqlStorageMode;
  static constexpr std::pair<std::string_view, Mode> modes[]{
      {"PLAIN", Mode::Plain}, {"EXTERNAL", Mode::External}, {"EXTENDED", Mode::Extended},
      {"MAIN", Mode::Main}, {"DEFAULT", Mode::Default}};
  for (const auto &[keyword, mode] : modes) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back(keyword);
    if (eat(keyword)) return {mode, {start, previous().range.end}};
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
  const auto &name = type.opaqueName;
  if (name.empty()) return asciiUpper(type.flavor);
  if (name.size() > 2 || (name.size() == 2 && name.front() != "pg_catalog") ||
      canonicalIdentifier(Dialect::PostgreSQL, name.back(), false) != name.back()) return {};
  return asciiUpper(name.back());
}

bool runtimeOnlyType(const SqlType &type) {
  return type.arrayDimensions || typeName(type) == "INET";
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
  return !runtimeOnlyType(type) && type.family != TypeFamily::Interval && type.family != TypeFamily::Bytes &&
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

namespace {
using Constraint = BasicConstraint<std::string, std::vector<std::string>>;
using ConstraintMap = std::map<std::string, AuroraDsqlConstraintDefinition, std::less<>>;

std::optional<std::string> constraintName(const Constraint &constraint) {
  if (constraint.name) return constraint.name;
  if (constraint.auroraDsql) return constraint.auroraDsql->usingIndex;
  return {};
}

std::optional<Diagnostic> addConstraint(ConstraintMap &entries, bool &complete, const Constraint &constraint) {
  const auto name = constraintName(constraint);
  if (!name) {
    complete = false; // The server assigns the implicit name.
    return {};
  }
  const auto deferrable = constraint.deferrable.value_or(constraint.initiallyDeferred.value_or(false));
  const bool valid = !constraint.auroraDsql || !constraint.auroraDsql->notValid;
  if (!entries.try_emplace(*name, AuroraDsqlConstraintDefinition{*name, constraint.kind, deferrable, valid}).second)
    return Diagnostic{DiagnosticCode::DuplicateAlias, constraint.origin, "constraint name already exists: " + *name};
  return {};
}

void setConstraints(TableDefinition &table, ConstraintMap entries, bool complete) {
  auto constraints = std::make_shared<std::vector<AuroraDsqlConstraintDefinition>>();
  constraints->reserve(entries.size());
  for (auto &[name, definition] : entries) constraints->push_back(std::move(definition));
  table.auroraDsqlConstraints = std::move(constraints);
  table.auroraDsqlConstraintsComplete = complete;
}

bool allowedStorage(const SqlType &type, AuroraDsqlStorageMode mode) {
  return mode == AuroraDsqlStorageMode::Plain || mode == AuroraDsqlStorageMode::Default ||
      runtimeOnlyType(type) || !fixedLengthStorage(type);
}
} // namespace

std::optional<Diagnostic> declareAuroraDsqlConstraints(TableDefinition &table, const ModelDdl &ddl) {
  ConstraintMap entries;
  bool complete = ddl.likeTable.empty();
  for (const auto &constraint : ddl.constraints)
    if (auto error = addConstraint(entries, complete, constraint)) return error;
  for (const auto &column : ddl.definitions)
    for (const auto &constraint : column.constraints)
      if (auto error = addConstraint(entries, complete, constraint)) return error;
  setConstraints(table, std::move(entries), complete);
  return {};
}

std::optional<Diagnostic> applyAuroraDsqlTableChanges(TableDefinition &table, const ModelDdl &ddl) {
  ConstraintMap entries;
  if (table.auroraDsqlConstraints)
    for (const auto &constraint : *table.auroraDsqlConstraints)
      entries.emplace(constraint.name, constraint);
  bool complete = table.auroraDsqlConstraintsComplete;
  std::set<std::string_view> addedColumns;
  for (const auto &action : ddl.actions)
    if (action.kind == AlterKind::AddColumn && action.column) addedColumns.insert(action.column->name);
  for (const auto &action : ddl.actions) {
    if (action.kind == AlterKind::DropColumn) {
      if (action.ifExists && table.complete &&
          std::none_of(table.columns.begin(), table.columns.end(),
                       [&](const auto &column) { return column.name == action.name; })) continue;
      // A dropped column can remove CHECK, UNIQUE and FK constraints. Their full
      // dependency lists may include expressions and cascaded changes.
      complete = false;
      entries.clear();
      continue;
    }
    if (action.kind == AlterKind::SetColumnStorage && action.name && action.auroraDsqlStorage) {
      const auto &name = *action.name;
      const auto column = std::find_if(table.columns.begin(), table.columns.end(),
                                      [&](const auto &existing) { return existing.name == name; });
      if (column == table.columns.end()) {
        if (table.complete && !addedColumns.count(name))
          return Diagnostic{DiagnosticCode::UnknownColumn, action.origin, "column does not exist: " + name};
      } else if (column->sqlType && !allowedStorage(*column->sqlType, action.auroraDsqlStorage->mode)) {
        return Diagnostic{DiagnosticCode::InvalidQueryShape, action.auroraDsqlStorage->origin,
                          "Aurora DSQL fixed-length types require PLAIN storage"};
      }
      continue;
    }
    if (action.kind == AlterKind::AddConstraint && action.constraint) {
      if (table.complete)
        for (const auto &name : action.constraint->columns)
          if (!addedColumns.count(name) && std::none_of(table.columns.begin(), table.columns.end(),
                  [&](const auto &column) { return column.name == name; }))
            return Diagnostic{DiagnosticCode::UnknownColumn, action.constraint->origin,
                              "constraint column does not exist: " + name};
      if (auto error = addConstraint(entries, complete, *action.constraint)) return error;
      continue;
    }
    if (action.kind == AlterKind::AddColumn && action.column) {
      if (action.ifNotExists && std::any_of(table.columns.begin(), table.columns.end(),
          [&](const auto &column) { return column.name == action.column->name; })) continue;
      for (const auto &constraint : action.column->constraints)
        if (auto error = addConstraint(entries, complete, constraint)) return error;
      continue;
    }
    if (action.kind != AlterKind::ValidateConstraint && action.kind != AlterKind::RenameConstraint &&
        action.kind != AlterKind::SetConstraintTiming && action.kind != AlterKind::DropConstraint) continue;
    const auto &name = *action.name;
    const auto position = entries.find(name);
    if (position == entries.end()) {
      if (complete && !action.ifExists)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "constraint does not exist: " + name};
      continue;
    }
    auto &constraint = position->second;
    switch (action.kind) {
    case AlterKind::ValidateConstraint:
      if (constraint.kind != ConstraintKind::Check && constraint.kind != ConstraintKind::ForeignKey)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "only CHECK and FOREIGN KEY can be validated"};
      if (constraint.validated != true) constraint.validated.reset();
      break;
    case AlterKind::RenameConstraint: {
      const auto &newName = *action.newName;
      if (entries.find(newName) != entries.end())
        return Diagnostic{DiagnosticCode::DuplicateAlias, action.origin, "constraint name already exists: " + newName};
      auto renamed = entries.extract(position);
      renamed.key() = newName;
      renamed.mapped().name = newName;
      entries.insert(std::move(renamed));
      break;
    }
    case AlterKind::SetConstraintTiming:
      if (constraint.kind != ConstraintKind::ForeignKey)
        return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "only FOREIGN KEY timing can be altered"};
      if (action.auroraDsqlDeferrable) constraint.deferrable = *action.auroraDsqlDeferrable;
      else if (action.auroraDsqlInitiallyDeferred == true) constraint.deferrable = true;
      break;
    case AlterKind::DropConstraint:
      entries.erase(position);
      break;
    default: break;
    }
  }
  setConstraints(table, std::move(entries), complete);
  return {};
}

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
    std::map<std::string_view, SqlType> columnTypes;
    for (const auto &column : ddl.definitions)
      columnTypes.emplace(column.name, resolveDeclaredType(column.type, c.model.sourceProfile()).type);
    const auto validateConstraint = [&](const Constraint &constraint) {
      if (constraint.kind != ConstraintKind::ForeignKey &&
          (constraint.deferrable == true || constraint.initiallyDeferred == true))
        c.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                 "Aurora DSQL supports deferrability only for FOREIGN KEY constraints");
      std::set<std::string_view> columns(constraint.columns.begin(), constraint.columns.end());
      if (columns.size() != constraint.columns.size())
        c.report(DiagnosticCode::DuplicateAlias, constraint.origin, "duplicate constraint column");
      for (const auto &name : columns) {
        const auto type = columnTypes.find(name);
        if (type == columnTypes.end()) {
          if (query.kind == StatementKind::Create && ddl.likeTable.empty() && !query.source)
            c.report(DiagnosticCode::UnknownColumn, constraint.origin, "constraint column does not exist: " + std::string(name));
        } else if ((constraint.kind == ConstraintKind::Unique || constraint.kind == ConstraintKind::PrimaryKey) &&
                   !supportsIndexKey(type->second)) {
          c.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                   "type is not supported as an Aurora DSQL primary or unique key");
        }
      }
      if (constraint.auroraDsql) {
        std::set<std::string_view> selected;
        for (const auto &name : constraint.auroraDsql->deleteActionColumns) {
          if (!columns.count(name))
            c.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                     "ON DELETE action column must belong to the FOREIGN KEY: " + name);
          else if (!selected.insert(name).second)
            c.report(DiagnosticCode::DuplicateAlias, constraint.origin, "duplicate ON DELETE action column: " + name);
        }
      }
    };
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
      if (runtimeOnlyType(type))
        c.report(DiagnosticCode::InvalidQueryShape, column.type.origin,
                 "Aurora DSQL supports this type at query runtime only; it cannot be stored in a table column");
      if (column.auroraDsqlStorage && !allowedStorage(type, column.auroraDsqlStorage->mode))
        c.report(DiagnosticCode::InvalidQueryShape, column.auroraDsqlStorage->origin,
                 "Aurora DSQL fixed-length types require PLAIN storage");
    };
    for (const auto &constraint : ddl.constraints) validateConstraint(constraint);
    for (const auto &column : ddl.definitions) {
      validateColumn(column);
      for (const auto &constraint : column.constraints) validateConstraint(constraint);
    }
    for (const auto &action : ddl.actions) {
      if (action.constraint) validateConstraint(*action.constraint);
      if (action.column) {
        validateColumn(*action.column);
        for (const auto &constraint : action.column->constraints) validateConstraint(constraint);
      }
    }
  }
}

} // namespace quesail::sql::compiler
