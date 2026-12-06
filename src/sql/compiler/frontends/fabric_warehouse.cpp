#include "frontends.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <map>
#include <set>
#include <utility>

namespace navidog::sql::compiler {
namespace {
using Storage = FabricWarehouseTableStorage;

bool supportedCollation(std::string_view name) {
  const auto key = asciiUpper(name);
  return key == "LATIN1_GENERAL_100_BIN2_UTF8" ||
         key == "LATIN1_GENERAL_100_CI_AS_KS_WS_SC_UTF8" || key == "DATABASE_DEFAULT";
}

bool badFabricName(std::string_view name) {
  return name.empty() || name.back() == '.' || name.find_first_of("/\\") != name.npos;
}

bool clusteringType(const SqlType &type) {
  using Family = TypeFamily;
  switch (type.family) {
  case Family::Unknown: return type.opaqueName.empty();
  case Family::Integer: return type.bits != 1 && type.bits != 8;
  case Family::Numeric: case Family::Decimal: case Family::Floating:
  case Family::Date: case Family::Time: case Family::Timestamp: return fabricWarehousePersistable(type);
  case Family::String: case Family::Character: case Family::VarCharacter:
    return type.flavor != "max" && fabricWarehousePersistable(type);
  default: return false;
  }
}
} // namespace

void setFabricWarehouseNamePolicy(NameResolutionContext &names, const LanguageOptions &options,
                                  const CatalogSnapshot *catalog) {
  if (options.extension != SqlExtension::FabricWarehouse) return;
  names.fabricWarehouseCaseSensitive = options.sqlServerCaseSensitiveIdentifiers.value_or(
      names.fabricWarehouseCaseSensitive.value_or(!catalog || !catalog->relationNameEquals("a", "A")));
}

bool fabricWarehousePersistable(const SqlType &type) {
  using Family = TypeFamily;
  if (type.arrayDimensions || type.structured || type.nationalCharacter == true) return false;
  if (!type.collation.empty() &&
      (type.collation.size() != 1 || !supportedCollation(type.collation.front()))) return false;
  switch (type.family) {
  case Family::Unknown: return type.opaqueName.empty() ||
      (type.opaqueName.size() <= 2 && asciiUpper(type.opaqueName.back()) == "UNIQUEIDENTIFIER");
  case Family::Integer: return type.bits != 8;
  case Family::Time: case Family::Timestamp:
    return type.precision.value_or(0) <= 6 && type.timeZone != TimeZoneKind::With &&
           type.timeZone != TimeZoneKind::Local && type.flavor.empty();
  case Family::String: case Family::Character: case Family::VarCharacter:
    return type.flavor.empty() || type.flavor == "max";
  case Family::VarBinary: return type.flavor.empty() || type.flavor == "max";
  case Family::Binary: case Family::Interval: return false;
  default: return true;
  }
}

void FabricWarehouseParser::validateColumnType(const BasicTypeSpec<QualifiedName> &type) {
  const auto spelling = [&](const NamePart &part) {
    return asciiUpper(context_.ast.identifier(part.identifier));
  };
  const auto name = type.name.empty() ? std::string{} : spelling(type.name.back());
  static const std::set<std::string, std::less<>> persisted{
      "BIGINT", "BIT", "CHAR", "CHARACTER", "DATE", "DATETIME2", "DEC", "DECIMAL",
      "DOUBLE PRECISION", "FLOAT", "INT", "INTEGER", "NUMERIC", "REAL", "SMALLINT",
      "TIME", "UNIQUEIDENTIFIER", "VARBINARY", "VARCHAR"};
  const auto reject = [&](std::string message) {
    context_.report(DiagnosticCode::InvalidQueryShape, type.origin, std::move(message));
    throw ParseFailure{};
  };
  if (!persisted.count(name) || type.name.size() > 2 ||
      (type.name.size() == 2 && spelling(type.name.front()) != "SYS") ||
      !type.modifiers.empty() || type.arrayDimensions)
    reject("data type is unavailable in Fabric Warehouse table storage: " + name);
  if (name == "TIME" || name == "DATETIME2") {
    int precision = -1;
    if (type.arguments.size() == 1) {
      const auto &written = type.arguments.front().value;
      const auto end = written.data() + written.size();
      const auto parsed = std::from_chars(written.data(), end, precision);
      if (parsed.ec != std::errc{} || parsed.ptr != end) precision = -1;
    }
    if (precision < 0 || precision > 6)
      reject(name + " requires an explicit fractional precision from 0 to 6 in Fabric Warehouse tables");
  }
}

void FabricWarehouseParser::validateColumn(const BasicColumnSpec<NamePart, QualifiedName> &column, bool adding) {
  const auto reject = [&](SourceRange origin, std::string message) {
    context_.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
    throw ParseFailure{};
  };
  if (column.generated || column.defaultValue || !column.constraints.empty())
    reject(column.origin, "Fabric Warehouse column declarations do not support computed columns, defaults or inline constraints");
  if (adding && column.nullable == false)
    reject(column.nullabilityOrigin, "Fabric Warehouse ALTER TABLE ADD requires a nullable column");
  if (column.identity != IdentityKind::None) {
    if (adding || column.identity != IdentityKind::Identity || column.identityStart ||
        column.identityIncrement || column.nullable == true ||
        asciiUpper(context_.ast.identifier(column.type.name.back().identifier)) != "BIGINT")
      reject(column.origin, "Fabric Warehouse identity needs a new BIGINT IDENTITY column without seed or increment");
  }
  if (!column.collation.empty() &&
      (column.collation.size() != 1 || !supportedCollation(context_.ast.identifier(column.collation.front().identifier))))
    reject(column.collation.front().range, "collation is unavailable for Fabric Warehouse storage");
}

bool FabricWarehouseParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  const auto &name = context_.ast.identifier(ddl.name.back().identifier);
  const bool temporary = name.front() == '#';
  if (ddl.ifNotExists || ddl.orReplace || ddl.name.size() > 3 || ddl.temporary || ddl.unlogged)
    fail("Fabric Warehouse CREATE TABLE expects a table name without creation modifiers");
  if (temporary && (name.compare(0, 2, "##") == 0 || ddl.name.size() != 1))
    fail("Fabric Warehouse supports only unqualified session-scoped #temp table names");
  auto layout = std::make_shared<BasicFabricWarehouseTable<NamePart>>();
  layout->storage = temporary ? Storage::LocalTemporary : Storage::Warehouse;
  ddl.temporary = temporary;
  if (eat("(")) {
    const bool list = nameToken() && (at(",", 1) || at(")", 1));
    do {
      if (list) {
        syntaxNode();
        ddl.columns.push_back(namePart());
      } else {
        if (constraintStart()) fail("add Fabric Warehouse keys using ALTER TABLE after creation");
        ddl.definitions.push_back(columnSpec());
        validateColumn(ddl.definitions.back(), false);
      }
    } while (eat(","));
    expect(")");
  }
  if (eat("WITH")) {
    layout->options.begin = previous().range.begin;
    expect("(");
    if (temporary) {
      expect("DISTRIBUTION");
      expect("=");
      expect("ROUND_ROBIN");
      layout->storage = Storage::DistributedTemporary;
    } else {
      expect("CLUSTER");
      expect("BY");
      expect("(");
      do {
        if (layout->clusteringColumns.size() == 4)
          fail("Fabric Warehouse data clustering supports up to four columns", DiagnosticCode::InvalidQueryShape);
        auto key = namePart();
        layout->clusteringOrigins.push_back(key.range);
        layout->clusteringColumns.push_back(std::move(key));
      } while (eat(","));
      expect(")");
    }
    expect(")");
    layout->options.end = previous().range.end;
  }
  if (eat("AS")) {
    if (!ddl.definitions.empty()) fail("Fabric Warehouse CTAS infers the column types from the query");
    const auto sourceBegin = current().range.begin;
    if (!queryAhead()) fail("expected a query after AS in Fabric Warehouse CTAS");
    auto query = select(false, true);
    const auto first = std::lower_bound(context_.tokens.begin(), context_.tokens.end(), sourceBegin,
        [](const Token &token, std::size_t offset) { return token.range.begin < offset; });
    for (auto token = first; token != context_.tokens.end() && token->range.begin < previous().range.end; ++token) {
      checkStop(context_);
      if (token->kind == TokenKind::Parameter && (!token->value.empty() && token->value.front() == '@')) {
        context_.report(DiagnosticCode::InvalidQueryShape, token->range, "local variables are unavailable in Fabric Warehouse CTAS");
        throw ParseFailure{};
      }
    }
    statement.source = storeQuery(std::move(query));
  } else if (ddl.definitions.empty()) {
    fail("Fabric Warehouse CREATE TABLE requires column definitions or AS SELECT");
  }
  ddl.fabricWarehouseTable = std::move(layout);
  return true;
}

