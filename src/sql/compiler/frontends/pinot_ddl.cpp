#include "frontends.hpp"

#include <charconv>
#include <limits>
#include <unordered_map>
#include <unordered_set>

namespace quesail::sql::compiler {
namespace {
struct ColumnType {
  std::string_view name;
  TypeFamily family;
  std::optional<int> bits = {};
  bool metric = false;
};

const ColumnType *columnType(std::string_view spelling) {
  static constexpr ColumnType types[]{
      {"INT", TypeFamily::Integer, 32, true}, {"INTEGER", TypeFamily::Integer, 32, true},
      {"LONG", TypeFamily::Integer, 64, true}, {"BIGINT", TypeFamily::Integer, 64, true},
      {"FLOAT", TypeFamily::Floating, 32, true}, {"REAL", TypeFamily::Floating, 32, true},
      {"DOUBLE", TypeFamily::Floating, 64, true}, {"DOUBLE PRECISION", TypeFamily::Floating, 64, true},
      {"DECIMAL", TypeFamily::Decimal, {}, true}, {"NUMERIC", TypeFamily::Decimal, {}, true},
      {"BIG_DECIMAL", TypeFamily::Decimal, {}, true}, {"BOOLEAN", TypeFamily::Boolean},
      {"TIMESTAMP", TypeFamily::Timestamp}, {"CHAR", TypeFamily::String}, {"VARCHAR", TypeFamily::String},
      {"STRING", TypeFamily::String}, {"BINARY", TypeFamily::Bytes, {}, true},
      {"VARBINARY", TypeFamily::Bytes, {}, true}, {"BYTES", TypeFamily::Bytes, {}, true},
      {"JSON", TypeFamily::Unknown}};
  for (const auto &type : types)
    if (type.name == spelling) return &type;
  return nullptr;
}

template <class T> std::optional<T> signedInteger(std::string_view literal) {
  if (!literal.empty() && literal.front() == '+') literal.remove_prefix(1);
  T integer = 0;
  const auto end = literal.data() + literal.size();
  const auto result = std::from_chars(literal.data(), end, integer);
  if (result.ec == std::errc{} && result.ptr == end) return integer;
  return {};
}

bool positiveInteger(std::string_view literal) {
  return signedInteger<std::int32_t>(literal).value_or(0) > 0;
}

bool granularityUnit(std::string_view unit) {
  return unit == "NANOSECONDS" || unit == "MICROSECONDS" || unit == "MILLISECONDS" ||
         unit == "SECONDS" || unit == "MINUTES" || unit == "HOURS" || unit == "DAYS";
}

bool validGranularity(std::string_view value) {
  if (value.empty()) return false;
  if (value.front() >= '0' && value.front() <= '9') {
    const auto colon = value.find(':');
    return colon != std::string_view::npos && positiveInteger(value.substr(0, colon)) &&
           granularityUnit(value.substr(colon + 1));
  }
  const auto pipe = value.find('|');
  return granularityUnit(value.substr(0, pipe)) &&
         (pipe == std::string_view::npos || positiveInteger(value.substr(pipe + 1)));
}

bool validFormat(std::string_view value) {
  if (value.empty()) return false;
  const auto epochUnit = [](std::string_view unit) {
    return granularityUnit(unit) || unit == "WEEKS" || unit == "MONTHS" || unit == "YEARS";
  };
  if (value.front() >= '0' && value.front() <= '9') {
    const auto first = value.find(':');
    if (first == std::string_view::npos) return false;
    const auto tail = value.substr(first + 1);
    const auto second = tail.find(':');
    if (second == std::string_view::npos) return false;
    const auto format = tail.substr(second + 1);
    const auto third = format.find(':');
    const auto kind = format.substr(0, third);
    if (kind == "EPOCH") return positiveInteger(value.substr(0, first)) && epochUnit(tail.substr(0, second));
    return kind == "TIMESTAMP" ||
           (kind == "SIMPLE_DATE_FORMAT" && third != std::string_view::npos && third + 1 < format.size());
  }
  const auto first = value.find('|');
  const auto kind = value.substr(0, first);
  if (kind == "TIMESTAMP") return true;
  if (first == std::string_view::npos) return kind == "EPOCH";
  const auto tail = value.substr(first + 1);
  const auto second = tail.find('|');
  if (kind == "EPOCH")
    return epochUnit(tail.substr(0, second)) &&
           (second == std::string_view::npos || positiveInteger(tail.substr(second + 1)));
  return kind == "SIMPLE_DATE_FORMAT" && !tail.substr(0, second).empty();
}

std::optional<std::string> literal(const ModelStatement &query, const ModelExpression &expression) {
  switch (expression.kind) {
  case ExprKind::String: case ExprKind::Boolean: case ExprKind::Number: case ExprKind::TypedLiteral:
    return expression.value;
  case ExprKind::Unary:
    if ((expression.value == "+" || expression.value == "-") && expression.operands.size() == 1) {
      const auto &number = query.expressions.at(expression.operands.front());
      if (number.kind == ExprKind::Number) return expression.value + number.value;
    }
    return {};
  default:
    return {};
  }
}

} // namespace

bool PinotParser::typeNameToken() const {
  return at("LONG") || at("STRING") || at("BYTES") || at("BIG_DECIMAL") || Parser::typeNameToken();
}

void PinotParser::requireTableDdlVersion() const {
  if (context_.options.nativeProductVersion && !context_.options.nativeProductVersion->couldMeet(1, 6))
    fail("Apache Pinot SQL table management requires version 1.6", DiagnosticCode::UnsupportedVersion);
}

PinotTableType PinotParser::pinotTableType() {
  if (eat("OFFLINE")) return PinotTableType::Offline;
  expect("REALTIME");
  return PinotTableType::Realtime;
}

BasicColumnSpec<NamePart, QualifiedName> PinotParser::pinotColumn() {
  BasicColumnSpec<NamePart, QualifiedName> column;
  column.origin.begin = current().range.begin;
  column.name = namePart(true);
  column.type = typeSpec();
  if (at("NOT") || at("NULL")) {
    column.nullabilityOrigin.begin = current().range.begin;
    column.nullable = !eat("NOT");
    expect("NULL");
    column.nullabilityOrigin.end = previous().range.end;
  }
  if (eat("DEFAULT")) {
    if (current().kind != TokenKind::String && current().kind != TokenKind::Number &&
        !at("+") && !at("-") && !at("NULL") && !at("TRUE") && !at("FALSE") &&
        !at("DATE") && !at("TIME") && !at("TIMESTAMP"))
      fail("Apache Pinot DEFAULT requires a literal");
    if (at("+") || at("-")) {
      const auto sign = take();
      if (current().kind != TokenKind::Number) fail("expected a number after the default value sign");
      const auto number = primary();
      column.defaultValue = node({ExprKind::Unary, {sign.range.begin, previous().range.end}, sign.value, {}, {number}});
    } else {
      column.defaultValue = primary();
    }
  }
  auto &role = column.pinot.emplace();
  role.origin.begin = current().range.begin;
  if (eat("DIMENSION")) {
    role.explicitRole = true;
    role.multiValue = eat("ARRAY");
    if (role.multiValue) column.type.arrayDimensions = 1;
  } else if (eat("METRIC")) {
    role.explicitRole = true;
    role.role = PinotColumnRole::Metric;
  } else if (eat("DATETIME")) {
    role.explicitRole = true;
    role.role = PinotColumnRole::DateTime;
    expect("FORMAT");
    if (current().kind != TokenKind::String) fail("Apache Pinot FORMAT requires a string");
    role.formatOrigin = current().range;
    role.format = take().value;
    expect("GRANULARITY");
    if (current().kind != TokenKind::String) fail("Apache Pinot GRANULARITY requires a string");
    role.granularityOrigin = current().range;
    role.granularity = take().value;
  }
  column.origin.end = previous().range.end;
  role.origin.end = role.explicitRole ? column.origin.end : role.origin.begin;
  return column;
}

bool PinotParser::createDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  requireTableDdlVersion();
  if (ddl.orReplace || ddl.temporary || ddl.unlogged || ddl.unique)
    fail("unsupported Apache Pinot CREATE TABLE modifier");
  auto table = std::make_shared<PinotTableSyntax>();
  if (eat("WITH")) {
    table->externalOptions = true;
    expect("(");
    do {
      if (table->properties.size() == context_.options.limits.columnsPerQuery)
        fail("Apache Pinot table property limit exceeded", DiagnosticCode::ResourceLimit);
      auto item = queryOption(false, true);
      table->properties.push_back({std::move(item.name), std::move(item.value), item.origin, item.valueOrigin});
    } while (eat(","));
    expect(")");
  } else {
    expect("(");
    do {
      if (ddl.definitions.size() == context_.options.limits.columnsPerQuery)
        fail("Apache Pinot column limit exceeded", DiagnosticCode::ResourceLimit);
      ddl.definitions.push_back(pinotColumn());
    } while (eat(","));
    expect(")");
    if (eat("PRIMARY")) {
      expect("KEY");
      BasicConstraint<NamePart, QualifiedName> key;
      key.kind = ConstraintKind::PrimaryKey;
      columnList(key.columns);
      ddl.constraints.push_back(std::move(key));
    }
    expect("TABLE_TYPE");
    expect("=");
    table->type = pinotTableType();
    if (eat("PROPERTIES")) {
      expect("(");
      if (!at(")")) do {
        if (table->properties.size() == context_.options.limits.columnsPerQuery)
          fail("Apache Pinot table property limit exceeded", DiagnosticCode::ResourceLimit);
        if (current().kind != TokenKind::String) fail("Apache Pinot property keys require strings");
        const auto key = take();
        expect("=");
        if (current().kind != TokenKind::String) fail("Apache Pinot property values require strings");
        const auto value = take();
        table->properties.push_back({key.value, value.value, {key.range.begin, value.range.end}, value.range});
      } while (eat(","));
      expect(")");
    }
  }
  ddl.pinotTable = std::move(table);
  return true;
}

