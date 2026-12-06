#include "frontends.hpp"
#include "navidog/sql/compiler/script_context.hpp"

#include <algorithm>
#include <set>

namespace navidog::sql::compiler {
namespace {

bool positiveInt32(std::uint64_t value) {
  return value > 0 && value <= 2'147'483'647;
}

void validatePartition(Compilation &c, const TableDefinition &table, const std::string &column, SourceRange range) {
  const auto found = std::find_if(table.columns.begin(), table.columns.end(),
                                 [&](const auto &candidate) { return candidate.name == column; });
  if (found == table.columns.end()) {
    if (table.complete) c.report(DiagnosticCode::UnknownColumn, range, "VoltDB partition column does not exist: " + column);
    return;
  }
  if (!found->nonNullKnown && table.voltDb)
    c.report(DiagnosticCode::InvalidQueryShape, range, "VoltDB partition column must be declared NOT NULL");

  if (found->sqlType) {
    const auto &type = *found->sqlType;
    if (type.arrayDimensions || (type.family != TypeFamily::Unknown && type.family != TypeFamily::Integer &&
        type.family != TypeFamily::VarCharacter && type.family != TypeFamily::String &&
        type.family != TypeFamily::VarBinary && type.family != TypeFamily::Bytes))
      c.report(DiagnosticCode::InvalidQueryShape, range, "VoltDB partition column must be integral, VARCHAR, or VARBINARY");
  }
  if (!table.voltDb) return;
  for (const auto &unique : table.voltDb->keys) {
    checkStop(c);
    const auto includesPartition = std::find(unique.columns.begin(), unique.columns.end(), column) != unique.columns.end();
    if (unique.assumed && includesPartition)
      c.report(DiagnosticCode::InvalidQueryShape, range, "VoltDB ASSUMEUNIQUE must exclude the partition column");
    if (!unique.assumed && !includesPartition)
      c.report(DiagnosticCode::InvalidQueryShape, range, "VoltDB unique keys must include the partition column");
  }
}

} // namespace

std::optional<Statement> VoltDbParser::dialectStatement() {
  if (at("CREATE") && at("STREAM", 1)) return streamStatement(false);
  if (at("DROP") && at("STREAM", 1)) return streamStatement(true);
  if (at("PARTITION") && at("TABLE", 1)) return partitionStatement();
  return {};
}

bool VoltDbParser::createDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (ddl.temporary || ddl.unlogged || ddl.orReplace || ddl.name.size() != 1)
    fail("VoltDB CREATE TABLE requires a managed, unqualified table name");
  auto &spec = ddl.voltDbTable.emplace();
  const auto begin = ddl.name.front().range.begin;
  if (at("EXPORT") || at("MIGRATE")) spec.route = route(false);
  tableDefinition(ddl, false);
  if (at("USING") && at("TTL", 1)) spec.ttl = ttl();
  spec.origin = {begin, previous().range.end};
  return true;
}

bool VoltDbParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (!(at("ADD") && at("USING", 1) && at("TTL", 2)) && !(at("DROP") && at("TTL", 1)))
    return false;
  auto &spec = ddl.voltDbTable.emplace();
  const auto begin = current().range.begin;
  if (eat("ADD")) spec.ttl = ttl();
  else {
    expect("DROP");
    expect("TTL");
    spec.dropTtl = true;
  }
  spec.origin = {begin, previous().range.end};
  return true;
}

Statement VoltDbParser::streamStatement(bool drop) {
  Statement statement;
  statement.kind = drop ? StatementKind::Drop : StatementKind::Create;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  const auto begin = take().range.begin;
  expect("STREAM");
  auto &spec = ddl.voltDbTable.emplace();
  spec.stream = true;
  ddl.name.push_back(namePart());
  if (drop) {
    ifExists(ddl);
  } else {
    for (int i = 0; i < 2; ++i) {
      if (!spec.partition && at("PARTITION")) partitionColumn(spec);
      else if (!spec.route && at("EXPORT")) spec.route = route(true);
      else break;
    }
    tableDefinition(ddl, true);
  }
  spec.origin = {begin, previous().range.end};
  return statement;
}

