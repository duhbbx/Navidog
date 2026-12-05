#include "frontends.hpp"
#include <charconv>

namespace navidog::sql::compiler {

void SapIqParser::queryTail(SelectStatement &query) {
  SqlAnywhereParser::queryTail(query);
  if (query.limit.syntax == LimitSyntax::None) return;
  if (depth_ > 1) fail("SAP IQ row limits are restricted to the outer SELECT block", DiagnosticCode::UnsupportedSyntax);
  if (query.orderBy.empty()) fail("SAP IQ FIRST, TOP and LIMIT require ORDER BY", DiagnosticCode::InvalidQueryShape);
}

void SapIqParser::writeStatementTail(Statement &statement) {
  if (statement.kind == StatementKind::Update) SqlAnywhereParser::writeStatementTail(statement);
}

void SapIqParser::typePrefix(BasicTypeSpec<QualifiedName> &type) {
  if (eat("UNSIGNED")) type.modifiers.push_back("UNSIGNED");
  else if (at("LONG") && (at("VARCHAR", 1) || at("BINARY", 1))) {
    take();
    type.modifiers.push_back("LONG");
  }
}

bool SapIqParser::customTableOption(DdlSyntax &ddl) {
  if ((at("ENABLE") || at("DISABLE")) && at("RLV", 1)) {
    if (ddl.sapIqRlvStore.has_value()) fail("duplicate SAP IQ RLV STORE option");
    const bool enabled = eat("ENABLE");
    if (!enabled) expect("DISABLE");
    expect("RLV");
    expect("STORE");
    ddl.sapIqRlvStore = enabled;
    return true;
  }
  if (eat("IN")) {
    if (!ddl.tablespace.empty()) fail("duplicate SAP IQ table dbspace");
    const auto name = namePart();
    ddl.tablespace = context_.ast.identifier(name.identifier);
    return true;
  }
  return SqlAnywhereParser::customTableOption(ddl);
}

bool SapIqParser::customColumnGeneration(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (at("CONSTRAINT") && at("IQ", 2) && at("UNIQUE", 3))
    fail("SAP IQ UNIQUE is a cardinality declaration and cannot be named");
  if (!at("IQ") || !at("UNIQUE", 1)) return SqlAnywhereParser::customColumnGeneration(column);
  if (column.sapIqCardinality) fail("duplicate SAP IQ UNIQUE cardinality declaration");
  const auto begin = take().range.begin;
  expect("UNIQUE");
  expect("(");
  const auto value = ddlUnsignedInteger();
  expect(")");
  column.sapIqCardinality = SapIqCardinality{value, {begin, previous().range.end}};
  return true;
}

void SapIqParser::validateDialectStatement(const Statement &statement) {
  SqlAnywhereParser::validateDialectStatement(statement);
  if (!statement.ddl) return;
  const auto &ddl = *statement.ddl;
  if (ddl.object == ObjectKind::View && statement.source) {
    const auto &source = context_.ast.query(statement.source);
    if (!source.orderBy.empty() || source.limit.syntax != LimitSyntax::None) {
      context_.report(DiagnosticCode::InvalidQueryShape, source.range,
                      "SAP IQ view definitions cannot use ORDER BY or row limitation");
      throw ParseFailure{};
    }
  }
  if (ddl.object != ObjectKind::Table || statement.kind != StatementKind::Create) return;
  if (ddl.orReplace) fail("SAP IQ CREATE TABLE does not support OR REPLACE");
  if (ddl.sapIqRlvStore && ddl.temporary)
    fail("SAP IQ RLV STORE is unavailable on temporary tables", DiagnosticCode::InvalidQueryShape);
  if (asciiUpper(ddl.tablespace) == "IQ_SHARED_TEMP")
    fail("SAP IQ does not allow explicit placement in IQ_SHARED_TEMP", DiagnosticCode::InvalidQueryShape);
}

TypeResolution resolveSapIqType(const BasicTypeSpec<std::vector<std::string>> &syntax, TypeUse use) {
  const auto fallback = [&] { return resolveDeclaredType(syntax, Dialect::SqlAnywhere, use); };
  if (syntax.name.size() != 1 || (!syntax.nameQuoted.empty() && syntax.nameQuoted.front())) return fallback();
  const auto name = asciiUpper(syntax.name.front());
  const bool unsignedType = !syntax.modifiers.empty() && syntax.modifiers.front() == "UNSIGNED";
  const bool longType = !syntax.modifiers.empty() && syntax.modifiers.front() == "LONG";
  const auto integerArgument = [&](std::size_t index) -> std::optional<int> {
    if (index >= syntax.arguments.size() || syntax.arguments[index].kind != TokenKind::Number) return {};
    const auto &value = syntax.arguments[index].value;
    int integer = 0;
    const auto end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, integer);
    return parsed.ec == std::errc{} && parsed.ptr == end ? std::optional{integer} : std::nullopt;
  };
  SqlType type;
  if (!unsignedType && !longType && name == "BIT") {
    if (!syntax.arguments.empty()) return {{}, "SAP IQ BIT takes no length arguments"};
    type.family = TypeFamily::Boolean;
    type.flavor = "BIT";
    return {std::move(type), {}};
  }
  if (longType || name == "CLOB" || name == "BLOB" || name == "TEXT" || name == "IMAGE") {
    if (!syntax.arguments.empty()) return {{}, "SAP IQ large object types take no length arguments"};
    const bool binary = name == "BINARY" || name == "BLOB" || name == "IMAGE";
    type.family = binary ? TypeFamily::Bytes : TypeFamily::String;
    type.flavor = longType ? "LONG " + name : name;
    return {std::move(type), {}};
  }
  if (unsignedType || name == "TINYINT") {
    if (unsignedType && !(name == "INT" || name == "INTEGER" || name == "BIGINT"))
      return {{}, "SAP IQ UNSIGNED qualifies only INT, INTEGER or BIGINT"};
    if (!syntax.arguments.empty()) return {{}, "SAP IQ integer types take no length arguments"};
    type.family = TypeFamily::Integer;
    type.bits = name == "BIGINT" ? 64 : name == "TINYINT" ? 8 : 32;
    type.unsignedInteger = true;
    return {std::move(type), {}};
  }
  if (name == "DECIMAL" || name == "NUMERIC") {
    type.family = TypeFamily::Decimal;
    type.precision = syntax.arguments.empty() ? std::optional{126} : integerArgument(0);
    type.scale = syntax.arguments.empty() ? std::optional{38} : integerArgument(1);
    if (syntax.arguments.size() > 2 || !type.precision || *type.precision < 1 || *type.precision > 126 ||
        (syntax.arguments.size() == 2 && (!type.scale || *type.scale < 0 || *type.scale > *type.precision)))
      return {{}, "SAP IQ DECIMAL requires precision 1 to 126 and scale 0 to precision"};
    return {std::move(type), {}};
  }
  if (name == "TIME" || name == "TIMESTAMP" || name == "DATETIME" || name == "SMALLDATETIME") {
    if (!syntax.arguments.empty() || !syntax.modifiers.empty())
      return {{}, "SAP IQ time and timestamp types have fixed microsecond precision"};
    type.family = name == "TIME" ? TypeFamily::Time : TypeFamily::Timestamp;
    type.precision = 6;
    type.timeZone = TimeZoneKind::Without;
    return {std::move(type), {}};
  }
  if (name == "FLOAT" && syntax.arguments.empty()) {
    type.family = TypeFamily::Floating;
    type.bits = 32;
    return {std::move(type), {}};
  }
  if (name == "UNIQUEIDENTIFIER") {
    if (!syntax.arguments.empty()) return {{}, "SAP IQ UNIQUEIDENTIFIER takes no length arguments"};
    type.family = TypeFamily::Binary;
    type.length = 16;
    type.lengthUnit = LengthUnit::Bytes;
    type.flavor = name;
    return {std::move(type), {}};
  }
  if (name == "UNIQUEIDENTIFIERSTR") {
    if (!syntax.arguments.empty()) return {{}, "SAP IQ UNIQUEIDENTIFIERSTR takes no length arguments"};
    type.family = TypeFamily::Character;
    type.length = 36;
    type.lengthUnit = LengthUnit::Bytes;
    type.flavor = name;
    return {std::move(type), {}};
  }
  auto result = fallback();
  auto &resolved = result.type;
  if (name == "CHAR" || name == "CHARACTER" || name == "VARCHAR" || name == "BINARY" || name == "VARBINARY") {
    resolved.lengthUnit = LengthUnit::Bytes;
    if (syntax.arguments.empty() && use != TypeUse::Catalog) resolved.length = 1;
    if (resolved.length && *resolved.length > 32767)
      result.error = "SAP IQ character and binary columns support up to 32767 bytes";
  }
  return result;
}

} // namespace navidog::sql::compiler
