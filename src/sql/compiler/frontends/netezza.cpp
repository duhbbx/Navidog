#include "frontends.hpp"
#include "quesail/sql/compiler/script_context.hpp"

#include <algorithm>
#include <set>

namespace quesail::sql::compiler {
namespace {

template <class ColumnSpec>
void advisoryConstraints(ColumnSpec &constraints) {
  for (auto &constraint : constraints)
    if (constraint.kind == ConstraintKind::PrimaryKey || constraint.kind == ConstraintKind::ForeignKey ||
        constraint.kind == ConstraintKind::Unique)
      constraint.notEnforced = true;
}

} // namespace

Parser::DmlGrammar NetezzaParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.updateFrom = true;
  grammar.deleteUsing = true;
  return grammar;
}

bool NetezzaParser::customAliasBoundary() const {
  return at("DISTRIBUTE") || at("ORGANIZE") || at("BACKUP") || at("DATA_VERSION_RETENTION_TIME") ||
         at("STORAGETYPE") || (at("ROW") && at("SECURITY", 1));
}

void NetezzaParser::pagination(SelectStatement &query) { limitOffset(query, false, true); }

void NetezzaParser::tableRevision(TableSource &source, bool rowSource) {
  if (!at("FOR") || !at("SYSTEM_TIME", 1)) return;
  if (!rowSource || source.query)
    fail("Netezza time travel requires a base table row source", DiagnosticCode::InvalidQueryShape);
  if (source.netezzaTimeTravel) fail("duplicate Netezza temporal clause");
  const auto begin = take().range.begin;
  expect("SYSTEM_TIME");
  auto &temporal = source.netezzaTimeTravel.emplace();
  if (eat("AS")) {
    expect("OF");
    temporal.mode = NetezzaTimeMode::AsOf;
  } else if (eat("BEFORE")) {
    temporal.mode = NetezzaTimeMode::Before;
  } else if (eat("BETWEEN")) {
    temporal.mode = NetezzaTimeMode::Between;
  } else {
    expect("FROM");
    temporal.mode = NetezzaTimeMode::FromTo;
  }

  const auto bound = [&] {
    if (at("RETENTION_START_TIMESTAMP"))
      fail("RETENTION_START_TIMESTAMP is only valid as the lower bound of AS OF, BETWEEN or FROM");
    const auto value = expression(precedence("AND") + 1);
    requireScalar(value);
    return value;
  };
  if (temporal.mode != NetezzaTimeMode::Before && eat("RETENTION_START_TIMESTAMP"))
    temporal.retentionStart = true;
  else
    temporal.lower = bound();
  if (temporal.mode == NetezzaTimeMode::Between || temporal.mode == NetezzaTimeMode::FromTo) {
    expect(temporal.mode == NetezzaTimeMode::Between ? "AND" : "TO");
    temporal.upper = bound();
  }
  temporal.origin = {begin, previous().range.end};
}

void NetezzaParser::tableRevisionAfterAlias(TableSource &source, bool rowSource) {
  tableRevision(source, rowSource);
}


ExprId NetezzaParser::postfix(ExprId value) {
  while (eat("::")) value = castType(value, context_.ast.expression(value).range.begin);
  return Parser::postfix(value);
}