bool FabricWarehouseParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (ddl.name.size() > 3 || ddl.ifExists)
    fail("invalid Fabric Warehouse ALTER TABLE target");
  const auto begin = current().range.begin;
  const auto add = [&](auto &&read) {
    do {
      syntaxNode();
      auto &action = ddl.actions.emplace_back();
      action.origin.begin = current().range.begin;
      read(action);
      action.origin.end = previous().range.end;
    } while (eat(","));
  };
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"ADD", "DROP", "ALTER COLUMN"};
  if (eat("ADD")) {
    if (completionNameAhead())
      nameCompletionProbe_->keywords = {"CONSTRAINT", "PRIMARY KEY", "UNIQUE", "FOREIGN KEY"};
    const bool constraint = constraintStart();
    add([&](auto &action) {
      if (constraint) {
        action.kind = AlterKind::AddConstraint;
        action.constraint = constraintSpec();
      } else {
        action.kind = AlterKind::AddColumn;
        action.column = columnSpec();
        validateColumn(*action.column, true);
      }
    });
  } else if (eat("DROP")) {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"COLUMN", "CONSTRAINT"};
    auto kind = AlterKind::DropConstraint;
    add([&](auto &action) {
      if (eat("COLUMN")) kind = AlterKind::DropColumn;
      else if (eat("CONSTRAINT")) kind = AlterKind::DropConstraint;
      action.kind = kind;
      if (kind == AlterKind::DropColumn) noteTableColumn(ddl.name);
      action.name = namePart();
    });
  } else if (eat("ALTER")) {
    expect("COLUMN");
    noteTableColumn(ddl.name);
    auto &action = ddl.actions.emplace_back();
    action.kind = AlterKind::AlterType;
    action.column = columnSpec();
    validateColumn(*action.column, false);
    if (action.column->identity != IdentityKind::None)
      fail("ALTER COLUMN cannot add an identity in Fabric Warehouse");
    action.name = action.column->name;
    action.type = action.column->type;
    action.nullable = action.column->nullable;
    action.origin = {begin, previous().range.end};
  } else {
    fail("Fabric Warehouse ALTER TABLE expects ADD, DROP or ALTER COLUMN", DiagnosticCode::UnsupportedSyntax);
  }
  return true;
}