Statement VoltDbParser::partitionStatement() {
  Statement statement;
  statement.kind = StatementKind::Alter;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  const auto begin = take().range.begin;
  expect("TABLE");
  ddl.name.push_back(namePart());
  auto &spec = ddl.voltDbTable.emplace();
  expect("ON");
  expect("COLUMN");
  spec.partition = namePart();
  spec.partitionOrigin = spec.partition->range;
  spec.origin = {begin, previous().range.end};
  return statement;
}

void VoltDbParser::partitionColumn(BasicVoltTable<NamePart> &spec) {
  expect("PARTITION");
  expect("ON");
  expect("COLUMN");
  spec.partition = namePart();
  spec.partitionOrigin = spec.partition->range;
}

void VoltDbParser::tableDefinition(DdlSyntax &ddl, bool stream) {
  expect("(");
  do {
    if (ddl.definitions.size() + ddl.constraints.size() >=
        std::min<std::size_t>(1024, context_.options.limits.columnsPerQuery))
      fail("VoltDB table column or constraint count exceeds the supported range", DiagnosticCode::ResourceLimit);
    if (at("ASSUMEUNIQUE") || (at("CONSTRAINT") && at("ASSUMEUNIQUE", 2))) {
      BasicConstraint<NamePart, QualifiedName> key;
      key.origin.begin = current().range.begin;
      if (eat("CONSTRAINT")) key.name = namePart();
      expect("ASSUMEUNIQUE");
      key.kind = ConstraintKind::Unique;
      key.voltAssumeUnique = key.notEnforced = true;
      columnList(key.columns);
      key.origin.end = previous().range.end;
      ddl.constraints.push_back(std::move(key));
    } else if (constraintStart()) {
      ddl.constraints.push_back(constraintSpec());
    } else {
      ddl.definitions.push_back(columnSpec());
    }
  } while (eat(","));
  expect(")");
  if (ddl.definitions.empty()) fail("VoltDB definitions require at least one column");
  const auto checkConstraints = [&](auto &constraints) {
    for (auto &constraint : constraints) {
      if (constraint.kind == ConstraintKind::ForeignKey)
        fail("VoltDB tables do not support FOREIGN KEY constraints");
      if (constraint.kind == ConstraintKind::Check) constraint.notEnforced = true;
    }
  };
  checkConstraints(ddl.constraints);
  for (auto &column : ddl.definitions) checkConstraints(column.constraints);
  if (stream && (!ddl.constraints.empty() || std::any_of(ddl.definitions.begin(), ddl.definitions.end(),
      [](const auto &column) { return !column.constraints.empty(); })))
    fail("VoltDB streams cannot declare keys or other table constraints");
}

bool VoltDbParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!eat("ASSUMEUNIQUE")) return false;
  auto &key = column.constraints.emplace_back();
  key.kind = ConstraintKind::Unique;
  key.voltAssumeUnique = key.notEnforced = true;
  key.origin = previous().range;
  return true;
}

bool VoltDbParser::nameToken() const {
  return current().kind != TokenKind::Identifier && Parser::nameToken();
}

bool VoltDbParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (!at("(") || type.name.size() != 1 || type.name.front().quoted) return false;
  const auto name = asciiUpper(context_.ast.identifier(type.name.front().identifier));
  if (name != "VARCHAR" && name != "VARBINARY" && name != "GEOGRAPHY") return false;
  expect("(");
  const auto length = ddlUnsignedInteger();
  type.arguments.push_back({TokenKind::Number, std::to_string(length)});
  if (name == "VARCHAR" && eat("BYTES")) type.lengthSemantics = "BYTE";
  expect(")");
  return true;
}