bool NetezzaParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (ddl.name.empty() || ddl.name.size() > 3 || ddl.unlogged || ddl.orReplace)
    fail("Netezza expects a database, schema and table name for CREATE TABLE");
  if (eat("(")) {
    if ((current().kind == TokenKind::Word || current().kind == TokenKind::Identifier) &&
        (at(",", 1) || at(")", 1))) {
      do {
        syntaxNode();
        if (ddl.columns.size() >= context_.options.limits.columnsPerQuery)
          fail("Netezza CTAS name count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
        ddl.columns.push_back(namePart());
      } while (eat(","));
    } else {
      do {
        if (ddl.definitions.size() + ddl.constraints.size() >= context_.options.limits.columnsPerQuery)
          fail("Netezza table element count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
        if (constraintStart()) ddl.constraints.push_back(constraintSpec());
        else ddl.definitions.push_back(columnSpec());
      } while (eat(","));
    }
    expect(")");
  }

  if (eat("AS")) {
    if (!ddl.definitions.empty() || !ddl.constraints.empty())
      fail("Netezza CTAS uses column names without type declarations");
    statement.source = storeQuery(select(false, true));
  } else if (ddl.definitions.empty()) {
    fail("Netezza CREATE TABLE requires column definitions or AS SELECT");
  }

  auto &spec = ddl.netezzaTable.emplace();
  if (at("DISTRIBUTE")) placement(ddl, true);
  if (at("ORGANIZE")) placement(ddl, false);
  if (at("BACKUP")) spec.backup = backup();
  if (eat("DATA_VERSION_RETENTION_TIME")) spec.retentionDays = retention(ddl.temporary);
  if (eat("STORAGETYPE")) {
    if (current().kind != TokenKind::String) fail("Netezza STORAGETYPE requires 'BLOCK' or 'OBJECT'");
    const auto type = asciiUpper(current().value);
    if (type == "BLOCK") spec.storage = NetezzaStorage::Block;
    else if (type == "OBJECT") spec.storage = NetezzaStorage::Object;
    else fail("Netezza STORAGETYPE requires 'BLOCK' or 'OBJECT'");
    take();
  }
  if (eat("ROW")) {
    expect("SECURITY");
    spec.rowSecurity = true;
  }
  if (customAliasBoundary()) fail("duplicate or misplaced Netezza table option");
  spec.origin = {ddl.name.front().range.begin, previous().range.end};
  advisoryConstraints(ddl.constraints);
  for (auto &column : ddl.definitions) advisoryConstraints(column.constraints);
  return true;
}

void NetezzaParser::placement(DdlSyntax &ddl, bool distribution) {
  const auto start = take().range.begin;
  expect("ON");
  if (!ddl.mppLayout) {
    ddl.mppLayout.emplace();
    ddl.mppLayout->origin.begin = start;
  }
  auto &layout = *ddl.mppLayout;
  if (distribution && eat("RANDOM")) {
    layout.placement = MppPlacement::Random;
    if (at("(")) fail("Netezza random distribution does not take a key list");
  } else if (!distribution && eat("NONE")) {
    ddl.netezzaTable->organizeNone = true;
  } else {
    if (distribution) {
      layout.placement = MppPlacement::Hash;
      eat("HASH");
    }
    auto &keys = distribution ? layout.distributionColumns : layout.sortColumns;
    expect("(");
    do {
      if (keys.size() == 4)
        fail("Netezza distribution and organization accept at most four columns",
             DiagnosticCode::InvalidQueryShape);
      keys.push_back(namePart());
    } while (eat(","));
    expect(")");
  }
  layout.origin.end = previous().range.end;
}

NetezzaBackup NetezzaParser::backup() {
  expect("BACKUP");
  if (eat("ON")) return NetezzaBackup::On;
  if (eat("OFF")) return NetezzaBackup::Off;
  expect("DATA");
  expect("OFF");
  return NetezzaBackup::DataOff;
}

std::uint64_t NetezzaParser::retention(bool temporary) {
  const auto days = ddlUnsignedInteger();
  if (days > 99 || temporary)
    fail(temporary ? "Netezza temporary tables do not have historical retention" :
                     "Netezza table retention must be between 0 and 99 days", DiagnosticCode::InvalidQueryShape);
  return days;
}

bool NetezzaParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table ||
      !(at("ORGANIZE") || at("BACKUP") || at("DATA_VERSION_RETENTION_TIME"))) return false;
  auto &spec = ddl.netezzaTable.emplace();
  const auto start = current().range.begin;
  if (at("ORGANIZE")) placement(ddl, false);
  else if (at("BACKUP")) spec.backup = backup();
  else {
    expect("DATA_VERSION_RETENTION_TIME");
    spec.retentionDays = retention(false);
  }
  spec.origin = {start, previous().range.end};
  return true;
}

std::optional<Statement> NetezzaParser::dialectStatement() {
  if (at("GENERATE") && at("STATISTICS", 1)) return statistics();
  if (at("GROOM") && at("TABLE", 1)) return groom();
  return {};
}

Statement NetezzaParser::statistics() {
  Statement statement;
  statement.kind = StatementKind::NetezzaMaintenance;
  const auto start = take().range.begin;
  expect("STATISTICS");
  auto &maintenance = statement.netezzaMaintenance.emplace();
  if (eat("ON")) {
    maintenance.table = referencedName(NameCompletionKind::Table);
    if (at("(")) columnList(maintenance.columns);
  }
  maintenance.origin = {start, previous().range.end};
  return statement;
}

Statement NetezzaParser::groom() {
  Statement statement;
  statement.kind = StatementKind::NetezzaMaintenance;
  const auto start = take().range.begin;
  expect("TABLE");
  auto &maintenance = statement.netezzaMaintenance.emplace();
  maintenance.table = referencedName(NameCompletionKind::Table);
  maintenance.groom = NetezzaGroomMode::Default;
  if (eat("RECORDS")) {
    if (eat("READY")) maintenance.groom = NetezzaGroomMode::RecordsReady;
    else {
      expect("ALL");
      maintenance.groom = NetezzaGroomMode::RecordsAll;
    }
  } else if (eat("PAGES")) {
    if (eat("ALL")) maintenance.groom = NetezzaGroomMode::PagesAll;
    else {
      expect("START");
      maintenance.groom = NetezzaGroomMode::PagesStart;
    }
  } else if (eat("VERSIONS")) {
    maintenance.groom = NetezzaGroomMode::Versions;
  }
  if (eat("RECLAIM")) {
    expect("BACKUPSET");
    if (eat("NONE")) maintenance.reclaim = NetezzaReclaimMode::None;
    else if (eat("DEFAULT")) maintenance.reclaim = NetezzaReclaimMode::Default;
    else {
      const auto &token = current();
      if (token.kind != TokenKind::Number || token.value.size() != 14 ||
          token.value.find_first_not_of("0123456789") != std::string::npos)
        fail("Netezza backup set ID requires a 14-digit value");
      maintenance.reclaim = NetezzaReclaimMode::Named;
      maintenance.backupSet = take().value;
    }
  }
  maintenance.origin = {start, previous().range.end};
  return statement;
}