void FabricWarehouseParser::customConstraintTail(BasicConstraint<NamePart, QualifiedName> &constraint) {
  const auto key = constraint.kind;
  if (key == ConstraintKind::PrimaryKey || key == ConstraintKind::Unique) {
    if (constraint.clustering != PrimaryKeyClustering::Nonclustered || !constraint.sqlServerKeyDescending.empty())
      fail("Fabric Warehouse primary and unique keys require NONCLUSTERED without key direction");
  } else if (key == ConstraintKind::ForeignKey) {
    if (constraint.onDelete != ReferenceAction::None || constraint.onUpdate != ReferenceAction::None)
      fail("Fabric Warehouse foreign keys do not support referential actions");
  } else {
    fail("Fabric Warehouse supports primary, unique and foreign key constraints in ALTER TABLE");
  }
  expect("NOT");
  expect("ENFORCED");
  constraint.notEnforced = true;
}

void FabricWarehouseParser::selectAfterProjections(SelectStatement &query, bool embedded) {
  if (!eat("INTO")) return;
  const auto begin = previous().range.begin;
  if (embedded)
    fail("Fabric Warehouse SELECT INTO requires the outer SELECT statement", DiagnosticCode::UnsupportedSyntax);
  auto &ddl = query.ddl.emplace();
  ddl.object = ObjectKind::Table;
  ddl.name = referencedName(NameCompletionKind::Table);
  if (ddl.name.size() > 3) fail("Fabric Warehouse SELECT INTO allows up to three destination name parts");
  const auto &name = context_.ast.identifier(ddl.name.back().identifier);
  ddl.temporary = !name.empty() && name.front() == '#';
  if (ddl.temporary && (name.compare(0, 2, "##") == 0 || ddl.name.size() != 1))
    fail("Fabric Warehouse supports only unqualified session-scoped #temp table names");
  auto layout = std::make_shared<BasicFabricWarehouseTable<NamePart>>();
  layout->storage = ddl.temporary ? Storage::LocalTemporary : Storage::Warehouse;
  layout->selectInto = SourceRange{begin, previous().range.end};
  ddl.fabricWarehouseTable = std::move(layout);
}

