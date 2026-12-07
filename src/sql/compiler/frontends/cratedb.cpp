#include "frontends.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <map>
#include <set>

namespace quesail::sql::compiler {
namespace {
using Index = CrateColumnIndexKind;
using ColumnPath = BasicCrateColumnPath<std::string>;
using TypeSpec = BasicTypeSpec<std::vector<std::string>>;
constexpr std::string_view objectKeyParameter = "error_on_unknown_object_key";
constexpr auto maxShardCount = static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max());

std::optional<std::uint64_t> unsignedValue(std::string_view text) {
  if (text.empty()) return {};
  std::uint64_t value = 0;
  const auto end = text.data() + text.size();
  const auto parsed = std::from_chars(text.data(), end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end || value > maxShardCount) return {};
  return value;
}

bool validReplicaCount(std::string_view text) {
  const auto dash = text.find('-');
  const auto first = unsignedValue(text.substr(0, dash));
  if (!first) return false;
  if (dash == std::string_view::npos) return true;
  const auto max = text.substr(dash + 1);
  if (asciiUpper(max) == "ALL") return true;
  const auto last = unsignedValue(max);
  return last && *last >= *first;
}

bool partitionType(const TypeSpec &declaration, const SqlType &type) {
  if (declaration.arrayDimensions || declaration.structured || type.family == TypeFamily::Bytes ||
      type.family == TypeFamily::Binary || type.family == TypeFamily::VarBinary)
    return false;
  if (type.opaqueName.empty()) return true;
  const auto name = asciiUpper(type.opaqueName.back());
  return name != "OBJECT" && name != "GEO_POINT" && name != "GEO_SHAPE" && name != "FLOAT_VECTOR";
}

bool fullTextType(const TypeSpec &declaration, const SqlType &type) {
  if (declaration.structured || type.flavor == "crate-object" || type.family == TypeFamily::Character || type.length) return false;
  return type.family == TypeFamily::Unknown || type.family == TypeFamily::String || type.family == TypeFamily::VarCharacter;
}

bool systemColumn(std::string_view name) {
  return name == "_id" || name == "_doc" || name == "_raw" || name == "_score" || name == "_version" ||
      name == "_seq_no" || name == "_primary_term" || name == "_fetchid" || name == "_uid";
}

using ColumnIdentity = std::pair<std::string_view, std::vector<std::string>>;
ColumnIdentity identity(const ColumnPath &path) { return {path.column, path.fields}; }
} // namespace

bool CrateDbParser::typeNameToken() const {
  return at("ARRAY") || PostgreSQLParser::typeNameToken();
}

bool CrateDbParser::objectKeySetting(std::size_t offset) const {
  if (cursor_ + offset >= tokens_.size()) return false;
  const auto &token = tokens_[cursor_ + offset];
  return (token.kind == TokenKind::Word || token.kind == TokenKind::Identifier) &&
      asciiUpper(token.value) == "ERROR_ON_UNKNOWN_OBJECT_KEY";
}

bool CrateDbParser::sessionStatementAhead() const {
  if (at("SHOW")) return objectKeySetting(1);
  if (!at("SET")) return false;
  const auto offset = at("SESSION", 1) || at("LOCAL", 1) ? 2u : 1u;
  return objectKeySetting(offset);
}

