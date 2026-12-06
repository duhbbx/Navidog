#include "frontends.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <map>
#include <set>

namespace navidog::sql::compiler {
namespace {
using Storage = YdbStorage;
using Unit = YdbTtlUnit;

std::optional<Unit> ttlUnit(std::string_view unit) {
  const auto word = asciiUpper(unit);
  if (word == "SECONDS") return Unit::Seconds;
  if (word == "MILLISECONDS") return Unit::Milliseconds;
  if (word == "MICROSECONDS") return Unit::Microseconds;
  if (word == "NANOSECONDS") return Unit::Nanoseconds;
  return {};
}

bool numericTableSetting(std::string_view name) {
  return name == "AUTO_PARTITIONING_PARTITION_SIZE_MB" ||
         name == "AUTO_PARTITIONING_MIN_PARTITIONS_COUNT" ||
         name == "AUTO_PARTITIONING_MAX_PARTITIONS_COUNT" ||
         name == "UNIFORM_PARTITIONS";
}

bool switchTableSetting(std::string_view name) {
  return name == "AUTO_PARTITIONING_BY_SIZE" || name == "AUTO_PARTITIONING_BY_LOAD" ||
         name == "KEY_BLOOM_FILTER";
}

std::optional<std::uint64_t> integer(std::string_view text) {
  std::uint64_t value = 0;
  const auto end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
  return value;
}

std::optional<std::uint64_t> durationMicros(std::string_view text) {
  if (text.empty() || text.front() != 'P') return {};
  text.remove_prefix(1);
  constexpr std::uint64_t factors[]{604800000000ULL, 86400000000ULL, 3600000000ULL,
                                    60000000ULL, 1000000ULL};
  constexpr auto maximum = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  std::uint64_t total = 0;
  bool time = false, component = false;
  std::size_t nextUnit = 0;
  while (!text.empty()) {
    if (text.front() == 'T') {
      if (time) return {};
      time = true;
      component = false;
      nextUnit = 2;
      text.remove_prefix(1);
      continue;
    }
    const auto length = text.find_first_not_of("0123456789");
    if (length == std::string_view::npos) return {};
    const auto whole = integer(text.substr(0, length));
    if (!whole) return {};
    text.remove_prefix(length);
    std::uint64_t fraction = 0;
    const bool fractional = !text.empty() && text.front() == '.';
    if (fractional) {
      text.remove_prefix(1);
      const auto digits = text.find_first_not_of("0123456789");
      if (digits == 0 || digits > 6) return {};
      fraction = *integer(text.substr(0, digits));
      for (auto i = digits; i < 6; ++i) fraction *= 10;
      text.remove_prefix(digits);
    }
    if (text.empty()) return {};
    const auto unit = time ? std::string_view("  HMS").find(text.front(), 2)
                           : std::string_view("WD").find(text.front());
    if (unit >= 5 || unit < nextUnit || (fractional && unit != 4)) return {};
    if (fraction > maximum - total || *whole > (maximum - total - fraction) / factors[unit]) return {};
    total += *whole * factors[unit] + fraction;
    nextUnit = unit + 1;
    component = true;
    text.remove_prefix(1);
  }
  return component ? std::optional(total) : std::nullopt;
}

struct NumericLiteral {
  std::string value;
  std::string_view type;
};

std::optional<NumericLiteral> numericLiteral(std::string_view raw) {
  const auto storage = asciiUpper(raw);
  std::string_view text(storage);
  int base = 10;
  std::string_view allowed = "0123456789";
  if (text.substr(0, 2) == "0X") {
    base = 16;
    allowed = "0123456789ABCDEF";
  } else if (text.substr(0, 2) == "0O") {
    base = 8;
    allowed = "01234567";
  } else if (text.substr(0, 2) == "0B") {
    base = 2;
    allowed = "01";
  }
  if (base != 10) text.remove_prefix(2);
  if (base == 10 && !text.empty() && text.back() == 'F') {
    text.remove_suffix(1);
    if (!text.empty() && text.find_first_not_of("0123456789.E+-") == std::string_view::npos)
      return NumericLiteral{std::string(text), "Float"};
    return {};
  }
  const auto split = text.find_first_not_of(allowed);
  const auto suffix = split == std::string_view::npos ? std::string_view{} : text.substr(split);
  const auto digits = text.substr(0, split);
  std::uint64_t value = 0;
  const auto end = digits.data() + digits.size();
  const auto parsed = std::from_chars(digits.data(), end, value, base);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
  std::string_view type;
  if (suffix == "T") type = "Int8";
  else if (suffix == "S") type = "Int16";
  else if (suffix == "L") type = "Int64";
  else if (suffix == "UT") type = "Uint8";
  else if (suffix == "US") type = "Uint16";
  else if (suffix == "U") type = "Uint32";
  else if (suffix == "UL") type = "Uint64";
  else if (suffix.empty()) {
    type = value <= std::numeric_limits<std::int32_t>::max() ? "Int32" :
           value <= std::numeric_limits<std::int64_t>::max() ? "Int64" : "Uint64";
  } else return {};
  return NumericLiteral{std::to_string(value), type};
}

bool comparableKey(const SqlType &type) {
  if (type.arrayDimensions || type.structured || type.family == TypeFamily::Floating ||
      type.family == TypeFamily::Decimal || type.family == TypeFamily::Numeric)
    return false;
  if (!type.opaqueName.empty()) {
    const auto name = asciiUpper(type.opaqueName.front());
    if (name == "JSON" || name == "JSONDOCUMENT" || name == "YSON") return false;
  }
  return true;
}

bool ttlType(const SqlType &type, bool explicitUnit) {
  if (type.arrayDimensions || type.structured) return false;
  if (type.family == TypeFamily::Unknown && type.opaqueName.empty()) return true;
  if (explicitUnit)
    return (type.family == TypeFamily::Integer && type.unsignedInteger == true &&
            (type.bits == 32 || type.bits == 64)) ||
           type.opaqueName == std::vector<std::string>{"DYNUMBER"};
  return type.family == TypeFamily::Date || type.family == TypeFamily::Timestamp;
}
} // namespace

std::pair<std::string, int> YdbParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 65};
  return Parser::binaryOperator();
}