void FabricWarehouseParser::finishDialectStatement(Statement &statement) {
  if (statement.kind != StatementKind::Select || !statement.ddl || !statement.ddl->fabricWarehouseTable ||
      !statement.ddl->fabricWarehouseTable->selectInto) return;
  auto target = std::move(statement.ddl);
  statement.ddl.reset();
  Statement result;
  result.kind = StatementKind::Create;
  result.range = statement.range;
  result.source = storeQuery(std::move(statement));
  result.ddl = std::move(target);
  statement = std::move(result);
}

namespace {
bool fabricUtcTimestamp(std::string_view time) {
  if (time.size() < 19 || time.size() > 23 || time[4] != '-' || time[7] != '-' ||
      time[10] != 'T' || time[13] != ':' || time[16] != ':') return false;
  const auto number = [&](std::size_t begin, std::size_t size) {
    int value = 0;
    for (const auto ch : time.substr(begin, size)) {
      if (ch < '0' || ch > '9') return -1;
      value = value * 10 + (ch - '0');
    }
    return value;
  };
  const int year = number(0, 4), month = number(5, 2), day = number(8, 2);
  if (year <= 0 || month < 1 || month > 12 || day < 1) return false;
  constexpr std::array monthLengths{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leap = year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  if (day > monthLengths[month - 1] + (month == 2 && leap)) return false;
  const int hour = number(11, 2), minute = number(14, 2), second = number(17, 2);
  if (hour < 0 || hour >= 24 || minute < 0 || minute >= 60 || second < 0 || second >= 60) return false;
  return time.size() == 19 || (time.size() >= 21 && time[19] == '.' && number(20, time.size() - 20) >= 0);
}
}

void FabricWarehouseParser::queryTail(SelectStatement &query) {
  SQLServerParser::queryTail(query);
  if (query.sqlServerOutput && query.sqlServerOutput->mode != SqlServerOutputMode::Browse &&
      !isSqlServerJsonOutput(query.sqlServerOutput->mode))
    fail("FOR XML is unavailable in Fabric Warehouse", DiagnosticCode::UnsupportedSyntax);
  if (!eat("OPTION")) return;
  const auto begin = previous().range.begin;
  expect("(");
  const auto offer = [&](std::string_view keyword) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back(keyword);
  };
  offer("FOR TIMESTAMP AS OF");
  expect("FOR");
  offer("TIMESTAMP AS OF");
  expect("TIMESTAMP");
  offer("AS OF");
  expect("AS");
  expect("OF");
  if (current().kind != TokenKind::String)
    fail("Fabric Warehouse FOR TIMESTAMP AS OF requires a constant UTC timestamp string");
  const auto value = take();
  if (!fabricUtcTimestamp(value.value)) {
    context_.report(DiagnosticCode::InvalidQueryShape, value.range,
                    "expected a Fabric Warehouse UTC timestamp in yyyy-MM-ddTHH:mm:ss[.fff] format");
    throw ParseFailure{};
  }
  expect(")");
  query.fabricWarehouseSnapshot = std::make_shared<const FabricWarehouseSnapshot>(
      FabricWarehouseSnapshot{value.value, {begin, previous().range.end}, value.range});
}