std::optional<Statement> PinotParser::tableCommand() {
  Statement statement;
  if ((at("DROP") && at("TABLE", 1)) ||
      (at("SHOW") && (at("TABLES", 1) || (at("CREATE", 1) && at("TABLE", 2))))) {
    requireTableDdlVersion();
    if (eat("DROP")) {
      expect("TABLE");
      statement.kind = StatementKind::Drop;
      auto &ddl = statement.ddl.emplace();
      ddl.object = ObjectKind::Table;
      if (eat("IF")) {
        expect("EXISTS");
        ddl.ifExists = true;
      }
      ddl.name = referencedName(NameCompletionKind::Table);
      auto table = std::make_shared<PinotTableSyntax>();
      if (eat("TYPE")) table->type = pinotTableType();
      ddl.pinotTable = std::move(table);
    } else {
      expect("SHOW");
      statement.kind = StatementKind::Inspect;
      auto &inspection = statement.inspection.emplace();
      if (eat("TABLES")) {
        if (eat("FROM")) inspection.database = namePart(true);
      } else {
        expect("CREATE");
        expect("TABLE");
        inspection.kind = InspectionKind::CreateDefinition;
        inspection.target = referencedName(NameCompletionKind::Table);
        if (inspection.target.size() > 2)
          fail("expected a table or database.table in Apache Pinot");
        if (eat("TYPE")) inspection.pinotTableType = pinotTableType();
      }
    }
    return statement;
  }
  return {};
}