void YdbParser::pagination(SelectStatement &query) {
  limitOffset(query, false, false);
}

ExprId YdbParser::specializedValue() {
  if (current().kind != TokenKind::String && current().kind != TokenKind::YdbNumber) return 0;
  auto token = take();
  std::string_view typeName = "String";
  if (token.kind == TokenKind::YdbNumber) {
    auto numeric = numericLiteral(token.value);
    if (!numeric) {
      context_.report(DiagnosticCode::LexicalError, token.range, "invalid YDB numeric literal or type suffix");
      throw ParseFailure{};
    }
    typeName = numeric->type;
    token.value = std::move(numeric->value);
  } else if (current().kind == TokenKind::Word && token.range.end == current().range.begin) {
    const auto suffix = asciiUpper(current().value);
    if (suffix == "U") typeName = "Utf8";
    else if (suffix == "J") typeName = "Json";
    else if (suffix == "Y") typeName = "Yson";
    else if (suffix != "S") fail("unsupported YDB string literal suffix");
    take();
  }
  auto type = std::make_shared<BasicTypeSpec<QualifiedName>>();
  type->name.push_back({context_.ast.intern(std::string(typeName)), false, token.range});
  Expr expression;
  expression.kind = ExprKind::TypedLiteral;
  expression.range = {token.range.begin, previous().range.end};
  expression.value = std::move(token.value);
  expression.castType = std::move(type);
  return node(std::move(expression));
}

std::optional<NativeUpsertMode> YdbParser::nativeUpsertMode() const {
  if (at("UPSERT")) return NativeUpsertMode::YdbUpsert;
  if (at("REPLACE")) return NativeUpsertMode::YdbReplace;
  return {};
}