void FabricWarehouseParser::validateDialectStatement(const Statement &statement) {
  const auto reject = [&](SourceRange origin, std::string message) {
    context_.report(DiagnosticCode::UnsupportedSyntax, origin, std::move(message));
    throw ParseFailure{};
  };
  if (statement.kind != StatementKind::Select) {
    const auto rejectNested = [&](const auto &ctes) {
      for (const auto &item : ctes)
        if (!context_.ast.query(item.query).ctes.empty())
          reject(item.range, "Fabric Warehouse nested CTEs require a standalone SELECT");
    };
    rejectNested(statement.ctes);
    if (statement.source) rejectNested(context_.ast.query(statement.source).ctes);
  }
  if (statement.trigger) reject(statement.range, "triggers are unavailable in Fabric Warehouse");
  if (statement.sqlServerCreateStatistics && statement.sqlServerCreateStatistics->columns.size() > 1)
    reject(statement.range, "Fabric Warehouse manual statistics support one column");
  if (!statement.ddl) return;
  const auto &ddl = *statement.ddl;
  if (ddl.object == ObjectKind::View && statement.source)
    if (const auto &snapshot = context_.ast.query(statement.source).fabricWarehouseSnapshot)
      reject(snapshot->origin, "Fabric Warehouse view definitions cannot include time travel");
  if (ddl.object == ObjectKind::MaterializedView)
    reject(statement.range, "materialized views are unavailable in Fabric Warehouse");
  if (ddl.object == ObjectKind::Database || ddl.object == ObjectKind::Type)
    reject(statement.range, "this object is unavailable through Fabric Warehouse T-SQL DDL");
  if (ddl.object == ObjectKind::Table || ddl.object == ObjectKind::Schema) {
    const auto validateName = [&](const QualifiedName &name) {
      for (const auto &part : name)
        if (badFabricName(context_.ast.identifier(part.identifier)))
          reject(part.range, "Fabric Warehouse schema and table names cannot contain slash characters or end in a dot");
    };
    validateName(ddl.name);
    for (const auto &name : ddl.names) validateName(name);
  }
}