Statement CrateDbParser::sessionStatement() {
  Statement result;
  result.kind = StatementKind::PostgresRuntimeSetting;
  auto setting = std::make_shared<PgRuntimeSetting>();
  setting->crateObjectKeyPolicy.emplace();
  result.postgresRuntimeSetting = setting;
  if (eat("SHOW")) setting->action = PgSettingAction::Show;
  else {
    expect("SET");
    if (eat("LOCAL")) setting->action = PgSettingAction::SetLocal;
    else eat("SESSION");
  }
  setting->parameterOrigin = take().range;
  setting->parameter.emplace_back(objectKeyParameter);
  if (setting->action == PgSettingAction::Show) return result;
  if (!eat("TO")) expect("=");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"TRUE", "FALSE", "DEFAULT"};
  if (eat("DEFAULT")) {
    setting->values.push_back({PgSettingValueKind::Default, {}, previous().range});
    return result;
  }
  const auto &token = current();
  if (token.kind != TokenKind::Word && token.kind != TokenKind::Number && token.kind != TokenKind::String)
    fail("CrateDB expects a Boolean literal for error_on_unknown_object_key");
  const auto word = asciiUpper(token.value);
  if (token.kind == TokenKind::Number) {
    std::int64_t number = 0;
    const auto end = token.value.data() + token.value.size();
    const auto parsed = std::from_chars(token.value.data(), end, number);
    if (parsed.ec != std::errc{} || parsed.ptr != end)
      fail("CrateDB expects an integer or Boolean value for error_on_unknown_object_key");
    setting->crateObjectKeyPolicy->errorOnUnknownKey = number != 0;
  } else if (word == "TRUE" || word == "T" || word == "ON" || word == "YES" || word == "1")
    setting->crateObjectKeyPolicy->errorOnUnknownKey = true;
  else if (word == "FALSE" || word == "F" || word == "OFF" || word == "NO" || word == "0")
    setting->crateObjectKeyPolicy->errorOnUnknownKey = false;
  else
    fail("invalid Boolean value for CrateDB error_on_unknown_object_key", DiagnosticCode::InvalidQueryShape);
  const auto value = take();
  setting->values.push_back({value.kind == TokenKind::Number ? PgSettingValueKind::Number : PgSettingValueKind::Text,
                             value.value, value.range});
  return result;
}

ExprId CrateDbParser::specializedValue() {
  if (at("[")) return arrayConstructor(false);
  if (!eat("{")) return 0;
  const auto begin = previous().range.begin;
  Expr object{ExprKind::CrateObject, {begin, begin}, {}, {}, {}};
  std::set<std::string> keys;
  if (!at("}"))
    do {
      if (object.name.size() >= context_.options.limits.columnsPerQuery)
        fail("CrateDB object literal exceeds the field limit", DiagnosticCode::ResourceLimit);
      if (at("}")) fail("expected a CrateDB object key after ','");
      const auto key = namePart();
      const auto effective = canonicalIdentifier(Dialect::PostgreSQL, context_.ast.identifier(key.identifier), key.quoted);
      if (!keys.insert(effective).second) {
        context_.report(DiagnosticCode::DuplicateAlias, key.range, "duplicate CrateDB object key: " + effective);
        throw ParseFailure{};
      }
      expect("=");
      const auto value = expression();
      requireScalar(value);
      object.name.push_back(key);
      object.operands.push_back(value);
    } while (eat(","));
  expect("}");
  object.range.end = previous().range.end;
  return node(std::move(object));
}

bool CrateDbParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (!at("(") || type.name.size() != 1 || type.name.front().quoted) return false;
  const auto name = asciiUpper(context_.ast.identifier(type.name.front().identifier));
  if (name == "OBJECT") {
    expect("(");
    if (!at("DYNAMIC") && !at("STRICT") && !at("IGNORED")) fail("expected CrateDB OBJECT policy");
    type.modifiers.push_back(asciiUpper(take().value));
    expect(")");
    return true;
  }
  return wrappedArrayType(type);
}

void CrateDbParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || type.name.front().quoted) return;
  if (type.arrayDimensions > 32) fail("CrateDB array nesting limit exceeded", DiagnosticCode::ResourceLimit);
  if (asciiUpper(context_.ast.identifier(type.name.front().identifier)) != "OBJECT" || type.structured ||
      !at("AS") || !at("(", 1) || at("{", 2)) return;
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("CrateDB object nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting { std::size_t &depth; ~Nesting() { --depth; } } nesting{depth_};
  ++depth_;
  expect("AS");
  expect("(");
  auto fields = std::make_shared<BasicTypeSpec<QualifiedName>::Structured>();
  fields->kind = StructuredTypeKind::Row;
  std::set<std::string> names;
  do {
    if (fields->fields.size() >= context_.options.limits.columnsPerQuery)
      fail("CrateDB object field count exceeds the column limit", DiagnosticCode::ResourceLimit);
    const auto field = namePart();
    if (!names.insert(canonicalIdentifier(Dialect::PostgreSQL, context_.ast.identifier(field.identifier), field.quoted)).second)
      fail("duplicate CrateDB object field");
    fields->names.push_back({field});
    fields->fields.push_back(typeSpec());
  } while (eat(","));
  expect(")");
  type.structured = std::move(fields);
  type.origin.end = previous().range.end;
}

bool CrateDbParser::customAliasBoundary() const {
  return at("CLUSTERED") || at("PARTITIONED") || at("SET");
}