std::optional<Statement> YdbParser::dialectStatement() {
  if (!eat("DECLARE")) return {};
  Statement statement;
  statement.kind = StatementKind::YdbDeclare;
  auto &declaration = statement.ydbDeclaration.emplace();
  declaration.origin.begin = previous().range.begin;
  if (current().kind != TokenKind::Parameter) fail("YDB DECLARE requires a dollar-prefixed parameter name");
  auto parameter = take();
  declaration.name = std::move(parameter.value);
  declaration.nameOrigin = parameter.range;
  expect("AS");
  declaration.type = typeSpec();
  declaration.optional = eat("?");
  declaration.origin.end = previous().range.end;
  return statement;
}

bool YdbParser::customAliasBoundary() const {
  return at("SET") || at("VIEW") || (at("WITH") && at("(", 1));
}

bool YdbParser::customInlineIndexAhead(std::size_t offset) const {
  return at("INDEX", offset);
}

BasicTableIndex<NamePart> YdbParser::customInlineIndex(const DdlSyntax &ddl) {
  syntaxNode();
  BasicTableIndex<NamePart> result;
  result.origin.begin = current().range.begin;
  expect("INDEX");
  result.name = namePart();
  auto options = std::make_shared<BasicYdbIndexOptions<NamePart>>();
  options->nameOrigin = result.name->range;
  if (at("LOCAL"))
    fail("YDB local indexes require a specialized index method", DiagnosticCode::UnsupportedSyntax);
  expect("GLOBAL");
  result.global = true;
  result.unique = eat("UNIQUE");
  if (eat("ASYNC")) {
    options->asynchronous = true;
    if (result.unique)
      context_.report(DiagnosticCode::UnsupportedSyntax, previous().range,
                      "YDB does not support asynchronous unique indexes");
  } else {
    eat("SYNC");
  }
  if (at("USING"))
    fail("this YDB index method requires a specialized index definition", DiagnosticCode::UnsupportedSyntax);
  expect("ON");
  expect("(");
  do {
    syntaxNode();
    if (options->keyColumns.size() >= context_.options.limits.columnsPerQuery)
      fail("YDB index key column limit exceeded", DiagnosticCode::ResourceLimit);
    if (completionNameAhead()) noteTableColumn(ddl.name);
    const auto column = namePart();
    options->keyColumns.push_back(column);
    options->keyOrigins.push_back(column.range);
  } while (eat(","));
  expect(")");
  if (eat("COVER")) {
    expect("(");
    do {
      syntaxNode();
      if (options->coveredColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("YDB index covering column limit exceeded", DiagnosticCode::ResourceLimit);
      if (completionNameAhead()) noteTableColumn(ddl.name);
      const auto column = namePart();
      options->coveredColumns.push_back(column);
      options->coveredOrigins.push_back(column.range);
    } while (eat(","));
    expect(")");
  }
  result.ydb = std::move(options);
  result.origin.end = previous().range.end;
  return result;
}

bool YdbParser::alterDialectTableAction(const DdlSyntax &, BasicAlterAction<NamePart, QualifiedName> &action) {
  if (at("RENAME") && at("COLUMN", 1)) fail("YDB does not support RENAME COLUMN");
  if (!(at("DROP") || at("RENAME")) || !at("INDEX", 1)) return false;
  const bool rename = eat("RENAME");
  if (!rename) expect("DROP");
  expect("INDEX");
  if (at("IF") && at("EXISTS", 1)) fail("YDB DROP INDEX has no IF EXISTS clause");
  action.name = namePart();
  action.kind = rename ? AlterKind::RenameIndex : AlterKind::DropIndex;
  if (rename) {
    expect("TO");
    action.newName = namePart();
  }
  return true;
}

void YdbParser::tableRevision(TableSource &source, bool rowSource) {
  if (!rowSource || !eat("VIEW")) return;
  auto &view = source.ydbIndexView.emplace();
  view.origin.begin = previous().range.begin;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"PRIMARY KEY"};
  if (eat("PRIMARY")) {
    expect("KEY");
  } else {
    view.index = namePart();
    view.nameOrigin = view.index->range;
  }
  view.origin.end = previous().range.end;
}