void validateFabricWarehouseTable(Compilation &c, const ModelStatement &statement, const TableDefinition *source) {
  const auto &ddl = *statement.ddl;
  const auto &layout = *ddl.fabricWarehouseTable;
  const auto key = [&](std::string_view name) {
    return statement.context.fabricWarehouseCaseSensitive == false ? asciiUpper(name) : std::string(name);
  };
  const auto begin = statement.origin;
  if (source && source->arityKnown && !ddl.columns.empty() && ddl.columns.size() != source->columns.size())
    c.report(DiagnosticCode::InvalidQueryShape, begin, "Fabric Warehouse CTAS column names do not match the source width");
  std::map<std::string, std::pair<SqlType, bool>, std::less<>> columns;
  const auto record = [&](std::string name, SqlType type, bool identity, SourceRange origin) {
    if (!name.empty() && !columns.emplace(key(name), std::pair{std::move(type), identity}).second)
      c.report(DiagnosticCode::DuplicateAlias, origin, "duplicate Fabric Warehouse column: " + name);
  };
  if (source) {
    for (std::size_t i = 0; i < source->columns.size(); ++i) {
      checkStop(c);
      const auto &column = source->columns[i];
      auto name = ddl.columns.empty() ? column.name : i < ddl.columns.size() ? ddl.columns[i] : std::string{};
      if (name.empty() && source->arityKnown && ddl.columns.empty())
        c.report(DiagnosticCode::InvalidQueryShape, begin, "Fabric Warehouse CTAS requires names for all output columns");
      const auto type = column.sqlType ? *column.sqlType : SqlType{};
      if (!fabricWarehousePersistable(type))
        c.report(DiagnosticCode::InvalidQueryShape, begin, "Fabric Warehouse CTAS cannot persist the type of column: " + name);
      record(std::move(name), type, false, begin);
    }
    for (auto i = source->columns.size(); i < ddl.columns.size(); ++i) record(ddl.columns[i], {}, false, begin);
  } else {
    bool identitySeen = false;
    for (const auto &column : ddl.definitions) {
      checkStop(c);
      const auto type = resolveDeclaredType(column.type, c.dialect, TypeUse::Declaration);
      if (!type.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, column.type.origin, type.error);
      const bool identity = column.identity != IdentityKind::None;
      if (identity && std::exchange(identitySeen, true))
        c.report(DiagnosticCode::InvalidQueryShape, column.origin, "Fabric Warehouse allows one identity column per table");
      record(column.name, type.type, identity, column.origin);
    }
  }
  std::set<std::string> seen;
  for (std::size_t i = 0; i < layout.clusteringColumns.size(); ++i) {
    const auto &written = layout.clusteringColumns[i];
    const auto origin = layout.clusteringOrigins[i];
    const auto name = key(written);
    if (!seen.insert(name).second) {
      c.report(DiagnosticCode::DuplicateAlias, origin, "duplicate Fabric Warehouse clustering column: " + written);
      continue;
    }
    const auto found = columns.find(name);
    if (found == columns.end()) {
      if (!source || source->complete || !ddl.columns.empty())
        c.report(DiagnosticCode::UnknownColumn, origin, "unknown Fabric Warehouse clustering column: " + written);
    } else if (found->second.second || !clusteringType(found->second.first)) {
      c.report(DiagnosticCode::InvalidQueryShape, origin, "column type or identity is unavailable for Fabric Warehouse data clustering");
    }
  }
}

namespace {
bool fabricTypeWidens(const SqlType &before, const SqlType &after) {
  using Family = TypeFamily;
  const auto family = before.family, target = after.family;
  if (family == Family::Unknown || target == Family::Unknown)
    return before.opaqueName.empty() || after.opaqueName.empty() || before.opaqueName == after.opaqueName;
  if (family == Family::Integer) {
    if (target == Family::Integer)
      return !before.bits || !after.bits || (*before.bits > 8 ? *after.bits >= *before.bits : *after.bits == *before.bits);
    if (before.bits != 16 && before.bits != 32) return false;
    if (target == Family::Floating) return after.bits.value_or(64) == 64;
    if (target == Family::Decimal || target == Family::Numeric)
      return after.precision.value_or(18) - after.scale.value_or(0) >= 10;
    return false;
  }
  if (family == Family::Decimal || family == Family::Numeric) {
    if (target != Family::Numeric && target != Family::Decimal) return false;
    if (!before.precision || !before.scale || !after.precision || !after.scale) return true;
    return *after.scale >= *before.scale &&
           *after.precision - *after.scale >= *before.precision - *before.scale;
  }
  if (family == Family::Floating)
    return target == family && (!before.bits || !after.bits || *after.bits >= *before.bits);
  if (family == Family::Character || family == Family::VarCharacter || family == Family::VarBinary) {
    if (family == Family::VarBinary ? target != family : target != Family::Character && target != Family::VarCharacter)
      return false;
    if (before.flavor == "max") return after.flavor == "max";
    return after.flavor == "max" || !before.length || !after.length || *after.length >= *before.length;
  }
  if (family == Family::Time || family == Family::Timestamp)
    return (target == family || (family == Family::Time && target == Family::Timestamp)) &&
           (!before.precision || !after.precision || *after.precision >= *before.precision);
  return family == target;
}
} // namespace