void NetezzaParser::validateDialectStatement(const Statement &statement) {
  if (statement.ddl && statement.ddl->object == ObjectKind::Index)
    fail("Netezza organizes tables through distribution and organization keys", DiagnosticCode::UnsupportedSyntax);
}

void validateNetezza(Compilation &c, const ModelStatement &statement, const ScriptContext &catalog) {
  if (statement.netezzaMaintenance) {
    const auto &command = *statement.netezzaMaintenance;
    if (command.table.empty()) return;
    const auto table = catalog.findTable(statement.context, command.table);
    if (!table) {
      if (catalog.tableLookupComplete(statement.context, command.table))
        c.report(DiagnosticCode::UnknownTable, command.origin, "Netezza maintenance table does not exist");
      return;
    }
    if (table->kindKnown && table->kind != ObjectKind::Table)
      c.report(DiagnosticCode::InvalidQueryShape, command.origin, "Netezza maintenance requires a base table");
    std::set<std::string> seen;
    for (const auto &column : command.columns) {
      checkStop(c);
      if (!seen.insert(column).second)
        c.report(DiagnosticCode::InvalidQueryShape, command.origin, "duplicate Netezza statistics column: " + column);
      else if (table->complete && std::none_of(table->columns.begin(), table->columns.end(),
             [&](const auto &candidate) { return catalog.columnNameEquals(candidate.name, column); }))
        c.report(DiagnosticCode::UnknownColumn, command.origin, "unknown Netezza statistics column: " + column);
    }
  }

  if (statement.kind == StatementKind::Update && statement.target && statement.target->definition) {
    const auto &keys = statement.target->definition->netezzaDistribution;
    if (keys.empty()) return;
    for (const auto &assignment : statement.assignments) {
      for (const auto id : assignment.targets) {
        checkStop(c);
        const auto &target = statement.expressions.at(id);
        if (!target.name.empty() && std::find(keys.begin(), keys.end(), target.name.back()) != keys.end())
          c.report(DiagnosticCode::InvalidQueryShape, target.origin,
                   "Netezza cannot update a column used as a distribution key");
      }
    }
  }
}


void validateNetezzaTimeTravel(Compilation &c) {
  for (const auto &query : c.model.queries) {
    for (const auto &table : query.tables) {
      checkStop(c);
      if (!table.netezzaTimeTravel) continue;
      for (const auto id : {table.netezzaTimeTravel->lower, table.netezzaTimeTravel->upper}) {
        if (!id) continue;
        const auto &bound = query.expressions.at(id);
        std::vector<ExprId> pending{id};
        while (!pending.empty()) {
          checkStop(c);
          const auto &expression = query.expressions.at(pending.back());
          pending.pop_back();
          const bool randomCall = expression.kind == ExprKind::Call && expression.name.size() == 1 &&
                                  expression.name.front() == "RANDOM";
          const bool nonconstant = expression.kind == ExprKind::Subquery || expression.kind == ExprKind::Exists ||
                                  expression.kind == ExprKind::Star || expression.query ||
                                  (expression.kind == ExprKind::Name && !expression.localSymbol) ||
                                  expression.routineVolatility == FunctionVolatility::Volatile ||
                                  expression.routineKind == RoutineKind::Aggregate ||
                                  expression.routineKind == RoutineKind::Window ||
                                  randomCall;
          if (nonconstant) {
            c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                     "Netezza time travel bounds must be row-independent timestamp expressions");
            break;
          }
          pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
        }
        const auto &type = c.model.types.get(bound.sqlType);
        if (type.arrayDimensions || (type.family != TypeFamily::Unknown && type.family != TypeFamily::Timestamp &&
            type.family != TypeFamily::Date && type.family != TypeFamily::String &&
            type.family != TypeFamily::Character && type.family != TypeFamily::VarCharacter))
          c.report(DiagnosticCode::InvalidQueryShape, bound.origin,
                   "Netezza time travel bound must be a timestamp or convertible character or date expression");
      }
    }
  }
}

} // namespace quesail::sql::compiler