bool YdbParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (eat("PARTITION")) {
    auto &layout = ddl.ydbTable ? *ddl.ydbTable : ddl.ydbTable.emplace();
    if (!layout.partitions.empty()) fail("duplicate YDB partition declaration");
    expect("BY");
    expect("HASH");
    expect("(");
    do {
      syntaxNode();
      if (layout.partitions.size() >= context_.options.limits.columnsPerQuery)
        fail("YDB partition key column limit exceeded", DiagnosticCode::ResourceLimit);
      const auto column = namePart();
      layout.partitions.push_back(column);
      layout.partitionOrigins.push_back(column.range);
    } while (eat(","));
    expect(")");
    return true;
  }
  if (at("WITH") && at("(", 1)) {
    tableSettings(ddl, take().range, false);
    return true;
  }
  return false;
}

void YdbParser::validateDialectStatement(const Statement &statement) {
  if (statement.kind != StatementKind::Create || !statement.ddl) return;
  if (statement.ddl->object == ObjectKind::Index) {
    context_.report(DiagnosticCode::ExpectedToken, statement.ddl->name.front().range,
                    "YDB secondary indexes are defined within CREATE TABLE or ALTER TABLE");
    return;
  }
  if (statement.ddl->object != ObjectKind::Table) return;
  for (const auto &column : statement.ddl->definitions)
    for (const auto &constraint : column.constraints)
      if (constraint.kind == ConstraintKind::PrimaryKey)
        context_.report(DiagnosticCode::ExpectedToken, constraint.origin,
                        "YDB primary keys must be written as a table constraint");
}

bool YdbParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("(", 1) || (!at("SET") && !at("RESET"))) return false;
  const bool reset = at("RESET");
  tableSettings(ddl, take().range, reset);
  return true;
}

void YdbParser::tableSettings(DdlSyntax &ddl, SourceRange start, bool reset) {
  auto &layout = ddl.ydbTable ? *ddl.ydbTable : ddl.ydbTable.emplace();
  if (layout.settingsOrigin) fail("duplicate YDB settings clause");
  std::set<std::string> seen;
  expect("(");
  do {
    syntaxNode();
    if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier)
      fail("expected a YDB table setting");
    const auto option = take();
    const auto name = asciiUpper(option.value);
    if (!seen.insert(name).second) fail("duplicate YDB table setting: " + option.value);
    if (!reset) expect("=");
    if (name == "TTL") {
      if (reset) layout.resetTtl = true;
      else layout.ttl = ttlPolicy();
      continue;
    }
    YdbTableSetting setting;
    setting.name = std::move(name);
    setting.origin.begin = option.range.begin;
    setting.reset = reset;
    if (!reset) {
      if (setting.name == "STORE") {
        if (eat("ROW")) layout.storage = Storage::Row;
        else if (eat("COLUMN")) layout.storage = Storage::Column;
        else fail("YDB STORE requires ROW or COLUMN");
        setting.value = previous().value;
      } else if (numericTableSetting(setting.name)) {
        if (current().kind != TokenKind::Number) fail("YDB table setting requires an integer");
        const auto value = take();
        setting.value = value.value;
        setting.integer = integer(value.value);
        if (!setting.integer || *setting.integer == 0)
          context_.report(DiagnosticCode::InvalidQueryShape, value.range, "YDB partition settings require a positive integer");
      } else if (switchTableSetting(setting.name)) {
        if (eat("ENABLED")) setting.enabled = true;
        else if (eat("DISABLED")) setting.enabled = false;
        else fail("YDB table setting requires ENABLED or DISABLED");
        setting.value = previous().value;
      } else {
        const auto begin = current().range.begin;
        setting.expression = expression();
        requireScalar(setting.expression);
        setting.value = std::string(context_.source.slice({begin, previous().range.end}));
      }
    }
    setting.origin.end = previous().range.end;
    layout.settings.push_back(std::move(setting));
  } while (eat(","));
  expect(")");
  layout.settingsOrigin = SourceRange{start.begin, previous().range.end};
}