std::optional<Diagnostic> alterFabricWarehouseTable(TableDefinition &table, const ModelStatement &query,
                                                    const CatalogSnapshot &catalog) {
  const auto &ddl = *query.ddl;
  if (table.kindKnown && table.kind != ObjectKind::Table)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin, "Fabric Warehouse ALTER TABLE requires a table"};
  auto storage = table.fabricWarehouse ? std::make_shared<FabricWarehouseTableCatalog>(*table.fabricWarehouse)
                                       : std::make_shared<FabricWarehouseTableCatalog>();
  if (table.fabricWarehouse && storage->layout.storage == Storage::LocalTemporary)
    return Diagnostic{DiagnosticCode::InvalidQueryShape, query.origin, "only distributed Fabric Warehouse #temp tables can be altered"};
  const auto equals = [&](std::string_view a, std::string_view b) { return catalog.columnNameEquals(a, b); };
  const auto contains = [&](const auto &names, std::string_view name) {
    return std::any_of(names.begin(), names.end(), [&](const auto &candidate) { return equals(candidate, name); });
  };
  const auto findColumn = [&](auto &columns, std::string_view name) {
    return std::find_if(columns.begin(), columns.end(), [&](const auto &column) { return equals(column.name, name); });
  };
  auto &keys = storage->advisoryKeys;
  for (const auto &action : ddl.actions) {
    const auto reject = [&](std::string message, DiagnosticCode code = DiagnosticCode::InvalidQueryShape) {
      return Diagnostic{code, action.origin, std::move(message)};
    };
    const auto kind = action.kind;
    if (kind == AlterKind::AddConstraint) {
      const auto &constraint = *action.constraint;
      const auto &name = constraint.name;
      if (name && std::any_of(keys.begin(), keys.end(), [&](const auto &k) { return equals(k.name, *name); }))
        return reject("Fabric Warehouse constraint name already exists: " + *name, DiagnosticCode::DuplicateAlias);
      if (constraint.kind == ConstraintKind::PrimaryKey &&
          std::any_of(keys.begin(), keys.end(), [](const auto &k) { return k.kind == ConstraintKind::PrimaryKey; }))
        return reject("Fabric Warehouse table already has a primary key");
      std::vector<std::string> seen;
      for (const auto &column : constraint.columns) {
        if (contains(seen, column)) return reject("duplicate Fabric Warehouse key column: " + column);
        seen.push_back(column);
        const auto source = findColumn(table.columns, column);
        if (source == table.columns.end()) {
          if (table.complete) return reject("Fabric Warehouse key column not found: " + column, DiagnosticCode::UnknownColumn);
        } else if (constraint.kind == ConstraintKind::PrimaryKey && source->sqlType &&
                   source->sqlType->nullability == Nullability::Nullable) {
          return reject("Fabric Warehouse primary key requires a non-nullable column: " + column);
        }
      }
      if (!constraint.referencedTable.empty()) {
        const auto target = catalog.findTable(query.context, constraint.referencedTable);
        if (!target && catalog.tableLookupComplete(query.context, constraint.referencedTable))
          return reject("Fabric Warehouse foreign key target table not found", DiagnosticCode::UnknownTable);
        if (target) {
          if (target->kindKnown && target->kind != ObjectKind::Table)
            return reject("Fabric Warehouse foreign keys reference tables");
          for (const auto &column : constraint.referencedColumns)
            if (target->complete && findColumn(target->columns, column) == target->columns.end())
              return reject("Fabric Warehouse foreign key target column not found: " + column, DiagnosticCode::UnknownColumn);
          if (target->fabricWarehouse && target->fabricWarehouse->keysComplete) {
            const auto &targetKeys = target->fabricWarehouse->advisoryKeys;
            const auto compatible = std::any_of(targetKeys.begin(), targetKeys.end(), [&](const auto &k) {
              if (k.kind == ConstraintKind::ForeignKey) return false;
              if (constraint.referencedColumns.empty())
                return k.kind == ConstraintKind::PrimaryKey && k.columns.size() == constraint.columns.size();
              return k.columns.size() == constraint.referencedColumns.size() &&
                     std::equal(k.columns.begin(), k.columns.end(), constraint.referencedColumns.begin(), equals);
            });
            if (!compatible) return reject("Fabric Warehouse foreign key requires a matching referenced key");
          }
        }
      }
      if (keys.size() >= 1024) return reject("Fabric Warehouse key metadata exceeds the script limit", DiagnosticCode::ResourceLimit);
      keys.push_back({constraint.kind, name.value_or(std::string{}), constraint.columns,
                      constraint.referencedTable, constraint.referencedColumns});
      continue;
    }
    if (kind == AlterKind::AddColumn) {
      const auto &definition = *action.column;
      if (findColumn(table.columns, definition.name) != table.columns.end())
        return reject("Fabric Warehouse column is already declared: " + definition.name, DiagnosticCode::DuplicateAlias);
      table.columns.push_back(declaredColumn(definition, Dialect::SQLServer));
      continue;
    }
    const auto &name = *action.name;
    if (kind == AlterKind::DropConstraint) {
      const auto found = std::find_if(keys.begin(), keys.end(), [&](const auto &k) { return equals(k.name, name); });
      if (found != keys.end()) keys.erase(found);
      else if (storage->keysComplete) return reject("Fabric Warehouse constraint not found: " + name);
      continue;
    }
    const auto existing = findColumn(table.columns, name);
    if (existing == table.columns.end()) {
      if (table.complete) return reject("Fabric Warehouse column not found: " + name, DiagnosticCode::UnknownColumn);
      continue;
    }
    if (contains(storage->layout.clusteringColumns, name))
      return reject("a Fabric Warehouse data clustering column cannot be changed or dropped");
    if (kind == AlterKind::DropColumn) {
      if (std::any_of(keys.begin(), keys.end(), [&](const auto &k) { return contains(k.columns, name); }))
        return reject("remove the Fabric Warehouse constraint before dropping its column");
      if (storage->identity && equals(*storage->identity, name)) storage->identity.reset();
      table.columns.erase(existing);
    } else if (kind == AlterKind::AlterType) {
      if (storage->identity && equals(*storage->identity, name))
        return reject("a Fabric Warehouse identity column cannot be altered");
      if (action.nullable == false && !existing->nonNullKnown &&
          existing->sqlType && existing->sqlType->nullability == Nullability::Nullable)
        return reject("Fabric Warehouse cannot change an existing nullable column to NOT NULL");
      auto replacement = declaredColumn(*action.column, Dialect::SQLServer);
      if (existing->sqlType && replacement.sqlType) {
        auto type = *replacement.sqlType;
        const auto &before = *existing->sqlType;
        if (!type.collation.empty() && !before.collation.empty() && type.collation != before.collation)
          return reject("Fabric Warehouse cannot change the collation of an existing column");
        if (type.collation.empty()) type.collation = before.collation;
        if (!fabricTypeWidens(before, type)) return reject("Fabric Warehouse ALTER COLUMN requires a metadata-compatible type widening");
        if (!action.nullable) type.nullability = before.nullability;
        replacement.sqlType = std::make_shared<const SqlType>(std::move(type));
      }
      if (!action.nullable) replacement.nonNullKnown = existing->nonNullKnown;
      *existing = std::move(replacement);
    }
  }
  table.fabricWarehouse = std::move(storage);
  return {};
}
} // namespace navidog::sql::compiler