bool CrateDbParser::createDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object == ObjectKind::Index)
    fail("CrateDB defines indexes as part of a table");
  if (ddl.object != ObjectKind::Table) return false;
  if (ddl.temporary || ddl.unlogged || ddl.name.size() > 2)
    fail("CrateDB CREATE TABLE uses a permanent table name with at most one schema qualifier");
  if ((at("(") && at(")", 1)) || at("CLUSTERED") || at("PARTITIONED") || (at("WITH") && at("(", 1)))
    fail("CrateDB table layout clauses require a column definition list");
  return false;
}

void CrateDbParser::customConstraintTail(BasicConstraint<NamePart, QualifiedName> &constraint) {
  if (constraint.kind != ConstraintKind::PrimaryKey && constraint.kind != ConstraintKind::Check)
    fail("CrateDB supports PRIMARY KEY and CHECK table constraints");
  if (constraint.deferrable || constraint.initiallyDeferred || constraint.postgres)
    fail("CrateDB constraints do not have PostgreSQL constraint options", DiagnosticCode::UnsupportedSyntax);
}

std::optional<std::string> CrateDbParser::analyzer() {
  if (!eat("WITH")) return {};
  expect("(");
  if (current().kind == TokenKind::Identifier && current().value == "analyzer") take();
  else expect("ANALYZER");
  expect("=");
  if (current().kind == TokenKind::Word || current().kind == TokenKind::Identifier)
    fail("CrateDB analyzer names are string literals; this name is interpreted as a column", DiagnosticCode::UnknownColumn);
  if (current().kind != TokenKind::String) fail("expected a CrateDB analyzer name string");
  const auto token = take();
  expect(")");
  return token.value;
}

BasicCrateColumnPath<NamePart> CrateDbParser::columnPath() {
  syntaxNode();
  BasicCrateColumnPath<NamePart> path;
  path.column = namePart();
  path.origin = path.column.range;
  while (eat("[")) {
    if (path.fields.size() >= context_.options.limits.nesting)
      fail("CrateDB object path nesting limit exceeded", DiagnosticCode::ResourceLimit);
    if (current().kind != TokenKind::String) fail("CrateDB object paths require a quoted field key");
    path.fields.push_back(take().value);
    expect("]");
    path.origin.end = previous().range.end;
  }
  return path;
}

std::vector<BasicCrateColumnPath<NamePart>> CrateDbParser::keyColumns() {
  std::vector<BasicCrateColumnPath<NamePart>> columns;
  expect("(");
  do {
    if (columns.size() >= context_.options.limits.columnsPerQuery)
      fail("CrateDB key list exceeds the column limit", DiagnosticCode::ResourceLimit);
    columns.push_back(columnPath());
  } while (eat(","));
  expect(")");
  return columns;
}

bool CrateDbParser::customTableElement(DdlSyntax &ddl) {
  if (!at("INDEX") || !at("USING", 2)) return false;
  const auto begin = take().range.begin;
  auto &layout = ddl.crateTable ? *ddl.crateTable : ddl.crateTable.emplace();
  auto &index = layout.fullTextIndexes.emplace_back();
  index.name = namePart();
  index.nameOrigin = index.name.range;
  expect("USING");
  expect("FULLTEXT");
  index.columns = keyColumns();
  index.analyzer = analyzer();
  index.origin = {begin, previous().range.end};
  return true;
}

bool CrateDbParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (!eat("INDEX")) return false;
  const auto begin = previous().range.begin;
  if (column.crateIndex) fail("duplicate CrateDB column index");
  auto &index = column.crateIndex.emplace();
  if (!eat("OFF")) {
    expect("USING");
    if (eat("PLAIN")) index.kind = Index::Plain;
    else {
      expect("FULLTEXT");
      index.kind = Index::FullText;
      index.analyzer = analyzer();
    }
  }
  index.origin = {begin, previous().range.end};
  return true;
}