BasicYdbTtl<NamePart, QualifiedName> YdbParser::ttlPolicy() {
  BasicYdbTtl<NamePart, QualifiedName> result;
  result.origin.begin = current().range.begin;
  do {
    syntaxNode();
    BasicYdbTtlTier<QualifiedName> tier;
    tier.origin.begin = current().range.begin;
    expect("INTERVAL");
    expect("(");
    if (current().kind != TokenKind::String) fail("YDB TTL INTERVAL requires an ISO 8601 duration string");
    const auto interval = take();
    tier.duration = interval.value;
    tier.microseconds = durationMicros(tier.duration);
    if (!tier.microseconds)
      context_.report(DiagnosticCode::InvalidQueryShape, interval.range, "invalid nonnegative ISO 8601 YDB TTL duration");
    expect(")");
    if (eat("TO")) {
      expect("EXTERNAL");
      expect("DATA");
      expect("SOURCE");
      tier.externalSource = referencedName(NameCompletionKind::Table);
    } else {
      const bool deleteAction = eat("DELETE");
      if (!deleteAction && !result.tiers.empty())
        fail("YDB TTL tiers must specify DELETE or an external data source");
      if (!deleteAction && !at("ON")) fail("YDB TTL requires ON, DELETE or external storage");
    }
    tier.origin.end = previous().range.end;
    result.tiers.push_back(std::move(tier));
    if (!eat(",")) break;
    if (result.tiers.back().externalSource.empty()) fail("YDB TTL DELETE must be the last tier");
  } while (true);
  expect("ON");
  result.column = namePart();
  result.columnOrigin = result.column.range;
  if (eat("AS")) {
    const auto unit = ttlUnit(current().value);
    if (!unit || current().kind != TokenKind::Word)
      fail("unknown YDB TTL unit");
    take();
    result.unit = unit;
  }
  result.origin.end = previous().range.end;
  return result;
}