TypeResolution resolvePinotType(const BasicTypeSpec<std::vector<std::string>> &syntax, TypeUse use) {
  TypeResolution result;
  const auto name = syntax.name.size() == 1 ? asciiUpper(syntax.name.front()) : std::string{};
  if (const auto *known = columnType(name)) {
    result.type.family = known->family;
    if (name == "JSON") result.type.opaqueName = {"JSON"};
    result.type.bits = known->bits;
    result.type.arrayDimensions = syntax.arrayDimensions;
  } else if (use == TypeUse::Catalog) {
    result.type.opaqueName = syntax.name;
  } else {
    result.error = "unsupported Apache Pinot column type: " + name;
  }
  return result;
}

void validatePinotTable(Compilation &c, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  const auto &table = *ddl.pinotTable;
  const auto error = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  if (ddl.name.size() > 2) error(query.origin, "expected a table or database.table in Apache Pinot");
  if (query.kind != StatementKind::Create) return;
  if (table.externalOptions) {
    error(query.origin, "Apache Pinot CREATE TABLE WITH requires a cluster-specific table handler");
    return;
  }
  std::unordered_set<std::string> folded;
  std::unordered_map<std::string_view, const PinotColumnSyntax *> columns;
  for (const auto &column : ddl.definitions) {
    checkStop(c);
    if (!folded.insert(asciiUpper(column.name)).second)
      c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate Apache Pinot column: " + column.name);
    const auto &role = *column.pinot;
    columns.emplace(column.name, &role);
    const auto name = column.type.name.size() == 1 ? asciiUpper(column.type.name.front()) : std::string{};
    const auto *type = columnType(name);
    if (!type) {
      error(column.type.origin, "unsupported Apache Pinot column type: " + name);
      continue;
    }
    if (role.role == PinotColumnRole::Metric && !type->metric)
      error(role.origin, "Apache Pinot METRIC requires a numeric or bytes column");
    if (role.role == PinotColumnRole::DateTime) {
      if (!validFormat(*role.format)) error(role.formatOrigin, "invalid Apache Pinot DATETIME format");
      if (!validGranularity(*role.granularity))
        error(role.granularityOrigin, "invalid Apache Pinot DATETIME granularity");
    }
    if (column.defaultValue) {
      const auto &value = query.expressions.at(column.defaultValue);
      const auto decoded = literal(query, value);
      if (!decoded || (type->family == TypeFamily::Integer &&
          (*type->bits == 32 ? !signedInteger<std::int32_t>(*decoded) : !signedInteger<std::int64_t>(*decoded))))
        error(value.origin, "Apache Pinot DEFAULT value is incompatible with column " + column.name);
    }
  }
  for (const auto &constraint : ddl.constraints)
    for (const auto &column : constraint.columns)
      if (!columns.count(column))
        c.report(DiagnosticCode::UnknownColumn, query.origin, "Apache Pinot primary key column is not declared: " + column);
  folded.clear();
  for (const auto &property : table.properties) {
    checkStop(c);
    const auto key = asciiUpper(property.key);
    if (!folded.insert(key).second)
      c.report(DiagnosticCode::DuplicateAlias, property.origin, "duplicate Apache Pinot property: " + property.key);
    if (key == "TABLETYPE" || key == "TABLENAME" || key == "IFNOTEXISTS")
      error(property.origin, "Apache Pinot reserves property " + property.key + " for the CREATE TABLE clause");
    if (key == "REPLICATION" && !positiveInteger(property.value))
      error(property.valueOrigin, "Apache Pinot replication requires a positive integer");
    if (key == "REPLICASPERPARTITION" && !signedInteger<std::int32_t>(property.value))
      error(property.valueOrigin, "Apache Pinot replicasPerPartition requires an integer");
    if (key == "NULLHANDLINGENABLED") {
      const auto value = asciiUpper(property.value);
      if (value != "TRUE" && value != "FALSE")
        error(property.valueOrigin, "Apache Pinot nullHandlingEnabled requires true or false");
    }
    if (table.type == PinotTableType::Offline &&
        (key == "STREAMTYPE" || key.compare(0, 7, "STREAM.") == 0 || key.compare(0, 9, "REALTIME.") == 0))
      error(property.origin, "Apache Pinot stream properties require a REALTIME table");
    if (key.compare(0, 5, "TASK.") == 0) {
      const auto separator = key.find('.', 5);
      if (separator == std::string::npos || separator == 5 || separator + 1 == key.size())
        error(property.origin, "Apache Pinot task properties require task.<taskType>.<key>");
    }
    if (key == "TIMECOLUMNNAME") {
      const auto column = columns.find(property.value);
      if (column == columns.end())
        c.report(DiagnosticCode::UnknownColumn, property.valueOrigin, "Apache Pinot timeColumnName is not declared");
      else if (column->second->role != PinotColumnRole::DateTime)
        error(property.valueOrigin, "Apache Pinot timeColumnName must reference a DATETIME column");
    }
  }
}

} // namespace quesail::sql::compiler