bool CrateDbParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (eat("PARTITIONED")) {
    auto &layout = ddl.crateTable ? *ddl.crateTable : ddl.crateTable.emplace();
    if (!layout.partitions.empty()) fail("duplicate CrateDB PARTITIONED BY clause");
    expect("BY");
    layout.partitions = keyColumns();
    return true;
  }
  if (eat("CLUSTERED")) {
    auto &layout = ddl.crateTable ? *ddl.crateTable : ddl.crateTable.emplace();
    if (layout.clusterOrigin) fail("duplicate CrateDB CLUSTERED clause");
    const auto begin = previous().range.begin;
    if (eat("BY")) {
      expect("(");
      layout.routing = columnPath();
      expect(")");
    }
    if (eat("INTO")) {
      layout.shards = ddlUnsignedInteger();
      if (*layout.shards == 0 || *layout.shards > maxShardCount)
        fail("CrateDB shard count must be a positive 32-bit integer", DiagnosticCode::InvalidQueryShape);
      expect("SHARDS");
    }
    layout.clusterOrigin = SourceRange{begin, previous().range.end};
    return true;
  }
  if (!at("WITH") || !at("(", 1)) return false;
  settings(ddl, take().range, false);
  return true;
}

bool CrateDbParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("(", 1) || (!at("SET") && !at("RESET"))) return false;
  const bool reset = at("RESET");
  settings(ddl, take().range, reset);
  return true;
}

void CrateDbParser::settings(DdlSyntax &ddl, SourceRange start, bool reset) {
  auto &layout = ddl.crateTable ? *ddl.crateTable : ddl.crateTable.emplace();
  if (layout.settingsOrigin) fail("duplicate CrateDB table setting clause");
  std::set<std::string> seen;
  expect("(");
  do {
    syntaxNode();
    if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier)
      fail("expected a CrateDB table setting");
    const auto option = take();
    auto &setting = layout.settings.emplace_back();
    setting.name = canonicalIdentifier(Dialect::PostgreSQL, option.value, option.kind == TokenKind::Identifier);
    setting.origin.begin = option.range.begin;
    setting.reset = reset;
    if (!seen.insert(setting.name).second) fail("duplicate CrateDB table setting: " + option.value);
    if (!reset) {
      expect("=");
      setting.expression = expression();
      requireScalar(setting.expression);
    }
    setting.origin.end = previous().range.end;
  } while (eat(","));
  expect(")");
  layout.settingsOrigin = {start.begin, previous().range.end};
}

SqlType inferCrateDbSubscript(Compilation &c, const ModelStatement &query, const ModelExpression &subscript,
                             const std::vector<SqlType> &types) {
  auto value = types.front();
  std::size_t offset = 1;
  const auto stringType = [](TypeFamily family) {
    return family == TypeFamily::String || family == TypeFamily::Character || family == TypeFamily::VarCharacter;
  };
  const auto numberType = [](TypeFamily family) {
    return family == TypeFamily::Integer || family == TypeFamily::Numeric ||
           family == TypeFamily::Decimal || family == TypeFamily::Floating;
  };
  const auto hasParameter = [&](ExprId root) {
    std::vector<ExprId> pending{root};
    while (!pending.empty()) {
      checkStop(c);
      const auto id = pending.back();
      pending.pop_back();
      const auto &part = query.expressions.at(id);
      if (part.kind == ExprKind::Parameter) return true;
      pending.insert(pending.end(), part.operands.begin(), part.operands.end());
    }
    return false;
  };
  const auto unsupported = [&](SourceRange origin, const char *message) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, message);
    return SqlType{};
  };
  for (const auto writtenAxis : subscript.value) {
    const auto axis = static_cast<SubscriptKind>(writtenAxis);
    const auto count = axis == SubscriptKind::Range ? 2u : axis == SubscriptKind::Full ? 0u : 1u;
    for (std::size_t index = 0; index < count; ++index)
      if (hasParameter(subscript.operands.at(offset + index)))
        return unsupported(query.expressions.at(subscript.operands.at(offset + index)).origin,
                           "CrateDB does not support parameters in a subscript index");

    const bool object = value.flavor == "crate-object" || value.flavor == "crate-object-literal";
    const bool known = object || value.arrayDimensions || !value.opaqueName.empty() ||
                       (value.family != TypeFamily::Unknown && value.family != TypeFamily::Null);
    if (axis != SubscriptKind::Index) {
      if (known && !value.arrayDimensions)
        return unsupported(subscript.origin, "a CrateDB slice requires an array");
      for (std::size_t index = 0; index < count; ++index) {
        const auto family = types[offset + index].family;
        if (family != TypeFamily::Unknown && family != TypeFamily::Null && !numberType(family))
          return unsupported(query.expressions.at(subscript.operands.at(offset + index)).origin,
                             "CrateDB array slice bounds require a numeric index");
      }
      offset += count;
      continue;
    }
    const auto &index = query.expressions.at(subscript.operands.at(offset));
    const auto key = types[offset++];
    if (index.kind == ExprKind::String || stringType(key.family)) {
      if (known && !object) {
        c.report(DiagnosticCode::UnknownColumn, index.origin, "CrateDB field access requires an object or array of objects");
        return {};
      }
      if (index.kind != ExprKind::String || !object) {
        value = {};
        continue;
      }
      const auto row = value.structured;
      if (row) {
        const auto found = std::find(row->names.begin(), row->names.end(), index.value);
        if (found != row->names.end()) {
          const auto dimensions = value.arrayDimensions;
          value = row->fields.at(static_cast<std::size_t>(found - row->names.begin()));
          value.arrayDimensions += dimensions;
          continue;
        }
      }
      const bool strict = std::find(value.opaqueModifiers.begin(), value.opaqueModifiers.end(), "STRICT") !=
                          value.opaqueModifiers.end();
      if (strict || (value.flavor == "crate-object-literal" && query.context.crateErrorOnUnknownObjectKey.value_or(true))) {
        c.report(DiagnosticCode::UnknownColumn, index.origin, "unknown CrateDB object field: " + index.value);
        return {};
      }
      value = {};
      continue;
    }
    if (key.family == TypeFamily::Null && value.arrayDimensions) {
      --value.arrayDimensions;
      continue;
    }
    if (!numberType(key.family)) {
      if (key.family != TypeFamily::Unknown || !key.opaqueName.empty() || key.arrayDimensions || key.structured)
        return unsupported(index.origin, "CrateDB requires a numeric array index or a text object key");
      value = {};
      continue;
    }
    if (known && !value.arrayDimensions)
      return unsupported(index.origin, "a numeric CrateDB index requires an array");
    if (value.arrayDimensions) --value.arrayDimensions;
  }
  value.nullability = Nullability::Nullable;
  return value;
}