void validateYdbTable(Compilation &c, const ModelStatement &query, const TableDefinition *table) {
  if (!query.ddl || query.ddl->object != ObjectKind::Table) return;
  const auto &ddl = *query.ddl;
  const bool creating = query.kind == StatementKind::Create;
  if (!creating && !ddl.ydbTable &&
      std::none_of(ddl.actions.begin(), ddl.actions.end(), [](const auto &action) {
        return action.index && action.index->ydb;
      })) return;
  const auto *layout = ddl.ydbTable ? &*ddl.ydbTable : nullptr;
  const auto storage = layout && layout->storage ? layout->storage :
      creating ? std::optional<Storage>(Storage::Row) : std::nullopt;
  std::map<std::string_view, SqlType> columns;
  std::set<std::string_view> primary;
  std::vector<std::string_view> primaryOrder;
  const auto addKey = [&](const auto &constraint) {
    if (constraint.kind != ConstraintKind::PrimaryKey) return;
    primary.insert(constraint.columns.begin(), constraint.columns.end());
    primaryOrder.insert(primaryOrder.end(), constraint.columns.begin(), constraint.columns.end());
  };
  if (creating) {
    for (const auto &column : ddl.definitions) {
      columns.emplace(column.name, resolveDeclaredType(column.type, c.model.sourceProfile(), TypeUse::Declaration).type);
      for (const auto &constraint : column.constraints) addKey(constraint);
    }
    for (const auto &constraint : ddl.constraints) addKey(constraint);
    if (primary.empty())
      c.report(DiagnosticCode::InvalidQueryShape, query.origin, "YDB table requires a primary key");
    for (const auto &key : primary) {
      const auto found = columns.find(key);
      if (found != columns.end() && !comparableKey(found->second))
        c.report(DiagnosticCode::InvalidQueryShape, query.origin, "unsupported YDB primary key type for " + std::string(key));
    }
  } else if (table) {
    for (const auto &column : table->columns) columns.emplace(column.name, column.sqlType ? *column.sqlType : SqlType{});
    if (table->primaryKeyKnown) primary.insert(table->primaryKey.begin(), table->primaryKey.end());
  }
  std::set<std::string_view> indexNames;
  const auto checkIndex = [&](const BasicTableIndex<std::string> &index) {
    if (!index.ydb || !index.name) return;
    checkStop(c);
    const auto &options = *index.ydb;
    if (!indexNames.insert(*index.name).second)
      c.report(DiagnosticCode::InvalidQueryShape, options.nameOrigin, "duplicate YDB secondary index: " + *index.name);
    std::set<std::string_view> used;
    const auto checkColumns = [&](const auto &names, const auto &origins, bool key) {
      for (std::size_t i = 0; i < names.size(); ++i) {
        checkStop(c);
        const auto &column = names[i];
        const auto origin = origins[i];
        if (!used.insert(column).second || (!key && primary.count(column))) {
          c.report(DiagnosticCode::InvalidQueryShape, origin, "overlapping YDB index column: " + column);
          continue;
        }
        const auto found = columns.find(column);
        if (found == columns.end()) {
          if (creating ? !query.source : table && table->complete)
            c.report(DiagnosticCode::UnknownColumn, origin, "unknown YDB index column: " + column);
          continue;
        }
        const auto &type = found->second;
        if (key && type.family != TypeFamily::Decimal && type.family != TypeFamily::Numeric &&
            !comparableKey(type))
          c.report(DiagnosticCode::InvalidQueryShape, origin, "unsupported YDB secondary index key type for " + column);
      }
    };
    checkColumns(options.keyColumns, options.keyOrigins, true);
    checkColumns(options.coveredColumns, options.coveredOrigins, false);
    if (!primary.empty() && std::all_of(options.keyColumns.begin(), options.keyColumns.end(),
                                       [&](const auto &column) { return primary.count(column); }))
      c.report(DiagnosticCode::InvalidQueryShape, options.keyOrigins.front(),
               "YDB secondary index needs a key outside the table primary key");
  };
  for (const auto &index : ddl.tableIndexes) checkIndex(index);
  const BasicTableIndex<std::string> *added = nullptr;
  for (const auto &action : ddl.actions) {
    if (!action.index || !action.index->ydb) continue;
    if (added)
      c.report(DiagnosticCode::InvalidQueryShape, action.index->ydb->nameOrigin,
               "YDB ALTER TABLE adds only one index per statement");
    else
      added = &*action.index;
    checkIndex(*action.index);
  }
  if (!layout) return;
  if (!creating && layout->storage)
    c.report(DiagnosticCode::InvalidQueryShape, *layout->settingsOrigin, "YDB STORE can only be specified during table creation");
  std::set<std::string_view> seen;
  std::vector<std::string_view> partitionOrder;
  for (std::size_t i = 0; i < layout->partitions.size(); ++i) {
    checkStop(c);
    const auto &column = layout->partitions[i];
    const auto origin = layout->partitionOrigins[i];
    if (seen.insert(column).second) partitionOrder.push_back(column);
    if (!query.source && !columns.count(column))
      c.report(DiagnosticCode::UnknownColumn, origin, "unknown YDB partition column: " + column);
    else if (!primary.empty() && !primary.count(column))
      c.report(DiagnosticCode::InvalidQueryShape, origin, "YDB partition columns must form a subset of the primary key");
  }
  if (!primaryOrder.empty() && !partitionOrder.empty() && storage == Storage::Row && partitionOrder != primaryOrder)
    c.report(DiagnosticCode::InvalidQueryShape, layout->partitionOrigins.front(),
             "YDB row table partition keys must match the primary key in order");
  if (layout->ttl) {
    const auto &ttl = *layout->ttl;
    std::optional<std::uint64_t> preceding;
    for (const auto &tier : ttl.tiers) {
      if (preceding && tier.microseconds && *tier.microseconds <= *preceding)
        c.report(DiagnosticCode::InvalidQueryShape, tier.origin, "YDB TTL tier ages must be strictly increasing");
      preceding = tier.microseconds;
    }
    const auto column = columns.find(ttl.column);
    if (column == columns.end()) {
      if (creating ? !query.source : table && table->complete)
        c.report(DiagnosticCode::UnknownColumn, ttl.columnOrigin, "unknown YDB TTL column: " + ttl.column);
    } else if (!ttlType(column->second, bool(ttl.unit))) {
      c.report(DiagnosticCode::InvalidQueryShape, ttl.columnOrigin, "YDB TTL column type does not match its epoch unit");
    }
    if (storage == Storage::Row)
      for (const auto &tier : ttl.tiers)
        if (!tier.externalSource.empty())
          c.report(DiagnosticCode::InvalidQueryShape, tier.origin, "YDB eviction tiers require column storage");
  }
}

