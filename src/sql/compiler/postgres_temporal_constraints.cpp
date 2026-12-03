#include "postgres_temporal_constraints.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
#include "parser.hpp"
#include <algorithm>
#include <array>
#include <iterator>

namespace navidog::sql::compiler {
std::optional<PgBuiltinRange> postgresBuiltinRange(const SqlType &type) {
  static constexpr std::string_view ranges[][2] = {
      {"int4range", "int4multirange"}, {"int8range", "int8multirange"},
      {"numrange", "nummultirange"}, {"daterange", "datemultirange"},
      {"tsrange", "tsmultirange"}, {"tstzrange", "tstzmultirange"}};
  for (std::size_t i = 0; i < std::size(ranges); ++i) {
    if (postgresNativeType(type, ranges[i][0])) return PgBuiltinRange{i, false};
    if (postgresNativeType(type, ranges[i][1])) return PgBuiltinRange{i, true};
  }
  return {};
}
bool possiblePostgresPeriodType(const SqlType &type) {
  return type.arrayDimensions == 0 && (type.family == TypeFamily::Unknown || postgresBuiltinRange(type));
}

using Constraint = BasicConstraint<std::string, std::vector<std::string>>;

bool postgresWithoutOverlaps(const Constraint &key) {
  return key.postgres && key.postgres->withoutOverlaps;
}

std::shared_ptr<const std::vector<PostgresTemporalKeyDefinition>> declaredPostgresTemporalKeys(const ModelDdl &ddl) {
  std::shared_ptr<std::vector<PostgresTemporalKeyDefinition>> keys;
  const auto append = [&](const Constraint &constraint) {
    if (!postgresWithoutOverlaps(constraint)) return;
    if (!keys) keys = std::make_shared<std::vector<PostgresTemporalKeyDefinition>>();
    keys->push_back({constraint.columns, constraint.kind == ConstraintKind::PrimaryKey,
                    constraint.deferrable.value_or(constraint.initiallyDeferred.value_or(false))});
  };
  for (const auto &constraint : ddl.constraints) append(constraint);
  for (const auto &action : ddl.actions)
    if (action.constraint) append(*action.constraint);
  return keys;
}

namespace {
bool matchingTemporalKey(const PostgresTemporalKeyDefinition &key, const std::vector<std::string> &target) {
  if (key.deferrable) return false;
  if (target.empty()) return key.primary;
  if (key.columns.size() != target.size() || key.columns.back() != target.back()) return false;
  if (key.columns == target) return true;
  std::vector<std::string_view> primary(key.columns.begin(), std::prev(key.columns.end()));
  std::vector<std::string_view> foreign(target.begin(), std::prev(target.end()));
  std::sort(primary.begin(), primary.end());
  std::sort(foreign.begin(), foreign.end());
  return primary == foreign;
}

std::optional<SqlType> columnType(const TableDefinition &table, const std::string &name) {
  const auto column = std::find_if(table.columns.begin(), table.columns.end(),
                                   [&](const auto &item) { return item.name == name; });
  if (column == table.columns.end()) return {};
  return column->sqlType ? *column->sqlType : categoryType(column->type);
}

} // namespace

void validatePostgresConstraints(Compilation &c, const ModelStatement &q, const CatalogSnapshot *catalog) {
  if (c.dialect != Dialect::PostgreSQL || c.options.extension != SqlExtension::None ||
      !q.ddl || q.ddl->object != ObjectKind::Table) return;
  const auto &ddl = *q.ddl;
  const auto creating = q.kind == StatementKind::Create;
  const auto knownTable = [&] (const std::vector<std::string> &name) -> std::optional<TableDefinition> {
    return catalog && catalog->current() ? catalog->findTable(q.context, name) : std::nullopt;
  };
  std::optional<TableDefinition> existing;
  bool lookedUp = false;
  const auto localType = [&](const std::string &name) -> std::optional<SqlType> {
    const auto written = std::find_if(ddl.definitions.begin(), ddl.definitions.end(),
                                       [&](const auto &column) { return column.name == name; });
    if (written != ddl.definitions.end()) return resolveDeclaredType(written->type, c.dialect).type;
    for (const auto &action : ddl.actions)
      if (action.kind == AlterKind::AddColumn && action.column && action.column->name == name)
        return resolveDeclaredType(action.column->type, c.dialect).type;
    if (!creating && !lookedUp) {
      existing = knownTable(ddl.name);
      lookedUp = true;
    }
    return existing ? columnType(*existing, name) : std::nullopt;
  };
  const auto error = [&](SourceRange origin, const std::string &message) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, message);
  };
  const auto check = [&](const Constraint &key) {
    checkStop(c);
    const auto &options = key.postgres;
    const bool period = options && options->period;
    const bool referencedPeriod = options && options->referencedPeriod;
    if (options && !options->includedColumns.empty() && creating && ddl.likeTable.empty())
      for (const auto &name : options->includedColumns)
        if (!localType(name) && !ddl.definitions.empty())
          c.report(DiagnosticCode::UnknownColumn, key.origin, "constraint INCLUDE column is not declared: " + name);
    if (postgresWithoutOverlaps(key)) {
      const auto origin = *options->withoutOverlaps;
      if (key.columns.size() < 2)
        error(origin, "WITHOUT OVERLAPS requires at least one equality column and a range or multirange column");
      else if (const auto type = localType(key.columns.back()); type && !possiblePostgresPeriodType(*type))
        error(origin, "WITHOUT OVERLAPS requires a range or multirange column: " + key.columns.back());
    }
    if (key.kind != ConstraintKind::ForeignKey) return;
    if ((period != referencedPeriod && !key.referencedColumns.empty()) || (referencedPeriod && !period)) {
      error(period ? *options->period : *options->referencedPeriod, "a temporal foreign key requires PERIOD on both written column lists");
      return;
    }
    if (period) {
      const auto origin = *options->period;
      if (key.columns.size() < 2 || (!key.referencedColumns.empty() && key.referencedColumns.size() < 2)) {
        error(origin, "a PERIOD foreign key requires at least one equality column");
        return;
      }
      const auto supportedAction = [](ReferenceAction action) {
        return action == ReferenceAction::None || action == ReferenceAction::NoAction;
      };
      if (!supportedAction(key.onDelete) || !supportedAction(key.onUpdate))
        error(origin, "PostgreSQL PERIOD foreign keys support only the NO ACTION referential action");
      if (const auto local = localType(key.columns.back()); local && !possiblePostgresPeriodType(*local))
        error(origin, "PERIOD requires a range or multirange column: " + key.columns.back());
    }
    // Ordinary explicit foreign keys use equality. A temporal key alone only
    // rules out an ordinary foreign key when it selects the primary key implicitly.
    if (!period && !key.referencedColumns.empty()) return;
    const bool self = creating && ddl.name == key.referencedTable;
    const auto parent = self ? std::nullopt : knownTable(key.referencedTable);
    const auto keys = self ? declaredPostgresTemporalKeys(ddl) : parent ? parent->postgresTemporalKeys : nullptr;
    const bool complete = self ? ddl.likeTable.empty() && !ddl.postgresPartitionLink
                               : parent && parent->postgresTemporalKeysComplete;
    if (!period) {
      if (keys && std::any_of(keys->begin(), keys->end(), [](const auto &candidate) { return candidate.primary; }))
        error(key.origin, "a foreign key referencing a temporal primary key implicitly requires PERIOD");
      return;
    }
    const PostgresTemporalKeyDefinition *matched = nullptr;
    if (keys) {
      const auto found = std::find_if(keys->begin(), keys->end(),
          [&](const auto &candidate) { return matchingTemporalKey(candidate, key.referencedColumns); });
      if (found != keys->end()) matched = &*found;
    }
    if (!matched && complete) {
      error(*options->period, "the referenced columns need a matching non-deferrable key with WITHOUT OVERLAPS");
      return;
    }
    const auto &referenced = matched && key.referencedColumns.empty() ? matched->columns : key.referencedColumns;
    if (referenced.empty()) return;
    if (referenced.size() != key.columns.size()) {
      error(*options->period, "foreign key local and temporal primary key column counts differ");
      return;
    }
    const auto remote = self ? localType(referenced.back())
                             : parent ? columnType(*parent, referenced.back()) : std::nullopt;
    if (!remote) return;
    const auto origin = options->referencedPeriod.value_or(*options->period);
    if (!possiblePostgresPeriodType(*remote)) {
      error(origin, "referenced PERIOD requires a range or multirange column: " + referenced.back());
      return;
    }
    const auto local = localType(key.columns.back());
    const auto sourceRange = local ? postgresBuiltinRange(*local) : std::nullopt;
    const auto targetRange = postgresBuiltinRange(*remote);
    if (sourceRange && targetRange &&
        (sourceRange->subtype != targetRange->subtype || sourceRange->multirange != targetRange->multirange))
      error(origin, "incompatible PostgreSQL PERIOD range types");
  };
  for (const auto &constraint : ddl.constraints) check(constraint);
  for (const auto &column : ddl.definitions)
    for (const auto &constraint : column.constraints) check(constraint);
  for (const auto &action : ddl.actions) {
    if (action.constraint) check(*action.constraint);
    if (action.column)
      for (const auto &constraint : action.column->constraints) check(constraint);
  }
}
} // namespace navidog::sql::compiler