void validateCrateTable(Compilation &c, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  if (ddl.object != ObjectKind::Table) return;
  using ModelColumn = BasicColumnSpec<std::string, std::vector<std::string>>;
  const auto profile = c.model.sourceProfile();
  const auto checkColumn = [&](const ModelColumn &column) {
    if (systemColumn(column.name))
      c.report(DiagnosticCode::InvalidQueryShape, column.origin, "CrateDB system column name is reserved: " + column.name);
    if (column.crateIndex && column.crateIndex->kind == Index::FullText &&
        !fullTextType(column.type, resolveDeclaredType(column.type, profile, TypeUse::Declaration).type))
      c.report(DiagnosticCode::InvalidQueryShape, column.crateIndex->origin, "CrateDB FULLTEXT indexes require unbounded text columns");
  };
  std::map<std::string_view, const ModelColumn *> columns;
  std::set<std::string_view> primary;
  const auto collectKey = [&](const auto &constraint) {
    if (constraint.kind == ConstraintKind::PrimaryKey)
      primary.insert(constraint.columns.begin(), constraint.columns.end());
  };
  for (const auto &column : ddl.definitions) {
    checkStop(c);
    checkColumn(column);
    columns.emplace(column.name, &column);
    for (const auto &constraint : column.constraints) collectKey(constraint);
  }
  for (const auto &action : ddl.actions)
    if (action.column) checkColumn(*action.column);
  if (!ddl.crateTable) return;
  for (const auto &constraint : ddl.constraints) collectKey(constraint);
  const auto &layout = *ddl.crateTable;
  const auto declaredColumn = [&](const ColumnPath &path) -> const ModelColumn * {
    if (systemColumn(path.column)) {
      c.report(DiagnosticCode::InvalidQueryShape, path.origin, "CrateDB system column cannot be used here: " + path.column);
      return nullptr;
    }
    const auto found = columns.find(path.column);
    if (found == columns.end()) {
      c.report(DiagnosticCode::UnknownColumn, path.origin, "unknown CrateDB column: " + path.column);
      return nullptr;
    }
    return found->second;
  };
  const auto selectType = [&](const ModelColumn &column, const ColumnPath &path) -> const TypeSpec * {
    const auto *type = &column.type;
    for (const auto &field : path.fields) {
      if (!type->structured) return nullptr;
      const auto &names = type->structured->names;
      std::size_t at = 0;
      while (at < names.size() && (names[at].empty() || names[at].front() != field)) ++at;
      if (at == names.size()) {
        c.report(DiagnosticCode::UnknownColumn, path.origin, "unknown CrateDB object field: " + field);
        return nullptr;
      }
      type = &type->structured->fields[at];
    }
    return type;
  };
  std::set<ColumnIdentity> partition;
  const auto bind = [&](const ColumnPath &path, bool isPartition) {
    const auto *column = declaredColumn(path);
    if (!column) return;
    if (!primary.empty() && (!path.fields.empty() || !primary.count(path.column)))
      c.report(DiagnosticCode::InvalidQueryShape, path.origin, "CrateDB layout column must belong to the primary key: " + path.column);
    if (isPartition)
      if (const auto *type = selectType(*column, path)) {
        const bool fullText = path.fields.empty() && column->crateIndex && column->crateIndex->kind == Index::FullText;
        if (!partitionType(*type, resolveDeclaredType(*type, profile, TypeUse::Declaration).type) || fullText)
          c.report(DiagnosticCode::InvalidQueryShape, path.origin, "unsupported CrateDB partition column type or index: " + path.column);
      }
  };
  for (const auto &path : layout.partitions) {
    checkStop(c);
    partition.insert(identity(path));
    bind(path, true);
  }
  if (layout.routing) {
    bind(*layout.routing, false);
    if (partition.count(identity(*layout.routing)))
      c.report(DiagnosticCode::InvalidQueryShape, layout.routing->origin, "CrateDB routing column cannot be a partition column");
  }
  std::set<std::string_view> indexNames;
  for (const auto &index : layout.fullTextIndexes) {
    checkStop(c);
    if (!indexNames.insert(index.name).second || columns.count(index.name) || systemColumn(index.name))
      c.report(DiagnosticCode::DuplicateAlias, index.nameOrigin, "invalid or duplicate CrateDB full-text field: " + index.name);
    std::set<ColumnIdentity> sources;
    for (const auto &path : index.columns) {
      if (!sources.insert(identity(path)).second)
        c.report(DiagnosticCode::DuplicateAlias, path.origin, "duplicate CrateDB full-text source: " + path.column);
      if (const auto *column = declaredColumn(path))
        if (const auto *type = selectType(*column, path))
          if (!fullTextType(*type, resolveDeclaredType(*type, profile, TypeUse::Declaration).type))
            c.report(DiagnosticCode::InvalidQueryShape, path.origin, "CrateDB FULLTEXT indexes require unbounded text columns");
    }
  }
  const bool creating = query.kind == StatementKind::Create;
  for (const auto &setting : layout.settings) {
    checkStop(c);
    const auto &name = setting.name;
    if (!creating && name == "number_of_routing_shards")
      c.report(DiagnosticCode::InvalidQueryShape, setting.origin, "CrateDB number_of_routing_shards is immutable");
    if (creating && name == "number_of_shards")
      c.report(DiagnosticCode::InvalidQueryShape, setting.origin, "CrateDB CREATE TABLE specifies the shard count in CLUSTERED INTO");
    if (!setting.expression) continue;
    const auto &value = query.expressions.at(setting.expression);
    if (name == "column_policy" && value.kind == ExprKind::String) {
      const auto policy = asciiUpper(value.value);
      if (policy != "DYNAMIC" && policy != "STRICT")
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "CrateDB column_policy must be dynamic or strict");
    } else if (name == "number_of_replicas") {
      if ((value.kind == ExprKind::String || value.kind == ExprKind::Number) && !validReplicaCount(value.value))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "invalid CrateDB replica count or range");
      if (value.kind == ExprKind::Unary && value.value == "-")
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "CrateDB replica count cannot be negative");
    } else if (name == "number_of_routing_shards" || name == "number_of_shards") {
      const auto *literal = &value;
      if (value.kind == ExprKind::Unary && value.value == "+" && value.operands.size() == 1)
        literal = &query.expressions.at(value.operands.front());
      if (literal->kind == ExprKind::Unary && literal->value == "-") {
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "CrateDB shard count cannot be negative");
        continue;
      }
      if (literal->kind != ExprKind::Number && literal->kind != ExprKind::String) continue;
      const auto count = unsignedValue(literal->value);
      if (!count || !*count || (creating && layout.shards && *count % *layout.shards))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                 "CrateDB shard count must be positive and routing shards must be a multiple of primary shards");
    }
  }
}
} // namespace quesail::sql::compiler