BasicVoltRoute<NamePart> VoltDbParser::route(bool stream) {
  BasicVoltRoute<NamePart> route;
  const auto begin = current().range.begin;
  route.migrate = eat("MIGRATE");
  if (!route.migrate) expect("EXPORT");
  expect("TO");
  route.topic = eat("TOPIC");
  if (route.topic && context_.options.nativeProductVersion && context_.options.nativeProductVersion->major < 11)
    fail("VoltDB topic export and migration require version 11 or later", DiagnosticCode::UnsupportedVersion);
  if (!route.topic) expect("TARGET");
  route.target = namePart();
  if (!stream && !route.migrate && eat("ON")) {
    std::set<VoltExportEvent> seen;
    do {
      VoltExportEvent event;
      if (eat("INSERT")) event = VoltExportEvent::Insert;
      else if (eat("DELETE")) event = VoltExportEvent::Delete;
      else if (eat("UPDATE_OLD")) event = VoltExportEvent::UpdateOld;
      else {
        expect("UPDATE_NEW");
        event = VoltExportEvent::UpdateNew;
      }
      if (!seen.insert(event).second) fail("duplicate VoltDB export event");
      route.events.push_back(event);
    } while (eat(","));
  }
  if (route.topic && eat("WITH")) {
    if (eat("KEY")) columnList(route.key);
    if (eat("VALUE")) columnList(route.value);
    if (route.key.empty() && route.value.empty()) fail("VoltDB topic WITH requires KEY or VALUE");
  }
  route.origin = {begin, previous().range.end};
  return route;
}

BasicVoltTtl<NamePart> VoltDbParser::ttl() {
  const auto begin = current().range.begin;
  expect("USING");
  expect("TTL");
  BasicVoltTtl<NamePart> spec;
  spec.value = ddlUnsignedInteger();
  if (eat("MINUTES")) spec.unit = IntervalUnit::Minute;
  else if (eat("HOURS")) spec.unit = IntervalUnit::Hour;
  else if (eat("DAYS")) spec.unit = IntervalUnit::Day;
  else eat("SECONDS");
  expect("ON");
  expect("COLUMN");
  spec.column = namePart();
  if (eat("BATCH_SIZE")) spec.batchSize = ddlUnsignedInteger();
  if (eat("MAX_FREQUENCY")) spec.maxFrequency = ddlUnsignedInteger();
  spec.origin = {begin, previous().range.end};
  return spec;
}

ExprId VoltDbParser::specializedValue() {
  if (!at("NOW") || at("(", 1)) return 0;
  const auto value = take();
  Expr expr;
  expr.kind = ExprKind::Call;
  expr.range = value.range;
  expr.name.push_back({context_.ast.intern("NOW"), false, value.range});
  return node(std::move(expr));
}

void VoltDbParser::pagination(SelectStatement &query) { limitOffset(query, false, true); }