namespace {
std::vector<std::string> ydbIndexColumns(const BasicYdbIndexOptions<std::string> &index) {
  auto columns = index.keyColumns;
  columns.insert(columns.end(), index.coveredColumns.begin(), index.coveredColumns.end());
  return columns;
}
} // namespace

void declareYdbIndexes(TableDefinition &table, const ModelDdl &ddl) {
  auto indexes = std::make_shared<TableDefinition::YdbIndexes>();
  for (const auto &index : ddl.tableIndexes)
    if (index.ydb && index.name) indexes->emplace(*index.name, ydbIndexColumns(*index.ydb));
  table.ydbIndexes = std::move(indexes);
}

std::optional<Diagnostic> applyYdbIndexChanges(TableDefinition &table, const ModelDdl &ddl) {
  std::shared_ptr<TableDefinition::YdbIndexes> updated;
  const auto edit = [&]() -> TableDefinition::YdbIndexes & {
    if (!updated) updated = std::make_shared<TableDefinition::YdbIndexes>(*table.ydbIndexes);
    return *updated;
  };
  for (const auto &action : ddl.actions) {
    if (action.kind == AlterKind::DropColumn && action.name && table.primaryKeyKnown &&
        std::find(table.primaryKey.begin(), table.primaryKey.end(), *action.name) != table.primaryKey.end())
      return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "YDB cannot drop a primary key column"};
    if (!table.ydbIndexes) continue;
    const auto &indexes = updated ? *updated : *table.ydbIndexes;
    if (action.index && action.index->ydb && action.index->name) {
      const auto &name = *action.index->name;
      if (indexes.count(name))
        return Diagnostic{DiagnosticCode::InvalidQueryShape, action.index->ydb->nameOrigin,
                          "YDB secondary index already exists: " + name};
      edit().emplace(name, ydbIndexColumns(*action.index->ydb));
    } else if ((action.kind == AlterKind::DropIndex || action.kind == AlterKind::RenameIndex) && action.name) {
      const auto &name = *action.name;
      const auto current = indexes.find(name);
      if (current == indexes.end())
        return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "unknown YDB secondary index: " + name};
      if (action.kind == AlterKind::RenameIndex && action.newName) {
        if (indexes.count(*action.newName))
          return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, "YDB secondary index already exists: " + *action.newName};
        auto entry = edit().extract(name);
        entry.key() = *action.newName;
        edit().insert(std::move(entry));
      } else {
        edit().erase(name);
      }
    } else if (action.kind == AlterKind::DropColumn && action.name) {
      for (const auto &[name, columns] : indexes)
        if (std::find(columns.begin(), columns.end(), *action.name) != columns.end())
          return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin,
                            "YDB column belongs to secondary index " + name + ": " + *action.name};
    }
  }
  if (updated) table.ydbIndexes = std::move(updated);
  return {};
}

void validateYdbNumericLiterals(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    std::set<ExprId> negated;
    for (const auto &expression : query.expressions) {
      checkStop(c);
      if (expression.kind == ExprKind::Unary && expression.value == "-" && expression.operands.size() == 1)
        negated.insert(expression.operands.front());
    }
    for (ExprId id = 1; id < query.expressions.size(); ++id) {
      checkStop(c);
      const auto &expression = query.expressions.at(id);
      if (expression.kind != ExprKind::TypedLiteral) continue;
      const auto &declared = c.model.types.get(expression.sqlType);
      if (declared.family != TypeFamily::Integer || !declared.bits) continue;
      const auto magnitude = integer(expression.value);
      if (!magnitude) continue;
      const auto precision = *declared.bits - (declared.unsignedInteger == true ? 0 : 1);
      const bool allowMinimum = declared.unsignedInteger != true && negated.count(id);
      if (precision < 64 && *magnitude > (std::uint64_t{1} << precision) - (allowMinimum ? 0 : 1))
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "YDB integer literal is outside its declared type range");
    }
  }
}

} // namespace navidog::sql::compiler