static void validateVoltStatement(Compilation &c, const ModelStatement &statement, const ScriptContext &catalog) {
  if (statement.kind == StatementKind::Select)
    for (const auto &source : statement.tables) {
      if (source.pseudo || !source.definition || !source.definition->voltDb || !source.definition->voltDb->stream) continue;
      c.report(DiagnosticCode::InvalidQueryShape, source.sourceNameOrigin, "VoltDB streams cannot be read by SQL queries");
    }
  if (statement.target && statement.target->definition && statement.target->definition->voltDb &&
      statement.target->definition->voltDb->stream && statement.kind != StatementKind::Insert)
    c.report(DiagnosticCode::InvalidQueryShape, statement.target->sourceNameOrigin,
             "VoltDB streams only accept INSERT");
  if (!statement.ddl || !statement.ddl->voltDbTable) return;
  const auto &ddl = *statement.ddl;
  const auto &spec = *ddl.voltDbTable;
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  const auto relation = catalog.findTable(statement.context, ddl.name);
  if (statement.kind == StatementKind::Drop) {
    if (relation && relation->voltDb && relation->voltDb->stream != spec.stream)
      report(spec.origin, "VoltDB DROP STREAM and DROP TABLE target different objects");
    return;
  }
  if (statement.kind == StatementKind::Alter) {
    if (!relation && catalog.tableLookupComplete(statement.context, ddl.name))
      c.report(DiagnosticCode::UnknownTable, spec.origin, "VoltDB table does not exist");
    if (relation && relation->voltDb) {
      const auto &definition = *relation->voltDb;
      if (definition.stream) report(spec.origin, "VoltDB table changes require a table, not a stream");
      if (spec.ttl && definition.ttlPresent == true) report(spec.origin, "VoltDB table already has a TTL policy");
      if (spec.dropTtl && definition.ttlPresent == false) report(spec.origin, "VoltDB table does not have a TTL policy");
    }
    if (relation && spec.partition)
      validatePartition(c, *relation, *spec.partition, spec.partitionOrigin.value_or(spec.origin));
  }
  if (spec.ttl && (spec.ttl->value > 2'147'483'647 ||
       (spec.ttl->batchSize && !positiveInt32(*spec.ttl->batchSize)) ||
       (spec.ttl->maxFrequency && !positiveInt32(*spec.ttl->maxFrequency))))
    report(spec.ttl->origin, "VoltDB TTL requires a nonnegative 32-bit value, batch size and frequency must be positive");

  const TableDefinition *table = relation ? &*relation : nullptr;
  TableDefinition declared;
  if (statement.kind == StatementKind::Create) {
    declared.voltDb = std::make_shared<VoltDbCatalog>();
    for (const auto &column : ddl.definitions) declared.columns.push_back(declaredColumn(column, Dialect::VoltDb));
    table = &declared;
  }
  if (!table) return;
  if (statement.kind == StatementKind::Create && spec.partition)
    validatePartition(c, *table, *spec.partition, spec.partitionOrigin.value_or(spec.origin));
  if (spec.ttl) {
    const auto &ttl = *spec.ttl;
    const auto column = std::find_if(table->columns.begin(), table->columns.end(),
                                    [&](const auto &item) { return item.name == ttl.column; });
    if (column == table->columns.end()) {
      if (table->complete)
        c.report(DiagnosticCode::UnknownColumn, ttl.origin, "VoltDB TTL column does not exist: " + ttl.column);
    } else {
      const auto &product = c.options.nativeProductVersion;
      const bool legacyIntegers = product && product->major == 10 && product->minor == 1;
      const auto type = column->sqlType ? column->sqlType->family : TypeFamily::Unknown;
      const bool temporal = type == TypeFamily::Unknown || type == TypeFamily::Timestamp ||
                            (legacyIntegers && type == TypeFamily::Integer);
      if (!temporal || (table->voltDb && !column->nonNullKnown))
        report(ttl.origin, legacyIntegers ? "VoltDB 10.1 TTL requires a NOT NULL timestamp or integer" :
                                          "VoltDB TTL requires a NOT NULL TIMESTAMP");
    }
  }
  if (spec.route) {
    const auto check = [&](const auto &columns) {
      std::set<std::string> seen;
      for (const auto &name : columns) {
        checkStop(c);
        if (!seen.insert(name).second) report(spec.route->origin, "duplicate VoltDB topic mapping column: " + name);
        if (table->complete && std::none_of(table->columns.begin(), table->columns.end(),
                                           [&](const auto &column) { return column.name == name; }))
          c.report(DiagnosticCode::UnknownColumn, spec.route->origin, "VoltDB topic mapping column does not exist: " + name);
      }
    };
    check(spec.route->key);
    check(spec.route->value);
  }
}

void validateVoltDb(Compilation &c, QueryId root, const ScriptContext &catalog) {
  for (std::size_t i = root - 1; i < c.model.queries.size(); ++i) {
    checkStop(c);
    validateVoltStatement(c, c.model.at(i), catalog);
  }
}

} // namespace navidog::sql::compiler
