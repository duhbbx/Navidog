#include "parser.hpp"
#include "db2_registers.hpp"
#include "firebird_context.hpp"
#include "firebird_temporal.hpp"
#include "firebird_numeric.hpp"
#include "local_scope.hpp"
#include "mariadb_sequences.hpp"
#include "oracle_collection.hpp"
#include "oracle_qualified_iterator.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "postgres_temporal_constraints.hpp"
#include "sql_literal.hpp"
#include "spark_literals.hpp"
#include "sqlserver_syntax.hpp"
#include "sqlserver_type_methods.hpp"
#include "trino_types.hpp"
#include "conversion_internal.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <charconv>
#include <cmath>
#include <iterator>
#include <limits>
#include <map>
#include <set>
#include <tuple>

namespace quesail::sql::compiler {
ColumnDefinition declaredColumn(const BasicColumnSpec<std::string,std::vector<std::string>> &syntax,Dialect dialect) {
  return declaredColumn(syntax, DialectProfile{dialect});
}
ColumnDefinition declaredColumn(const BasicColumnSpec<std::string,std::vector<std::string>> &syntax, DialectProfile profile) {
  const auto dialect = profile.dialect;
  ColumnDefinition column;column.name=syntax.name;
  column.cqlStatic = syntax.cqlStatic;
  column.cnosDbRole = syntax.cnosDbRole;
  column.db2iSystemColumn = syntax.db2iSystemColumn;
  if (profile.extension == SqlExtension::MySqlNdb) {
    column.mysqlNdbBit = !syntax.type.name.empty() && asciiUpper(syntax.type.name.back()) == "BIT";
    column.mysqlNdbVirtual = syntax.generated && !syntax.stored;
    column.mysqlNdbExplicitDisk = syntax.mysqlNdbStorage && syntax.mysqlNdbStorage->medium == MySqlNdbStorageMedium::Disk;
  }
  column.hidden = syntax.visibility && !syntax.visibility->visible;
  if (dialect == Dialect::Flink)
    column.writable = !syntax.generated && !(syntax.flinkMetadata && syntax.flinkMetadata->virtualColumn);
  if (dialect == Dialect::H2) column.writable = !syntax.generated;
  if (dialect == Dialect::Derby) {
    column.derbyGeneratedExpression = syntax.generated != 0;
    column.derbyIdentityAlways = syntax.identity == IdentityKind::GeneratedAlways;
  }
  if (dialect == Dialect::PostgreSQL) {
    column.postgresGenerated = PostgresGeneratedStorage::Ordinary;
    if (syntax.generated) {
      column.postgresGenerated = syntax.stored ? PostgresGeneratedStorage::Stored : PostgresGeneratedStorage::Virtual;
      if (profile.extension == SqlExtension::SpannerPostgres) column.writable = false;
    }
  }
  column.type=syntax.type.arrayDimensions?ValueType::Unknown:typeCategory(syntax.type.name,dialect);
  auto type=resolveDeclaredType(syntax.type, profile).type;
  if (syntax.hsqlDbBoundary) {
    column.hsqlDbBoundary = syntax.hsqlDbBoundary->role;
    type.family = TypeFamily::Timestamp;
    type.timeZone = TimeZoneKind::With;
    type.precision = 6;
  }
  if (profile.extension == SqlExtension::AuroraDsql && type.family == TypeFamily::Decimal &&
      syntax.type.arguments.empty() && !type.arrayDimensions) {
    type.precision = 18;
    type.scale = 6;
  }
  if (profile.extension == SqlExtension::Vastbase || profile.extension == SqlExtension::SapAse ||
      profile.extension == SqlExtension::Yellowbrick || profile.extension == SqlExtension::Babelfish ||
      profile.extension == SqlExtension::SapIq || dialect == Dialect::H2)
    column.type = valueCategory(type);
  if (profile.extension == SqlExtension::Babelfish && type.flavor == "rowversion") column.writable = false;
  if (type.flavor == "spanner-commit-timestamp") column.type = valueCategory(type);
  type.nullability=syntax.nullable?(*syntax.nullable?Nullability::Nullable:Nullability::NotNull):
      dialect==Dialect::SQLServer?Nullability::Unknown:Nullability::Nullable;
  column.nonNullKnown=syntax.nullable && !*syntax.nullable;
  if (syntax.auroraDsqlIdentity) {
    column.nonNullKnown = true;
    type.nullability = Nullability::NotNull;
  }
  for(const auto &key:syntax.constraints)if(key.kind==ConstraintKind::PrimaryKey &&
      dialect != Dialect::Netezza && profile.extension != SqlExtension::Spanner) {
    const bool sqliteInteger=dialect==Dialect::SQLite && syntax.type.name.size()==1 && asciiUpper(syntax.type.name[0])=="INTEGER" && syntax.type.arguments.empty() &&
      (syntax.type.nameQuoted.empty() || !syntax.type.nameQuoted[0]);
    if(key.deferrable!=true && (dialect!=Dialect::SQLite || sqliteInteger))type.nullability=Nullability::NotNull;
    else if(dialect!=Dialect::SQLite && !column.nonNullKnown)type.nullability=Nullability::Unknown;
  }
  type.collation=syntax.collation;type.characterSet=syntax.characterSet;
  column.sqlType=std::make_shared<const SqlType>(std::move(type));return column;
}
namespace {
enum class PgTypeCategory { Numeric, Text, Boolean, Bytes, DateTime, Interval };
std::optional<PgTypeCategory> knownPgCategory(const SqlType &type) {
  if (type.arrayDimensions || !type.opaqueName.empty() ||
      type.flavor == "untyped-string-literal")
    return {};
  switch (type.family) {
  case TypeFamily::Integer: case TypeFamily::Numeric: case TypeFamily::Decimal: case TypeFamily::Floating:
    return PgTypeCategory::Numeric;
  case TypeFamily::String: case TypeFamily::Character: case TypeFamily::VarCharacter:
    return PgTypeCategory::Text;
  case TypeFamily::Boolean: return PgTypeCategory::Boolean;
  case TypeFamily::Bytes: case TypeFamily::Binary: case TypeFamily::VarBinary:
    return PgTypeCategory::Bytes;
  case TypeFamily::Date: case TypeFamily::Time: case TypeFamily::Timestamp:
    return PgTypeCategory::DateTime;
  case TypeFamily::Interval: return PgTypeCategory::Interval;
  case TypeFamily::Null: case TypeFamily::Unknown: return {};
  }
  return {};
}
Nullability combined(const std::vector<SqlType> &types) {
  bool unknown=false;
  for(const auto &type:types) {
    if(type.nullability==Nullability::Nullable)return Nullability::Nullable;
    unknown |= type.nullability==Nullability::Unknown;
  }
  return unknown?Nullability::Unknown:Nullability::NotNull;
}
// Conservative common facts, not a substitute for each dialect's full overload
// and coercion rules. Incompatible/unknown attributes are explicitly forgotten.
SqlType common(const std::vector<SqlType> &types) {
  SqlType result;bool initialized=false;
  for(auto type:types) {
    if(type.family==TypeFamily::Null && !type.arrayDimensions)continue;
    type.nullability=Nullability::Unknown;
    if(!initialized){result=std::move(type);initialized=true;continue;}
    if(result==type)continue;
    if(result.family!=type.family || result.arrayDimensions!=type.arrayDimensions ||
       result.sqliteAffinity!=type.sqliteAffinity || result.opaqueName!=type.opaqueName ||
       result.opaqueArguments!=type.opaqueArguments || result.opaqueModifiers!=type.opaqueModifiers ||
       result.flavor!=type.flavor ||
       (result.structured != type.structured &&
        (!result.structured || !type.structured || result.structured->identity() != type.structured->identity())))return {};
    if(result.intervalLeading!=type.intervalLeading || result.intervalTrailing!=type.intervalTrailing || result.intervalUnit!=type.intervalUnit || result.intervalLeadingPrecision!=type.intervalLeadingPrecision) {
      result.intervalLeading=IntervalField::None;result.intervalTrailing=IntervalField::None;result.intervalUnit=IntervalUnit::None;
      result.intervalLeadingPrecision.reset();if(result.family==TypeFamily::Interval)result.precision.reset();
    }
    if(result.precision!=type.precision)result.precision.reset();
    if(result.scale!=type.scale)result.scale.reset();
    if(result.bits!=type.bits)result.bits.reset();
    if(result.length!=type.length)result.length.reset();
    if(result.lengthUnit!=type.lengthUnit){result.lengthUnit=LengthUnit::Unknown;result.length.reset();}
    if(result.unsignedInteger!=type.unsignedInteger)result.unsignedInteger.reset();
    if(result.nationalCharacter!=type.nationalCharacter)result.nationalCharacter.reset();
    if(result.timeZone!=type.timeZone)result.timeZone=TimeZoneKind::Unknown;
    if(result.characterSet!=type.characterSet)result.characterSet.clear();
    if(result.collation!=type.collation)result.collation.clear();
  }
  if(!initialized)result.family=types.empty()?TypeFamily::Unknown:TypeFamily::Null;
  result.nullability=types.empty()?Nullability::Unknown:combined(types);return result;
}
bool cubridCollectionType(const SqlType &type) {
  return type.structured && isCubridCollection(type.structured->kind) && !type.arrayDimensions;
}

bool cubridKnownScalar(const SqlType &type) {
  return !type.structured && !type.arrayDimensions &&
      type.family != TypeFamily::Unknown && type.family != TypeFamily::Null;
}

SqlType cubridCollectionResult(StructuredTypeKind kind, const std::vector<SqlType> &elements,
                               Nullability nullability, std::size_t maxDomains) {
  auto domains = std::make_shared<StructuredSqlType>();
  domains->kind = kind;
  std::set<SqlType> seen;
  for (auto element : elements) {
    if (element.family == TypeFamily::Null) continue;
    if (element.family == TypeFamily::Unknown && !element.structured && element.opaqueName.empty()) {
      domains->fields.clear();
      break;
    }
    element.nullability = Nullability::Unknown;
    if (seen.insert(element).second) {
      if (domains->fields.size() >= maxDomains) {
        domains->fields.clear();
        break;
      }
      domains->fields.push_back(std::move(element));
    }
  }
  SqlType type;
  type.structured = std::move(domains);
  type.nullability = nullability;
  return type;
}

SqlType pgNumericLiteral(std::string_view spelling, bool negative = false) {
  SqlType type;
  type.nullability = Nullability::NotNull;
  std::uint64_t magnitude = 0;
  const auto *end = spelling.data() + spelling.size();
  const auto parsed = std::from_chars(spelling.data(), end, magnitude);
  const auto max64 = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
  const auto max32 = static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max());
  if (parsed.ec != std::errc{} || parsed.ptr != end || magnitude > max64 + negative) {
    type.family = TypeFamily::Decimal;
  } else {
    type.family = TypeFamily::Integer;
    type.bits = magnitude <= max32 + negative ? 32 : 64;
    type.unsignedInteger = false;
  }
  return type;
}
std::optional<SqlType> firebirdNumericArithmetic(std::string_view op, const SqlType &a, const SqlType &b,
                                                bool extended) {
  if (op != "+" && op != "-" && op != "*" && op != "/") return {};
  // Native arithmetic assigns an untyped NULL the other operand's descriptor.
  const auto &left = a.family == TypeFamily::Null ? b : a;
  const auto &right = b.family == TypeFamily::Null ? a : b;
  const auto binaryFloat = [](const SqlType &type) {
    return !type.arrayDimensions && type.opaqueName.empty() && type.flavor.empty() &&
        type.family == TypeFamily::Floating && (type.bits == 32 || type.bits == 64);
  };
  const auto decimalFloat = [](const SqlType &type) {
    return type.flavor == "firebird-decfloat" && !type.arrayDimensions;
  };
  const bool leftExact = isFirebirdExactNumeric(left), rightExact = isFirebirdExactNumeric(right);
  const bool leftBinary = binaryFloat(left), rightBinary = binaryFloat(right);
  const bool leftDecimal = decimalFloat(left), rightDecimal = decimalFloat(right);
  if ((!leftExact && !leftBinary && !leftDecimal) || (!rightExact && !rightBinary && !rightDecimal)) return {};
  if (leftDecimal || rightDecimal)
    return firebirdDecimalFloat(leftDecimal && rightDecimal && left.precision == 16 && right.precision == 16 ? 16 : 34);
  if (leftBinary || rightBinary) {
    SqlType result;
    result.family = TypeFamily::Floating;
    result.bits = 64;
    return result;
  }
  const auto widest = std::max(*left.bits, *right.bits);
  const auto leftScale = left.scale.value_or(0), rightScale = right.scale.value_or(0);
  const bool multiplyOrDivide = op == "*" || op == "/";
  const auto scale = multiplyOrDivide ? leftScale + rightScale : std::max(leftScale, rightScale);
  if (scale > 127) return SqlType{};
  const bool wide = extended && (widest == 128 || (widest == 64 && multiplyOrDivide));
  auto result = firebirdExactNumeric(wide ? 128 : 64, scale);
  if (left.family == TypeFamily::Decimal || right.family == TypeFamily::Decimal) {
    result.family = TypeFamily::Decimal;
    result.scale = scale;
  }
  return result;
}
int tsqlNumericRank(const SqlType &type) {
  if (type.arrayDimensions || type.sqliteAffinity || !type.opaqueName.empty() || !type.flavor.empty()) return 0;
  if (type.family == TypeFamily::Integer) {
    if (type.bits == 8 && type.unsignedInteger == true) return 1;
    if (type.unsignedInteger == false) {
      if (type.bits == 16) return 2;
      if (type.bits == 32) return 3;
      if (type.bits == 64) return 4;
    }
  }
  if (type.family == TypeFamily::Decimal && type.unsignedInteger != true) return 5;
  if (type.family == TypeFamily::Floating) {
    if (type.bits == 32) return 6;
    if (type.bits == 64) return 7;
  }
  return 0;
}
std::optional<std::pair<int,int>> tsqlDecimalShape(const SqlType &type, const ModelExpression &source) {
  if (type.family == TypeFamily::Decimal && type.precision && type.scale && *type.precision >= 1 &&
      *type.precision <= 38 && *type.scale >= 0 && *type.scale <= *type.precision)
    return std::make_pair(*type.precision, *type.scale);
  // SQL Server can assign a different decimal precision to an integer
  // constant depending on whether the server auto-parameterizes the query.
  if (type.family != TypeFamily::Integer ||
      (source.kind != ExprKind::Cast && !source.binding && !source.localSymbol)) return {};
  constexpr int precision[] = {0, 3, 5, 10, 19};
  const auto rank = tsqlNumericRank(type);
  if (rank < 1 || rank > 4) return {};
  return std::make_pair(precision[rank], 0);
}
std::optional<SqlType> tsqlNumericArithmetic(const ModelSelect &q, const ModelExpression &e,
                                            const SqlType &a, const SqlType &b) {
  const int left = tsqlNumericRank(a), right = tsqlNumericRank(b);
  if (!left || !right) return {};
  const int rank = std::max(left, right);
  if (rank != 5) {
    if (e.value == "%" && rank > 5) return {};
    return left >= right ? a : b;
  }
  SqlType result;
  result.family = TypeFamily::Decimal;
  result.unsignedInteger = false;
  const auto x = tsqlDecimalShape(a, q.expressions.at(e.operands.at(0)));
  const auto y = tsqlDecimalShape(b, q.expressions.at(e.operands.at(1)));
  if (!x || !y) return result;
  const auto [p1, s1] = *x;
  const auto [p2, s2] = *y;
  int scale = std::max(s1, s2);
  int precision;
  const bool product = e.value == "*", quotient = e.value == "/";
  if (product) {
    scale = s1 + s2;
    precision = p1 + p2 + 1;
  } else if (quotient) {
    scale = std::max(6, s1 + p2 + 1);
    precision = p1 - s1 + s2 + scale;
  } else if (e.value == "%") {
    precision = std::min(p1 - s1, p2 - s2) + scale;
  } else {
    precision = std::max(p1 - s1, p2 - s2) + scale + 1;
  }
  if (precision > 38) {
    result.precision = 38;
    if (!product && !quotient) return result;
    const int wholeDigits = precision - scale;
    scale = wholeDigits < 32 ? std::min(scale, 38 - wholeDigits) : std::min(scale, 6);
  } else {
    result.precision = precision;
  }
  result.scale = scale;
  return result;
}
constexpr int mysqlMaxPrecision = 65;
constexpr int mysqlMaxScale = 30;

SqlType mysqlNumericLiteral(std::string_view spelling, bool negative = false) {
  SqlType type;
  type.nullability = Nullability::NotNull;
  if (spelling.find_first_of("eE") != std::string_view::npos) {
    type.family = TypeFamily::Floating;
    type.bits = 64;
    return type;
  }
  const auto dot = spelling.find('.');
  if (dot == std::string_view::npos) {
    std::uint64_t magnitude = 0;
    const auto *end = spelling.data() + spelling.size();
    const auto parsed = std::from_chars(spelling.data(), end, magnitude);
    const auto max64 = static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max());
    if (parsed.ec == std::errc{} && parsed.ptr == end && (!negative || magnitude <= max64 + 1)) {
      type.family = TypeFamily::Integer;
      // Native SELECT result metadata uses MYSQL_TYPE_LONGLONG. A
      // CREATE TABLE AS SELECT may choose a narrower storage column.
      type.bits = 64;
      type.unsignedInteger = !negative && magnitude > max64;
      return type;
    }
  }
  type.family = TypeFamily::Decimal;
  type.unsignedInteger = false;
  const auto whole = spelling.substr(0, dot);
  const auto first = whole.find_first_not_of('0');
  const auto scale = dot == std::string_view::npos ? 0 : spelling.size() - dot - 1;
  const auto wholeDigits = first == std::string_view::npos
      ? std::size_t(!whole.empty()) : whole.size() - first;
  const auto precision = wholeDigits + scale;
  if (precision <= mysqlMaxPrecision && scale <= mysqlMaxScale) {
    type.precision = std::max(1, static_cast<int>(precision));
    type.scale = static_cast<int>(scale);
  }
  return type;
}

SqlType mariaDbOracleConcatType(const std::vector<SqlType> &operands) {
  SqlType type;
  type.family = TypeFamily::VarCharacter;
  type.lengthUnit = LengthUnit::Characters;
  type.nullability = Nullability::Nullable;
  for (const auto &operand : operands) {
    if (operand.family == TypeFamily::Binary || operand.family == TypeFamily::VarBinary || operand.family == TypeFamily::Bytes) {
      type.family = TypeFamily::VarBinary;
      type.lengthUnit = LengthUnit::Bytes;
    }
    if (operand.nullability == Nullability::NotNull) type.nullability = Nullability::NotNull;
  }
  return type;
}

bool mysqlArithmeticNumeric(const SqlType &type) {
  return !type.arrayDimensions && !type.sqliteAffinity && type.opaqueName.empty() &&
      type.flavor.empty() && (type.family == TypeFamily::Integer ||
      type.family == TypeFamily::Decimal || type.family == TypeFamily::Floating);
}

std::optional<int> mysqlDivisionIncrement(const LanguageOptions &options) {
  const auto value = options.mysqlDivisionPrecisionIncrement;
  if (!value || *value < 0 || *value > mysqlMaxScale) return {};
  return value;
}

std::optional<std::pair<int,int>> mysqlExactShape(const ModelSelect &query,
                                                 ExprId id, const SqlType &type) {
  if (!mysqlArithmeticNumeric(type)) return {};
  if (type.family == TypeFamily::Decimal && type.precision && type.scale &&
      *type.precision >= 1 && *type.precision <= mysqlMaxPrecision &&
      *type.scale >= 0 && *type.scale <= mysqlMaxScale && *type.scale <= *type.precision)
    return std::make_pair(*type.precision, *type.scale);
  if (type.family != TypeFamily::Integer || !type.unsignedInteger) return {};
  const auto &expression = query.expressions.at(id);
  const ModelExpression *literal = &expression;
  if (expression.kind == ExprKind::Unary && expression.value == "-" &&
      expression.operands.size() == 1)
    literal = &query.expressions.at(expression.operands.front());
  if (literal->kind == ExprKind::Number && literal->value.size() <= mysqlMaxPrecision &&
      literal->value.find_first_not_of("0123456789") == std::string::npos)
    return std::make_pair(static_cast<int>(literal->value.size()), 0);
  // Width alone cannot recover the server's expression display length.
  // Infer from declared column types when the input is directly bound.
  if (expression.kind != ExprKind::Name || !expression.binding ||
      expression.binding->scope != query.id || expression.binding->table >= query.tables.size() ||
      query.tables.at(expression.binding->table).query) return {};
  switch (type.bits.value_or(0)) {
  case 8: return std::make_pair(3, 0);
  case 16: return std::make_pair(5, 0);
  case 24: return std::make_pair(8, 0);
  case 32: return std::make_pair(10, 0);
  case 64: return std::make_pair(*type.unsignedInteger ? 20 : 19, 0);
  default: return {};
  }
}

std::optional<SqlType> mysqlNumericArithmetic(const ModelSelect &query,
    const ModelExpression &expression, const SqlType &left, const SqlType &right,
    const LanguageOptions &options) {
  if (!mysqlArithmeticNumeric(left) || !mysqlArithmeticNumeric(right)) return {};
  SqlType result;
  const auto &op = expression.value;
  if (op == "DIV") {
    result.family = TypeFamily::Integer;
    result.bits = 64;
    if (left.unsignedInteger==false && right.unsignedInteger==false)
      result.unsignedInteger = false;
    else if (left.family==TypeFamily::Integer && right.family==TypeFamily::Integer &&
             left.unsignedInteger && right.unsignedInteger)
      result.unsignedInteger = *left.unsignedInteger || *right.unsignedInteger;
    return result;
  }
  if (left.family == TypeFamily::Floating || right.family == TypeFamily::Floating) {
    result.family = TypeFamily::Floating;
    result.bits = 64;
    return result;
  }
  const bool integer = left.family == TypeFamily::Integer &&
      right.family == TypeFamily::Integer && op != "/";
  result.family = integer ? TypeFamily::Integer : TypeFamily::Decimal;
  if (left.unsignedInteger && right.unsignedInteger) {
    const bool isUnsigned = op == "%" ? *left.unsignedInteger :
        integer ? (*left.unsignedInteger || *right.unsignedInteger) :
        (*left.unsignedInteger && *right.unsignedInteger);
    if (op != "-" || !isUnsigned) result.unsignedInteger = isUnsigned;
    else if (options.mysqlNoUnsignedSubtraction)
      result.unsignedInteger = !*options.mysqlNoUnsignedSubtraction;
  }
  if (integer) {
    result.bits = 64;
    return result;
  }
  // MOD scale and precision depend on the native display length.
  if (op == "%") return result;
  const auto a = mysqlExactShape(query, expression.operands.at(0), left);
  const auto b = mysqlExactShape(query, expression.operands.at(1), right);
  if (!a || !b) return result;
  const auto [p1, s1] = *a;
  const auto [p2, s2] = *b;
  if (op == "/") {
    if (const auto increment = mysqlDivisionIncrement(options)) {
      result.precision = std::min(mysqlMaxPrecision, p1 + s2 + *increment);
      result.scale = std::min(mysqlMaxScale, s1 + *increment);
    }
  } else if (op == "*") {
    result.precision = std::min(mysqlMaxPrecision, p1 + p2);
    result.scale = std::min(mysqlMaxScale, s1 + s2);
  } else {
    result.scale = std::max(s1, s2);
    result.precision = std::min(mysqlMaxPrecision, std::max(p1 - s1, p2 - s2) + 1 + *result.scale);
  }
  return result;
}

unsigned pgNumericRank(const SqlType &type) {
  if (type.arrayDimensions || type.sqliteAffinity || !type.opaqueName.empty() || !type.flavor.empty())
    return 0;
  if (type.family == TypeFamily::Integer && type.unsignedInteger == false) {
    if (type.bits == 16) return 1;
    if (type.bits == 32) return 2;
    if (type.bits == 64) return 3;
  }
  if (type.family == TypeFamily::Decimal) return 4;
  // Both implicit numeric-to-floating conversions exist. Once a floating
  // input chooses that overload family, widening can reach double.
  if (type.family == TypeFamily::Floating && type.bits == 32) return 5;
  if (type.family == TypeFamily::Floating && type.bits == 64) return 6;
  return 0;
}
SqlType pgNumericCommon(const std::vector<SqlType> &types) {
  unsigned least = 7, greatest = 0;
  const SqlType *choice = nullptr;
  for (const auto &type : types) {
    if (type.family == TypeFamily::Null) continue;
    const auto rank = pgNumericRank(type);
    if (!rank) return common(types);
    least = std::min(least, rank);
    if (rank > greatest) {
      greatest = rank;
      choice = &type;
    }
  }
  if (!choice || least == greatest) return common(types);
  auto result = *choice;
  result.nullability = combined(types);
  result.precision.reset();
  result.scale.reset();
  return result;
}
bool pgUntyped(const SqlType &type) {
  return type.family == TypeFamily::Null || type.flavor == "untyped-string-literal" ||
      type.flavor == "postgres-bind-parameter";
}
bool pgJsonType(const SqlType &type) {
  return postgresNativeType(type, "json") || postgresNativeType(type, "jsonb") ||
      postgresNativeType(type, "jsonpath");
}
bool pgTypeIsUnresolved(const SqlType &type) {
  return !type.arrayDimensions && type.family == TypeFamily::Unknown && type.opaqueName.empty();
}
bool pgKnownNonJson(const SqlType &type) {
  return !pgUntyped(type) && (type.arrayDimensions || knownPgCategory(type) ||
      postgresNativeType(type, "jsonpath"));
}
bool pgKnownNonText(const SqlType &type) {
  const auto category = knownPgCategory(type);
  return (category && *category != PgTypeCategory::Text) ||
         (type.arrayDimensions && type.opaqueName.empty()) || pgJsonType(type);
}
bool pgDifferentArrayElements(SqlType left, SqlType right) {
  left.arrayDimensions = right.arrayDimensions = 0;
  const auto a = knownPgCategory(left), b = knownPgCategory(right);
  if (!a || !b) return false;
  if (a != b) return true;
  if (*a == PgTypeCategory::Numeric) {
    if ((left.family == TypeFamily::Integer) != (right.family == TypeFamily::Integer) ||
        (left.family == TypeFamily::Floating) != (right.family == TypeFamily::Floating)) return true;
    return left.bits && right.bits && left.bits != right.bits;
  }
  if (*a == PgTypeCategory::DateTime) {
    return left.family != right.family ||
        (left.timeZone != TimeZoneKind::Unknown && right.timeZone != TimeZoneKind::Unknown && left.timeZone != right.timeZone);
  }
  return false;
}
SqlType pgCommon(const std::vector<SqlType> &types) {
  if (types.empty()) return {};
  std::vector<SqlType> concrete;
  concrete.reserve(types.size());
  for (const auto &type : types)
    if (!pgUntyped(type)) concrete.push_back(type);
  if (concrete.empty()) {
    SqlType text;
    text.family = TypeFamily::VarCharacter;
    text.flavor = "TEXT";
    text.nationalCharacter = false;
    text.lengthUnit = LengthUnit::Characters;
    text.nullability = combined(types);
    return text;
  }
  auto chosen = pgNumericCommon(concrete);
  chosen.nullability = combined(types);
  if (concrete.size() != types.size()) {
    // Coercing an untyped value does not prove that it has a declared
    // typmod, even when the surrounding expression chooses that base type.
    chosen.precision.reset();
    chosen.scale.reset();
    chosen.length.reset();
  }
  return chosen;
}
bool nonJsonMySqlType(TypeFamily family) {
  switch (family) {
  case TypeFamily::Integer: case TypeFamily::Numeric: case TypeFamily::Decimal: case TypeFamily::Floating:
  case TypeFamily::Boolean: case TypeFamily::Date: case TypeFamily::Time:
  case TypeFamily::Timestamp: case TypeFamily::Interval:
    return true;
  default:
    return false;
  }
}
std::string_view trimMySqlNumber(std::string_view text) {
  constexpr std::string_view whitespace = " \t\r\n\f\v";
  const auto begin = text.find_first_not_of(whitespace);
  if (begin == text.npos) return {};
  return text.substr(begin, text.find_last_not_of(whitespace) - begin + 1);
}
bool mySqlJsonDefaultFits(const ModelSelect &query, const ModelExpression &expression, const SqlType &type) {
  const auto *literal = &expression;
  bool negative = false;
  if (expression.kind == ExprKind::Unary && expression.operands.size() == 1) {
    negative = expression.value == "-";
    literal = &query.expressions.at(expression.operands.front());
  }
  if (type.family == TypeFamily::VarCharacter && type.length && literal->kind == ExprKind::String &&
      std::none_of(literal->value.begin(), literal->value.end(), [](unsigned char ch) { return ch >= 128; }))
    return literal->value.size() <= *type.length;
  if (type.family != TypeFamily::Integer && type.family != TypeFamily::Decimal) return true;
  if (literal->kind != ExprKind::Number && literal->kind != ExprKind::String) return true;

  auto value = trimMySqlNumber(literal->value);
  if (!value.empty() && (value.front() == '-' || value.front() == '+')) {
    negative = value.front() == '-';
    value.remove_prefix(1);
  }
  if (type.family == TypeFamily::Integer) {
    if (literal->kind == ExprKind::Number && value.find_first_of("eE") != value.npos) return true;
    std::uint64_t magnitude = 0;
    if (value.empty()) return false;
    const auto end = value.data() + value.size();
    const auto integer = std::from_chars(value.data(), end, magnitude);
    if (integer.ec != std::errc{} || integer.ptr != end) return false;
    if (type.unsignedInteger.value_or(false)) return !negative || magnitude == 0;
    return magnitude <= std::uint64_t(std::numeric_limits<std::int64_t>::max()) + unsigned(negative);
  }
  if (!type.precision || !type.scale || value.empty()) return true;
  const auto dot = value.find('.');
  const auto whole = value.substr(0, dot);
  const auto fraction = dot == value.npos ? std::string_view{} : value.substr(dot + 1);
  if (whole.find_first_not_of("0123456789") != whole.npos ||
      fraction.find_first_not_of("0123456789") != fraction.npos)
    return true; // Native exponent and character-set conversion.
  const auto first = whole.find_first_not_of('0');
  const auto last = fraction.find_last_not_of('0');
  return (first == whole.npos || whole.size() - first <= std::size_t(*type.precision - *type.scale)) &&
         (last == fraction.npos || last < std::size_t(*type.scale));
}
class Inference {
  Compilation &c;
  std::vector<std::vector<unsigned char>> states;
  std::vector<std::vector<bool>> nullableTables;
  std::size_t visits=0;
  std::map<std::uint32_t,std::shared_ptr<const SqlType>> localTypes;
  const SqlType *localType(std::uint32_t symbol) const {
    if (!symbol) return nullptr;
    if (c.names.localScope) return c.names.localScope->type(symbol);
    const auto found = localTypes.find(symbol);
    return found == localTypes.end() ? nullptr : found->second.get();
  }
  struct LambdaTypeSource {
    QueryId query;
    ExprId list, seed;
    bool index;
    bool columnName = false;
  };
  std::unordered_map<std::uint32_t, LambdaTypeSource> lambdaTypes;
  struct OracleIteratorTypeSource {
    QueryId query = 0;
    ExprId expression = 0;
    bool index = false;
    std::optional<SqlType> declared;
    std::shared_ptr<const TableDefinition> declaredRecord;
  };
  std::unordered_map<std::uint32_t, OracleIteratorTypeSource> oracleIteratorTypes;
  std::map<std::pair<QueryId, std::size_t>, SqlType> valuesTypes;
  std::map<std::pair<QueryId, std::size_t>, std::optional<std::vector<ColumnDefinition>>> trinoUnnestTypes;
  std::map<QueryId, SqlType> googleSqlValueTypes;
  std::map<std::pair<QueryId, std::size_t>, std::optional<std::vector<ColumnDefinition>>> sparkSourceTypes;
  std::map<std::tuple<QueryId,std::size_t,std::size_t>,SqlType> unpivotTypes;
  std::map<std::pair<QueryId,ExprId>, SqlType> arrayCastTypes;
  std::map<std::pair<QueryId,ExprId>,std::vector<std::size_t>> arrayShapes;
  std::map<std::string, std::optional<SqlType>, std::less<>> sqlServerXmlValueTypes;
  [[noreturn]] void limit(const char *text) {c.report(DiagnosticCode::ResourceLimit,{},text);throw CompilationAborted{};}
  void tick(std::size_t depth) {
    if((++visits & 255u)==0)checkStop(c);
    if(depth>std::min<std::size_t>(256,c.options.limits.nesting) || visits>std::min<std::size_t>(1000000,std::max<std::size_t>(1,c.options.limits.nodes))*16)
      limit("SQL type inference visit/depth limit exceeded");
  }
  TypeId intern(SqlType type) {
    try{return c.model.types.intern(std::move(type),c.options.limits.types);}
    catch(const std::length_error &e){limit(e.what());}
    catch(const std::invalid_argument &){return 0;} // Invalid optional external facts remain unknown.
  }
  void validate(const BasicTypeSpec<std::vector<std::string>> &syntax, TypeUse use,
                const ModelStatement &query) {
    const auto type = resolveDeclaredType(syntax, c.model.sourceProfile(query), use);
    if(!type.error.empty())c.report(DiagnosticCode::InvalidQueryShape,syntax.origin,type.error);
    intern(type.error.empty()?type.type:SqlType{});
  }
  std::optional<SqlType> sqlServerXmlValueType(const std::string &literal) {
    if (const auto found = sqlServerXmlValueTypes.find(literal); found != sqlServerXmlValueTypes.end())
      return found->second;
    const auto result = catalogTypeFromText(Dialect::SQLServer, literal);
    // Common return types repeat across projections. Bound the cache for
    // queries with many independently chosen type literals.
    if (sqlServerXmlValueTypes.size() < 64 && literal.size() < 256)
      sqlServerXmlValueTypes.emplace(literal, result);
    return result;
  }
  SqlType commonResult(const std::vector<SqlType> &types,
                       std::optional<SourceRange> conflict = {}) {
    if (c.dialect == Dialect::Trino) return trinoCommonTypes(types, 0);
    if (c.dialect != Dialect::PostgreSQL) return common(types);
    if (conflict) {
      std::optional<PgTypeCategory> category;
      for (const auto &type : types) {
        const auto known = knownPgCategory(type);
        if (!known) continue;
        if (category && *category != *known) {
          c.report(DiagnosticCode::InvalidQueryShape, *conflict,
                   "expression combines incompatible PostgreSQL type categories");
          return {};
        }
        category = known;
      }
    }
    return pgCommon(types);
  }
  SqlType trinoCommonTypes(const std::vector<SqlType> &types, std::size_t depth) {
    tick(depth);
    const auto first = std::find_if(types.begin(), types.end(), [](const auto &type) {
      return type.structured || type.arrayDimensions || type.family != TypeFamily::Null;
    });
    if (first == types.end() || !first->structured) {
      if (first != types.end() && first->family == TypeFamily::Integer) {
        auto widened = *first;
        const auto fits = [&](const SqlType &next) {
          return (next.family == TypeFamily::Null && !next.arrayDimensions) || trinoWidenIntegers(widened, next);
        };
        if (std::all_of(types.begin(), types.end(), fits)) {
          widened.nullability = combined(types);
          return widened;
        }
      }
      return common(types);
    }
    const auto &shape = *first->structured;
    auto names = shape.names;
    for (const auto &type : types) {
      if (type.family == TypeFamily::Null && !type.arrayDimensions) continue;
      if (!type.structured || type.arrayDimensions != first->arrayDimensions ||
          type.structured->kind != shape.kind || type.structured->fields.size() != shape.fields.size())
        return {};
      for (std::size_t i = 0; i < names.size(); ++i)
        if (type.structured->names.size() <= i || asciiUpper(names[i]) != asciiUpper(type.structured->names[i]))
          names[i].clear();
    }
    auto merged = std::make_shared<StructuredSqlType>();
    merged->kind = shape.kind;
    merged->names = std::move(names);
    for (std::size_t i = 0; i < shape.fields.size(); ++i) {
      std::vector<SqlType> fields;
      for (const auto &type : types)
        if (type.structured) fields.push_back(type.structured->fields[i]);
      merged->fields.push_back(trinoCommonTypes(fields, depth + 1));
    }
    auto result = *first;
    result.nullability = combined(types);
    result.structured = std::move(merged);
    return result;
  }
  static bool googleSqlDateLiteral(std::string_view text) {
    const auto first = text.find('-'), last = text.rfind('-');
    if (first != 4 || first == last || last - first < 2 || last - first > 3 ||
        text.size() - last < 2 || text.size() - last > 3) return false;
    const auto digits = [](std::string_view field) {
      int number = 0;
      for (char digit : field) {
        if (digit < '0' || digit > '9') return 0;
        number = number * 10 + digit - '0';
      }
      return number;
    };
    const auto year = digits(text.substr(0, first));
    const auto month = digits(text.substr(first + 1, last - first - 1));
    const auto day = digits(text.substr(last + 1));
    if (!year || !month || month > 12 || !day) return false;
    constexpr int days[]{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    const bool leap = month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
    return day <= days[month - 1] + leap;
  }

  bool googleSqlTimeLiteral(std::string_view text) {
    const auto first = text.find(':'), last = text.rfind(':'), point = text.find('.');
    if (first == text.npos || first == last || (point != text.npos && point < last)) return false;
    const auto secondsEnd = point == text.npos ? text.size() : point;
    const auto fieldWithin = [](std::string_view field, int maximum) {
      if (field.empty() || field.size() > 2 || field.front() < '0' || field.front() > '9') return false;
      int number = 0;
      const auto end = field.data() + field.size();
      const auto result = std::from_chars(field.data(), end, number);
      return result.ec == std::errc{} && result.ptr == end && number <= maximum;
    };
    if (!fieldWithin(text.substr(0, first), 23) ||
        !fieldWithin(text.substr(first + 1, last - first - 1), 59) ||
        !fieldWithin(text.substr(last + 1, secondsEnd - last - 1), 60)) return false;
    if (point == text.npos) return true;
    if (point == text.size() - 1) return false;
    for (char digit : text.substr(point + 1)) {
      tick(0);
      if (digit < '0' || digit > '9') return false;
    }
    return true;
  }

  bool googleSqlDecimalLiteral(std::string_view text, const SqlType &type) {
    const auto first = text.find_first_not_of(" \t\r\n");
    if (first == text.npos) return false;
    text = text.substr(first, text.find_last_not_of(" \t\r\n") - first + 1);
    if (text.front() == '+' || text.front() == '-') text.remove_prefix(1);
    std::int64_t digits = 0, integerDigits = 0;
    std::optional<std::int64_t> firstSignificant;
    bool point = false;
    std::size_t offset = 0;
    for (; offset < text.size(); ++offset) {
      tick(0);
      const char ch = text[offset];
      if (ch == '.' && !point) {
        point = true;
      } else if (ch >= '0' && ch <= '9') {
        if (ch != '0' && !firstSignificant) firstSignificant = digits;
        ++digits;
        if (!point) ++integerDigits;
      } else {
        break;
      }
    }
    if (!digits) return false;
    int exponent = 0;
    if (offset < text.size()) {
      const char marker = text[offset++];
      if (marker != 'e' && marker != 'E') return false;
      auto exp = text.substr(offset);
      if (!exp.empty() && exp.front() == '+') {
        exp.remove_prefix(1);
        if (!exp.empty() && exp.front() == '-') return false;
      }
      const auto parsed = std::from_chars(exp.data(), exp.data() + exp.size(), exponent);
      if (parsed.ec != std::errc{} || parsed.ptr != exp.data() + exp.size()) return false;
    }
    if (!firstSignificant || !type.precision || !type.scale) return true;
    const auto whole = integerDigits - *firstSignificant + exponent;
    // BIGNUMERIC has part of a 39th integral digit. Leave its exact boundary to the engine.
    const int limit = *type.precision - *type.scale + int(type.flavor == "bignumeric");
    return whole <= limit;
  }

  bool googleSqlCoercible(const ModelStatement &q, ExprId id,
                           const SqlType &input, const SqlType &target, std::size_t depth) {
    tick(depth);
    if (input.family == TypeFamily::Null) return true;
    if (input.arrayDimensions != target.arrayDimensions) return false;
    if (input.structured && target.structured) {
      const auto &left = *input.structured, &right = *target.structured;
      if (left.kind != right.kind || left.fields.size() != right.fields.size()) return false;
      const ModelExpression *expr = id ? &q.expressions.at(id) : nullptr;
      for (std::size_t field = 0; field < left.fields.size(); ++field) {
        const auto child = expr && expr->kind == ExprKind::Row && field < expr->operands.size()
            ? expr->operands[field] : ExprId{};
        if (!googleSqlCoercible(q, child, left.fields[field], right.fields[field], depth + 1)) return false;
      }
      return true;
    }
    if (input.family == TypeFamily::Unknown && input.opaqueName.empty() && !input.structured) return true;
    if (target.family == TypeFamily::Unknown && target.opaqueName.empty() && !target.structured) return true;
    if (input.family == target.family && !input.structured && !target.structured) {
      if (!input.opaqueName.empty() && !target.opaqueName.empty()) return input.opaqueName == target.opaqueName;
      if (input.family == TypeFamily::Timestamp && input.timeZone != TimeZoneKind::Unknown &&
          target.timeZone != TimeZoneKind::Unknown) return input.timeZone == target.timeZone;
      if (input.family == TypeFamily::Decimal && input.flavor == "bignumeric")
        return target.flavor == "bignumeric";
      return !input.arrayDimensions || input.bits == target.bits;
    }
    if (input.arrayDimensions) return false;
    if (input.family == TypeFamily::Integer &&
        (target.family == TypeFamily::Floating || target.family == TypeFamily::Decimal)) return true;
    if (input.family == TypeFamily::Decimal && target.family == TypeFamily::Floating) return true;
    if (c.options.extension != SqlExtension::Spanner && input.family == TypeFamily::Date &&
        target.family == TypeFamily::Timestamp && target.timeZone == TimeZoneKind::Without) return true;
    if (!id) return false;
    const auto &value = q.expressions.at(id);
    if (value.kind == ExprKind::String && input.family == TypeFamily::String) {
      if (target.family == TypeFamily::Date) return googleSqlDateLiteral(value.value);
      if (target.family == TypeFamily::Time) return googleSqlTimeLiteral(value.value);
      return target.family == TypeFamily::Timestamp;
    }
    if (input.family == TypeFamily::Floating && target.family == TypeFamily::Decimal) {
      const bool sign = value.kind == ExprKind::Unary && (value.value == "+" || value.value == "-");
      const auto &literal = sign ? q.expressions.at(value.operands.front()) : value;
      return literal.kind == ExprKind::Number && googleSqlDecimalLiteral(literal.value, target);
    }
    return false;
  }

  bool googleSqlComparable(const SqlType &type, std::size_t depth = 0) {
    tick(depth);
    if (type.arrayDimensions) return false;
    if (type.structured)
      return std::all_of(type.structured->fields.begin(), type.structured->fields.end(),
                         [&](const auto &field) { return googleSqlComparable(field, depth + 1); });
    if (type.opaqueName.size() != 1) return true;
    const auto name = asciiUpper(type.opaqueName.front());
    return name != "JSON" && name != "GEOGRAPHY";
  }

  SqlType googleSqlInUnnest(const ModelStatement &q, const ModelExpression &predicate,
                           const SqlType &subject, SqlType input) {
    const auto &array = q.expressions.at(predicate.operands[1]);
    if (!input.arrayDimensions) {
      if (input.family != TypeFamily::Unknown || !input.opaqueName.empty() || input.structured)
        c.report(DiagnosticCode::InvalidQueryShape, array.origin, "GoogleSQL IN UNNEST requires an array argument");
      return categoryType(ValueType::Boolean, Nullability::Nullable);
    }
    --input.arrayDimensions;
    const bool emptyConstructor = array.kind == ExprKind::ArrayConstructor && !array.query && array.operands.empty();
    const bool emptyUntyped = emptyConstructor && !array.castType;
    const auto &value = q.expressions.at(predicate.operands.front());
    if (!googleSqlComparable(subject) || (!emptyUntyped && !googleSqlComparable(input)))
      c.report(DiagnosticCode::InvalidQueryShape, value.origin, "GoogleSQL IN UNNEST requires equality-comparable values");
    else if (!emptyUntyped && !googleSqlCoercible(q, predicate.operands.front(), subject, input, 0))
      c.report(DiagnosticCode::InvalidQueryShape, value.origin, "GoogleSQL IN UNNEST value does not coerce to the array element type");
    const bool castNull = array.kind == ExprKind::Cast && !array.operands.empty() &&
        q.expressions.at(array.operands.front()).kind == ExprKind::Null;
    return categoryType(ValueType::Boolean, emptyConstructor || castNull ? Nullability::NotNull : Nullability::Nullable);
  }

  SqlType googleSqlArrayType(const ModelStatement &query, const ModelExpression &e,
                             const std::vector<SqlType> &elements) {
    if (std::any_of(elements.begin(), elements.end(), [](const auto &element) { return element.arrayDimensions > 0; })) {
      c.report(DiagnosticCode::InvalidQueryShape, e.origin, "GoogleSQL ARRAY elements cannot be arrays");
      return {};
    }
    SqlType type;
    if (e.castType) {
      const auto declared = resolveDeclaredType(*e.castType, c.model.sourceProfile(), TypeUse::Literal);
      if (!declared.error.empty()) {
        c.report(DiagnosticCode::InvalidQueryShape, e.castType->origin, declared.error);
        return {};
      }
      type = declared.type;
      --type.arrayDimensions;
      for (std::size_t i = 0; i < elements.size(); ++i)
        if (!googleSqlCoercible(query, e.operands[i], elements[i], type, 0))
          c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(e.operands[i]).origin,
                   "GoogleSQL ARRAY element does not coerce to its declared type");
    } else {
      type = trinoCommonTypes(elements, 0);
      if (std::all_of(elements.begin(), elements.end(), [](const auto &item) { return item.family == TypeFamily::Null; })) {
        type.family = TypeFamily::Integer;
        type.bits = 64;
        type.unsignedInteger = false;
      } else if (type.family == TypeFamily::Unknown && !type.structured && type.opaqueName.empty()) {
        const SqlType *supertype = nullptr;
        for (const auto &item : elements) {
          tick(0);
          const int rank = item.family == TypeFamily::Floating ? 3 : item.family == TypeFamily::Decimal ? 2 : 1;
          const int current = !supertype ? 0 : supertype->family == TypeFamily::Floating ? 3 :
              supertype->family == TypeFamily::Decimal ? 2 : 1;
          if (item.family != TypeFamily::Null && item.family != TypeFamily::Unknown && rank > current)
            supertype = &item;
        }
        if (supertype) {
          for (std::size_t i = 0; i < elements.size(); ++i) {
            if (!googleSqlCoercible(query, e.operands[i], elements[i], *supertype, 0)) {
              c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(e.operands[i]).origin,
                       "GoogleSQL ARRAY elements have incompatible types");
              return {};
            }
          }
          type = *supertype;
        }
      }
    }
    ++type.arrayDimensions;
    type.nullability = Nullability::NotNull;
    return type;
  }

  SqlType crateDbArrayType(const std::vector<SqlType> &elements) {
    std::map<std::string, SqlType> fields;
    int dimensions = 0;
    bool objects = false, exact = true, other = false;
    for (const auto &element : elements) {
      tick(0);
      dimensions = std::max(dimensions, element.arrayDimensions);
      if (element.family == TypeFamily::Null && !element.arrayDimensions) continue;
      if (element.flavor != "crate-object" && element.flavor != "crate-object-literal") {
        other = true;
        continue;
      }
      objects = true;
      exact = exact && element.flavor == "crate-object-literal" && element.structured;
      if (!element.structured) continue;
      const auto &row = *element.structured;
      for (std::size_t index = 0; index < row.names.size(); ++index) {
        tick(0);
        const auto &type = row.fields[index];
        const auto [entry, added] = fields.try_emplace(row.names[index], type);
        if (!added && entry->second != type) entry->second = common({entry->second, type});
        if (fields.size() > c.options.limits.columnsPerQuery) {
          SqlType fallback;
          fallback.flavor = "crate-object";
          fallback.opaqueName = {"OBJECT"};
          fallback.arrayDimensions = dimensions + 1;
          return fallback;
        }
      }
    }
    auto type = common(elements);
    if (objects && !other) {
      auto row = std::make_shared<StructuredSqlType>();
      row->kind = StructuredTypeKind::Row;
      for (auto &[name, field] : fields) {
        row->names.push_back(name);
        field.nullability = Nullability::Nullable;
        row->fields.push_back(std::move(field));
      }
      type.opaqueName = {"OBJECT"};
      type.flavor = exact ? "crate-object-literal" : "crate-object";
      type.structured = std::move(row);
    }
    type.arrayDimensions = dimensions + 1;
    type.nullability = Nullability::NotNull;
    return type;
  }

  SqlType arrayType(QueryId query,ExprId id,const ModelExpression &e,std::vector<SqlType> elements) {
    if (c.options.extension == SqlExtension::CrateDb) return crateDbArrayType(elements);
    if (c.options.extension == SqlExtension::DuckDb) {
      const auto type = common(elements);
      auto list = type;
      if (elements.empty()) list.family = TypeFamily::Null;
      ++list.arrayDimensions;
      list.nullability = Nullability::NotNull;
      return list;
    }
    if (c.dialect == Dialect::GoogleSql) return googleSqlArrayType(c.model.at(query - 1), e, elements);
    if (c.dialect == Dialect::Trino || isWarehouseSql(c.dialect)) {
      auto type = trinoCommonTypes(elements, 0);
      if (elements.empty()) type.family = TypeFamily::Null;
      ++type.arrayDimensions;
      type.nullability = Nullability::NotNull;
      return type;
    }
    if (c.dialect == Dialect::H2) {
      int dimensions = 0;
      for (auto &element : elements) {
        dimensions = std::max(dimensions, element.arrayDimensions);
        element.arrayDimensions = 0;
      }
      auto type = commonResult(elements, e.origin);
      if (elements.empty()) type.family = TypeFamily::Null;
      type.arrayDimensions = dimensions + 1;
      type.nullability = Nullability::NotNull;
      return type;
    }
    const auto key=std::make_pair(query,id);
    const auto expected=arrayCastTypes.find(key);
    if (elements.empty() && expected==arrayCastTypes.end()) {
      c.report(DiagnosticCode::InvalidQueryShape,e.origin,"an empty PostgreSQL ARRAY requires an explicit array cast");
      return {};
    }
    bool nested=false,scalar=false;
    for (auto &element:elements) {
      nested|=element.arrayDimensions>0;
      scalar|=!element.arrayDimensions && element.family!=TypeFamily::Unknown && element.family!=TypeFamily::Null;
      element.arrayDimensions=0;
    }
    if (nested && scalar) {
      c.report(DiagnosticCode::InvalidQueryShape,e.origin,"PostgreSQL ARRAY cannot mix scalar and array elements");
      return {};
    }
    auto type=expected==arrayCastTypes.end()?commonResult(elements,e.origin):expected->second;
    if (type.family==TypeFamily::Unknown && type.opaqueName.empty()) return type;
    // PostgreSQL stores the element type in the SQL type identity. The
    // actual dimensions belong to each array value, even after a cast.
    type.arrayDimensions=1;
    type.nullability=Nullability::NotNull;

    std::vector<std::size_t> shape{elements.size()};
    if (nested) {
      const auto &expressions=c.model.queries[query-1].expressions;
      const std::vector<std::size_t> empty{0};
      const std::vector<std::size_t> *extent=nullptr;
      bool allKnown=true;
      for (auto child:e.operands) {
        tick(0);
        const auto known=arrayShapes.find({query,child});
        const auto &value=expressions.at(child);
        const auto &valueType=c.model.types.get(value.sqlType);
        const bool literalNull=value.kind==ExprKind::Null ||
            (value.kind==ExprKind::Cast && valueType.arrayDimensions && valueType.opaqueName.empty() &&
             value.operands.size()==1 &&
             expressions.at(value.operands.front()).kind==ExprKind::Null);
        const auto *current=known!=arrayShapes.end()?&known->second:literalNull?&empty:nullptr;
        if (!current) { allKnown=false; continue; }
        if (extent && *extent!=*current) {
          c.report(DiagnosticCode::InvalidQueryShape,e.origin,"PostgreSQL multidimensional arrays require matching dimensions");
          return type;
        }
        extent=current;
      }
      if (!allKnown || !extent) return type;
      if (*extent==empty) shape=empty;
      else shape.insert(shape.end(),extent->begin(),extent->end());
    } else if (std::any_of(elements.begin(),elements.end(),[](const auto &element) {
      return element.family==TypeFamily::Unknown && !pgUntyped(element);
    })) return type;
    if (shape.size()>postgresArrayMaxDimensions) {
      c.report(DiagnosticCode::InvalidQueryShape,e.origin,"PostgreSQL array values support at most six dimensions");
      return type;
    }
    arrayShapes.insert_or_assign(key,std::move(shape));
    return type;
  }
  void declarations(ModelStatement &q) {
    if(!q.ddl)return;
    auto column=[&](const auto &col){validate(col.type, TypeUse::Declaration, q);};
    for(const auto &col:q.ddl->definitions)column(col);
    for(const auto &action:q.ddl->actions) {
      if(action.column)column(*action.column);
      if(action.type)validate(*action.type, TypeUse::Declaration, q);
    }
    if(q.kind!=StatementKind::Create || q.ddl->object!=ObjectKind::Table || q.tables.empty() || !q.tables.front().pseudo || !q.tables.front().definition)return;
    auto definition=*q.tables.front().definition;
    for(std::size_t i=0;i<definition.columns.size() && i<q.ddl->definitions.size();++i) {
      const auto &syntax=q.ddl->definitions[i];
      const bool spanner = c.options.extension == SqlExtension::Spanner;
      const bool auroraDsql = c.options.extension == SqlExtension::AuroraDsql;
      const bool nativeType = spanner || auroraDsql || c.options.extension == SqlExtension::MariaDbOracle ||
          c.options.extension == SqlExtension::Redshift ||
          c.options.extension == SqlExtension::SpannerPostgres ||
          c.options.extension == SqlExtension::EdbAdvancedServer || c.dialect == Dialect::H2;
      auto column=declaredColumn(syntax, nativeType ? c.model.sourceProfile(q) : DialectProfile{c.dialect});
      auto type=*column.sqlType;
      for(const auto &key:q.ddl->constraints)if(!spanner && key.kind==ConstraintKind::PrimaryKey &&
          std::find(key.columns.begin(),key.columns.end(),syntax.name)!=key.columns.end()) {
        const bool rowid=c.dialect==Dialect::SQLite && key.columns.size()==1 && syntax.type.name.size()==1 &&
          asciiUpper(syntax.type.name[0])=="INTEGER" && syntax.type.arguments.empty() &&
          (syntax.type.nameQuoted.empty() || !syntax.type.nameQuoted[0]);
        if(key.deferrable!=true && (c.dialect!=Dialect::SQLite || rowid))type.nullability=Nullability::NotNull;
        else if(c.dialect!=Dialect::SQLite && !column.nonNullKnown)type.nullability=Nullability::Unknown;
      }
      column.sqlType=std::make_shared<const SqlType>(std::move(type));
      definition.columns[i]=std::move(column);
    }
    q.tables.front().definition=std::make_shared<const TableDefinition>(std::move(definition));
  }
  void outerNullable(std::size_t query) {
    const auto &q=c.model.queries[query];auto &nullable=nullableTables[query];nullable.resize(q.tables.size());
    if (q.postgresReturning) {
      const bool losesSource = q.kind == StatementKind::Merge &&
          std::any_of(q.mergeClauses.begin(), q.mergeClauses.end(), [](const auto &branch) {
            return branch.match == MergeMatch::NotMatchedSource && branch.action != MergeAction::Nothing;
          });
      for (std::size_t i = 0; i < q.tables.size(); ++i) {
        const auto &table = q.tables[i];
        if (table.rowVersion) nullable[i] = dmlRowVersionMayBeMissing(q, *table.rowVersion);
        else if (losesSource && !table.pseudo && q.targetTable != i) nullable[i] = true;
      }
    }
    auto mark=[&](RelationId root) {
      std::vector<RelationId> work{root};std::set<RelationId> seen;
      while(!work.empty()) {
        tick(0);const auto id=work.back();work.pop_back();
        if(!id || id>q.relations.size() || !seen.insert(id).second)continue;
        const auto &r=q.relations[id-1];
        if(!r.left && !r.right){if(r.table<nullable.size())nullable[r.table]=true;}
        else {work.push_back(r.left);work.push_back(r.right);}
      }
    };
    for(const auto &r:q.relations) {
      if(r.join==JoinKind::Left || r.join==JoinKind::Full)mark(r.right);
      if(r.join==JoinKind::Right || r.join==JoinKind::Full)mark(r.left);
    }
  }
  SqlType projectedComposite(const ModelStatement &query, const ModelProjection &projection,
                             std::size_t column, std::size_t depth) {
    if (!projection.compositeFields || column >= projection.compositeFields->columns.size()) return {};
    const auto &whole = query.expressions.at(projection.expression);
    const auto &field = projection.compositeFields->columns[column];
    if (whole.kind == ExprKind::Star && !projection.trinoWildcardAliases.empty()) {
      if (column < projection.trinoWildcardColumns.size())
        return binding(projection.trinoWildcardColumns[column], depth + 1);
      return field.sqlType ? *field.sqlType : categoryType(field.type);
    }
    const auto &input = query.expressions.at(whole.operands.front());
    if (whole.kind == ExprKind::TrinoRowWildcard) {
      const auto row = expression(query.id, whole.operands.front(), depth + 1);
      if (row.structured && !row.arrayDimensions && row.structured->kind == StructuredTypeKind::Row &&
          column < row.structured->fields.size()) {
        auto field = row.structured->fields[column];
        if (row.nullability != Nullability::NotNull) field.nullability = Nullability::Nullable;
        return field;
      }
    } else if (input.kind == ExprKind::Row)
      return expression(query.id, input.operands.at(column), depth + 1);
    if (input.rowBinding) {
      const auto &row = *input.rowBinding;
      const auto *record = postgresCompositeDefinition(c.model, input, c.options);
      if (record && record->columns.size() == projection.compositeFields->columns.size())
        return binding({row.table, column, row.scope}, depth + 1);
    }
    return field.sqlType ? *field.sqlType : categoryType(field.type);
  }
  SqlType projected(QueryId query,std::size_t column,std::size_t depth) {
    if(!query || query>c.model.queries.size())return {};
    const auto &q=c.model.queries[query-1];
    if (q.sqlServerOutput && q.sqlServerOutput->mode != SqlServerOutputMode::Browse)
      return column == 0 ? sqlServerSerializedType(*q.sqlServerOutput) : SqlType{};
    const auto &fields=q.kind==StatementKind::Select?q.projections:q.returning;
    if (q.hasCompositeExpansion) {
      for (const auto &projection : fields) {
        const auto &item = q.expressions.at(projection.expression);
        if (const auto &shape = projection.compositeFields) {
          if (column < shape->columns.size() && shape->arityKnown)
            return projectedComposite(q, projection, column, depth);
          if (!shape->arityKnown) return {};
          column -= shape->columns.size();
        } else if (item.kind == ExprKind::Star) {
          return {};
        } else if (column-- == 0) {
          return expression(query, projection.expression, depth + 1);
        }
      }
      return {};
    }
    if(column>=fields.size())return {};
    // An expanded star can shift later expression ordinals. Its bound
    // definition supplies the column's type when this is a returning shape.
    if (q.expressions.at(fields[column].expression).kind==ExprKind::Star ||
        (q.kind!=StatementKind::Select && std::any_of(fields.begin(),fields.end(),[&](const auto &field) {
          return q.expressions.at(field.expression).kind==ExprKind::Star;
        }))) return {};
    return expression(query,fields[column].expression,depth+1);
  }
  enum class OracleTypeGroup { Numeric, Character, DateTime, Interval, Binary };
  static std::optional<OracleTypeGroup> oracleTypeGroup(const SqlType &type) {
    if (type.arrayDimensions || !type.opaqueName.empty()) return {};
    switch (type.family) {
    case TypeFamily::Integer:case TypeFamily::Numeric:case TypeFamily::Decimal:case TypeFamily::Floating:
      return OracleTypeGroup::Numeric;
    case TypeFamily::Character:case TypeFamily::VarCharacter:case TypeFamily::String:
      return OracleTypeGroup::Character;
    case TypeFamily::Date:case TypeFamily::Time:case TypeFamily::Timestamp:
      return OracleTypeGroup::DateTime;
    case TypeFamily::Interval:return OracleTypeGroup::Interval;
    case TypeFamily::Binary:case TypeFamily::VarBinary:case TypeFamily::Bytes:
      return OracleTypeGroup::Binary;
    default:return {};
    }
  }
  SqlType unpivotCharacter() {
    auto type=catalogTypeFromText(c.dialect,"VARCHAR2(128)").value_or(SqlType{});
    type.length.reset();
    return type;
  }
  SqlType oracleUnpivotType(const std::vector<SqlType> &types,
                            const std::vector<SourceRange> &origins,bool label) {
    std::optional<OracleTypeGroup> group;
    bool unknown=false;
    for (std::size_t i=0;i<types.size();++i) {
      const auto &type=types[i];
      if (type.family==TypeFamily::Null) continue;
      const auto found=oracleTypeGroup(type);
      if (!found) unknown=true;
      else if (group && group!=found) {
        c.report(DiagnosticCode::InvalidQueryShape,origins[i],label?
            "corresponding UNPIVOT labels require compatible data types":
            "corresponding Oracle UNPIVOT measures require the same data type group");
        return {};
      } else group=found;
    }
    auto combinedType=common(types);
    if (unknown) return combinedType;
    if (group==OracleTypeGroup::Numeric) {
      const auto rank=[](const SqlType &type) {
        return type.family==TypeFamily::Floating?type.bits.value_or(32):0;
      };
      const auto widest=std::max_element(types.begin(),types.end(),[&](const auto &a,const auto &b) { return rank(a)<rank(b); });
      if (widest!=types.end() && rank(*widest)>0) combinedType=*widest;
      else if (label || combinedType.family!=TypeFamily::Decimal)
        combinedType=catalogTypeFromText(c.dialect,"NUMBER").value_or(SqlType{});
    } else if (group==OracleTypeGroup::Character && (label || combinedType.family==TypeFamily::Unknown)) {
      combinedType=unpivotCharacter();
      if (!label && std::all_of(types.begin(),types.end(),[](const auto &type) {
            return type.family==TypeFamily::Character || type.family==TypeFamily::Null;
          })) combinedType.family=TypeFamily::Character;
    } else if (!group && label && combinedType.family==TypeFamily::Null) {
      combinedType=unpivotCharacter();
    }
    combinedType.nullability=combined(types);
    return combinedType;
  }
  SqlType unpivotDescriptor(const ModelStatement &q,std::size_t tableIndex,std::size_t index,std::size_t depth) {
    const auto &table=q.tables.at(tableIndex);
    const auto &shape=*table.unpivot;
    if (c.dialect!=Dialect::Oracle) return {};
    auto [cached,fresh]=unpivotTypes.try_emplace({q.id,tableIndex,index});
    if (!fresh) return cached->second;
    std::vector<SqlType> types;
    std::vector<SourceRange> origins;
    for (const auto &input:shape.inputs) {
      tick(depth);
      if (input.labels.empty()) {
        auto type=categoryType(ValueType::String);
        type.nullability=Nullability::NotNull;
        types.push_back(std::move(type));
        origins.push_back(input.origin);
      } else {
        if (index>=input.labels.size()) return {};
        const auto id=input.labels[index];
        const auto &label=q.expressions.at(id);
        if (label.kind==ExprKind::Null || (label.kind==ExprKind::String && label.value.empty()))
          types.push_back(categoryType(ValueType::Null));
        else
          types.push_back(expression(q.id,id,depth+1));
        origins.push_back(label.origin);
      }
    }
    return cached->second=oracleUnpivotType(types,origins,true);
  }
  SqlType unpivotMeasure(const ModelStatement &q,std::size_t tableIndex,std::size_t index,std::size_t depth) {
    const auto &table=q.tables.at(tableIndex);
    const auto &shape=*table.unpivot;
    if (!table.unpivotInput || shape.inputOrdinals.size()!=shape.inputs.size() || shape.inputOrdinals.empty()) return {};
    auto [cached,fresh]=unpivotTypes.try_emplace({q.id,tableIndex,shape.descriptors.size()+index});
    if (!fresh) return cached->second;
    std::vector<SqlType> types;
    std::vector<SourceRange> origins;
    std::optional<SqlType> exact;
    bool reported=false;
    for (std::size_t i=0;i<shape.inputOrdinals.size();++i) {
      tick(depth);
      const auto ordinal=shape.inputOrdinals[i].at(index);
      const auto &column=table.unpivotInput->columns.at(ordinal);
      auto input=table.query?projected(table.query,ordinal,depth+1):SqlType{};
      const bool exactType=input.family!=TypeFamily::Unknown || column.sqlType;
      if (input.family==TypeFamily::Unknown) input=column.sqlType?*column.sqlType:categoryType(column.type);
      if (column.nonNullKnown) input.nullability=Nullability::NotNull;
      if (c.dialect==Dialect::SQLServer && exactType &&
          input.family!=TypeFamily::Unknown && input.family!=TypeFamily::Null) {
        auto signature=input;
        signature.nullability=Nullability::Unknown;
        if (!exact) exact=std::move(signature);
        else if (!reported && *exact!=signature) {
          c.report(DiagnosticCode::InvalidQueryShape,shape.inputs[i].origin,
                   "SQL Server UNPIVOT requires identical input column types");
          reported=true;
        }
      }
      types.push_back(std::move(input));
      origins.push_back(shape.inputs[i].origin);
    }
    if (c.dialect==Dialect::Oracle) return cached->second=oracleUnpivotType(types,origins,false);
    return cached->second=commonResult(types,shape.origin);
  }
  SqlType pivotInputType(const ModelTable &table,std::size_t ordinal,std::size_t depth) {
    if (table.query) {
      auto type=projected(table.query,ordinal,depth+1);
      if (type.family!=TypeFamily::Unknown) return type;
    }
    if (!table.pivotInput || ordinal>=table.pivotInput->columns.size()) return {};
    const auto &column=table.pivotInput->columns[ordinal];
    return column.sqlType?*column.sqlType:categoryType(column.type);
  }
  void finalizePostgresPivot(const ModelStatement &query,ModelTable &table) {
    const auto &shape=*table.pivot;
    if (!table.definition || !table.definition->complete || shape.axisOrdinals.empty()) return;
    std::vector<SqlType> axes;
    for (auto ordinal:shape.axisOrdinals) {
      tick(0);
      axes.push_back(pivotInputType(table,ordinal,0));
    }
    for (const auto &bucket:shape.buckets) {
      for (std::size_t i=0;i<bucket.values.size();++i) {
        tick(0);
        const auto axis=knownPgCategory(axes.at(i));
        const auto &constant=query.expressions.at(bucket.values[i]);
        const auto category=knownPgCategory(c.model.types.get(constant.sqlType));
        if (axis && category && axis!=category)
          c.report(DiagnosticCode::InvalidQueryShape,constant.origin,
                   "PIVOT bucket type is incompatible with its axis");
      }
    }
    const auto argument=shape.argumentOrdinal?pivotInputType(table,*shape.argumentOrdinal,0):SqlType{};
    auto result=resolveAggregateType(c.dialect,shape.aggregate,argument);
    if (!result.error.empty()) {
      c.report(DiagnosticCode::InvalidQueryShape,shape.argumentOrigin,result.error);
      return;
    }
    auto definition=*table.definition;
    const auto type=std::make_shared<const SqlType>(std::move(result.type));
    for (std::size_t i=shape.groupingOrdinals.size();i<definition.columns.size();++i) {
      tick(0);
      auto &column=definition.columns[i];
      column.type=valueCategory(*type);
      column.sqlType=type;
    }
    table.definition=std::make_shared<const TableDefinition>(std::move(definition));
    if (table.query && table.pivotInput) {
      auto input=*table.pivotInput;
      const auto set=[&](std::size_t ordinal,const SqlType &value) {
        auto &column=input.columns.at(ordinal);
        if (value.family==TypeFamily::Unknown) return;
        column.type=valueCategory(value);
        column.sqlType=std::make_shared<const SqlType>(value);
      };
      for (std::size_t i=0;i<axes.size();++i)
        set(shape.axisOrdinals[i],axes[i]);
      if (shape.argumentOrdinal) set(*shape.argumentOrdinal,argument);
      table.pivotInput=std::make_shared<const TableDefinition>(std::move(input));
    }
  }
  SqlType h2UnnestElement(QueryId query, ExprId argument, std::size_t depth) {
    auto type = expression(query, argument, depth + 1);
    if (type.arrayDimensions) {
      --type.arrayDimensions;
    } else if (type.opaqueName.empty() || asciiUpper(type.opaqueName.back()) != "JSON") {
      const auto original = type.family;
      type = {};
      if (original != TypeFamily::Unknown) type.family = TypeFamily::Null;
    }
    type.nullability = Nullability::Nullable;
    return type;
  }

  const std::optional<std::vector<ColumnDefinition>> &trinoUnnestColumns(const ModelStatement &query,
      std::size_t table, std::size_t depth) {
    const auto key = std::make_pair(query.id, table);
    if (const auto found = trinoUnnestTypes.find(key); found != trinoUnnestTypes.end()) return found->second;
    const auto &function = *query.tables.at(table).trinoUnnest;
    std::vector<ColumnDefinition> columns;
    bool known = true;
    for (const auto argument : function.syntax.arguments) {
      tick(depth);
      const auto type = expression(query.id, argument, depth + 1);
      auto fields = trinoUnnestFields(type);
      if (fields.empty()) {
        known = false;
        if (type.family != TypeFamily::Unknown || type.structured || !type.opaqueName.empty())
          c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(argument).origin,
                   "Trino UNNEST requires ARRAY or MAP arguments");
      } else if (known) {
        if (fields.size() > c.options.limits.columnsPerQuery - columns.size())
          limit("Trino UNNEST output column limit exceeded");
        columns.insert(columns.end(), std::make_move_iterator(fields.begin()), std::make_move_iterator(fields.end()));
      }
    }
    if (!known) return trinoUnnestTypes.emplace(key, std::nullopt).first->second;
    if (function.syntax.withOrdinality) {
      if (columns.size() == c.options.limits.columnsPerQuery) limit("Trino UNNEST output column limit exceeded");
      columns.push_back({{}, ValueType::Integer, std::make_shared<const SqlType>(trinoOrdinalityType())});
    }
    return trinoUnnestTypes.emplace(key, std::move(columns)).first->second;
  }

  std::optional<SqlType> mergeGoogleSqlValues(const ModelStatement &q, SqlType left, const SqlType &right,
                                               std::size_t depth) {
    tick(depth);
    const auto nullability = combined({left, right});
    if (left.family == TypeFamily::Null ||
        (left.family == TypeFamily::Unknown && !left.structured && left.opaqueName.empty()))
      left = right;
    else if (right.family != TypeFamily::Null &&
             (right.family != TypeFamily::Unknown || right.structured || !right.opaqueName.empty())) {
      if (left.arrayDimensions == right.arrayDimensions && left.structured && right.structured &&
          left.structured->fields.size() == right.structured->fields.size()) {
        auto unionRow = std::make_shared<StructuredSqlType>(*left.structured);
        for (std::size_t i = 0; i < unionRow->fields.size(); ++i) {
          auto field = mergeGoogleSqlValues(q, unionRow->fields[i], right.structured->fields[i], depth + 1);
          if (!field) return {};
          unionRow->fields[i] = std::move(*field);
        }
        left.structured = std::move(unionRow);
      } else if (googleSqlCoercible(q, 0, left, right, depth + 1)) {
        left = right;
      } else if (!googleSqlCoercible(q, 0, right, left, depth + 1)) {
        return {};
      }
    }
    left.nullability = nullability;
    return left;
  }

  const SqlType &googleSqlValueType(const ModelStatement &q, std::size_t depth) {
    tick(depth);
    auto [cached, fresh] = googleSqlValueTypes.try_emplace(q.id);
    if (!fresh) return cached->second;
    if (q.setOperation) {
      const auto &set = *q.setOperation;
      const auto left = googleSqlValueType(c.model.queries.at(set.left - 1), depth + 1);
      const auto &right = googleSqlValueType(c.model.queries.at(set.right - 1), depth + 1);
      if (auto combined = mergeGoogleSqlValues(q, left, right, depth + 1))
        cached->second = std::move(*combined);
      else
        c.report(DiagnosticCode::InvalidQueryShape, set.origin, "GoogleSQL value-table set operands have incompatible types");
      return cached->second;
    }
    const auto &value = *q.googleSqlValueTable;
    if (!value.arityKnown) return cached->second;
    const auto fieldType = [&](const ModelGoogleSqlValueTable::Field &field) {
      if (field.expression) return expression(q.id, field.expression, depth + 1);
      if (field.bindings.size() == 1) return binding(field.bindings.front(), depth + 1);
      std::vector<SqlType> types;
      for (const auto &reference : field.bindings)
        types.push_back(binding(reference, depth + 1));
      return commonResult(types);
    };
    if (value.syntax.mode == GoogleSqlSelectAs::Value) {
      if (value.fields.size() == 1) cached->second = fieldType(value.fields.front());
      return cached->second;
    }
    auto row = std::make_shared<StructuredSqlType>();
    row->kind = StructuredTypeKind::Row;
    for (const auto &field : value.fields) {
      tick(depth);
      row->names.push_back(field.name);
      row->fields.push_back(fieldType(field));
    }
    cached->second.structured = std::move(row);
    cached->second.nullability = Nullability::NotNull;
    return cached->second;
  }

  SqlType googleSqlValueColumn(const ModelStatement &q, std::size_t column, std::size_t depth) {
    const auto &value = googleSqlValueType(q, depth + 1);
    if (value.structured && !value.arrayDimensions) {
      if (column >= value.structured->fields.size()) return {};
      auto field = value.structured->fields[column];
      if (value.nullability == Nullability::Nullable) field.nullability = Nullability::Nullable;
      return field;
    }
    return column == 0 ? value : SqlType{};
  }

  SqlType googleSqlUnnestElement(const ModelStatement &q, const ModelGoogleSqlUnnest &source, std::size_t depth) {
    auto input = expression(q.id, source.syntax.expression, depth + 1);
    if (input.arrayDimensions != 1) return {};
    --input.arrayDimensions;
    input.nullability = Nullability::Nullable;
    return input;
  }

  const std::optional<std::vector<ColumnDefinition>> &sparkSourceColumns(
      const ModelStatement &query, std::size_t table, std::size_t depth) {
    const auto key = std::make_pair(query.id, table);
    auto [cached, fresh] = sparkSourceTypes.try_emplace(key);
    if (!fresh) return cached->second;
    const auto &view = query.tables.at(table).sparkGenerator->syntax;
    if (view.kind == SparkGeneratorKind::Custom) return cached->second;
    std::vector<SqlType> arguments;
    arguments.reserve(view.arguments.size());
    for (const auto argument : view.arguments) arguments.push_back(expression(query.id, argument, depth + 1));
    cached->second = sparkGeneratorColumns(query, view, arguments, c.options.extension, &c);
    return cached->second;
  }

  SqlType binding(const ColumnBinding &binding,std::size_t depth) {
    if(!binding.scope || binding.scope>c.model.queries.size())return {};
    const auto &q=c.model.queries[binding.scope-1];
    if(binding.table>=q.tables.size())return {};
    const auto &table=q.tables[binding.table];SqlType type;
    if (table.sparkGenerator && table.sparkGenerator->syntax.kind != SparkGeneratorKind::Custom) {
      const auto &columns = sparkSourceColumns(q, binding.table, depth);
      if (columns && binding.column < columns->size()) {
        type = *columns->at(binding.column).sqlType;
        if (nullableTables[q.id - 1][binding.table]) type.nullability = Nullability::Nullable;
        return type;
      }
    }
    if (const auto &source = table.googleSqlUnnest) {
      if (source->offsetColumn == binding.column) {
        type = categoryType(ValueType::Integer, Nullability::NotNull);
        type.bits = 64;
        type.unsignedInteger = false;
      } else {
        type = googleSqlUnnestElement(q, *source, depth);
        if (source->structElement && type.structured && binding.column < type.structured->fields.size()) {
          auto field = type.structured->fields[binding.column];
          field.nullability = Nullability::Nullable;
          type = std::move(field);
        }
      }
      if (nullableTables[q.id - 1][binding.table]) type.nullability = Nullability::Nullable;
      return type;
    }
    if (table.trinoUnnest) {
      const auto &columns = trinoUnnestColumns(q, binding.table, depth);
      if (columns && binding.column < columns->size()) return *columns->at(binding.column).sqlType;
    }
    if (const auto &function = table.h2RowFunction;
        function && function->kind == H2RowFunctionKind::Unnest && binding.column < function->arguments.size())
      return h2UnnestElement(q.id, function->arguments[binding.column], depth);
    if (const auto &function = table.postgresTableFunction;
        function && !function->arrayOutputArguments.empty()) {
      const auto field = std::lower_bound(function->arrayOutputArguments.begin(), function->arrayOutputArguments.end(),
          binding.column, [](const auto &item, auto ordinal) { return item.first < ordinal; });
      if (field != function->arrayOutputArguments.end() && field->first == binding.column) {
        type = expression(q.id, field->second, depth + 1);
        if (type.arrayDimensions) type.arrayDimensions = 0;
        else type = {};
        type.nullability = Nullability::Nullable;
      }
    }
    if (const auto &function = table.postgresTableFunction;
        function && function->withOrdinality && table.definition && !table.definition->columns.empty() &&
        binding.column == table.definition->columns.size() - 1 && table.definition->columns.back().sqlType) {
      type = *table.definition->columns.back().sqlType;
    } else if(q.valuesQuery && binding.table==0) {
      const auto key=std::make_pair(binding.scope,binding.column);
      if(auto known=valuesTypes.find(key);known!=valuesTypes.end())type=known->second;
      else {
        std::vector<SqlType> cells;
        std::optional<PgTypeCategory> category;
        bool incompatible=false;
        for(const auto &row:q.rows) {
          tick(depth);
          if(binding.column>=row.size())continue;
          cells.push_back(expression(q.id,row[binding.column],depth+1));
          if(c.dialect!=Dialect::PostgreSQL || incompatible)continue;
          if(const auto observed=knownPgCategory(cells.back())) {
            if(category && category!=observed) {
              c.report(DiagnosticCode::InvalidQueryShape,q.expressions[row[binding.column]].origin,
                       "VALUES column combines incompatible PostgreSQL type categories");
              incompatible=true;
            }
            category=observed;
          }
        }
        type=commonResult(cells);
        valuesTypes.emplace(key,type);
      }
    } else if(q.setOperation && binding.table==0 && q.googleSqlValueTable) {
      type = googleSqlValueColumn(q, binding.column, depth);
    } else if(q.setOperation && binding.table==0) {
      type=projected(q.setOperation->left,binding.column,depth);
      if (!q.setOperation->recursive) {
        auto right = projected(q.setOperation->right, binding.column, depth);
        if (c.dialect == Dialect::Oracle) {
          const auto leftGroup = oracleTypeGroup(type), rightGroup = oracleTypeGroup(right);
          if (leftGroup && rightGroup && leftGroup != rightGroup)
            c.report(DiagnosticCode::InvalidQueryShape, q.setOperation->origin,
                     "corresponding Oracle set operands must belong to the same data type group");
        }
        type = commonResult({std::move(type), std::move(right)}, q.setOperation->origin);
      }
    }
    else if (table.unpivot) {
      const auto &unpivot=*table.unpivot;
      if (table.query && binding.column<unpivot.retainedOrdinals.size())
        type=projected(table.query,unpivot.retainedOrdinals[binding.column],depth);
      else if (binding.column>=unpivot.retainedOrdinals.size()) {
        const auto generated=binding.column-unpivot.retainedOrdinals.size();
        if (generated<unpivot.descriptors.size()) type=unpivotDescriptor(q,binding.table,generated,depth);
        else if (generated<unpivot.descriptors.size()+unpivot.measures.size())
          type=unpivotMeasure(q,binding.table,generated-unpivot.descriptors.size(),depth);
      }
    } else if (table.query && table.pivot) {
      const auto &pivot = *table.pivot;
      if (binding.column < pivot.groupingOrdinals.size())
        type = projected(table.query, pivot.groupingOrdinals[binding.column], depth);
      else if (pivot.argumentOrdinal)
        type = resolveAggregateType(c.dialect, pivot.aggregate,
                                    projected(table.query, *pivot.argumentOrdinal, depth)).type;
    } else if (table.ordinalityColumn && binding.column==1 && table.definition &&
               table.definition->columns.size()==2 && table.definition->columns.back().sqlType) {
      type=*table.definition->columns.back().sqlType;
    } else if (table.query && c.model.queries.at(table.query - 1).googleSqlValueTable) {
      type = googleSqlValueColumn(c.model.queries.at(table.query - 1), binding.column, depth);
    } else if(table.query)type=projected(table.query,binding.column,depth);
    const bool typedDynamicValue = type.flavor == "redshift-super" || type.flavor == "snowflake-semi-structured";
    if(type.family==TypeFamily::Unknown && !typedDynamicValue && table.definition && binding.column<table.definition->columns.size()) {
      const auto &column=table.definition->columns[binding.column];
      type=column.sqlType?*column.sqlType:categoryType(column.type);
      if (table.h2RowFunction) type.nullability = Nullability::Nullable;
      else if(!q.catalogChecked)type.nullability=Nullability::Unknown;
      else if (column.nonNullKnown || (c.options.extension != SqlExtension::Spanner && table.definition->primaryKeyKnown &&
               std::find(table.definition->primaryKey.begin(), table.definition->primaryKey.end(), column.name) !=
                   table.definition->primaryKey.end())) type.nullability = Nullability::NotNull;
    }
    const bool mergeOutputNullable=c.dialect==Dialect::SQLServer && q.kind==StatementKind::Merge &&
        (table.pseudo || (q.targetTable!=binding.table &&
         std::any_of(q.mergeClauses.begin(),q.mergeClauses.end(),[](const auto &branch) {
           return branch.match==MergeMatch::NotMatchedSource;
         })));
    if (table.unpivot && table.definition && binding.column>=table.unpivot->retainedOrdinals.size() &&
        binding.column<table.definition->columns.size())
      type.nullability=table.definition->columns[binding.column].nonNullKnown || type.nullability==Nullability::NotNull?
          Nullability::NotNull:Nullability::Nullable;
    if(nullableTables[binding.scope-1][binding.table] || table.workingTableOf || mergeOutputNullable ||
       (q.setOperation && q.setOperation->recursive))
      type.nullability=Nullability::Nullable;
    return type;
  }
  void recursiveTypes(const ModelStatement &q) {
    if (c.dialect != Dialect::PostgreSQL || !q.setOperation || !q.setOperation->recursive)
      return;
    const auto &seed = c.model.queries.at(q.setOperation->left - 1);
    const auto &member = c.model.queries.at(q.setOperation->right - 1);
    const auto hasStar = [](const ModelStatement &arm) {
      return std::any_of(arm.projections.begin(), arm.projections.end(), [&](const auto &projection) {
        return arm.expressions.at(projection.expression).kind == ExprKind::Star;
      });
    };
    if (seed.projections.size() != member.projections.size() || hasStar(seed) || hasStar(member))
      return;
    for (std::size_t i = 0; i < seed.projections.size(); ++i) {
      tick(0);
      const auto initial = projected(seed.id, i, 0);
      const auto recursive = projected(member.id, i, 0);
      const auto initialRank = pgNumericRank(initial);
      const auto recursiveRank = pgNumericRank(recursive);
      if (!initialRank || !recursiveRank)
        continue;
      const auto overall = commonResult({initial, recursive});
      if (initialRank != pgNumericRank(overall) || initial.precision != overall.precision ||
          initial.scale != overall.scale) {
        c.report(DiagnosticCode::InvalidQueryShape,
                 seed.expressions.at(seed.projections[i].expression).origin,
                 "recursive CTE column " + std::to_string(i + 1) +
                 " changes its PostgreSQL numeric type; cast the non-recursive term to the result type");
      }
    }
  }
  void windowTypes(const ModelStatement &q,const ModelExpression &e) {
    if(!e.window)return;
    const auto &spec=*e.window;const auto first=1+spec.partitions+spec.ordering.size();
    auto known=[&](ExprId id)->const SqlType&{return c.model.types.get(q.expressions.at(id).sqlType);};
    const auto temporal=[](TypeFamily f){return f==TypeFamily::Date || f==TypeFamily::Time || f==TypeFamily::Timestamp;};
    const auto numeric=[](TypeFamily f){return f==TypeFamily::Integer || f==TypeFamily::Decimal || f==TypeFamily::Floating || f==TypeFamily::Numeric;};
    for(std::size_t i=first;i<e.operands.size();++i) {
      tick(0);const auto &offset=known(e.operands[i]);const auto &value=q.expressions.at(e.operands[i]);
      auto report=[&](const char *message){c.report(DiagnosticCode::InvalidQueryShape,value.origin,message);};
      if(value.kind==ExprKind::Null)report("window frame offset must not be NULL");
      if(spec.frameUnit=="ROWS" || spec.frameUnit=="GROUPS") {
        if(offset.family==TypeFamily::Interval || temporal(offset.family) || (offset.family==TypeFamily::Boolean && (c.dialect==Dialect::PostgreSQL || c.dialect==Dialect::SQLServer)) || offset.arrayDimensions)
          report("ROWS / GROUPS offset requires a numeric value coercible to the native row-count type");
      }
      if(spec.frameUnit!="RANGE" || spec.ordering.size()!=1 ||
          (c.dialect!=Dialect::PostgreSQL && c.dialect!=Dialect::MySQL && c.dialect!=Dialect::MariaDB))continue;
      const auto &order=known(e.operands.at(1+spec.partitions));
      if (c.dialect==Dialect::MariaDB) {
        if (temporal(order.family))
          report("MariaDB RANGE with an offset requires numeric ordering");
        else if (offset.family!=TypeFamily::Interval && offset.family!=TypeFamily::Unknown &&
                 offset.family!=TypeFamily::Null && !numeric(offset.family))
          report("MariaDB RANGE requires a numeric offset");
        continue;
      }
      if(temporal(order.family) && offset.family!=TypeFamily::Unknown && offset.family!=TypeFamily::Null && offset.family!=TypeFamily::Interval)
        report("temporal RANGE ordering requires an interval offset in this dialect");
      else if(numeric(order.family) && offset.family!=TypeFamily::Unknown && offset.family!=TypeFamily::Null && !numeric(offset.family))
        report("numeric RANGE ordering requires a compatible numeric offset");
    }
  }
  bool definitelyNonCollatable(const SqlType &type) const {
    const auto family = type.family;
    return type.opaqueName.empty() && family != TypeFamily::Unknown && family != TypeFamily::Null &&
           family != TypeFamily::String && family != TypeFamily::Character && family != TypeFamily::VarCharacter;
  }
  SqlType timeZoneType(const ModelStatement &query, const ModelExpression &call,
                       const std::vector<SqlType> &operands) {
    const bool postgres = c.dialect == Dialect::PostgreSQL;
    const bool duckDb = c.options.extension == SqlExtension::DuckDb;
    const bool cockroach = c.options.extension == SqlExtension::CockroachDb;
    const bool openGauss = c.options.extension == SqlExtension::OpenGauss;
    const bool sqlServer = c.dialect == Dialect::SQLServer;
    const bool h2 = c.dialect == Dialect::H2;
    const bool firebird = c.dialect == Dialect::Firebird;
    const auto &input = operands.front();
    const auto character = [](TypeFamily family) {
      return family == TypeFamily::String || family == TypeFamily::Character || family == TypeFamily::VarCharacter;
    };
    const auto numeric = [](TypeFamily family) {
      return family == TypeFamily::Integer || family == TypeFamily::Decimal || family == TypeFamily::Numeric ||
             family == TypeFamily::Floating;
    };
    const auto known = [](const SqlType &type) {
      return type.family != TypeFamily::Unknown && type.family != TypeFamily::Null && type.opaqueName.empty();
    };
    const auto report = [&](std::size_t operand, const char *message) {
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(call.operands[operand]).origin, message);
    };
    const bool intervalZone = (postgres && !duckDb && !cockroach) || h2;
    if (operands.size() == 2) {
      const auto &zone = operands.back();
      const bool valid = (character(zone.family) && !(sqlServer && (zone.flavor == "TEXT" || zone.flavor == "NTEXT")) &&
                            !(h2 && (zone.flavor == "CLOB" || zone.flavor == "NCLOB"))) ||
                         (firebird && (zone.family == TypeFamily::Binary || zone.family == TypeFamily::VarBinary)) ||
                         (intervalZone && zone.family == TypeFamily::Interval &&
                            (!h2 || (zone.intervalLeading != IntervalField::Year && zone.intervalLeading != IntervalField::Month))) ||
                         ((openGauss || h2) && numeric(zone.family));
      if (zone.arrayDimensions || (known(zone) && !valid)) {
        report(1, openGauss ? "openGauss AT TIME ZONE requires a character or numeric zone, or an interval offset" :
                  h2 ? "H2 AT TIME ZONE requires a character or numeric zone, or a day-time interval" :
                  firebird ? "Firebird AT TIME ZONE requires a value convertible to an ASCII time zone string" :
                  intervalZone ? "AT TIME ZONE requires a character zone or an interval offset" :
                                 "AT TIME ZONE requires a character zone expression");
        return {};
      }
      const auto &zoneExpression = query.expressions.at(call.operands.back());
      if (firebird && zoneExpression.kind == ExprKind::String) {
        if (const auto error = firebirdTimeZoneError(zoneExpression.value); !error.empty()) {
          c.report(DiagnosticCode::InvalidQueryShape, zoneExpression.origin, std::string(error));
          return {};
        }
      }
      if (duckDb && zoneExpression.kind == ExprKind::String &&
          zoneExpression.value.find_first_of("0123456789") != std::string::npos &&
          zoneExpression.value.find_first_not_of("0123456789:+- \t") == std::string::npos) {
        report(1, "DuckDB AT TIME ZONE requires a named zone rather than a numeric UTC offset");
        return {};
      }
    }
    if (h2 || firebird) {
      if (input.arrayDimensions || input.family == TypeFamily::Null ||
          (known(input) && input.family != TypeFamily::Time && input.family != TypeFamily::Timestamp)) {
        report(0, firebird ? "Firebird AT TIME ZONE and AT LOCAL require a TIME or TIMESTAMP value" :
                             "H2 AT TIME ZONE and AT LOCAL require a TIME or TIMESTAMP value");
        return {};
      }
      if (input.family != TypeFamily::Time && input.family != TypeFamily::Timestamp) return {};
      auto result = input;
      result.timeZone = TimeZoneKind::With;
      if (firebird) result.precision = 4;
      result.nullability = combined(operands);
      return result;
    }
    if (cockroach && std::any_of(operands.begin(), operands.end(), [](const auto &operand) {
          return operand.family == TypeFamily::Null;
        })) return categoryType(ValueType::Null);
    const bool cockroachString = cockroach && character(input.family);
    const bool openGaussDate = openGauss && input.family == TypeFamily::Date;
    const bool openGaussString = openGauss && character(input.family);
    const bool openGaussNumeric = openGauss && input.family != TypeFamily::Floating && numeric(input.family) &&
        (!c.options.openGaussMode || c.options.openGaussMode == OpenGaussMode::MySql);
    const bool postgresPreferred = postgres && !duckDb && (input.flavor == "untyped-string-literal" || cockroachString ||
        (!cockroach && ((!openGauss && input.family == TypeFamily::Date) || input.family == TypeFamily::Null)));
    if (duckDb && input.flavor == "untyped-string-literal") {
      report(0, "DuckDB AT TIME ZONE requires an explicit timestamp or time-with-time-zone type for this literal");
      return {};
    }
    const bool validInput = (input.family == TypeFamily::Timestamp && input.flavor != "oracle-date") ||
                            (postgres && input.family == TypeFamily::Time && (!duckDb || input.timeZone != TimeZoneKind::Without)) ||
                            postgresPreferred || openGaussDate || openGaussString || openGaussNumeric ||
                            (duckDb && (input.family == TypeFamily::Date || input.family == TypeFamily::Null));
    if (input.arrayDimensions || (known(input) && !validInput)) {
      report(0, duckDb ? "DuckDB time zone conversion requires a date, timestamp or time with time zone" :
                cockroach ? "CockroachDB time zone conversion requires a timestamp, time or timestamp string" :
                openGauss ? "time zone conversion has no matching operand type in this openGauss compatibility mode" :
                postgres ? "time zone conversion requires a PostgreSQL-compatible date, time or timestamp" :
                sqlServer ? "AT TIME ZONE requires smalldatetime, datetime, datetime2 or datetimeoffset" :
                            "Oracle time zone conversion requires a TIMESTAMP value");
      return {};
    }
    SqlType result;
    if (postgres) {
      if (!validInput) return {};
      result.family = input.family == TypeFamily::Time || (duckDb && input.family == TypeFamily::Null)
                          ? TypeFamily::Time : TypeFamily::Timestamp;
      if (result.family == TypeFamily::Time) result.timeZone = TimeZoneKind::With;
      else if (openGaussDate) {
        // Mode A's DATE spelling maps to timestamp without time zone, but
        // CURRENT_DATE still returns the actual calendar-date type.
        const auto &value = query.expressions.at(call.operands.front());
        if (value.kind == ExprKind::Call && value.name.size() == 1 && asciiUpper(value.name.front()) == "CURRENT_DATE")
          result.timeZone = TimeZoneKind::Without;
        else if (c.options.openGaussMode == OpenGaussMode::Oracle) {
          if (value.kind == ExprKind::TypedLiteral || value.kind == ExprKind::Cast)
            result.timeZone = TimeZoneKind::With;
        } else if (c.options.openGaussMode) {
          result.timeZone = TimeZoneKind::Without;
        }
      } else if (postgresPreferred || input.timeZone == TimeZoneKind::With || openGaussNumeric)
        result.timeZone = TimeZoneKind::Without;
      else if (input.timeZone == TimeZoneKind::Without || openGaussString || (duckDb && input.family == TypeFamily::Date))
        result.timeZone = TimeZoneKind::With;
    } else {
      result.family = TypeFamily::Timestamp;
      result.timeZone = TimeZoneKind::With;
      result.precision = input.precision;
      if (sqlServer && (validInput || input.family == TypeFamily::Null))
        result.precision = input.flavor == "smalldatetime" ? 0 : input.flavor == "datetime" ? 3 :
                           input.precision.value_or(7);
      if (!sqlServer && input.family == TypeFamily::Null) result.precision = 1;
    }
    result.nullability = sqlServer ? Nullability::Nullable : combined(operands);
    return result;
  }
  SqlType mySqlUtcCastType(const ModelStatement &query, const ModelExpression &call, const SqlType &input) {
    const auto &value = query.expressions.at(call.operands.front());
    const bool timestampLiteral = value.kind == ExprKind::TypedLiteral && value.castType &&
        value.castType->name.size() == 1 && asciiUpper(value.castType->name.front()) == "TIMESTAMP";
    const auto knownNonTimestamp = input.family != TypeFamily::Unknown && input.family != TypeFamily::Null &&
        input.opaqueName.empty() && (input.family != TypeFamily::Timestamp || !input.flavor.empty());
    if (input.arrayDimensions || (knownNonTimestamp && !timestampLiteral))
      c.report(DiagnosticCode::InvalidQueryShape, value.origin, "MySQL UTC CAST requires a TIMESTAMP value");
    const auto resolved = resolveDeclaredType(*call.castType, c.model.sourceProfile(), TypeUse::Cast);
    if (!resolved.error.empty()) {
      c.report(DiagnosticCode::InvalidQueryShape, call.castType->origin, resolved.error);
      return {};
    }
    auto type = resolved.type;
    type.precision = type.precision.value_or(0);
    type.nullability = input.nullability;
    return type;
  }
  std::string mySqlLiteralCharset(const ModelExpression &e) const {
    auto charset = mySqlLiteralCharacterSet(e.mySqlLiteralIntroducer);
    if (charset == "utf8mb3" && c.dialect == Dialect::TiDB) charset = "utf8";
    return charset;
  }
  SqlType firebirdEncodedLiteral(const ModelExpression &literal) {
    const auto &charset = literal.firebirdLiteralCharset->name;
    const bool hex = literal.kind == ExprKind::BinaryLiteral;
    const auto decoded = hex ? decodeHexOctets(literal.value) : std::optional<std::string>{};
    const std::string_view bytes = decoded ? std::string_view(*decoded) : std::string_view(literal.value);
    SqlType type;
    type.family = charset == "OCTETS" ? TypeFamily::Binary : TypeFamily::Character;
    type.nullability = Nullability::NotNull;
    type.characterSet = {charset};
    if (hex && !decoded) {
      c.report(DiagnosticCode::InvalidQueryShape, literal.origin, "invalid Firebird hexadecimal literal");
      return type;
    }
    if (charset == "OCTETS") {
      type.length = bytes.size();
      type.lengthUnit = LengthUnit::Bytes;
    } else if (charset == "ASCII" || charset == "NONE" || charset == "ISO8859_1") {
      if (charset == "ASCII" && std::any_of(bytes.begin(), bytes.end(),
                                           [](unsigned char byte) { return byte > 0x7f; }))
        c.report(DiagnosticCode::InvalidQueryShape, literal.origin, "Firebird ASCII literal contains non-ASCII bytes");
      type.length = bytes.size();
      type.lengthUnit = LengthUnit::Characters;
    } else if (charset == "UTF8" || charset == "UNICODE_FSS") {
      const auto length = utf8LiteralCharacters(bytes);
      if (length) {
        type.length = *length;
        type.lengthUnit = LengthUnit::Characters;
      } else if (charset == "UTF8") {
        c.report(DiagnosticCode::InvalidQueryShape, literal.origin,
                 "Firebird literal has malformed bytes for character set " + charset);
      }
    }
    return type;
  }
  SqlType postgresRandom(const ModelStatement &query, const ModelExpression &call,
                        std::string_view name, const std::vector<SqlType> &inputs) {
    const bool normal = name == "RANDOM_NORMAL";
    if (normal && !c.options.postgresAtLeast(16)) {
      c.report(DiagnosticCode::UnsupportedVersion, call.origin, "RANDOM_NORMAL requires PostgreSQL 16 or later");
      return {};
    }
    const auto count = call.argumentCount();
    if (count > 2 || (!normal && count == 1)) return {};
    const std::vector<SqlType> arguments(inputs.begin(), inputs.begin() + count);
    const auto first = normal ? "mean" : "min";
    const auto second = normal ? "stddev" : "max";
    for (std::size_t i = 0; i < count; ++i) {
      const auto &argument = query.expressions.at(call.operands[i]);
      if (argument.kind != ExprKind::NamedArgument) continue;
      const auto &parameter = argument.name.front();
      if ((parameter != first && parameter != second) ||
          (i == 1 && parameter == first && query.expressions.at(call.operands.front()).kind != ExprKind::NamedArgument)) {
        c.report(DiagnosticCode::RoutineArgumentName, argument.origin, "unknown or already assigned random-function parameter");
        return {};
      }
    }
    if (normal || !count) {
      for (std::size_t i = 0; i < count; ++i) {
        const auto category = knownPgCategory(arguments[i]);
        if (arguments[i].arrayDimensions || (category && *category != PgTypeCategory::Numeric))
          c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(call.operands[i]).origin,
                   "RANDOM_NORMAL expects double precision parameters");
      }
      auto result = catalogTypeFromText(Dialect::PostgreSQL, "double precision").value_or(SqlType{});
      result.nullability = combined(arguments);
      return result;
    }
    if (!c.options.postgresAtLeast(17)) {
      c.report(DiagnosticCode::UnsupportedVersion, call.origin, "bounded RANDOM requires PostgreSQL 17 or later");
      return {};
    }
    // PostgreSQL's six range overloads take two inputs of the same type.
    // Prefer the signature with the most exact matches after implicit casts.
    struct RangeOverload {
      const char *type;
      TypeFamily family;
      int bits;
      TimeZoneKind zone;
    };
    static constexpr RangeOverload overloads[] = {
        {"integer", TypeFamily::Integer, 32, TimeZoneKind::Unknown},
        {"bigint", TypeFamily::Integer, 64, TimeZoneKind::Unknown},
        {"numeric", TypeFamily::Decimal, 0, TimeZoneKind::Unknown},
        {"date", TypeFamily::Date, 0, TimeZoneKind::Unknown},
        {"timestamp", TypeFamily::Timestamp, 0, TimeZoneKind::Without},
        {"timestamptz", TypeFamily::Timestamp, 0, TimeZoneKind::With}};
    const auto score = [](const SqlType &arg, const RangeOverload &candidate) {
      if (arg.arrayDimensions) return -1;
      if (pgUntyped(arg)) return 0;
      switch (candidate.family) {
      case TypeFamily::Integer:
        if (arg.family == TypeFamily::Integer && arg.bits && *arg.bits <= candidate.bits)
          return *arg.bits == candidate.bits ? 1 : 0;
        break;
      case TypeFamily::Decimal:
        if (arg.family == TypeFamily::Decimal || arg.family == TypeFamily::Numeric) return 1;
        if (arg.family == TypeFamily::Integer) return 0;
        break;
      case TypeFamily::Date:
        if (arg.family == TypeFamily::Date) return 1;
        break;
      case TypeFamily::Timestamp:
        if (arg.family == TypeFamily::Date) return 0;
        if (arg.family == TypeFamily::Timestamp &&
            (arg.timeZone == candidate.zone || candidate.zone == TimeZoneKind::With))
          return arg.timeZone == candidate.zone ? 1 : 0;
        break;
      default: break;
      }
      return -1;
    };
    if (std::any_of(arguments.begin(), arguments.end(), [](const SqlType &arg) {
          return (pgTypeIsUnresolved(arg) && !pgUntyped(arg)) || !arg.opaqueName.empty() ||
                 (arg.family == TypeFamily::Integer && !arg.bits) ||
                 (arg.family == TypeFamily::Timestamp && arg.timeZone == TimeZoneKind::Unknown);
        })) return {};
    const RangeOverload *best = nullptr;
    int bestScore = -1;
    bool ambiguous = false, later = false;
    for (const auto &candidate : overloads) {
      const auto lower = score(arguments[0], candidate), upper = score(arguments[1], candidate);
      if (lower < 0 || upper < 0) continue;
      const bool temporal = candidate.family == TypeFamily::Date || candidate.family == TypeFamily::Timestamp;
      if (temporal && !c.options.postgresAtLeast(19)) {
        later = true;
        continue;
      }
      const auto matches = lower + upper;
      if (matches > bestScore) {
        best = &candidate;
        bestScore = matches;
        ambiguous = false;
      } else if (matches == bestScore) {
        ambiguous = true;
      }
    }
    if (!best && later) {
      c.report(DiagnosticCode::UnsupportedVersion, call.origin, "date and timestamp RANDOM bounds require PostgreSQL 19 or later");
      return {};
    }
    if (ambiguous && std::any_of(arguments.begin(), arguments.end(), [](const SqlType &arg) {
          return arg.flavor == "postgres-bind-parameter";
        })) return {};
    if (!best || ambiguous) {
      c.report(DiagnosticCode::InvalidQueryShape, call.origin, ambiguous
          ? "RANDOM bounds are ambiguous; cast them to an explicit supported type"
          : "RANDOM bounds have no common integer, numeric, date or timestamp overload");
      return {};
    }
    auto result = catalogTypeFromText(Dialect::PostgreSQL, best->type).value_or(SqlType{});
    result.nullability = combined(arguments);
    return result;
  }
  SqlType postgresOverlapOrContainment(const ModelStatement &query, const ModelExpression &e,
                                     const std::vector<SqlType> &inputs) {
    const auto &left = inputs[0], &right = inputs[1];
    const auto boolean = [&] { return categoryType(ValueType::Boolean, combined(inputs)); };
    const auto invalid = [&](std::size_t index, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(e.operands[index]).origin, std::move(message));
    };
    if (left.arrayDimensions || right.arrayDimensions) {
      if (e.value != "&&" && e.value != "@>" && e.value != "<@") {
        invalid(left.arrayDimensions ? 0 : 1, "PostgreSQL range position operators do not accept arrays");
        return {};
      }
      if (left.arrayDimensions && right.arrayDimensions) {
        if (pgDifferentArrayElements(left, right))
          invalid(1, "PostgreSQL array overlap and containment require the same element type");
      } else {
        const auto index = left.arrayDimensions ? 1u : 0u;
        if (knownPgCategory(inputs[index]) || pgJsonType(inputs[index]))
          invalid(index, "PostgreSQL array overlap and containment require two array operands");
      }
      return boolean();
    }
    const auto knownTextQuery = [](const SqlType &value) { return postgresNativeType(value, "tsquery"); };
    if (knownTextQuery(left) || knownTextQuery(right)) {
      const auto other = knownTextQuery(left) ? 1u : 0u;
      if (e.value != "&&" || knownPgCategory(inputs[other]) || pgJsonType(inputs[other])) {
        invalid(other, "PostgreSQL accepts tsquery && tsquery, which returns a tsquery");
        return {};
      }
      auto type = knownTextQuery(left) ? left : right;
      type.nullability = combined(inputs);
      return type;
    }
      const auto a = postgresBuiltinRange(left), b = postgresBuiltinRange(right);
    if (a || b) {
      if (((a && a->multirange) || (b && b->multirange)) && !c.options.postgresAtLeast(14)) {
        c.report(DiagnosticCode::UnsupportedVersion, e.origin, "multirange operators require PostgreSQL 14 or later");
      } else if (a && b && a->subtype != b->subtype) {
        invalid(1, "PostgreSQL range operators require matching range element types");
      } else if (!a || !b) {
        const auto other = a ? 1u : 0u;
        if (knownPgCategory(inputs[other]) || pgJsonType(inputs[other]))
          invalid(other, "PostgreSQL range overlap and position require two range or multirange operands");
      }
      return boolean();
    }
    if ((knownPgCategory(left) || pgJsonType(left)) && (knownPgCategory(right) || pgJsonType(right)))
      invalid(1, "no PostgreSQL overlap or range overload for these scalar types");
    for (const auto geometry : {"box", "polygon", "circle"})
      if (e.value != "-|-" && postgresNativeType(left, geometry) && postgresNativeType(right, geometry))
        return boolean();
    return {}; // Extension types and unresolved overloads are left to the server.
  }
  bool requireJsonFeature(SqlFeature feature, SourceRange origin, const char *featureName, const char *version) {
    const auto status = featureStatus(c.dialect, c.options, feature);
    if (status == FeatureStatus::Available) return true;
    const auto message = status == FeatureStatus::RequiresNewerVersion ?
        std::string(featureName) + " requires PostgreSQL " + version + " or later" :
        std::string(featureName) + " is unavailable in the " +
            std::string(dialectProfileName(c.model.sourceProfile())) + " dialect profile";
    c.report(status == FeatureStatus::RequiresNewerVersion ? DiagnosticCode::UnsupportedVersion :
                 DiagnosticCode::UnsupportedSyntax, origin, message);
    return false;
  }
  void checkAlloyDbVectorLiteral(SqlType &type, const std::string &value, SourceRange origin) {
    const auto size = alloyDbVectorLiteralSize(c, value);
    if (!size)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "AlloyDB vector literal requires a nonempty bracketed list of finite values");
    else if (type.length && type.length != size)
      c.report(DiagnosticCode::InvalidQueryShape, origin,
               "AlloyDB vector literal size does not match its declared dimension");
    else
      type.length = size;
  }

  SqlType postgresJsonBinary(const ModelStatement &query, const ModelExpression &e,
                             PostgresJsonOperator op, const std::vector<SqlType> &inputs) {
    using Operand = PostgresOperatorOperand;
    using Result = PostgresOperatorResult;
    const auto &left = inputs[0], &right = inputs[1];
    const bool json = postgresNativeType(left, "json"), jsonb = postgresNativeType(left, "jsonb");
    const bool rightJsonb = postgresNativeType(right, "jsonb");
    const bool extraction = op.result == Result::Document || op.result == Result::Text;
    const bool containment = op.right == Operand::Json;
    const bool rightUntyped = pgUntyped(right) || pgTypeIsUnresolved(right);
    const bool leftUntyped = pgUntyped(left) || pgTypeIsUnresolved(left);
    const auto invalid = [&](std::size_t operand, std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(e.operands[operand]).origin,
               "PostgreSQL operator " + e.value + " " + std::move(message));
    };
    const auto boolean = [&] { return categoryType(ValueType::Boolean, combined(inputs)); };

    if (e.value == "@@" &&
        ((postgresNativeType(left, "tsvector") && postgresNativeType(right, "tsquery")) ||
         (postgresNativeType(left, "tsquery") && postgresNativeType(right, "tsvector"))))
      return boolean();
    if (!json && !jsonb && op.overloaded && !(containment && rightJsonb)) {
      // Arrays, ranges, geometric types, full text and extensions can use
      // the same spelling. Leave unresolved overloads for the server.
      if (containment && (left.arrayDimensions || right.arrayDimensions)) return boolean();
      return {};
    }
    if ((json && !extraction) || pgKnownNonJson(left) ||
        (!json && !jsonb && !leftUntyped && pgJsonType(left))) {
      invalid(0, extraction ? "expects json or jsonb on the left" : "expects jsonb on the left");
      return {};
    }
    if (!json && !jsonb && !leftUntyped && !rightJsonb) return {};
    if (op.right == Operand::JsonPath && (json || jsonb) &&
        !requireJsonFeature(SqlFeature::PostgresJsonPathOperators, e.origin, "JSON path operator", "12"))
      return {};
    if (op.result == Result::Jsonb && jsonb &&
        !requireJsonFeature(SqlFeature::PostgresJsonMutationOperators, e.origin, "JSONB deletion operator", "9.5"))
      return {};

    auto element = right;
    element.arrayDimensions = 0;
    const auto category = knownPgCategory(element);
    const bool text = category == PgTypeCategory::Text || postgresNativeType(element, "name");
    const bool integer = element.family == TypeFamily::Integer && !element.unsignedInteger.value_or(false) &&
        element.bits.value_or(32) <= 32;
    const bool known = category.has_value() || pgJsonType(element) || postgresNativeType(element, "name");
    if (!rightUntyped && (known || right.arrayDimensions)) {
      switch (op.right) {
      case Operand::KeyOrIndex:
        if (right.arrayDimensions || (!text && !integer)) invalid(1, "expects text or a 32-bit integer on the right");
        break;
      case Operand::Keys:
        if (!right.arrayDimensions || (known && !text)) invalid(1, "expects a text array on the right");
        break;
      case Operand::Key:
        if (right.arrayDimensions || !text) invalid(1, "expects a text key on the right");
        break;
      case Operand::Json:
        if (!rightJsonb) invalid(1, "expects jsonb on the right");
        break;
      case Operand::JsonPath:
        if (!postgresNativeType(right, "jsonpath")) invalid(1, "expects jsonpath on the right");
        break;
      }
    }
    switch (op.result) {
    case Result::Document: {
      auto result = json || jsonb ? left : SqlType{};
      result.nullability = Nullability::Nullable;
      return result;
    }
    case Result::Text: {
      auto result = catalogTypeFromText(Dialect::PostgreSQL, "text").value_or(SqlType{});
      result.nullability = Nullability::Nullable;
      return result;
    }
    case Result::Boolean:
      return e.value == "@@" ? categoryType(ValueType::Boolean, Nullability::Nullable) : boolean();
    case Result::Jsonb: {
      SqlType result;
      result.opaqueName = {"jsonb"};
      result.nullability = combined(inputs);
      return result;
    }
    }
    return {};
  }
  SqlType trinoRowField(SqlType receiver, const std::string &field, SourceRange origin) {
    if (receiver.arrayDimensions || (receiver.structured && receiver.structured->kind != StructuredTypeKind::Row) ||
        (!receiver.structured && receiver.family != TypeFamily::Unknown && receiver.family != TypeFamily::Null)) {
      c.report(DiagnosticCode::InvalidQueryShape, origin, "Trino field selection requires a ROW value");
      return {};
    }
    if (!receiver.structured) return {};
    const auto &row = *receiver.structured;
    const auto key = asciiUpper(field);
    std::optional<std::size_t> match;
    for (std::size_t i = 0; i < row.names.size(); ++i) {
      tick(0);
      if (row.names[i].empty() || asciiUpper(row.names[i]) != key) continue;
      if (match) {
        c.report(DiagnosticCode::AmbiguousColumn, origin, "ambiguous Trino ROW field: " + field);
        return {};
      }
      match = i;
    }
    if (!match) {
      c.report(DiagnosticCode::UnknownColumn, origin, "unknown Trino ROW field: " + field);
      return {};
    }
    auto result = row.fields.at(*match);
    if (receiver.nullability != Nullability::NotNull && result.nullability == Nullability::NotNull)
      result.nullability = receiver.nullability;
    return result;
  }

  SqlType trinoSubscript(const ModelStatement &query, const ModelExpression &expression, SqlType receiver) {
    const auto &index = query.expressions.at(expression.operands.at(1));
    if (receiver.arrayDimensions) {
      const auto &indexType = c.model.types.get(index.sqlType);
      if (indexType.family != TypeFamily::Integer && indexType.family != TypeFamily::Null &&
          indexType.family != TypeFamily::Unknown)
        c.report(DiagnosticCode::InvalidQueryShape, index.origin, "Trino array subscripts must have an integer type");
      --receiver.arrayDimensions;
      receiver.nullability = Nullability::Nullable;
      return receiver;
    }
    if (receiver.structured && receiver.structured->kind == StructuredTypeKind::Map) {
      auto result = receiver.structured->fields.at(1);
      result.nullability = Nullability::Nullable;
      return result;
    }
    if (receiver.structured && receiver.structured->kind == StructuredTypeKind::Row) {
      const auto &fields = receiver.structured->fields;
      const bool negative = index.kind == ExprKind::Unary && index.value == "-" && index.operands.size() == 1;
      const auto &literal = negative ? query.expressions.at(index.operands.front()) : index;
      std::uint64_t position = 0;
      const auto *end = literal.value.data() + literal.value.size();
      const auto parsed = std::from_chars(literal.value.data(), end, position);
      if (literal.kind != ExprKind::Number || parsed.ptr != end || parsed.ec != std::errc{}) {
        c.report(DiagnosticCode::InvalidQueryShape, index.origin, "Trino ROW subscripts require an integer literal");
        return {};
      }
      if (negative || !position || position > fields.size()) {
        c.report(DiagnosticCode::InvalidQueryShape, index.origin, "Trino ROW index is outside 1.." +
                 std::to_string(fields.size()));
        return {};
      }
      auto result = fields.at(static_cast<std::size_t>(position - 1));
      if (receiver.nullability != Nullability::NotNull && result.nullability == Nullability::NotNull)
        result.nullability = receiver.nullability;
      return result;
    }
    if (receiver.family != TypeFamily::Unknown && receiver.family != TypeFamily::Null)
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "Trino subscripts require an ARRAY, MAP or ROW value");
    return {};
  }

  SqlType expression(QueryId query,ExprId id,std::size_t depth) {
    tick(depth);
    if(!query || query>c.model.queries.size() || !id || id>=c.model.queries[query-1].expressions.size())return {};
    auto &state=states[query-1][id];auto &q=c.model.queries[query-1];auto &e=q.expressions[id];
    if(state==2)return c.model.types.get(e.sqlType);
    if(state==1)return {}; // Unknown facts for malformed/recursive alias dependencies.
    state=1;
    std::vector<SqlType> operands;for(auto child:e.operands)operands.push_back(expression(query,child,depth+1));
    auto type=categoryType(e.type);
    auto child=[&](std::size_t index){return index<operands.size()?operands[index]:SqlType{};};
    if(e.outputColumn && *e.outputColumn<q.projections.size() && q.projections[*e.outputColumn].expression!=id) {
      const auto &projection = q.projections[*e.outputColumn];
      type = e.expandedOutputField ? projectedComposite(q, projection, e.expandedOutputField - 1, depth)
                                   : expression(query, projection.expression, depth + 1);
    }
    else if (e.couchbaseName && e.couchbaseName->kind == CouchbaseNameBinding::Kind::Variable &&
             e.name.size() == 1) {
      const auto &binding = *e.couchbaseName;
      const auto &declaration = c.model.queries.at(binding.scope - 1).couchbaseBindings.at(binding.index);
      if (declaration.kind == CouchbaseBindingKind::GroupRows) {
        type.flavor = "json-array";
        type.arrayDimensions = 1;
        type.nullability = Nullability::NotNull;
      } else if (declaration.kind != CouchbaseBindingKind::IterationItem &&
                 declaration.kind != CouchbaseBindingKind::IterationPosition) {
        type = expression(binding.scope, declaration.value, depth + 1);
      }
    }
    else if (e.oracleSubscriptReceiver || e.kind == ExprKind::OracleRecordField) {
      if (e.routineType) type = *e.routineType;
    }
    else if (e.localRecordMember) {
      if (e.kind != ExprKind::Star && e.localRecord)
        for (const auto &column : e.localRecord->columns)
          if (column.name == e.name.back() && column.sqlType) {
            type = *column.sqlType;
            type.nullability = Nullability::Unknown;
            break;
          }
      if (c.dialect == Dialect::MariaDB && q.context.mySqlTriggerRows && e.localSymbol) {
        const auto &rows = *q.context.mySqlTriggerRows;
        if ((e.localSymbol == rows.oldSymbol && (rows.events & triggerEventBit(TriggerEvent::Insert))) ||
            (e.localSymbol == rows.newSymbol && (rows.events & triggerEventBit(TriggerEvent::Delete))))
          type.nullability = Nullability::Nullable;
      }
    }
    else if (e.oracleIteratorSymbol) {
      if (const auto entry = oracleIteratorTypes.find(e.oracleIteratorSymbol); entry != oracleIteratorTypes.end()) {
        const auto &source = entry->second;
        auto record = source.declaredRecord;
        if (source.expression) {
          expression(source.query, source.expression, depth + 1);
          const auto &iterationSource = c.model.queries.at(source.query - 1).expressions.at(source.expression);
          if (isOracleIteratorQuerySource(iterationSource)) {
            if (source.index) type = oracleCollectionIntegerIndex();
            else if (!record && !source.declared) record = iterationSource.oracleIteratorRow;
          } else if (const auto &collection = iterationSource.oracleCollectionValue) {
            type = source.index ? collection->index : collection->element;
            if (!source.index) {
              if (!record) record = collection->elementRecord;
              e.oracleCollectionValue = collection->elementCollection;
            }
          }
        } else {
          type = oracleCollectionIntegerIndex();
        }
        if (source.declared) type = *source.declared;
        e.oracleIteratorRow = record;
        if (e.name.size() > 1) {
          const auto field = findProceduralRecordField(record, std::next(e.name.begin()), e.name.end());
          e.oracleCollectionValue = field.column ? field.column->oracleCollection : nullptr;
          if (field.missing)
            c.report(DiagnosticCode::UnknownColumn, e.origin,
                     "field not found in Oracle iterator record: " + e.name.back());
          else if (!record && type.family != TypeFamily::Unknown)
            c.report(DiagnosticCode::InvalidQueryShape, e.origin, "the Oracle iterand does not have record fields");
          e.oracleIteratorRow = field.nested;
          type = field.column ? (field.column->sqlType ? *field.column->sqlType : categoryType(field.column->type)) : SqlType{};
        }
      }
    }
    else if (e.duckDbLambdaSymbol) {
      const auto binding = lambdaTypes.find(e.duckDbLambdaSymbol);
      if (binding != lambdaTypes.end()) {
        const auto &source = binding->second;
        if (source.index) {
          type.family = TypeFamily::Integer;
          type.bits = 64;
          type.nullability = Nullability::NotNull;
        } else if (source.columnName) {
          type = categoryType(ValueType::String, Nullability::NotNull);
        } else {
          type = expression(source.query, source.list, depth + 1);
          if (type.arrayDimensions) --type.arrayDimensions;
          else type = {};
          if (source.seed) type = common({type, expression(source.query, source.seed, depth + 1)});
          type.nullability = Nullability::Unknown;
        }
        if (e.name.size() > 1) {
          if (type.opaqueName.empty() &&
              (source.columnName || type.family == TypeFamily::Integer || type.family == TypeFamily::Floating ||
               type.family == TypeFamily::Decimal || type.family == TypeFamily::Boolean))
            c.report(DiagnosticCode::InvalidQueryShape, e.origin, "DuckDB cannot extract a field from this lambda parameter type");
          type = {};
        }
      }
    }
    else if (c.options.extension == SqlExtension::DuckDb && e.localSymbol &&
             e.localSymbol <= q.context.localSymbols().size()) {
      const auto &local = q.context.localSymbols()[e.localSymbol - 1];
      if (local.symbol == e.localSymbol && local.sqlType) type = *local.sqlType;
    }
    else if (e.oracleCollectionMethod && e.routineType) type = *e.routineType;
    else if (const auto *local = localType(e.localSymbol)) type = *local;
    else if (e.binding) {
      type = binding(*e.binding, depth + 1);
      if (e.redshiftSuperColumnParts) {
        if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null)
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "Redshift path navigation requires a SUPER column");
        type.nullability = Nullability::Nullable;
      }
    }
    else if(e.kind == ExprKind::Name && e.value == "ORACLE_RETURNING_ROWID")type.opaqueName = {"ROWID"};
    else if(e.oracleVersionColumn)type=oracleVersionColumnType(e.name.back()).value_or(SqlType{});
    else if(e.rowBinding && e.kind != ExprKind::Db2iRelativeRecordNumber) {
      const auto &row = *e.rowBinding;
      const auto &owner = c.model.queries.at(row.scope - 1);
      const auto &table = owner.tables.at(row.table);
      if (const auto &unnest = table.googleSqlUnnest) {
        type = googleSqlUnnestElement(owner, *unnest, depth);
      } else if (table.query && c.model.queries.at(table.query - 1).googleSqlValueTable) {
        type = googleSqlValueType(c.model.queries.at(table.query - 1), depth + 1);
        if (nullableTables.at(row.scope - 1).at(row.table)) type.nullability = Nullability::Nullable;
      } else {
        type = {};
        type.opaqueName = owner.target ? owner.target->name : std::vector<std::string>{"record"};
        type.nullability = nullableTables.at(row.scope - 1).at(row.table) ? Nullability::Nullable : Nullability::NotNull;
      }
    }
    else if(!e.coalescedBindings.empty()) {
      std::vector<SqlType> columns;for(const auto &column:e.coalescedBindings)columns.push_back(binding(column,depth+1));
      type=common(columns);type.nullability=Nullability::Unknown;
    } else switch(e.kind) {
    case ExprKind::Null:
      type = q.h2ActiveMode == SqlExtension::H2Oracle
          ? categoryType(ValueType::Null, Nullability::Nullable) : categoryType(ValueType::Null);
      break;
    case ExprKind::MariaDbTriggerPredicate:
      type = categoryType(ValueType::Boolean, Nullability::NotNull);
      break;
    case ExprKind::OracleRecordField:
    case ExprKind::OracleNestedCollectionElement:
      break;
    case ExprKind::OracleReturningColumn:
      type = child(0);
      if (q.kind == StatementKind::Merge || q.kind == StatementKind::Select ||
          (q.kind == StatementKind::Insert && e.value == "OLD") ||
          (q.kind == StatementKind::Delete && e.value == "NEW"))
        type.nullability = Nullability::Nullable;
      break;
    case ExprKind::OracleCursorAttribute:
    case ExprKind::OracleExceptionStatus: {
      type = categoryType(e.type);
      if (e.operands.empty()) break;
      const auto arg = child(0);
      if (arg.arrayDimensions || arg.structured || arg.family == TypeFamily::Boolean ||
          arg.family == TypeFamily::Bytes || arg.family == TypeFamily::Binary || arg.family == TypeFamily::VarBinary ||
          arg.family == TypeFamily::Date || arg.family == TypeFamily::Time || arg.family == TypeFamily::Timestamp ||
          arg.family == TypeFamily::Interval)
        c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                 e.kind == ExprKind::OracleCursorAttribute ? "bulk cursor attribute index must be numeric" :
                                                            "SQLERRM error code must be numeric");
      break;
    }
    case ExprKind::Db2iRelativeRecordNumber:
      type.family = TypeFamily::Decimal;
      type.precision = 15;
      type.scale = 0;
      type.nullability = Nullability::Nullable;
      break;
    case ExprKind::VitessSequenceValue:
      type.family = TypeFamily::Integer;
      type.bits = 64;
      type.unsignedInteger = false;
      type.nullability = Nullability::NotNull;
      break;
    case ExprKind::HierarchyValue:
      if (q.context.edbCompatibility) {
        type.family = TypeFamily::Integer;
        type.bits = 32;
        type.unsignedInteger = false;
        type.nullability = Nullability::NotNull;
        break;
      }
      [[fallthrough]];
    case ExprKind::OracleSequenceValue:
      type.family=TypeFamily::Decimal; // Oracle NUMBER without declared precision or scale.
      type.nullability=Nullability::NotNull;
      break;
    case ExprKind::SequenceValue:
      if (c.dialect == Dialect::H2) {
        type = c.model.types.get(e.sqlType);
        type.nullability = Nullability::NotNull;
        e.type = valueCategory(type);
      } else if (c.dialect == Dialect::Cubrid) {
        type.family = TypeFamily::Decimal;
        type.precision = 38;
        type.scale = 0;
        type.nullability = Nullability::NotNull;
        e.type = ValueType::Decimal;
      } else {
        type = mariaDbSequenceResultType(c.options, c.model.types.get(e.sqlType).unsignedInteger);
        e.type = ValueType::Integer;
      }
      e.routineVolatility = FunctionVolatility::Volatile;
      break;
    case ExprKind::PostgresMultiUnnest:
      for (std::size_t index = 0; index < operands.size(); ++index)
        if (!operands[index].arrayDimensions && operands[index].opaqueName.empty() &&
            operands[index].family != TypeFamily::Unknown)
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[index]).origin,
                   "multiple-array UNNEST requires each argument to be an array of known type");
      break;
    case ExprKind::PostgresSubstring: {
      const auto source = child(0);
      const auto category = knownPgCategory(source);
      const bool bytes = category == PgTypeCategory::Bytes;
      const bool text = category == PgTypeCategory::Text;
      if ((category && !text && !bytes) || source.arrayDimensions)
        c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                 "PostgreSQL SUBSTRING requires a string or byte string input");
      const auto canBePosition = [](const SqlType &arg) {
        return !arg.arrayDimensions && (pgUntyped(arg) || pgTypeIsUnresolved(arg) ||
            !arg.opaqueName.empty() || (arg.family == TypeFamily::Integer && (!arg.bits || *arg.bits <= 32)));
      };
      const auto begin = std::next(operands.begin());
      const bool positional = e.value != "SIMILAR" && std::all_of(begin, operands.end(), canBePosition);
      const bool pattern = e.value != "FOR" && !bytes && std::none_of(begin, operands.end(), pgKnownNonText);
      if (!positional && !pattern)
        c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                 "PostgreSQL SUBSTRING requires 32-bit positions or a text pattern and escape");
      if (bytes) type = source;
      else if (text || pattern || pgUntyped(source)) {
        type = catalogTypeFromText(Dialect::PostgreSQL, "text").value_or(SqlType{});
        type.collation = source.collation;
      }
      type.nullability = pattern ? Nullability::Nullable : combined(operands);
      break;
    }
    case ExprKind::SqlTrim: {
      const auto &source = operands.front();
      const bool duck = c.options.extension == SqlExtension::DuckDb;
      const bool openGauss = c.options.extension == SqlExtension::OpenGauss;
      const bool postgresOperands = c.dialect == Dialect::PostgreSQL &&
          (!openGauss || c.options.openGaussMode == OpenGaussMode::PostgreSql);
      const auto byteDomain = std::find_if(operands.begin(), operands.end(), [](const auto &operand) {
        return knownPgCategory(operand) == PgTypeCategory::Bytes;
      });
      const bool bytes = postgresOperands && !duck && byteDomain != operands.end();
      if (postgresOperands || c.dialect == Dialect::SQLServer)
        for (std::size_t index = 0; index < operands.size(); ++index) {
          const auto &operand = operands[index];
          const auto category = knownPgCategory(operand);
          if (operand.arrayDimensions || pgJsonType(operand) || (category && category !=
              (bytes ? PgTypeCategory::Bytes : PgTypeCategory::Text)))
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[index]).origin,
                     bytes ? "TRIM byte-string operands must both use BYTEA" : "TRIM requires text operands");
        }
      if (bytes && operands.size() == 1)
        c.report(DiagnosticCode::InvalidQueryShape, e.origin, "PostgreSQL BYTEA TRIM requires explicit trim bytes");
      if (c.dialect == Dialect::SQLServer && operands.size() == 2) {
        const auto &flavor = operands.back().flavor;
        if (flavor == "max" || flavor == "TEXT" || flavor == "NTEXT")
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.back()).origin,
                   "SQL Server TRIM characters require a non-LOB character type");
      }
      if (c.dialect == Dialect::Oracle && e.operands.size() == 2) {
        const auto &characters = q.expressions.at(e.operands.back());
        if (characters.kind == ExprKind::String &&
            std::count_if(characters.value.begin(), characters.value.end(),
                [](unsigned char ch) { return (ch & 0xc0) != 0x80; }) > 1)
          c.report(DiagnosticCode::InvalidQueryShape, characters.origin,
                   "Oracle TRIM accepts one trim character");
      }
      if (bytes) type = *byteDomain;
      else if (c.dialect == Dialect::PostgreSQL && !duck) {
        static const auto text = catalogTypeFromText(Dialect::PostgreSQL, "text").value_or(SqlType{});
        type = text;
        type.collation = source.collation;
      } else if (c.dialect == Dialect::SQLServer && knownPgCategory(source) == PgTypeCategory::Text) {
        type = source;
        if (type.family == TypeFamily::Character) type.family = TypeFamily::VarCharacter;
      } else {
        type = categoryType(ValueType::String);
      }
      const bool nullableEmpty = c.dialect == Dialect::Oracle ||
          (openGauss && (!c.options.openGaussMode || c.options.openGaussMode == OpenGaussMode::Oracle));
      type.nullability = nullableEmpty ? Nullability::Nullable : combined(operands);
      break;
    }
    case ExprKind::Db2SpecialRegister: {
      const auto *reg = db2SpecialRegister(e.value);
      if (!reg) break;
      type.family = reg->type;
      if (reg->type == TypeFamily::Integer) {
        type.bits = reg->size;
        type.unsignedInteger = false;
      } else if (reg->type == TypeFamily::Timestamp) {
        type.precision = e.operands.empty() ? reg->size : std::stoi(q.expressions.at(e.operands.front()).value);
        type.timeZone = TimeZoneKind::Without;
      } else if (reg->type == TypeFamily::Time) {
        type.precision = 0;
        type.timeZone = TimeZoneKind::Without;
      } else if (reg->size) {
        type.length = reg->size;
      }
      type.nullability = Nullability::NotNull;
      break;
    }
    case ExprKind::MergeAction: {
      static const auto actionType=catalogTypeFromText(Dialect::SQLServer,"nvarchar(10)").value_or(SqlType{});
      type=c.dialect == Dialect::PostgreSQL ? catalogTypeFromText(Dialect::PostgreSQL,"text").value_or(SqlType{}) : actionType;
      type.nullability=Nullability::NotNull;
      break;
    }
    case ExprKind::String:
      if (e.firebirdLiteralCharset) {
        type = firebirdEncodedLiteral(e);
        e.type = valueCategory(type);
        break;
      }
      if (c.options.extension == SqlExtension::OpenGauss && e.value.empty() &&
          c.options.openGaussMode == OpenGaussMode::Oracle) {
        type = categoryType(ValueType::Null, Nullability::Nullable);
        break;
      }
      type=categoryType(c.dialect==Dialect::Oracle && e.value.empty()?ValueType::Null:ValueType::String,Nullability::NotNull);
      type.flavor=c.dialect==Dialect::PostgreSQL?"untyped-string-literal":"connection-string-literal";
      if (const auto charset = mySqlLiteralCharset(e); !charset.empty()) {
        type.characterSet = {charset};
        type.flavor = "mysql-introduced-string-literal";
        if (charset == "binary") {
          type.family = TypeFamily::VarBinary;
          type.length = e.value.size();
          type.lengthUnit = LengthUnit::Bytes;
        }
      } else if (c.dialect == Dialect::PostgreSQL) {
        type.family = TypeFamily::Unknown;
        if (c.options.extension == SqlExtension::OpenGauss && e.value.empty() && !c.options.openGaussMode)
          type.nullability = Nullability::Unknown;
      }
      else if (c.dialect == Dialect::SQLServer) {
        type.family = TypeFamily::VarCharacter;
        type.nationalCharacter = e.unicodeString;
        type.lengthUnit = e.unicodeString ? LengthUnit::Utf16CodeUnits : LengthUnit::Bytes;
        if (e.unicodeString) {
          std::size_t units = 0;
          for (const unsigned char byte : e.value)
            if ((byte & 0xc0) != 0x80) units += byte < 0xf0 ? 1 : 2;
          if (units > 4000) type.flavor = "max";
          else type.length = std::max<std::size_t>(1, units);
        } else if (std::all_of(e.value.begin(), e.value.end(), [](unsigned char byte) { return byte < 0x80; })) {
          if (e.value.size() > 8000) type.flavor = "max";
          else type.length = std::max<std::size_t>(1, e.value.size());
        }
      }
      else if (c.dialect == Dialect::H2) {
        type.family = TypeFamily::VarCharacter;
        type.lengthUnit = LengthUnit::Utf16CodeUnits;
        type.length = 0;
        for (const unsigned char byte : e.value)
          if ((byte & 0xc0) != 0x80) *type.length += byte < 0xf0 ? 1 : 2;
      }
      break;
    case ExprKind::Parameter:
      if (q.vitessSequence && q.vitessSequence->count == id) {
        type.family = TypeFamily::Integer;
        type.bits = 64;
        type.unsignedInteger = false;
        type.nullability = Nullability::NotNull;
      }
      if ((c.dialect == Dialect::Ydb || c.dialect == Dialect::Db2 || c.dialect == Dialect::Netezza ||
           c.dialect == Dialect::HsqlDb || isTimesTenFamily(c.options.extension)) && e.sqlType)
        type = c.model.types.get(e.sqlType);
      if (c.dialect == Dialect::SQLite && q.sqliteMaintenance && q.sqliteMaintenance->filename == id)
        type = categoryType(ValueType::String);
      if (e.sqlServerScalar && q.context.sqlServerScalars &&
          *e.sqlServerScalar < q.context.sqlServerScalars->size()) {
        const auto &binding = (*q.context.sqlServerScalars)[*e.sqlServerScalar];
        if (binding.type) {
          type = *binding.type;
          if (type.nullability == Nullability::Unknown) type.nullability = Nullability::Nullable;
          e.type = valueCategory(type);
        }
      }
      if (!e.localSymbol && c.dialect == Dialect::PostgreSQL && !e.value.empty() && e.value.front() == '$') {
        const auto &resolved = c.model.types.get(e.sqlType);
        if (const auto *declared = preparedParameterType(q, e)) type = *declared;
        else if (pgTypeIsUnresolved(resolved)) type.flavor = "postgres-bind-parameter";
        else type = resolved;
      }
      break;
    case ExprKind::Number:
      if (c.dialect == Dialect::H2 && googleSqlHexIntegerPrefix(e.value)) {
        auto digits = std::string_view(e.value).substr(2);
        const auto first = digits.find_first_not_of('0');
        if (first == std::string_view::npos) digits = {};
        else digits.remove_prefix(first);
        const auto fits32 = digits.size() < 8 || (digits.size() == 8 && digits.front() < '8');
        const auto fits64 = digits.size() < 16 || (digits.size() == 16 && digits.front() < '8');
        type.family = fits64 ? TypeFamily::Integer : TypeFamily::Numeric;
        if (fits64) {
          type.bits = fits32 ? 32 : 64;
          type.unsignedInteger = false;
        } else type.scale = 0;
        type.nullability = Nullability::NotNull;
        break;
      }
      if (c.dialect == Dialect::Ydb) {
        type = sqlServerNumericLiteral(e.value);
        if (e.value.find('.') != std::string::npos) {
          type = categoryType(ValueType::Decimal);
          type.family = TypeFamily::Floating;
          type.bits = 64;
          type.nullability = Nullability::NotNull;
        }
        e.type = valueCategory(type);
      } else if (c.dialect == Dialect::Firebird) {
        type = firebirdNumericLiteral(e.value, false,
            featureStatus(c.dialect, c.options, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available);
        e.type = valueCategory(type);
      } else if (c.dialect == Dialect::PostgreSQL ||
          (c.dialect == Dialect::H2 && e.value.find_first_not_of("0123456789") == std::string::npos)) {
        type = pgNumericLiteral(e.value);
        if (type.family == TypeFamily::Decimal) e.type = ValueType::Decimal;
      } else if (c.dialect == Dialect::SQLServer) {
        type = sqlServerNumericLiteral(e.value);
        e.type = valueCategory(type);
      } else if (c.dialect == Dialect::SparkSql) {
        auto literal = sparkNumericType(e.value, c.options.extension == SqlExtension::Hive);
        if (!literal.error.empty()) c.report(DiagnosticCode::InvalidQueryShape, e.origin, std::move(literal.error));
        type = std::move(literal.type);
        e.type = valueCategory(type);
      } else if (c.dialect == Dialect::Trino && e.value.find_first_not_of("0123456789") == std::string::npos) {
        type = trinoIntegerLiteralType(e.value);
      } else if (c.dialect == Dialect::GoogleSql) {
        const bool integer = googleSqlIntegerToken(e.value);
        type.family = integer ? TypeFamily::Integer : TypeFamily::Floating;
        type.bits = 64;
        if (integer) {
          type.unsignedInteger = false;
          if (!googleSqlInteger(e.value))
            c.report(DiagnosticCode::InvalidQueryShape, e.origin, "GoogleSQL integer literal is outside the INT64 range");
        }
        type.nullability = Nullability::NotNull;
        e.type = valueCategory(type);
      } else if (c.dialect == Dialect::MySQL) {
        type = mysqlNumericLiteral(e.value);
        e.type = valueCategory(type);
      } else type.nullability=Nullability::NotNull;
      break;
    case ExprKind::Boolean:
      if (e.unresolvedBooleanName) type = {};
      else type.nullability=Nullability::NotNull;
      break;
    case ExprKind::Interval:
      type={};type.family=TypeFamily::Interval;
      if(e.interval) {
        const auto &s=*e.interval;
        type.precision=s.fractionalPrecision;
        type.intervalLeading=s.leading;type.intervalTrailing=s.trailing;type.intervalUnit=s.mysqlUnit;
        type.intervalLeadingPrecision=s.leadingPrecision;
        if(c.dialect==Dialect::Oracle) {
          if(!type.precision && static_cast<int>(s.leading)>=static_cast<int>(IntervalField::Day))type.precision=6;
          type.intervalLeadingPrecision=s.leadingPrecision.value_or(2);
          type.flavor=static_cast<int>(s.leading)<=static_cast<int>(IntervalField::Month)?"oracle-interval-year-month":"oracle-interval-day-second";
        } else if(s.mysqlUnit!=IntervalUnit::None)type.flavor="mysql-interval-expression";
      }
      break;
    case ExprKind::Extract:
      type={};type.family=isMySqlDialect(c.dialect)?TypeFamily::Integer:TypeFamily::Decimal;
      if(type.family==TypeFamily::Integer)type.bits=64;
      if(c.dialect==Dialect::Oracle && (e.value=="TIMEZONE_REGION" || e.value=="TIMEZONE_ABBR"))type.family=TypeFamily::String;
      type.nullability=child(0).nullability;
      if (c.dialect == Dialect::H2) {
        if (e.value == "EPOCH") type.family = TypeFamily::Numeric;
        else {
          type.family = TypeFamily::Integer;
          type.bits = 32;
          type.unsignedInteger = false;
        }
        const auto argument = child(0);
        if (argument.arrayDimensions || argument.family == TypeFamily::Integer ||
            argument.family == TypeFamily::Numeric || argument.family == TypeFamily::Decimal ||
            argument.family == TypeFamily::Floating)
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                   "H2 EXTRACT expects a date, time or interval argument");
      }
      if (c.dialect == Dialect::Firebird) {
        const auto &input = child(0);
        const bool dateField = e.value == "YEAR" || e.value == "MONTH" || e.value == "DAY" ||
                               e.value == "WEEK" || e.value == "WEEKDAY" || e.value == "YEARDAY";
        const bool validInput = input.family == TypeFamily::Timestamp || input.family == TypeFamily::Unknown ||
                                input.family == TypeFamily::Null ||
                                input.family == (dateField ? TypeFamily::Date : TypeFamily::Time);
        if (input.arrayDimensions || (!validInput && input.opaqueName.empty()))
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                   "the Firebird EXTRACT field does not exist in the input type");
        const bool fractional = e.value == "SECOND" || e.value == "MILLISECOND";
        type.family = fractional ? TypeFamily::Decimal : TypeFamily::Integer;
        type.bits = fractional ? 32 : 16;
        if (fractional) type.scale = e.value == "SECOND" ? 4 : 1;
      }
      if(c.dialect==Dialect::Oracle && child(0).flavor=="oracle-date" && e.value!="YEAR" && e.value!="MONTH" && e.value!="DAY")
        c.report(DiagnosticCode::InvalidQueryShape,e.origin,"Oracle EXTRACT treats DATE as ANSI DATE; this field requires TIMESTAMP or a compatible interval");
      break;
    case ExprKind::TypedLiteral:
      if(e.castType) {
        validate(*e.castType, TypeUse::Literal, q);
        const auto resolved = c.dialect == Dialect::GoogleSql || c.options.extension == SqlExtension::AlloyDb
            ? resolveDeclaredType(*e.castType, c.model.sourceProfile(q), TypeUse::Literal)
            : resolveDeclaredType(*e.castType, c.dialect, TypeUse::Literal);
        type=resolved.error.empty()?resolved.type:SqlType{};
        if (c.dialect == Dialect::GoogleSql && resolved.error.empty() &&
            ((type.family == TypeFamily::Date && !googleSqlDateLiteral(e.value)) ||
             (type.family == TypeFamily::Time && !googleSqlTimeLiteral(e.value)) ||
             (type.family == TypeFamily::Decimal && !googleSqlDecimalLiteral(e.value, type))))
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, "invalid GoogleSQL typed literal");
        if (c.options.extension == SqlExtension::AlloyDb && isAlloyDbVector(type))
          checkAlloyDbVectorLiteral(type, e.value, e.origin);
        if (c.dialect == Dialect::Firebird &&
            (type.family == TypeFamily::Date || type.family == TypeFamily::Time || type.family == TypeFamily::Timestamp)) {
          const bool modern = featureStatus(c.dialect, c.options, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available;
          const auto literal = inspectFirebirdTemporalLiteral(type.family, e.value, !modern);
          const auto valueOrigin = [&] {
            const auto token = std::lower_bound(c.tokens.begin(), c.tokens.end(), e.origin.end,
                [](const Token &entry, std::size_t end) { return entry.range.end < end; });
            if (token == c.tokens.end() || token->kind != TokenKind::String || token->range.end != e.origin.end)
              return e.origin;
            if (!literal.zone.empty()) {
              if (const auto map = SqlLiteralMap::create(c.dialect, c.options, c.source.text(), token->range,
                                                        e.value.size(), [&] { checkStop(c); })) {
                const auto begin = static_cast<std::size_t>(literal.zone.data() - e.value.data());
                return map->sourceRange({begin, begin + literal.zone.size()}).value_or(token->range);
              }
            }
            return token->range;
          };
          if (!literal.error.empty() && !modern &&
              !inspectFirebirdTemporalLiteral(type.family, e.value, false).zone.empty()) {
            c.report(DiagnosticCode::UnsupportedVersion, valueOrigin(), "zoned temporal literals require Firebird 4 or later");
          } else if (!literal.error.empty()) {
            c.report(DiagnosticCode::InvalidQueryShape, valueOrigin(), std::string(literal.error));
          } else if (literal.relative && modern) {
            c.report(DiagnosticCode::UnsupportedVersion, valueOrigin(),
                     "relative typed datetime literals require Firebird 3 or earlier. Use a CAST or current datetime expression");
          } else if (type.family != TypeFamily::Date) {
            type.timeZone = literal.zone.empty() ? TimeZoneKind::Without : TimeZoneKind::With;
          }
        }
        // Custom input functions and SQL modes may reject or alter a value.
        // Parsing syntax alone is not proof of a non-null successful value.
        type.nullability=Nullability::Unknown;
      }
      break;
    case ExprKind::Collate: {
      type = child(0);
      const auto family = type.family;
      if (c.dialect == Dialect::PostgreSQL &&
          (family == TypeFamily::Null || type.flavor == "untyped-string-literal")) {
        const auto nullable = type.nullability;
        type = catalogTypeFromText(c.dialect, "text").value_or(SqlType{});
        type.nullability = nullable;
      }
      if ((c.dialect == Dialect::PostgreSQL || c.dialect == Dialect::SQLServer) &&
          definitelyNonCollatable(type))
        c.report(DiagnosticCode::InvalidQueryShape, e.origin, "COLLATE requires a collatable character expression");
      if (isMySqlDialect(c.dialect) && !e.name.empty() && type.characterSet.size() == 1) {
        const auto collation = asciiUpper(e.name.front());
        auto requested = collation.substr(0, collation.find('_'));
        auto actual = asciiUpper(type.characterSet.front());
        if (requested == "UTF8MB3") requested = "UTF8";
        if (actual == "UTF8MB3") actual = "UTF8";
        if (requested != actual && (requested == "BINARY" || collation.find('_') != std::string::npos)) {
          const auto recognized = std::any_of(std::begin(mySqlLiteralCharsets), std::end(mySqlLiteralCharsets),
              [&](std::string_view name) { return asciiUpper(name) == requested; });
          if (recognized)
            c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                     "COLLATE character set differs from the literal character set");
        }
      }
      type.collation = e.name;
      e.type = valueCategory(type);
      break;
    }
    case ExprKind::AtTimeZone:
      type = e.castType ? mySqlUtcCastType(q, e, operands.front()) : timeZoneType(q, e, operands);
      e.routineVolatility = FunctionVolatility::Stable;
      break;
    case ExprKind::Cast:case ExprKind::Convert:
      if(e.castType) {
        validate(*e.castType, TypeUse::Cast, q);
        const auto ivory = c.options.extension == SqlExtension::IvorySql
            ? resolveIvorySqlType(*e.castType, q.context.ivorySqlMode, TypeUse::Cast) : std::nullopt;
        const auto resolved = ivory ? *ivory : resolveDeclaredType(*e.castType, c.model.sourceProfile(q), TypeUse::Cast);
        if (ivory && !ivory->error.empty() && e.castType->name.size() == 1)
          c.report(DiagnosticCode::InvalidQueryShape, e.castType->origin, ivory->error);
        type=resolved.error.empty()?resolved.type:SqlType{};
        if (c.dialect == Dialect::Cubrid && !operands.empty()) {
          const auto input = child(0);
          if ((cubridCollectionType(type) && cubridKnownScalar(input)) ||
              (cubridCollectionType(input) && (valueCategory(type) == ValueType::Integer ||
                                                valueCategory(type) == ValueType::Decimal)))
            c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                     "CUBRID cannot cast between a collection and this scalar type");
        }
        if (c.options.extension == SqlExtension::AlloyDb && isAlloyDbVector(type) && !e.operands.empty()) {
          const auto &input = q.expressions.at(e.operands.front());
          if (input.kind == ExprKind::String) checkAlloyDbVectorLiteral(type, input.value, input.origin);
        }
        if (c.dialect == Dialect::SQLServer && sqlServerMethodOwner(type.opaqueName) == SqlServerMethodOwner::HierarchyId &&
            child(0).family == TypeFamily::Integer)
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "SQL Server does not support an integer cast to hierarchyid");
        type.nullability=child(0).nullability==Nullability::Nullable?Nullability::Nullable:Nullability::Unknown;
        if (e.kind==ExprKind::Convert && (e.value!="CONVERT" ||
            (e.operands.size()==2 && child(1).nullability==Nullability::Nullable)))
          type.nullability=Nullability::Nullable;
        if (type.arrayDimensions && e.operands.size()==1) {
          const auto known=arrayShapes.find({query,e.operands.front()});
          if (known!=arrayShapes.end()) {
            arrayShapes.insert_or_assign(std::make_pair(query,id),known->second);
          }
        }
      }
      break;
    case ExprKind::SqlServerTypeMethod: {
      const bool scoped = e.value == "::";
      const auto owner = scoped ? sqlServerMethodOwner(e.name, true) : sqlServerMethodOwner(child(0).opaqueName);
      if (!owner) {
        if (!scoped && child(0).family != TypeFamily::Unknown && child(0).family != TypeFamily::Null)
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "SQL Server type methods require a CLR or XML receiver");
        break;
      }
      const auto *method = sqlServerTypeMethod(*owner, e.name.back(), scoped);
      if (!method) {
        c.report(DiagnosticCode::UnknownRoutine, e.origin,
                 std::string(sqlServerMethodOwnerName(*owner)) + " has no matching case-sensitive method " + e.name.back());
        break;
      }
      const std::size_t actual = operands.size() - (scoped ? 0u : 1u);
      if (actual != method->arity) {
        c.report(DiagnosticCode::RoutineArgumentCount, e.origin,
                 std::string(method->name) + " requires " + std::to_string(method->arity) + " argument(s)");
        break;
      }
      if (*owner == SqlServerMethodOwner::HierarchyId && method->name == "GetAncestor" &&
          child(0).nullability == Nullability::NotNull)
        if (const auto depth = exactSignedIntegerLiteral(q, e.operands[1]); depth && *depth < 0)
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[1]).origin,
                   "GetAncestor does not accept a negative level count");
      if (*owner == SqlServerMethodOwner::Xml) {
        if (!q.context.sqlServerQuotedIdentifier.value_or(c.options.tsqlQuotedIdentifier()))
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "XML scalar methods require SET QUOTED_IDENTIFIER ON");
        for (std::size_t i = 1; i < e.operands.size(); ++i) {
          const auto &argument = q.expressions.at(e.operands[i]);
          if (argument.kind != ExprKind::String)
            c.report(DiagnosticCode::InvalidQueryShape, argument.origin,
                     i == 1 ? "the XML method's XQuery argument must be a string literal" :
                              "the XML value method's SQL type must be a string literal");
        }
      }
      if (method->result == SqlServerMethodResult::LiteralType) {
        const auto &result = q.expressions.at(e.operands[2]);
        if (result.kind != ExprKind::String || result.value.size() > 4096) break;
        const auto resolved = sqlServerXmlValueType(result.value);
        if (!resolved || sqlServerForbiddenXmlValueType(*resolved)) {
          c.report(DiagnosticCode::InvalidQueryShape, result.origin,
                   "invalid SQL type for the XML value method");
          break;
        }
        type = *resolved;
        type.nullability = Nullability::Nullable;
      } else {
        type = sqlServerFixedMethodType(*method);
      }
      e.type = valueCategory(type);
      break;
    }
    case ExprKind::Exists:type=categoryType(ValueType::Boolean,Nullability::NotNull);break;
    case ExprKind::TruthTest:
      if (c.dialect == Dialect::HsqlDb) {
        const auto input = child(0);
        if (e.value == "IS TRUE" || e.value == "IS NOT FALSE") {
          // HyperSQL reduces these forms to their operand, including its type.
          type = input;
        } else if (e.value == "IS UNKNOWN" || e.value == "IS NOT UNKNOWN") {
          type = categoryType(ValueType::Boolean, Nullability::NotNull);
        } else {
          if (input.arrayDimensions || input.structured ||
              (input.family != TypeFamily::Boolean && input.family != TypeFamily::Unknown &&
               input.family != TypeFamily::Null))
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                     "HyperSQL requires a boolean operand for this truth test");
          type = categoryType(ValueType::Boolean, input.nullability);
        }
        break;
      }
      [[fallthrough]];
    case ExprKind::IsNull:
    case ExprKind::CouchbasePresenceTest:
      type=categoryType(ValueType::Boolean,Nullability::NotNull);break;
    case ExprKind::CouchbaseMissing:
      type.flavor = "missing";
      break;
    case ExprKind::CouchbaseObject:
      type.flavor = "json-object";
      break;
    case ExprKind::CouchbaseSlice:
      type.flavor = "json-array";
      type.arrayDimensions = 1;
      break;
    case ExprKind::CouchbaseField:
      break;
    case ExprKind::PostgresJsonPredicate:
      type = categoryType(ValueType::Boolean, child(0).nullability);
      break;
    case ExprKind::Subquery:
      if (c.dialect == Dialect::CouchbaseSql) {
        type.flavor = "json-array";
        type.arrayDimensions = 1;
        type.nullability = Nullability::NotNull;
        break;
      }
      type = e.query && c.model.queries.at(e.query - 1).googleSqlValueTable
          ? googleSqlValueType(c.model.queries.at(e.query - 1), depth + 1)
          : projected(e.query, 0, depth + 1);
      type.nullability = Nullability::Nullable;
      break;
    case ExprKind::Unary:
      if(e.value=="IS NULL" || e.value=="IS NOT NULL")type=categoryType(ValueType::Boolean,Nullability::NotNull);
      else {type=e.value=="NOT"?categoryType(ValueType::Boolean):child(0);type.nullability=combined(operands);}
      if (e.value == "PRIOR") type.nullability = Nullability::Nullable;
      if (c.dialect == Dialect::GoogleSql && e.value == "-" && type.family == TypeFamily::Integer) {
        const auto &operand = q.expressions.at(e.operands.front());
        if (operand.kind == ExprKind::Number && googleSqlInteger(operand.value) == std::numeric_limits<std::int64_t>::min())
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, "negating the GoogleSQL INT64 minimum would overflow");
      }
      if (c.dialect == Dialect::PostgreSQL && e.value == "-" && e.operands.size() == 1) {
        // PostgreSQL folds chains of raw negative constants before choosing
        // int4/int8/numeric. Unary plus and casts remain actual operators.
        auto operand = e.operands.front();
        bool negative = true;
        while (operand && operand < q.expressions.size()) {
          tick(depth + 1);
          const auto &inner = q.expressions[operand];
          if (inner.kind == ExprKind::Number) {
            type = pgNumericLiteral(inner.value, negative);
            break;
          }
          if (inner.kind != ExprKind::Unary || inner.value != "-" || inner.operands.size() != 1) break;
          negative = !negative;
          operand = inner.operands.front();
        }
      }
      if (c.dialect == Dialect::MySQL && e.value == "-" && e.operands.size() == 1 &&
          mysqlArithmeticNumeric(type)) {
        const auto &inner = q.expressions.at(e.operands.front());
        if (inner.kind == ExprKind::Number) {
          type = mysqlNumericLiteral(inner.value, true);
        } else {
          if (type.family == TypeFamily::Integer) type.bits.reset();
          type.unsignedInteger = false;
        }
      }
      if (c.dialect == Dialect::SQLServer && e.value == "-" && e.operands.size() == 1) {
        const auto &inner = q.expressions.at(e.operands.front());
        if (inner.kind == ExprKind::Number) {
          type = sqlServerNumericLiteral(inner.value, true);
        } else if (tsqlNumericRank(type) == 1) {
          type.bits = 16;
          type.unsignedInteger = false;
        }
      }
      if (c.dialect == Dialect::Trino && (e.value == "-" || e.value == "+") && e.operands.size() == 1) {
        const auto &inner = q.expressions.at(e.operands.front());
        if (inner.kind == ExprKind::Number && inner.value.find_first_not_of("0123456789") == std::string::npos)
          type = trinoIntegerLiteralType(inner.value, e.value == "-");
      }
      if (c.dialect == Dialect::Firebird && e.value == "-" && e.operands.size() == 1) {
        const auto &inner = q.expressions.at(e.operands.front());
        if (inner.kind == ExprKind::Number) {
          type = firebirdNumericLiteral(inner.value, true,
              featureStatus(c.dialect, c.options, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available);
          e.type = valueCategory(type);
        }
      }
      break;
    case ExprKind::LikeEscape: {
      type=categoryType(ValueType::Boolean);
      type.nullability=combined(operands);
      if (e.operands.size()!=3) {
        c.report(DiagnosticCode::InvalidQueryShape,e.origin,"LIKE ESCAPE requires three operands");
        break;
      }
      if (c.dialect == Dialect::PostgreSQL && postgresSimilarMatchOperator(e.value))
        for (std::size_t i = 0; i < operands.size(); ++i)
          if (pgKnownNonText(operands[i]))
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[i]).origin,
                     "PostgreSQL SIMILAR TO expects text operands");
      const auto &escape=q.expressions.at(e.operands[2]);
      if (c.dialect==Dialect::MySQL && escape.kind==ExprKind::Null)
        type.nullability=combined(std::vector<SqlType>{operands[0],operands[1]});
      if (c.dialect==Dialect::Oracle && escape.kind==ExprKind::String && escape.value.empty())
        type.nullability=Nullability::Nullable;
      if (escape.kind==ExprKind::String) {
        const auto characters=c.dialect==Dialect::TiDB?escape.value.size():std::count_if(escape.value.begin(),escape.value.end(),
            [](unsigned char ch) { return (ch & 0xc0) != 0x80; });
        // Oracle's empty SQL string is NULL, not a zero-length escape value.
        const bool emptyAllowed=c.dialect==Dialect::Oracle || c.dialect==Dialect::PostgreSQL || c.dialect==Dialect::TiDB ||
            (isMySqlDialect(c.dialect) && !c.options.mysqlNoBackslashEscapes);
        if (characters!=1 && !(emptyAllowed && characters==0))
          c.report(DiagnosticCode::InvalidQueryShape,escape.origin,
                   c.dialect==Dialect::TiDB?"TiDB ESCAPE requires one byte (or an empty string)":
                   "ESCAPE requires one character (or an empty string where supported)");
      }
      break;
    }
    case ExprKind::Binary: {
      const auto a=child(0),b=child(1);
      if (c.dialect == Dialect::Cubrid && (cubridCollectionType(a) || cubridCollectionType(b)) &&
          (e.value == "+" || e.value == "-" || e.value == "*" || e.value == "/")) {
        if (e.value == "/" || cubridKnownScalar(a) || cubridKnownScalar(b)) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "CUBRID collection arithmetic requires two collections and an operator of +, - or *");
        } else if (cubridCollectionType(a) && cubridCollectionType(b)) {
          const auto &left = *a.structured, &right = *b.structured;
          auto kind = StructuredTypeKind::CubridMultiset;
          if (left.kind == StructuredTypeKind::CubridSet && right.kind == StructuredTypeKind::CubridSet)
            kind = StructuredTypeKind::CubridSet;
          else if (left.kind == StructuredTypeKind::CubridSequence && right.kind == StructuredTypeKind::CubridSequence &&
                   e.value == "+")
            kind = StructuredTypeKind::CubridSequence;
          std::vector<SqlType> domains;
          if (!left.fields.empty() && !right.fields.empty()) {
            domains = left.fields;
            if (e.value == "+") domains.insert(domains.end(), right.fields.begin(), right.fields.end());
          }
          type = cubridCollectionResult(kind, domains, combined(operands), c.options.limits.columnsPerQuery);
        } else if (a.family == TypeFamily::Null || b.family == TypeFamily::Null) {
          type = cubridCollectionType(a) ? a : b;
          type.nullability = Nullability::Nullable;
        }
        e.type = valueCategory(type);
        break;
      }
      if (q.context.edbCompatibility && (e.value == "**" || e.value == "^")) {
        const auto numericRank = std::max(pgNumericRank(a), pgNumericRank(b));
        for (std::size_t index = 0; index < operands.size(); ++index) {
          const auto &operand = operands[index];
          const auto category = knownPgCategory(operand);
          if (operand.arrayDimensions || (category && *category != PgTypeCategory::Numeric &&
                                          *category != PgTypeCategory::Text && operand.opaqueName.empty()))
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[index]).origin,
                     "EDB exponentiation requires numeric operands");
        }
        if (numericRank >= 5) {
          type.family = TypeFamily::Floating;
          type.bits = 64;
        } else if (knownPgCategory(a) == PgTypeCategory::Numeric && knownPgCategory(b) == PgTypeCategory::Numeric) {
          type.family = TypeFamily::Numeric;
        }
        type.nullability = combined(operands);
        e.type = valueCategory(type);
        break;
      }
      if (q.context.edbCompatibility && q.context.edbCompatibility->concatenateNullAsEmpty && e.value == "CONCAT") {
        const auto text = [](const SqlType &input) {
          return !input.arrayDimensions && input.opaqueName.empty() && (input.family == TypeFamily::String ||
              input.family == TypeFamily::Character || input.family == TypeFamily::VarCharacter ||
              input.family == TypeFamily::Null || pgUntyped(input));
        };
        if (text(a) && text(b)) {
          type = categoryType(ValueType::String);
          type.nullability = a.nullability == Nullability::NotNull || b.nullability == Nullability::NotNull
              ? Nullability::NotNull : Nullability::Unknown;
          break;
        }
      }
      if (q.h2ActiveMode == SqlExtension::H2Oracle && e.value == "CONCAT" &&
          !a.arrayDimensions && !b.arrayDimensions && a.family != TypeFamily::Unknown && b.family != TypeFamily::Unknown) {
        using Family = TypeFamily;
        const auto binary = [](const SqlType &value) {
          return value.family == Family::Null || value.family == Family::Binary ||
              value.family == Family::VarBinary || value.family == Family::Bytes;
        };
        const bool bothBinary = binary(a) && binary(b);
        type.family = bothBinary ? Family::VarBinary : Family::VarCharacter;
        type.lengthUnit = bothBinary ? LengthUnit::Bytes : LengthUnit::Utf16CodeUnits;
        type.nullability = bothBinary ? combined(operands) :
            a.nullability == Nullability::NotNull || b.nullability == Nullability::NotNull
                ? Nullability::NotNull : Nullability::Nullable;
        if (a.length && b.length && a.lengthUnit == type.lengthUnit && b.lengthUnit == type.lengthUnit &&
            *a.length <= std::numeric_limits<std::uint64_t>::max() - *b.length)
          type.length = *a.length + *b.length;
        else if (!bothBinary && a.family == Family::Null) type.length = b.length;
        else if (!bothBinary && b.family == Family::Null) type.length = a.length;
        break;
      }
      if (c.options.extension == SqlExtension::MariaDbOracle && e.value == "CONCAT") {
        type = mariaDbOracleConcatType(operands);
        break;
      }
      if (c.options.extension == SqlExtension::AlloyDb && isAlloyDbVectorDistance(e.value)) {
        const auto dimensions = [&](SqlType input, ExprId id) -> std::optional<std::uint64_t> {
          const auto &expr = q.expressions.at(id);
          if (isAlloyDbVector(input)) return input.length;
          if (expr.kind == ExprKind::String) {
            input.length.reset();
            checkAlloyDbVectorLiteral(input, expr.value, expr.origin);
            return input.length;
          }
          if (input.arrayDimensions || (input.family != TypeFamily::Unknown && input.family != TypeFamily::Null))
            c.report(DiagnosticCode::InvalidQueryShape, expr.origin, "AlloyDB distance operators require vector operands");
          return {};
        };
        const auto left = dimensions(a, e.operands.at(0));
        const auto right = dimensions(b, e.operands.at(1));
        if (left && right && left != right)
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, "AlloyDB vector distance requires equal dimensions");
        type.family = TypeFamily::Floating;
        type.bits = 64;
        type.nullability = combined(operands);
        break;
      }
      if (isInterSystemsSql(c.dialect) && (e.value == "%STARTSWITH" || e.value == "[")) {
        type = categoryType(ValueType::Boolean, combined(operands));
        break;
      }
      if (c.dialect == Dialect::Access && e.value == "&") {
        type = categoryType(ValueType::String);
        break;
      }
      if (c.options.extension == SqlExtension::DuckDb && (e.value == "/" || e.value == "//")) {
        type = inferDuckDbDivision(q, e, a, b, c.options.duckDbIntegerDivision);
        type.nullability = Nullability::Nullable;
        e.type = valueCategory(type);
        break;
      }
      if (c.options.extension == SqlExtension::OpenGauss && e.value == "/" &&
          a.family == TypeFamily::Integer && b.family == TypeFamily::Integer &&
          a.opaqueName.empty() && b.opaqueName.empty() && !a.arrayDimensions && !b.arrayDimensions) {
        type.family = TypeFamily::Floating;
        type.bits = 64;
        type.nullability = Nullability::Nullable;
        break;
      }
      if (e.value == "MEMBER OF") {
        const auto &right = q.expressions.at(e.operands.at(1));
        if (right.kind == ExprKind::Row || nonJsonMySqlType(b.family) ||
            (c.dialect == Dialect::TiDB && right.kind == ExprKind::Null))
          c.report(DiagnosticCode::InvalidQueryShape, right.origin,
                   "MEMBER OF expects a JSON document or JSON text as the right operand");
        if (right.kind == ExprKind::String && !possibleJsonLiteral(right.value, true))
          c.report(DiagnosticCode::InvalidQueryShape, right.origin,
                   "invalid JSON text on the right of MEMBER OF");
        type.family = TypeFamily::Boolean;
        type.nullability = combined(operands);
        break;
      }
      if ((c.dialect == Dialect::MySQL || c.dialect == Dialect::TiDB) && (e.value == "->" || e.value == "->>")) {
        const auto &path = q.expressions.at(e.operands[1]);
        if (nonJsonMySqlType(a.family))
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[0]).origin,
                   "JSON column-path operator requires a JSON document or JSON text");
        if (!possibleMySqlJsonPath(path.value))
          c.report(DiagnosticCode::InvalidQueryShape, path.origin, "invalid MySQL JSON path");
        if (e.value == "->>") {
          type = categoryType(ValueType::String);
          type.characterSet = {"utf8mb4"};
        } else {
          type = {};
          type.opaqueName = {"json"};
        }
        type.nullability = Nullability::Nullable;
        break;
      }
      const bool pg=c.dialect==Dialect::PostgreSQL,ora=c.dialect==Dialect::Oracle;
      if (pg && usesCoreSqlGrammar(c.options.extension) &&
          (postgresOverlapOrRangeOperator(e.value) ||
           ((e.value == "@>" || e.value == "<@") && (a.arrayDimensions || b.arrayDimensions)))) {
        type = postgresOverlapOrContainment(q, e, operands);
        break;
      }
      if (pg && (postgresRegexMatchOperator(e.value) || postgresSimilarMatchOperator(e.value))) {
        for (std::size_t i = 0; i < operands.size(); ++i)
          if (pgKnownNonText(operands[i]))
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[i]).origin,
                     "PostgreSQL " + e.value + " expects text operands");
        type = categoryType(ValueType::Boolean);
        type.nullability = combined(operands);
        break;
      }
      if (hasFeatureGrammar(c.model.sourceProfile(), SqlFeature::PostgresJsonOperators)) {
        if (const auto op = postgresJsonOperator(e.value)) {
          type = postgresJsonBinary(q, e, *op, operands);
          break;
        }
        const bool jsonb = postgresNativeType(a, "jsonb");
        const bool jsonbConcat = e.value == "CONCAT" &&
            ((jsonb && (postgresNativeType(b, "jsonb") || pgUntyped(b))) ||
             (postgresNativeType(b, "jsonb") && pgUntyped(a)));
        if (jsonb && e.value == "-") {
          type = postgresJsonBinary(q, e,
              {b.arrayDimensions ? PostgresOperatorOperand::Keys : PostgresOperatorOperand::KeyOrIndex,
               PostgresOperatorResult::Jsonb, false}, operands);
          break;
        }
        if (jsonbConcat) {
          if (!hasFeatureGrammar(c.model.sourceProfile(), SqlFeature::PostgresJsonMutationOperators)) {
            if (jsonb && postgresNativeType(b, "jsonb"))
              requireJsonFeature(SqlFeature::PostgresJsonMutationOperators, e.origin, "JSONB concatenation operator", "9.5");
            type = {};
            break;
          }
          type = jsonb ? a : b;
          type.nullability = combined(operands);
          break;
        }
      }
      if (q.h2ActiveMode && supportsH2ModeFeature(*q.h2ActiveMode, H2ModeFeature::TextPlus) && e.value == "+" &&
          !a.arrayDimensions && !b.arrayDimensions) {
        const auto text = [](const SqlType &value) {
          return value.family == TypeFamily::Character || value.family == TypeFamily::VarCharacter ||
                 value.family == TypeFamily::String;
        };
        if (text(a) && text(b)) {
          type = categoryType(ValueType::String);
          type.nullability = combined(operands);
          break;
        }
        const auto number = [](const SqlType &value) {
          return value.family == TypeFamily::Integer || value.family == TypeFamily::Floating ||
                 value.family == TypeFamily::Numeric || value.family == TypeFamily::Decimal;
        };
        if ((text(a) && number(b)) || (text(b) && number(a))) {
          type = number(a) ? a : b;
          type.nullability = combined(operands);
          break;
        }
      }
      if(e.value=="+" || e.value=="-") {
        const auto dateTime=[](const SqlType &t){return t.family==TypeFamily::Date || t.family==TypeFamily::Time || t.family==TypeFamily::Timestamp;};
        const auto legacySqlServerDate = [](const SqlType &value) {
          return value.family == TypeFamily::Timestamp && !value.arrayDimensions &&
                 (value.flavor == "datetime" || value.flavor == "smalldatetime");
        };
        const auto numericDays = [](const SqlType &value) {
          return !value.arrayDimensions && value.opaqueName.empty() &&
              (value.family == TypeFamily::Integer || value.family == TypeFamily::Decimal ||
               value.family == TypeFamily::Numeric || value.family == TypeFamily::Floating);
        };
        if (c.dialect == Dialect::SQLServer && legacySqlServerDate(a) && numericDays(b)) type = a;
        else if (c.dialect == Dialect::SQLServer && legacySqlServerDate(b) && numericDays(a)) type = b;
        else if(dateTime(a) && b.family==TypeFamily::Interval) {
          type=a;
          if(pg && a.family==TypeFamily::Date){type.family=TypeFamily::Timestamp;type.timeZone=TimeZoneKind::Without;}
          // MySQL returns DATETIME for DATE + sub-day intervals, DATE for
          // year/month/day units; unknown units must not invent one domain.
          if(!pg && !ora && a.family==TypeFamily::Date) {
            const auto u=b.intervalUnit;
            if(u!=IntervalUnit::Year && u!=IntervalUnit::Quarter && u!=IntervalUnit::Month && u!=IntervalUnit::Week && u!=IntervalUnit::Day && u!=IntervalUnit::YearMonth)
              {type.family=TypeFamily::Timestamp;type.flavor="datetime";}
          }
        } else if(e.value=="+" && a.family==TypeFamily::Interval && dateTime(b)) {
          type=b;if(pg && b.family==TypeFamily::Date){type.family=TypeFamily::Timestamp;type.timeZone=TimeZoneKind::Without;}
          else if(!pg && !ora && b.family==TypeFamily::Date)type={}; // infer conservatively until unit-specific symmetry is validated.
        } else if(a.family==TypeFamily::Interval && b.family==TypeFamily::Interval) {
          type=common({a,b});if(type.family==TypeFamily::Unknown && pg){type={};type.family=TypeFamily::Interval;}
        } else if(pg && a.family==TypeFamily::Date && b.family==TypeFamily::Integer)type=a;
        else if(pg && e.value=="-" && a.family==TypeFamily::Date && b.family==TypeFamily::Date)type=categoryType(ValueType::Integer);
        else if((pg || ora) && e.value=="-" && a.family==TypeFamily::Timestamp && b.family==TypeFamily::Timestamp) {
          type={};type.family=ora && a.flavor=="oracle-date" && b.flavor=="oracle-date"?TypeFamily::Decimal:TypeFamily::Interval;
        }
      }
      if (pg && (e.value=="+" || e.value=="-" || e.value=="*" || e.value=="/" || e.value=="%")) {
        const auto leftRank = pgNumericRank(a), rightRank = pgNumericRank(b);
        if (leftRank && rightRank && (e.value != "%" || std::max(leftRank, rightRank) <= 4)) {
          type = commonResult({a,b});
          // Numeric operators return an unconstrained value even when both
          // operands were declared with the same precision and scale.
          type.precision.reset();
          type.scale.reset();
        }
      }
      if (c.dialect == Dialect::SQLServer &&
          (e.value=="+" || e.value=="-" || e.value=="*" || e.value=="/" || e.value=="%")) {
        if (auto numeric = tsqlNumericArithmetic(q, e, a, b)) type = *numeric;
      }
      if (c.dialect == Dialect::MySQL &&
          (e.value=="+" || e.value=="-" || e.value=="*" || e.value=="/" || e.value=="%" || e.value=="DIV")) {
        if (auto numeric = mysqlNumericArithmetic(q, e, a, b, c.options)) type = *numeric;
      }
      type.nullability=combined(operands);
      if(e.value=="NULL_SAFE_EQUAL" || e.value=="IS DISTINCT FROM" || e.value=="IS NOT DISTINCT FROM")type.nullability=Nullability::NotNull;
      else if(!pg && (e.value=="/" || e.value=="%" || e.value=="DIV"))type.nullability=Nullability::Nullable;
      if (c.dialect == Dialect::Firebird) {
        const bool extended = featureStatus(c.dialect, c.options, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available;
        if (auto numeric = firebirdNumericArithmetic(e.value, a, b, extended)) {
          type = *numeric;
          type.nullability = combined(operands);
          e.type = valueCategory(type);
        }
      }
      break;
    }
    case ExprKind::In:
      if (c.dialect == Dialect::GoogleSql && (e.value == "IN UNNEST" || e.value == "NOT IN UNNEST")) {
        type = googleSqlInUnnest(q, e, child(0), child(1));
        break;
      }
      type.nullability = e.query ? Nullability::Nullable :
          operands.size() == 1 ? Nullability::NotNull : combined(operands);
      break;
    case ExprKind::Quantified: {
      type.nullability=Nullability::Nullable;
      const auto op = std::string_view(e.value).substr(0, e.value.find(' '));
      if (c.dialect == Dialect::PostgreSQL && postgresRegexMatchOperator(op)) {
        if (pgKnownNonText(operands.front()))
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                   "PostgreSQL regular-expression comparison expects text on the left");
        auto item = e.query ? projected(e.query, 0, depth + 1) : child(1);
        if (!e.query) item.arrayDimensions = 0;
        if (pgKnownNonText(item))
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "PostgreSQL regular-expression comparison expects a text query column or text array");
        if (e.query || child(1).arrayDimensions) break;
      }
      if (!e.query && c.dialect==Dialect::PostgreSQL && operands.size()==2) {
        const auto &array=operands[1];
        const auto location=q.expressions.at(e.operands[1]).origin;
        if (!array.arrayDimensions && array.family!=TypeFamily::Unknown &&
            array.family!=TypeFamily::Null && array.opaqueName.empty())
          c.report(DiagnosticCode::InvalidQueryShape,location,
                   "PostgreSQL ANY, SOME and ALL require an array or a query on the right");
        if (array.arrayDimensions) {
          auto item=array;
          item.arrayDimensions=0;
          const auto left=knownPgCategory(operands.front()),element=knownPgCategory(item);
          if ((left && element && *left!=*element) ||
              (operands.front().arrayDimensions && element && operands.front().opaqueName.empty()))
            c.report(DiagnosticCode::InvalidQueryShape,location,
                     "array elements and the left operand have incompatible PostgreSQL comparison types");
        }
      }
      break;
    }
    case ExprKind::HsqlDbPeriodPredicate:
    case ExprKind::HsqlDbRowOverlaps: {
      const bool explicitPeriod = e.kind == ExprKind::HsqlDbPeriodPredicate;
      const auto input = [&](std::size_t i) -> const ModelExpression & {
        return q.expressions.at(e.operands[i]);
      };
      const auto report = [&](std::size_t i, std::string message) {
        c.report(DiagnosticCode::InvalidQueryShape, input(i).origin, std::move(message));
      };
      for (std::size_t i = 0; i < operands.size(); ++i) {
        const auto &value = operands[i];
        if (!value.arrayDimensions && !value.structured && !value.opaqueName.empty()) continue;
        const auto family = value.family;
        const bool datetime = family == TypeFamily::Date || family == TypeFamily::Timestamp;
        const bool text = family == TypeFamily::Character || family == TypeFamily::VarCharacter ||
                          family == TypeFamily::String;
        const bool permitted = datetime || (explicitPeriod ? text :
            (family == TypeFamily::Time || (i % 2 && family == TypeFamily::Interval)));
        if (value.arrayDimensions || value.structured ||
            (!permitted && family != TypeFamily::Unknown && family != TypeFamily::Null))
          report(i, explicitPeriod ? "HyperSQL period bounds require DATE or TIMESTAMP values" :
                                     "HyperSQL OVERLAPS requires a datetime pair or a datetime and an interval");
      }
      if (explicitPeriod) {
        for (std::size_t i = 0; i + 1 < operands.size(); i += 2) {
          const auto &first = input(i);
          const auto &last = input(i + 1);
          if (first.kind == ExprKind::Null && last.kind == ExprKind::Null)
            report(i + 1, "cast at least one NULL to a datetime type to specify the HyperSQL period");
          if (first.kind == ExprKind::TypedLiteral && last.kind == ExprKind::TypedLiteral &&
              operands[i].family == TypeFamily::Date && operands[i + 1].family == TypeFamily::Date &&
              first.value.size() == 10 && last.value.size() == 10 &&
              googleSqlDateLiteral(first.value) && googleSqlDateLiteral(last.value) && first.value >= last.value)
            report(i + 1, "the end of a HyperSQL period must be later than its start");
        }
      }
      type = categoryType(ValueType::Boolean, combined(operands));
      break;
    }
    case ExprKind::Between:type.nullability=combined(operands);break;
    case ExprKind::Row:
      if (c.dialect == Dialect::GoogleSql && e.castType) {
        const auto declared = resolveDeclaredType(*e.castType, c.model.sourceProfile(), TypeUse::Literal);
        if (!declared.error.empty() || !declared.type.structured || declared.type.structured->fields.size() != operands.size()) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, declared.error.empty() ?
                   "GoogleSQL STRUCT values must match the declared field count" : declared.error);
          break;
        }
        type = declared.type;
        for (std::size_t i = 0; i < operands.size(); ++i)
          if (!googleSqlCoercible(q, e.operands[i], operands[i], type.structured->fields[i], 0))
            c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[i]).origin,
                     "GoogleSQL STRUCT field does not coerce to its declared type");
        type.nullability = Nullability::NotNull;
      } else if (c.dialect == Dialect::Trino || c.dialect == Dialect::GoogleSql ||
                 (c.dialect == Dialect::SparkSql && e.value == "STRUCT")) {
        auto row = std::make_shared<StructuredSqlType>();
        row->kind = StructuredTypeKind::Row;
        if (c.dialect != Dialect::Trino) row->names = e.name;
        row->names.resize(operands.size());
        row->fields = operands;
        type.structured = std::move(row);
        type.nullability = Nullability::NotNull;
      }
      break;
    case ExprKind::CubridCollection: {
      auto kind = StructuredTypeKind::CubridSequence;
      if (e.value == "SET") kind = StructuredTypeKind::CubridSet;
      if (e.value == "MULTISET") kind = StructuredTypeKind::CubridMultiset;
      if (e.query) {
        const auto &input = c.model.queries.at(e.query - 1);
        for (std::size_t index = 0; index < input.projections.size(); ++index) {
          tick(depth);
          operands.push_back(projected(e.query, index, depth + 1));
        }
      }
      type = cubridCollectionResult(kind, operands, Nullability::NotNull, c.options.limits.columnsPerQuery);
      break;
    }
    case ExprKind::CubridCollectionPredicate:
      if ((e.value == "IN" || e.value == "NOT IN") && cubridKnownScalar(child(1)))
        c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands[1]).origin,
                 "CUBRID IN without parentheses requires a collection");
      type = categoryType(ValueType::Boolean, combined(operands));
      e.type = ValueType::Boolean;
      break;
    case ExprKind::CrateObject: {
      auto fields = std::make_shared<StructuredSqlType>();
      fields->kind = StructuredTypeKind::Row;
      fields->names = e.name;
      fields->fields = std::move(operands);
      type.structured = std::move(fields);
      type.opaqueName = {"OBJECT"};
      type.flavor = "crate-object-literal";
      type.nullability = Nullability::NotNull;
      break;
    }
    case ExprKind::ArrayConstructor:
      if (c.dialect == Dialect::Snowflake) {
        type = catalogTypeFromText(Dialect::Snowflake, "ARRAY").value_or(SqlType{});
        type.nullability = Nullability::NotNull;
        break;
      }
      if (c.dialect == Dialect::CouchbaseSql) {
        type.flavor = "json-array";
        type.arrayDimensions = 1;
        type.nullability = Nullability::NotNull;
        break;
      }
      if (e.query) {
        const auto &nested = c.model.queries.at(e.query - 1);
        type = nested.googleSqlValueTable ? googleSqlValueType(nested, depth + 1) :
            commonResult({projected(e.query, 0, depth + 1)});
        if (c.dialect == Dialect::GoogleSql && type.arrayDimensions) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, "GoogleSQL ARRAY subqueries cannot produce nested arrays");
          type = {};
        } else if (type.family != TypeFamily::Unknown || !type.opaqueName.empty() || type.structured ||
                   c.dialect == Dialect::GoogleSql) {
          type.arrayDimensions = 1;
        }
        type.nullability=Nullability::NotNull;
      } else type=arrayType(query,id,e,std::move(operands));
      break;
    case ExprKind::PostgresCompositeWildcard: {
      const auto record = child(0);
      if (!e.expandsComposite)
        c.report(DiagnosticCode::UnsupportedSyntax, e.origin, "composite wildcard is only supported as a projection");
      else if (pgKnownNonJson(record) || pgJsonType(record) ||
               postgresNativeType(record, "oid") || postgresNativeType(record, "uuid"))
        c.report(DiagnosticCode::InvalidQueryShape, e.origin, "wildcard expansion requires a composite value");
      break;
    }
    case ExprKind::TrinoRowField:
      type = trinoRowField(child(0), e.name.front(), e.trinoNameRanges->front());
      break;
    case ExprKind::PostgresCompositeField: {
      const auto &input = q.expressions.at(e.operands.front());
      const auto &name = e.name.front();
      if (input.kind == ExprKind::Row) {
        std::size_t position = 0;
        if (name.size() > 1 && name.front() == 'f' && name[1] != '0') {
          const auto end = name.data() + name.size();
          const auto parsed = std::from_chars(name.data() + 1, end, position);
          if (parsed.ec != std::errc{} || parsed.ptr != end) position = 0;
        }
        if (position && position <= input.operands.size()) {
          type = expression(q.id, input.operands[position - 1], depth + 1);
        } else {
          c.report(DiagnosticCode::UnknownColumn, e.origin, "field not found in anonymous record: " + name);
        }
        break;
      }
      if (const auto *shape = postgresCompositeDefinition(c.model, input, c.options)) {
        const auto field = std::find_if(shape->columns.begin(), shape->columns.end(),
                                        [&](const auto &column) { return column.name == name; });
        if (field == shape->columns.end()) {
          if (shape->complete)
            c.report(DiagnosticCode::UnknownColumn, e.origin, "field not found in composite value: " + name);
        } else if (input.rowBinding) {
          const auto &row = *input.rowBinding;
          type = binding({row.table, std::size_t(field - shape->columns.begin()), row.scope}, depth + 1);
        } else {
          type = field->sqlType ? *field->sqlType : categoryType(field->type);
        }
        break;
      }
      const auto record = child(0);
      if (pgKnownNonJson(record) || pgJsonType(record) ||
          postgresNativeType(record, "oid") || postgresNativeType(record, "uuid"))
        c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                 "field selection requires a composite value");
      break;
    }
    case ExprKind::Subscript: {
      if (c.dialect == Dialect::CouchbaseSql) break;
      if (c.options.extension == SqlExtension::CrateDb) {
        type = inferCrateDbSubscript(c, q, e, operands);
        e.type = valueCategory(type);
        break;
      }
      type=child(0);
      if (c.options.extension == SqlExtension::Redshift) {
        if (type.flavor != "redshift-super" &&
            ((type.family != TypeFamily::Unknown && type.family != TypeFamily::Null) ||
             !type.opaqueName.empty() || type.arrayDimensions || type.structured))
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "Redshift path navigation requires a SUPER value");
        type = {};
        type.opaqueName = {"super"};
        type.flavor = "redshift-super";
        type.nullability = Nullability::Nullable;
        break;
      }
      if (c.dialect == Dialect::Drill) {
        for (std::size_t i = 1; i < e.operands.size(); ++i) {
          const auto &key = q.expressions.at(e.operands[i]);
          if (key.kind == ExprKind::Number) {
            if (key.value.find_first_not_of("0123456789") != std::string::npos)
              c.report(DiagnosticCode::InvalidQueryShape, key.origin, "Drill array indexes must be nonnegative integer literals");
            if (type.arrayDimensions) --type.arrayDimensions;
            else type = {};
          } else if (type.structured && type.structured->kind == StructuredTypeKind::Row) {
            const auto row = type.structured;
            const auto field = std::find_if(row->names.begin(), row->names.end(), [&](const auto &name) {
              return asciiUpper(name) == asciiUpper(key.value);
            });
            if (field == row->names.end()) {
              c.report(DiagnosticCode::UnknownColumn, key.origin, "unknown Drill field: " + key.value);
              type = {};
            } else type = row->fields.at(static_cast<std::size_t>(field - row->names.begin()));
          } else type = {};
        }
        type.nullability = Nullability::Nullable;
        break;
      }
      if (isDataFusionSql(c.dialect)) {
        const auto &key = q.expressions.at(e.operands.at(1));
        if (type.structured && type.structured->kind == StructuredTypeKind::Row) {
          const auto &row = *type.structured;
          const auto field = std::find(row.names.begin(), row.names.end(), key.value);
          if (field != row.names.end()) {
            type = row.fields.at(std::size_t(field - row.names.begin()));
            type.nullability = Nullability::Nullable;
            break;
          }
          c.report(DiagnosticCode::InvalidQueryShape, key.origin,
                   "struct field does not exist: " + key.value);
        } else if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null) {
          c.report(DiagnosticCode::InvalidQueryShape, e.origin, "string-key field access requires a struct");
        }
        type = {};
        break;
      }
      if (c.dialect == Dialect::Snowflake) {
        if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null)
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "Snowflake path access requires a VARIANT, OBJECT or ARRAY value");
        type = {};
        type.opaqueName = {"VARIANT"};
        type.flavor = "snowflake-semi-structured";
        type.nullability = Nullability::Nullable;
        break;
      }
      type.nullability=Nullability::Nullable;
      if (c.options.extension == SqlExtension::DuckDb && type.arrayDimensions) {
        for (const auto axis : e.value)
          if (axis == char(SubscriptKind::Index) && type.arrayDimensions) --type.arrayDimensions;
        break;
      }
      if (c.dialect == Dialect::Firebird) {
        if (type.arrayDimensions) {
          if (static_cast<std::size_t>(type.arrayDimensions) != e.value.size())
            c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                     "Firebird subscripts must address every array dimension");
          type.arrayDimensions = 0;
        } else {
          if (type.opaqueName.empty() && type.family != TypeFamily::Unknown && type.family != TypeFamily::Null)
            c.report(DiagnosticCode::InvalidQueryShape, e.origin, "Firebird subscripting requires an array value");
          type = {};
        }
        break;
      }
      if (c.dialect == Dialect::Trino) {
        static_cast<void>(child(1));
        type = trinoSubscript(q, e, std::move(type));
        break;
      }
      if (c.dialect == Dialect::H2) {
        if (type.arrayDimensions) --type.arrayDimensions;
        else type = {};
        break;
      }
      const auto nativeJson=[&](std::string_view name) {
        return !type.opaqueName.empty() && type.opaqueName.back()==name &&
            (type.opaqueName.size()==1 || (type.opaqueName.size()==2 && type.opaqueName.front()=="pg_catalog"));
      };
      const bool slice=std::any_of(e.value.begin(),e.value.end(),[](auto axis) {
        return axis!=static_cast<char>(SubscriptKind::Index);
      });
      if (type.arrayDimensions) {
        if (!slice) type.arrayDimensions=0;
        if (e.value.size()>postgresArrayMaxDimensions)
          c.report(DiagnosticCode::InvalidQueryShape,e.origin,"PostgreSQL arrays support at most six subscripts");
        for (std::size_t i=1;i<operands.size();++i) {
          const auto &index=operands[i];
          const auto family=index.family;
          if (index.arrayDimensions || (index.opaqueName.empty() &&
              family!=TypeFamily::Unknown && family!=TypeFamily::Null &&
              family!=TypeFamily::Integer && family!=TypeFamily::Numeric &&
              family!=TypeFamily::Decimal && family!=TypeFamily::Floating))
            c.report(DiagnosticCode::InvalidQueryShape,q.expressions.at(e.operands[i]).origin,
                     "PostgreSQL array bounds must be coercible to integer");
        }
      } else if (nativeJson("jsonb")) {
        if (!requireJsonFeature(SqlFeature::PostgresJsonbSubscripts, e.origin, "JSONB subscripting", "14")) {
          type = {};
          break;
        }
        if (slice) c.report(DiagnosticCode::InvalidQueryShape,e.origin,"PostgreSQL JSONB subscripts do not support slices");
        for (std::size_t i=1;!slice && i<operands.size();++i) {
          const auto &index=operands[i];
          const auto family=index.family;
          const bool integer=family==TypeFamily::Integer && index.bits.value_or(32)<=32;
          const bool text=family==TypeFamily::String || family==TypeFamily::Character || family==TypeFamily::VarCharacter;
          if (index.arrayDimensions || (index.opaqueName.empty() && family!=TypeFamily::Unknown &&
              family!=TypeFamily::Null && !integer && !text))
            c.report(DiagnosticCode::InvalidQueryShape,q.expressions.at(e.operands[i]).origin,
                     "PostgreSQL JSONB subscripts require integer or text");
        }
      } else if (nativeJson("json") || (type.opaqueName.empty() && type.family!=TypeFamily::Unknown)) {
        c.report(DiagnosticCode::InvalidQueryShape,e.origin,"this PostgreSQL value type does not support subscripting");
        type={};
      } else type={}; // A custom PostgreSQL type may supply its own subscript handler.
      break;
    }
    case ExprKind::Case: {
      std::vector<SqlType> branches;
      for(std::size_t i=e.value=="simple"?2:1;i+1<operands.size();i+=2)branches.push_back(operands[i]);
      if(!operands.empty())branches.push_back(operands.back());
      type=commonResult(branches, e.origin);break;
    }
    case ExprKind::BinaryLiteral:
      if (e.firebirdLiteralCharset) {
        type = firebirdEncodedLiteral(e);
        e.type = valueCategory(type);
        break;
      }
      type.family = TypeFamily::VarBinary;
      if (c.dialect == Dialect::GoogleSql) type.family = TypeFamily::Bytes;
      if (isMySqlDialect(c.dialect) && mySqlBinaryLiteral(e.value)) {
        const auto prefix = asciiUpper(std::string_view(e.value).substr(0, 2));
        const bool quoted = e.value[1] == '\'';
        const bool bits = prefix == "0B" || prefix == "B'";
        const auto count = e.value.size() - 2 - std::size_t(quoted);
        type.length = bits ? (count + 7) / 8 : (count + 1) / 2;
      } else {
        type.length = (e.value.size() + 1) / 2;
      }
      type.lengthUnit = LengthUnit::Bytes;
      if (c.dialect == Dialect::Firebird) {
        type.family = TypeFamily::Binary;
        type.characterSet = {"OCTETS"};
      }
      if (isMySqlDialect(c.dialect)) {
        const auto charset = mySqlLiteralCharset(e);
        if ((c.dialect == Dialect::MySQL || c.dialect == Dialect::MariaDB) &&
            (charset == "utf8mb4" || charset == "utf8mb3") &&
            !mySqlBinaryLiteralHasValidUtf8(e.value, charset == "utf8mb4"))
          c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                   "binary literal contains invalid bytes for character set " + charset);
        type.characterSet = {charset.empty() ? "binary" : charset};
        if (!charset.empty() && charset != "binary") {
          type.family = TypeFamily::String;
          type.length.reset();
          type.lengthUnit = LengthUnit::Unknown;
        }
      }
      type.nullability = Nullability::NotNull;
      break;
    case ExprKind::OutputArgument:
    case ExprKind::NamedArgument: type = child(0); break;
    case ExprKind::OracleAssociativeChoice: type = child(1); break;
    case ExprKind::OracleAssociativeIterator: type = operands.back(); break;
    case ExprKind::OracleIteratorQuery: {
      if (!e.oracleIteratorRow || !e.oracleIteratorRow->arityKnown || !e.query) break;
      const auto &input = c.model.at(e.query - 1);
      if (input.setOperation || input.projections.size() != e.oracleIteratorRow->columns.size()) break;
      auto row = *e.oracleIteratorRow;
      for (std::size_t column = 0; column < row.columns.size(); ++column) {
        tick(depth);
        auto field = projected(e.query, column, depth + 1);
        if (field.family != TypeFamily::Unknown) {
          row.columns[column].type = valueCategory(field);
          row.columns[column].sqlType = std::make_shared<const SqlType>(std::move(field));
        }
      }
      e.oracleIteratorRow = std::make_shared<const TableDefinition>(std::move(row));
      break;
    }
    case ExprKind::DuckDbLambda:
      type = child(0);
      break;
    case ExprKind::Call: {
      if (e.h2IncomingValue) {
        type = child(0);
        break;
      }
      if (e.oracleMacroOperand) break;
      if (c.dialect == Dialect::SparkSql)
        if (auto construct = sparkConstructedType(q, e, operands, &c)) {
          type = std::move(*construct);
          break;
        }
      if (c.dialect == Dialect::Tdengine && e.value == "KEYWORD" && e.name.size() == 1) {
        const auto &name = e.name.front();
        if (name == "_WSTART" || name == "_WEND") {
          type.family = TypeFamily::Timestamp;
          type.timeZone = TimeZoneKind::Without;
          break;
        }
        if (name == "_WDURATION") {
          type.family = TypeFamily::Integer;
          type.bits = 64;
          break;
        }
      }
      if (isDataFusionSql(c.dialect) && e.name.size() == 1 && operands.size() >= 2) {
        const auto name = asciiUpper(e.name.front());
        if (name == "DATE_BIN" || (name == "DATE_BIN_GAPFILL" && c.dialect == Dialect::InfluxDb3)) {
          type = child(1);
          if (type.family == TypeFamily::Unknown || type.family == TypeFamily::String) {
            type = {};
            type.family = TypeFamily::Timestamp;
            type.precision = 9;
          }
          break;
        }
        if (c.dialect == Dialect::InfluxDb3 && operands.size() == 2 &&
            (name == "SELECTOR_FIRST" || name == "SELECTOR_LAST" ||
             name == "SELECTOR_MIN" || name == "SELECTOR_MAX")) {
          auto time = child(1);
          if (time.family == TypeFamily::Unknown) {
            time.family = TypeFamily::Timestamp;
            time.precision = 9;
          } else if (time.family != TypeFamily::Timestamp && time.family != TypeFamily::Null) {
            c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                     "InfluxDB selector time argument must be a timestamp");
          }
          auto row = std::make_shared<StructuredSqlType>();
          row->kind = StructuredTypeKind::Row;
          row->names = {"time", "value"};
          row->fields = {std::move(time), child(0)};
          type.structured = std::move(row);
          type.nullability = Nullability::Nullable;
          break;
        }
      }
      if (c.dialect == Dialect::Teradata && e.value == "KEYWORD" && e.name.size() == 1 &&
          asciiUpper(e.name.front()) == "SAMPLEID") {
        type.family = TypeFamily::Integer;
        type.nullability = Nullability::NotNull;
        break;
      }
      if (c.dialect == Dialect::Trino && e.value == "KEYWORD" && e.name.size() == 1 &&
          (e.name.front() == "CURRENT_PATH" || e.name.front() == "CURRENT_SCHEMA" || e.name.front() == "CURRENT_CATALOG")) {
        type.family = TypeFamily::VarCharacter;
        type.nullability = e.name.front() == "CURRENT_PATH" ? Nullability::NotNull : Nullability::Nullable;
        break;
      }
      if (c.dialect == Dialect::Firebird && e.value == "KEYWORD" && e.name.size() == 2 &&
          e.name.front() == "RDB$ERROR")
        if (const auto *field = firebirdErrorField(e.name.back())) {
          type = firebirdErrorType(*field);
          break;
        }
      if (c.dialect == Dialect::Firebird && e.value == "KEYWORD" && e.name.size() == 1)
        if (const auto *value = firebirdContextVariable(e.name.front())) {
          type = firebirdContextType(*value);
          break;
        }
      if (c.dialect == Dialect::Trino && trinoMapConstructor(e)) {
        if (!operands.empty() && operands.size() != 2) {
          c.report(DiagnosticCode::RoutineArgumentCount, e.origin,
                   "Trino MAP accepts no arguments or two arrays");
          break;
        }
        auto map = std::make_shared<StructuredSqlType>();
        map->kind = StructuredTypeKind::Map;
        for (auto item : operands) {
          if (item.arrayDimensions) --item.arrayDimensions;
          else {
            if (item.family != TypeFamily::Unknown && item.family != TypeFamily::Null)
              c.report(DiagnosticCode::InvalidQueryShape, e.origin,
                       "Trino MAP requires arrays of keys and values");
            item = {};
          }
          map->fields.push_back(std::move(item));
        }
        map->fields.resize(2);
        type.structured = std::move(map);
        type.nullability = Nullability::NotNull;
        break;
      }
      if (e.openGaussIncomingValue) {
        type = child(0);
        break;
      }
      if (e.mySqlFullText) {
        type.family = TypeFamily::Floating;
        type.bits = 64;
        break;
      }
      if (c.options.extension == SqlExtension::DuckDb && e.argumentCount() >= 2 &&
          q.expressions.at(e.operands[1]).duckDbLambda) {
        if (const auto function = duckDbLambdaFunction(e.name)) {
          using Kind = DuckDbLambdaFunction;
          type = child(0);
          if (*function == Kind::Transform) {
            type = child(1);
            ++type.arrayDimensions;
          } else if (*function == Kind::Reduce) {
            if (type.arrayDimensions) --type.arrayDimensions;
            if (e.operands.size() == 3) type = common({type, child(2)});
          }
          type.nullability = combined({child(0)});
          break;
        }
      }
      if (e.postgresJson) {
        if (e.castType) {
          const auto resolved = resolveDeclaredType(*e.castType, c.dialect, TypeUse::Cast);
          if (resolved.error.empty()) type = resolved.type;
          else c.report(DiagnosticCode::InvalidQueryShape, e.castType->origin, resolved.error);
        } else {
          switch (e.postgresJson->function) {
          case PostgresJsonFunction::Exists: type.family = TypeFamily::Boolean; break;
          case PostgresJsonFunction::Value: type.family = TypeFamily::String; break;
          case PostgresJsonFunction::Query: type.opaqueName = {"jsonb"}; break;
          }
        }
        type.nullability = Nullability::Nullable;
        break;
      }
      const auto op=builtinOperator(c.model.sourceProfile(q),e.name,e.nameQuoted,e.argumentCount());
      if (c.dialect == Dialect::H2 && op && !e.routineResolved && op->name == "ARRAY_SLICE" &&
          operands.size() == 3) {
        type = operands.front();
        if (!type.arrayDimensions && type.family != TypeFamily::Unknown && type.family != TypeFamily::Null)
          c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(e.operands.front()).origin,
                   "H2 ARRAY_SLICE requires an array");
        type.nullability = Nullability::Nullable;
        e.routineVolatility = op->volatility;
        break;
      }
      if (c.dialect == Dialect::H2 && op && op->name == "ROWNUM" && !e.routineResolved && op->nativeResult) {
        type = *op->nativeResult;
        type.nullability = Nullability::NotNull;
        e.routineVolatility = op->volatility;
        break;
      }
      if (op && op->nativeProfile == SqlExtension::TimescaleDb && !e.routineResolved &&
          e.name.size() == 1 && e.argumentCount() == 2 &&
          std::none_of(e.operands.begin(), e.operands.end(), [&](const auto id) {
            return q.expressions.at(id).kind == ExprKind::NamedArgument;
          })) {
        const auto &width = child(0);
        const auto &axis = child(1);
        const auto &widthExpression = q.expressions.at(e.operands.front());
        const bool unknownWidth = width.family == TypeFamily::Unknown || width.family == TypeFamily::Null ||
            widthExpression.kind == ExprKind::String;
        const bool timeAxis = axis.family == TypeFamily::Date || axis.family == TypeFamily::Timestamp;
        const bool integerAxis = axis.family == TypeFamily::Integer;
        if (!axis.arrayDimensions && !width.arrayDimensions &&
            ((timeAxis && (unknownWidth || width.family == TypeFamily::Interval)) ||
             (integerAxis && (unknownWidth || width.family == TypeFamily::Integer)))) {
          type = axis;
          if (integerAxis && width.family == TypeFamily::Integer && width.bits > axis.bits)
            type.bits = width.bits;
          if (width.nullability != Nullability::NotNull) type.nullability = Nullability::Nullable;
          break;
        }
      }
      if (op && op->nativeResult && (!e.routineResolved || e.routineSchema == "pg_catalog") &&
          (e.name.size() == 2 || postgresCatalogOperatorsFirst(q.context))) {
        if (c.dialect == Dialect::Snowflake)
          validateSnowflakeSemiStructuredCall(c, q, e, op->name, operands);
        if (op->nativeProfile == SqlExtension::Redshift)
          validateRedshiftSuperCall(c, q, e, op->name, operands);
        if (op->nativeParameters) {
          const auto &parameters = *op->nativeParameters;
          for (std::size_t arg = 0; arg < std::min(parameters.size(), operands.size()); ++arg) {
            const auto &value = operands[arg];
            const auto actual = knownPgCategory(value);
            const auto expected = knownPgCategory(parameters[arg]);
            auto id = e.operands[arg];
            if (q.expressions.at(id).kind == ExprKind::NamedArgument)
              id = q.expressions.at(id).operands.front();
            const bool untypedString = q.expressions.at(id).kind == ExprKind::String;
            const bool incompatibleOid = postgresNativeType(parameters[arg], "oid") &&
                actual && value.family != TypeFamily::Integer && !untypedString;
            const bool gaussInstrCast = op->nativeProfile == SqlExtension::OpenGauss && op->name == "INSTR" &&
                ((actual == PgTypeCategory::Numeric && expected == PgTypeCategory::Text) ||
                 (actual == PgTypeCategory::Boolean && expected == PgTypeCategory::Numeric));
            // Leave unknown, user-defined and string literal coercions to the server.
            if (value.arrayDimensions || incompatibleOid ||
                (actual && expected && actual != expected && !gaussInstrCast && !untypedString))
              c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(id).origin,
                       "argument type is incompatible with the native " + op->name + " signature");
          }
        }
        if (op->nativeProfile == SqlExtension::YugabyteDb && op->name == "YB_HASH_CODE")
          for (std::size_t arg = 0; arg < operands.size(); ++arg) {
            const auto &input = q.expressions.at(e.operands[arg]);
            if (input.kind == ExprKind::String || input.kind == ExprKind::Null)
              c.report(DiagnosticCode::InvalidQueryShape, input.origin,
                       "YB_HASH_CODE requires a declared type for this argument");
            else if (operands[arg].arrayDimensions)
              c.report(DiagnosticCode::InvalidQueryShape, input.origin,
                       "YB_HASH_CODE does not support array inputs");
          }
        type = *op->nativeResult;
        if (op->strict && std::any_of(operands.begin(), operands.end(), [](const auto &argument) {
              return argument.family == TypeFamily::Null || argument.nullability == Nullability::Nullable;
            }))
          type.nullability = Nullability::Nullable;
        break;
      }
      if (e.mySqlJsonValue) {
        const auto &document = q.expressions.at(e.operands.front());
        const auto &path = q.expressions.at(e.operands.at(1));
        if (document.kind == ExprKind::Row || nonJsonMySqlType(child(0).family))
          c.report(DiagnosticCode::InvalidQueryShape, document.origin, "JSON_VALUE expects a JSON document or JSON text");
        else if (document.kind == ExprKind::String && !possibleJsonLiteral(document.value, true))
          c.report(DiagnosticCode::InvalidQueryShape, document.origin, "invalid JSON_VALUE document literal");
        if (asciiUpper(e.mySqlJsonValue->pathIntroducer) == "_BINARY" || !possibleMySqlJsonPath(path.value))
          c.report(DiagnosticCode::InvalidQueryShape, path.origin, "invalid MySQL JSON_VALUE path");
        if (e.castType) {
          const auto resolved = resolveDeclaredType(*e.castType, Dialect::MySQL, TypeUse::Cast);
          type = resolved.type;
          if (!resolved.error.empty())
            c.report(DiagnosticCode::InvalidQueryShape, e.castType->origin, resolved.error);
          else
            for (std::size_t i = 2; i < e.operands.size(); ++i) {
              const auto &fallback = q.expressions.at(e.operands[i]);
              if (!mySqlJsonDefaultFits(q, fallback, type))
                c.report(DiagnosticCode::InvalidQueryShape, fallback.origin,
                         "JSON_VALUE default is incompatible with the declared return type");
            }
        } else {
          type.family = TypeFamily::VarCharacter;
          type.length = 512;
          type.lengthUnit = LengthUnit::Characters;
        }
        if (type.family == TypeFamily::VarCharacter && !type.nationalCharacter.value_or(false)) {
          const auto &charset = e.mySqlJsonValue->characterSet;
          type.characterSet = {charset.empty() ? "utf8mb4" : charset};
          if (asciiUpper(charset) == "BINARY") {
            type.family = TypeFamily::VarBinary;
            type.lengthUnit = LengthUnit::Bytes;
          } else if (charset.empty() && c.options.mySqlVersion &&
                     c.options.mySqlVersion->major == 8 && c.options.mySqlVersion->minor == 4) {
            type.collation = {"utf8mb4_0900_bin"};
          }
        }
        type.nullability = Nullability::Nullable;
        break;
      }
      if (jsonMembershipDialect(c.dialect) && op && !e.routineResolved &&
          (op->name == "JSON_ARRAY" || op->name == "JSON_OBJECT" || op->name == "JSON_EXTRACT")) {
        type = {};
        type.opaqueName = {"json"};
        type.nullability = op->name == "JSON_EXTRACT" ? Nullability::Nullable : Nullability::NotNull;
        break;
      }
      if (e.aggregateInputOrder) operands.resize(e.argumentCount());
      if (c.dialect == Dialect::SQLServer && op && !e.routineResolved && operands.empty()) {
        const auto &name = op->name;
        if (name == "ERROR_NUMBER" || name == "ERROR_SEVERITY" ||
            name == "ERROR_STATE" || name == "ERROR_LINE") {
          type = {};
          type.family = TypeFamily::Integer;
          type.bits = 32;
          type.nullability = Nullability::Nullable;
          break;
        }
        if (name == "ERROR_MESSAGE" || name == "ERROR_PROCEDURE") {
          type = {};
          type.family = TypeFamily::VarCharacter;
          type.nationalCharacter = true;
          type.length = name == "ERROR_MESSAGE" ? 4000 : 128;
          type.lengthUnit = LengthUnit::Utf16CodeUnits;
          type.nullability = Nullability::Nullable;
          break;
        }
      }
      if (c.dialect == Dialect::SQLServer && op && op->name == "STRING_AGG" &&
          !e.routineResolved && operands.size() == 2) {
        const auto isCharacter = [](const SqlType &value) {
          return value.family == TypeFamily::String || value.family == TypeFamily::Character ||
                 value.family == TypeFamily::VarCharacter;
        };
        const auto national = [&](std::size_t index) -> std::optional<bool> {
          const auto &value = operands[index];
          const auto &expr = q.expressions.at(e.operands[index]);
          return expr.kind == ExprKind::String ? std::optional<bool>{expr.unicodeString} : value.nationalCharacter;
        };
        const auto &input = operands.front();
        const auto &separator = operands.back();
        const bool text = isCharacter(input);
        auto unicode = text ? national(0) : std::optional<bool>{};
        if (!text) {
          const bool numericOrTemporal = input.family == TypeFamily::Integer || input.family == TypeFamily::Decimal ||
              input.family == TypeFamily::Numeric || input.family == TypeFamily::Floating ||
              input.family == TypeFamily::Date || input.family == TypeFamily::Time || input.family == TypeFamily::Timestamp;
          const bool money = input.opaqueName.size() == 1 &&
              (asciiUpper(input.opaqueName.front()) == "MONEY" || asciiUpper(input.opaqueName.front()) == "SMALLMONEY");
          if (numericOrTemporal || money) unicode = true;
        }
        const auto location = q.expressions.at(e.operands[1]).origin;
        if (separator.flavor == "max" || separator.flavor == "TEXT" || separator.flavor == "NTEXT")
          c.report(DiagnosticCode::InvalidQueryShape, location, "STRING_AGG separator cannot have a large-object type");
        else if (separator.arrayDimensions ||
                 (!isCharacter(separator) && separator.family != TypeFamily::Unknown && separator.family != TypeFamily::Null))
          c.report(DiagnosticCode::InvalidQueryShape, location, "STRING_AGG separator must be a character expression");
        else if (unicode == false && national(1) == true)
          c.report(DiagnosticCode::InvalidQueryShape, location,
                   "STRING_AGG with varchar input requires a non-Unicode separator");
        type = categoryType(ValueType::String, Nullability::Nullable);
        if (unicode) {
          type.family = TypeFamily::VarCharacter;
          type.nationalCharacter = unicode;
          type.lengthUnit = *unicode ? LengthUnit::Utf16CodeUnits : LengthUnit::Bytes;
          if (input.flavor == "max") type.flavor = "max";
          else type.length = *unicode ? 4000 : 8000;
          if (text) {
            type.collation = input.collation;
            type.characterSet = input.characterSet;
          }
        }
        break;
      }
      if (c.dialect == Dialect::PostgreSQL && op &&
          (!e.routineResolved || e.routineSchema == "pg_catalog")) {
        if (usesCoreSqlGrammar(c.options.extension) && (op->name == "RANDOM" || op->name == "RANDOM_NORMAL")) {
          type = postgresRandom(q, e, op->name, operands);
          break;
        }
        if (op->name == "ARRAY_AGG" && operands.size() == 1) {
          type = commonResult({child(0)});
          if (type.family != TypeFamily::Unknown || !type.opaqueName.empty()) type.arrayDimensions = 1;
          type.nullability = Nullability::Nullable;
          break;
        }
        if (op->name == "JSON_AGG" || op->name == "JSON_OBJECT_AGG" ||
            op->name == "JSONB_AGG" || op->name == "JSONB_OBJECT_AGG" || op->name == "XMLAGG") {
          type = {};
          type.opaqueName = {op->name == "XMLAGG" ? "xml" : op->name.rfind("JSONB", 0) == 0 ? "jsonb" : "json"};
          type.nullability = Nullability::Nullable;
          break;
        }
        if (op->name == "STRING_AGG" && valueCategory(child(0)) == ValueType::Binary) {
          type = child(0);
          type.nullability = Nullability::Nullable;
          break;
        }
      }
      if (e.mysqlGroupConcat) {
        const auto count = e.mysqlGroupConcat->arguments;
        bool known = true, binary = false, text = false;
        for (std::size_t i = 0; i < count; ++i) {
          const auto &arg = child(i);
          if (arg.family == TypeFamily::Null) continue;
          known &= arg.family != TypeFamily::Unknown && arg.opaqueName.empty();
          const bool bytes = arg.family == TypeFamily::Binary || arg.family == TypeFamily::VarBinary ||
                             arg.family == TypeFamily::Bytes;
          binary |= bytes;
          text |= !bytes;
        }
        type = {};
        if (known && binary != text) type.family = binary ? TypeFamily::VarBinary : TypeFamily::VarCharacter;
        type.nullability = Nullability::Nullable;
        break;
      }
      if (c.dialect == Dialect::Oracle && e.oracleListAgg) {
        const auto &measure = child(0);
        type = {};
        if (measure.family == TypeFamily::VarBinary && measure.flavor != "BLOB") {
          type.family = TypeFamily::VarBinary;
          type.lengthUnit = LengthUnit::Bytes;
        } else if (measure.family != TypeFamily::Unknown) {
          type.family = TypeFamily::VarCharacter;
          type.lengthUnit = LengthUnit::Bytes;
          type.nationalCharacter = false;
        }
        type.nullability = Nullability::Nullable;
        break;
      }
      if (c.dialect == Dialect::PostgreSQL && op && op->name == "ROW_TO_JSON" &&
          (!e.routineResolved || e.routineSchema == "pg_catalog")) {
        type = {};
        type.opaqueName = {"json"};
        type.nullability = combined(operands);
        break;
      }
      if (c.dialect==Dialect::SQLServer && e.jsonConstructor) {
        if (e.jsonConstructor->returningJson) {
          type={};
          type.opaqueName={"json"};
        } else type=catalogTypeFromText(Dialect::SQLServer,"nvarchar(max)").value_or(SqlType{});
        type.nullability = e.jsonConstructor->aggregate ? Nullability::Unknown : Nullability::NotNull;
        break;
      }
      if (c.dialect == Dialect::SQLServer && e.withinGroup && op &&
          (sqlServerExactPercentile(op->name) || sqlServerApproxPercentile(op->name)) && operands.size() == 2) {
        const auto &order = operands.back();
        const auto opaque = order.opaqueName.size() == 1 ? asciiUpper(order.opaqueName.front()) : std::string{};
        const bool money = opaque == "MONEY" || opaque == "SMALLMONEY";
        const bool approximate = sqlServerApproxPercentile(op->name);
        const bool continuous = op->name == "PERCENTILE_CONT" || op->name == "APPROX_PERCENTILE_CONT";
        const bool numeric = order.family == TypeFamily::Integer || order.family == TypeFamily::Decimal ||
                             order.family == TypeFamily::Numeric || order.family == TypeFamily::Floating || money;
        const bool known = order.family != TypeFamily::Unknown && order.family != TypeFamily::Null;
        const bool unsortable = order.arrayDimensions || order.flavor == "TEXT" || order.flavor == "NTEXT" ||
            opaque == "XML" || opaque == "IMAGE" || opaque == "GEOGRAPHY" || opaque == "GEOMETRY";
        const auto location = q.expressions.at(e.operands.back()).origin;
        if (unsortable)
          c.report(DiagnosticCode::InvalidQueryShape, location, "SQL Server percentile ORDER BY requires a sortable type");
        else if ((approximate || continuous) && known && !numeric)
          c.report(DiagnosticCode::InvalidQueryShape, location,
                   "SQL Server continuous and approximate percentiles require a numeric ORDER BY expression");
        else if (approximate && !continuous && !money && (order.family == TypeFamily::Decimal ||
                 (order.family == TypeFamily::Floating && order.bits == 64)))
          c.report(DiagnosticCode::InvalidQueryShape, location,
                   "APPROX_PERCENTILE_DISC does not accept decimal or float(53) ordering");
        type = continuous ? catalogTypeFromText(Dialect::SQLServer, "float(53)").value_or(SqlType{}) : order;
        type.nullability = Nullability::Nullable;
        break;
      }
      if (e.withinGroup && op && op->requiresWithinGroup &&
          operands.size()==op->minArguments &&
          (!e.routineResolved || e.routineSchema=="pg_catalog")) {
        const auto &key=operands.back();
        const bool percentile=op->name!="MODE";
        const bool continuous=op->name=="PERCENTILE_CONT";
        const auto numeric=[](const SqlType &input) {
          return input.family==TypeFamily::Integer || input.family==TypeFamily::Decimal ||
                 input.family==TypeFamily::Floating;
        };
        const auto error=[&](ExprId part,const char *message) {
          c.report(DiagnosticCode::InvalidQueryShape,q.expressions.at(part).origin,message);
        };
        bool fractions=false;
        if (percentile) {
          const auto &fraction=operands.front();
          fractions=fraction.arrayDimensions!=0;
          if (fraction.opaqueName.empty() && !numeric(fraction) &&
              fraction.family!=TypeFamily::Unknown && fraction.family!=TypeFamily::Null)
            error(e.operands.front(),"percentile fraction must be a numeric scalar or array");
        }
        type=key;
        if (continuous) {
          type={};
          if (key.opaqueName.empty() && !key.arrayDimensions) {
            if (key.family==TypeFamily::Interval) type.family=TypeFamily::Interval;
            else if (numeric(key) || pgUntyped(key)) {
              type.family=TypeFamily::Floating;
              type.bits=64;
            } else if (key.family!=TypeFamily::Unknown)
              error(e.operands.back(),"continuous percentile requires numeric or interval ordering");
          } else if (key.arrayDimensions)
            error(e.operands.back(),"continuous percentile ordering cannot be an array");
        } else {
          if (key.family==TypeFamily::Null || key.flavor=="untyped-string-literal")
            error(e.operands.back(),"ordered-set aggregate needs a known ordered value type; use an explicit cast");
          if (fractions && key.arrayDimensions)
            error(e.operands.back(),"array fractions require a non-array discrete ordering value");
        }
        if (fractions) type.arrayDimensions=1;
        type.length.reset();
        type.precision.reset();
        type.scale.reset();
        type.nullability=Nullability::Nullable;
        break;
      }
      if (c.dialect==Dialect::PostgreSQL && op && op->name=="UNNEST" && operands.size()==1 &&
          (!e.routineResolved || (e.routineSchema=="pg_catalog" && e.routineKind==RoutineKind::TableFunction))) {
        const auto &array=operands.front();
        if (array.arrayDimensions>0 && array.opaqueName.empty()) {
          type=array;
          type.arrayDimensions=0;
          type.nullability=Nullability::Nullable;
        }
        break;
      }
      if (c.dialect==Dialect::PostgreSQL && op && op->name=="GENERATE_SERIES" &&
          operands.size()>=2 && operands.size()<=4 &&
          (!e.routineResolved || (e.routineSchema=="pg_catalog" && e.routineKind==RoutineKind::TableFunction))) {
        const auto exactNumeric=[](const auto &operand) {
          return !operand.arrayDimensions && operand.opaqueName.empty() &&
              (operand.family==TypeFamily::Integer || operand.family==TypeFamily::Decimal ||
               operand.family==TypeFamily::Unknown || operand.family==TypeFamily::Null);
        };
        if (operands.size()<=3 && std::all_of(operands.begin(),operands.end(),exactNumeric)) {
          const auto has=[&](TypeFamily family,int bits=0) {
            return std::any_of(operands.begin(),operands.end(),[&](const auto &operand) {
              return operand.family==family && (!bits || operand.bits==bits);
            });
          };
          if (has(TypeFamily::Decimal)) type.family=TypeFamily::Decimal;
          else if (has(TypeFamily::Integer,64)) type=pgNumericLiteral("2147483648");
          else if (has(TypeFamily::Integer,32)) type=pgNumericLiteral("0");
        } else if (operands.size()>=3 && operands[0].family==TypeFamily::Timestamp &&
                   operands[1].family==TypeFamily::Timestamp && operands[2].family==TypeFamily::Interval &&
                   std::none_of(operands.begin(),operands.end(),[](const auto &operand) { return operand.arrayDimensions; })) {
          type=operands[0].timeZone==TimeZoneKind::With?operands[0]:operands[1];
          type.precision.reset();
        }
        type.nullability=Nullability::NotNull;
        break;
      }
      if (e.routineResolved) {
        if (e.routineType) type = *e.routineType;
        // The catalog binds a family of native overloads by name and arity.
        // Infer its exact aggregate result from the bound argument instead of
        // treating the intersection of all overloads as an exact result.
        const bool nativeAggregate = (c.dialect == Dialect::PostgreSQL && e.routineSchema == "pg_catalog") ||
                                     (c.dialect == Dialect::Db2 && e.routineSchema == "SYSIBM");
        if (!nativeAggregate || e.routineKind != RoutineKind::Aggregate || !op || op->kind != RoutineKind::Aggregate)
          break;
      }
      if (!op) break;
      const auto name=asciiUpper(e.name.back());
      const bool pg=c.dialect==Dialect::PostgreSQL,ora=c.dialect==Dialect::Oracle,
        my=isMySqlDialect(c.dialect);
      if (ora && e.value == "KEYWORD" && (name == "SESSIONTIMEZONE" || name == "DBTIMEZONE")) {
        type = categoryType(ValueType::String);
        type.nullability = Nullability::NotNull;
        break;
      }
      if (pg && op->kind==RoutineKind::Window &&
          ((name=="NTILE" && !operands.empty()) ||
           ((name=="NTH_VALUE" || name=="LAG" || name=="LEAD") && operands.size()>1))) {
        const auto position=name=="NTILE"?0u:1u;
        const auto &argument=operands.at(position);
        if (argument.opaqueName.empty() && (argument.arrayDimensions || (knownPgCategory(argument) &&
            (argument.family!=TypeFamily::Integer || (argument.bits && *argument.bits>32)))))
          c.report(DiagnosticCode::InvalidQueryShape,q.expressions.at(e.operands[position]).origin,
                   name+" requires a PostgreSQL integer argument in this position");
      }
      if (op->kind==RoutineKind::Window &&
          (c.dialect==Dialect::MySQL || c.dialect==Dialect::MariaDB || c.dialect==Dialect::TiDB) &&
          ((name=="NTILE" && !operands.empty()) ||
           ((name=="NTH_VALUE" || name=="LAG" || name=="LEAD") && operands.size()>1))) {
        const bool tidb=c.dialect==Dialect::TiDB;
        const auto position=name=="NTILE"?0u:1u;
        const auto &argument=q.expressions.at(e.operands.at(position));
        const bool positive=name=="NTILE" || (name=="NTH_VALUE" && c.dialect!=Dialect::MariaDB);
        const bool exactInteger=tidb || (c.dialect==Dialect::MySQL && name=="NTH_VALUE");
        const bool nullForbidden=(c.dialect==Dialect::MySQL && name=="NTH_VALUE") ||
            (c.dialect==Dialect::MariaDB && name=="NTILE");
        auto report=[&](const std::string &message) { c.report(DiagnosticCode::InvalidQueryShape,argument.origin,message); };
        if (argument.kind==ExprKind::Null && nullForbidden)
          report(name+" does not permit a NULL position/bucket count in this dialect");
        if (positive && argument.kind==ExprKind::Boolean && argument.value=="FALSE")
          report(name+" requires a positive position/bucket count");
        if (exactInteger && argument.kind==ExprKind::String)
          report(name+" requires an integer-typed argument, not a string literal");
        if (((c.dialect==Dialect::MySQL && name=="NTH_VALUE") ||
             (tidb && (name=="NTILE" || name=="NTH_VALUE"))) &&
            argument.kind==ExprKind::Name && argument.binding)
          report(name+" requires an execution-constant argument rather than a query column");
        const ModelExpression *literal=&argument;
        bool negative=false;
        if (argument.kind==ExprKind::Unary && argument.operands.size()==1 &&
            (argument.value=="-" || argument.value=="+")) {
          negative=argument.value=="-";
          literal=&q.expressions.at(argument.operands.front());
        }
        const auto &sqlType=operands.at(position);
        if (exactInteger && literal->kind!=ExprKind::Number && argument.kind!=ExprKind::String &&
            argument.kind!=ExprKind::Null && sqlType.opaqueName.empty() &&
            (sqlType.family==TypeFamily::Decimal || sqlType.family==TypeFamily::Floating ||
             sqlType.family==TypeFamily::String || sqlType.family==TypeFamily::Character ||
             sqlType.family==TypeFamily::VarCharacter || sqlType.family==TypeFamily::Date ||
             sqlType.family==TypeFamily::Time || sqlType.family==TypeFamily::Timestamp ||
             sqlType.family==TypeFamily::Interval || sqlType.family==TypeFamily::Bytes ||
             sqlType.family==TypeFamily::Binary || sqlType.family==TypeFamily::VarBinary))
          report(name+" requires an integer-typed execution-constant argument");
        if (literal->kind==ExprKind::Number) {
          std::uint64_t value=0;
          const auto end=literal->value.data()+literal->value.size();
          const auto parsed=std::from_chars(literal->value.data(),end,value);
          const bool integer=!literal->value.empty() && parsed.ec==std::errc{} && parsed.ptr==end;
          if (exactInteger && !integer)
            report(name+" requires an integer-typed numeric literal");
          if (positive && integer && (value==0 || negative))
            report(name+" requires a positive position/bucket count");
          if (integer && !negative && value>static_cast<std::uint64_t>(std::numeric_limits<std::int64_t>::max()) &&
              (c.dialect==Dialect::MySQL || (c.dialect==Dialect::MariaDB && name=="NTILE")))
            report(name+" integer literal exceeds this dialect's signed execution range");
        }
      }
      const bool h2 = c.dialect == Dialect::H2;
      if (q.h2ActiveMode == SqlExtension::H2Oracle && name == "HEXTORAW" && operands.size() == 1) {
        type.family = TypeFamily::VarBinary;
        type.lengthUnit = LengthUnit::Bytes;
        type.nullability = child(0).nullability;
        const auto &argument = q.expressions.at(e.operands.front());
        if (argument.kind == ExprKind::String) {
          const auto size = argument.value.size();
          if (size % 2 || argument.value.find_first_not_of("0123456789abcdefABCDEF") != std::string::npos)
            c.report(DiagnosticCode::InvalidQueryShape, argument.origin, "H2 HEXTORAW requires pairs of hexadecimal digits");
          else type.length = size / 2;
        }
        break;
      }
      const bool openGaussMySql = c.options.extension == SqlExtension::OpenGauss &&
          c.options.openGaussMode == OpenGaussMode::MySql;
      if(pg || ora || my || h2 || c.dialect==Dialect::SQLServer) {
        if(name=="NOW" || name=="CURRENT_TIMESTAMP" || name=="LOCALTIMESTAMP" || name=="GETDATE" || name=="SYSDATETIME" || name=="SYSDATE" || name=="SYSTIMESTAMP" || (my && name=="UTC_TIMESTAMP") ||
           (c.dialect==Dialect::SQLServer && (name=="GETUTCDATE" || name=="SYSUTCDATETIME" || name=="SYSDATETIMEOFFSET"))) {
          type={};type.family=TypeFamily::Timestamp;
          type.timeZone=(pg && (name=="NOW" || name=="CURRENT_TIMESTAMP")) || (ora && (name=="SYSTIMESTAMP" || name=="CURRENT_TIMESTAMP"))?TimeZoneKind::With:TimeZoneKind::Without;
          if ((h2 || c.dialect == Dialect::HsqlDb) && (name == "CURRENT_TIMESTAMP" || name == "SYSTIMESTAMP"))
            type.timeZone = TimeZoneKind::With;
          if (q.h2ActiveMode == SqlExtension::H2Oracle) {
            if (name == "SYSDATE") type.precision = 0;
            if (name == "SYSTIMESTAMP") {
              if (e.operands.empty()) type.precision = 6;
              else {
                const auto &value = q.expressions.at(e.operands.front()).value;
                if (value.size() == 1 && value.front() >= '0' && value.front() <= '9')
                  type.precision = value.front() - '0';
              }
            }
          }
          if (c.options.extension == SqlExtension::OpenGauss && (name == "CURRENT_TIMESTAMP" || name == "NOW")) {
            if (openGaussMySql) type.timeZone = TimeZoneKind::Without;
            else if (!c.options.openGaussMode) type.timeZone = TimeZoneKind::Unknown;
          }
          if(my || name=="GETDATE")type.flavor="datetime";
          if (c.dialect == Dialect::SQLServer) {
            if (name == "CURRENT_TIMESTAMP" || name == "GETUTCDATE") type.flavor = "datetime";
            if (name == "SYSDATETIMEOFFSET") type.timeZone = TimeZoneKind::With;
          }
          if(ora && name=="SYSDATE")type.flavor="oracle-date";
          type.nullability=Nullability::NotNull;
        } else if(name=="CURRENT_DATE" || (h2 && name=="TODAY") || (my && (name=="CURDATE" || name=="UTC_DATE"))) {
          type={};type.family=ora?TypeFamily::Timestamp:TypeFamily::Date;if(ora)type.flavor="oracle-date";
          type.nullability=Nullability::NotNull;
        } else if(name=="CURRENT_TIME" || name=="LOCALTIME" || (my && (name=="CURTIME" || name=="UTC_TIME"))) {
          type={};type.family=TypeFamily::Time;
          type.timeZone = (pg || h2) && name == "CURRENT_TIME" && !openGaussMySql ? TimeZoneKind::With : TimeZoneKind::Without;
          if (c.options.extension == SqlExtension::OpenGauss && !c.options.openGaussMode && name == "CURRENT_TIME")
            type.timeZone = TimeZoneKind::Unknown;
          type.nullability=Nullability::NotNull;
        }
      }
      if(my && (name=="DATE" || name=="TIME" || name=="TIMESTAMP")) {
        type={};type.family=name=="DATE"?TypeFamily::Date:name=="TIME"?TypeFamily::Time:TypeFamily::Timestamp;
        if(name=="TIMESTAMP")type.flavor="datetime";
        type.nullability=Nullability::Nullable;
      }
      if(my && (name=="DATE_ADD" || name=="DATE_SUB" || name=="ADDDATE" || name=="SUBDATE") && child(1).family==TypeFamily::Interval) {
        type=child(0);const auto u=child(1).intervalUnit;
        const bool dateUnit=u==IntervalUnit::Year || u==IntervalUnit::Quarter || u==IntervalUnit::Month || u==IntervalUnit::Week || u==IntervalUnit::Day || u==IntervalUnit::YearMonth;
        if(type.family==TypeFamily::Date && !dateUnit)type.family=TypeFamily::Timestamp;
        if(type.family==TypeFamily::Timestamp)type.flavor="datetime";
        if(type.family==TypeFamily::Time && dateUnit)type={};
        type.nullability=Nullability::Nullable;
      }
      if(type.family==TypeFamily::Timestamp || type.family==TypeFamily::Time) {
        const bool precisionFunction=name=="NOW" || name=="CURRENT_TIMESTAMP" || name=="CURRENT_TIME" || name=="LOCALTIME" || name=="LOCALTIMESTAMP" ||
          (my && (name=="CURTIME" || name=="UTC_TIME" || name=="UTC_TIMESTAMP"));
        if(precisionFunction && !e.operands.empty()) {
          const auto &argument=q.expressions.at(e.operands[0]);
          const bool dynamicNow=c.dialect==Dialect::TiDB && name=="NOW";
          const auto *literal=&argument;
          bool negative=false;
          if (dynamicNow && argument.kind==ExprKind::Unary && argument.operands.size()==1 &&
              (argument.value=="+" || argument.value=="-")) {
            negative=argument.value=="-";
            literal=&q.expressions.at(argument.operands.front());
          }
          if (dynamicNow && literal->kind==ExprKind::Null) type.precision=0;
          else if (literal->kind==ExprKind::Number && !literal->value.empty() &&
                   literal->value.find_first_not_of("0123456789")==std::string::npos) {
            auto digits=std::string_view(literal->value);
            const auto nonzero=digits.find_first_not_of('0');
            if (nonzero==std::string_view::npos) type.precision=0;
            else {
              digits.remove_prefix(nonzero);
              if (negative || digits.size()>1 || digits.front()>'0'+((ora || h2)?9:6))
                c.report(DiagnosticCode::InvalidQueryShape,argument.origin,"temporal precision is outside this dialect's supported range");
              else type.precision=digits.front()-'0';
            }
          } else if (dynamicNow) {
            // TiDB NOW accepts expressions and performs an integer cast at
            // evaluation time. Do not invent a literal-only grammar or fsp.
            type.precision.reset();
          } else c.report(DiagnosticCode::InvalidQueryShape,argument.origin,"temporal precision requires an integer literal");
        } else if(my && precisionFunction)type.precision=0;
        else if(h2 && precisionFunction)type.precision=type.family==TypeFamily::Time?0:6;
      }
      if(op->kind==RoutineKind::Aggregate) {
        const auto resolved = c.dialect == Dialect::Firebird &&
            (name == "SUM" || name == "AVG" || name == "MIN" || name == "MAX")
            ? firebirdAggregateType(name, child(0),
                featureStatus(c.dialect, c.options, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available)
            : resolveAggregateType(c.dialect, name, child(0), c.options.db2Aggregates);
        if(!resolved.error.empty())c.report(DiagnosticCode::InvalidQueryShape,e.operands.empty()?e.origin:q.expressions.at(e.operands[0]).origin,resolved.error);
        if(resolved.type.family!=TypeFamily::Unknown || !resolved.type.opaqueName.empty())type=resolved.type;
        if (c.dialect == Dialect::MySQL && type.family == TypeFamily::Decimal &&
            (name == "SUM" || name == "AVG") && !e.operands.empty()) {
          type.unsignedInteger = false;
          const auto shape = mysqlExactShape(q, e.operands.front(), child(0));
          const auto growth = name == "SUM" ? std::optional<int>(22) : mysqlDivisionIncrement(c.options);
          if (shape && growth) {
            type.precision = std::min(mysqlMaxPrecision, shape->first + *growth);
            type.scale = name == "SUM" ? shape->second : std::min(mysqlMaxScale, shape->second + *growth);
          }
        }
      }
      if(name=="COUNT" || name=="COUNT_BIG" || name=="ROW_NUMBER" || name=="RANK" || name=="DENSE_RANK" || name=="GROUPING") {
        type.nullability=Nullability::NotNull;
        if (c.dialect == Dialect::Db2 && op->kind == RoutineKind::Window) {
          type.bits = 64;
          type.unsignedInteger = false;
        }
        if(c.dialect==Dialect::SQLServer && (name=="COUNT" || name=="COUNT_BIG"))type.nullability=Nullability::Unknown;
      } else if(name=="COALESCE" || ((c.dialect == Dialect::H2 || c.dialect == Dialect::MariaDB || q.context.edbCompatibility) && name=="NVL")) {
        type=commonResult(operands, e.origin);
        for(const auto &operand:operands)if(operand.nullability==Nullability::NotNull){type.nullability=Nullability::NotNull;break;}
      } else if ((c.dialect == Dialect::H2 || c.dialect == Dialect::MariaDB || q.context.edbCompatibility) && name == "NVL2" && operands.size() == 3) {
        type = commonResult({operands[1], operands[2]}, e.origin);
      } else if (c.options.extension == SqlExtension::MariaDbOracle && name == "CONCAT") {
        type = mariaDbOracleConcatType(operands);
      } else if ((c.options.extension == SqlExtension::MariaDbOracle || q.context.edbCompatibility) &&
                 name == "DECODE" && operands.size() >= 3) {
        std::vector<SqlType> results;
        for (std::size_t i = 2; i < operands.size(); i += 2) results.push_back(operands[i]);
        if (operands.size() % 2 == 0) results.push_back(operands.back());
        else results.push_back(categoryType(ValueType::Null, Nullability::Nullable));
        type = commonResult(results, e.origin);
        if (q.context.edbCompatibility) e.type = valueCategory(type);
      } else if ((pg || (q.h2ActiveMode && supportsH2ModeFeature(*q.h2ActiveMode, H2ModeFeature::IgnoreNullExtremes))) &&
                 (name=="GREATEST" || name=="LEAST")) {
        type = commonResult(operands, e.origin);
        if (q.context.edbCompatibility && q.context.edbCompatibility->greatestLeastPropagateNull) {
          type.nullability = combined(operands);
        } else {
          for (const auto &operand : operands)
            if (operand.nullability == Nullability::NotNull) {
              type.nullability = Nullability::NotNull;
              break;
            }
        }
      } else if (name=="NULLIF") {
        const auto left = child(0), right = child(1);
        type = left;
        // PostgreSQL has equality overloads for different widths within
        // the integer and floating families. Those preserve the left type.
        if (pg && (pgUntyped(left) ||
                   (pgNumericRank(left) && pgNumericRank(right) && left.family != right.family)))
          type = commonResult(operands, e.origin);
        type.nullability = Nullability::Nullable;
      }
      else if(c.dialect==Dialect::SQLServer && name.compare(0,6,"ERROR_")==0) {
        type.nullability=Nullability::Nullable;
        if(type.family==TypeFamily::Integer) {
          type.bits=32;
          type.unsignedInteger=false;
        }
      }
      else if ((pg || c.dialect==Dialect::TiDB) && name=="NTILE") {
        if (pg) type=pgNumericLiteral("0");
        type.nullability=Nullability::Nullable;
      }
      else if(name=="FIRST_VALUE" || name=="LAST_VALUE" || name=="NTH_VALUE") {
        const auto input = child(0);
        if (!input.arrayDimensions && !input.sqliteAffinity && input.opaqueName.empty() &&
            (input.family == TypeFamily::Integer || input.family == TypeFamily::Boolean))
          type=input;
        type.nullability=Nullability::Nullable; // The selected frame position may not exist.
      }
      else if(op->kind==RoutineKind::Aggregate && !(c.dialect==Dialect::SQLite && name=="TOTAL"))type.nullability=Nullability::Nullable;
      break;
    }
    case ExprKind::AggregateFilter:type=child(0);break;
    case ExprKind::Window:type=child(0);windowTypes(q,e);break;
    default:break;
    }
    // Grouped source columns may be replaced by NULL in a subtotal. This is a
    // conservative fact even when the same column occurs inside an aggregate.
    if(e.binding && !q.groupingSets.empty()) {
      bool omitted=false;
      for(const auto &set:q.groupingSets) {
        bool retained=false;
        for(auto key:set) {
          const auto &k=q.expressions.at(key);
          if(k.binding && k.binding->scope==e.binding->scope && k.binding->table==e.binding->table && k.binding->column==e.binding->column)retained=true;
        }
        omitted |= !retained;
      }
      if(omitted)type.nullability=Nullability::Nullable;
    }
    if (e.trinoRowColumnParts)
      for (std::size_t i = e.trinoRowColumnParts; i < e.name.size(); ++i)
        type = trinoRowField(std::move(type), e.name[i], e.trinoNameRanges->at(i));
    e.sqlType=intern(std::move(type));state=2;return c.model.types.get(e.sqlType);
  }
  static const SqlType *preparedParameterType(const ModelStatement &query, const ModelExpression &value) {
    const auto &parameters = query.context.postgresPreparedParameters;
    if (!parameters) return nullptr;
    const auto ordinal = postgresParameterOrdinal(value.value);
    if (!ordinal || *ordinal > parameters->size()) return nullptr;
    const auto &type = parameters->at(*ordinal - 1);
    return pgTypeIsUnresolved(type) ? nullptr : &type;
  }
  bool parameterTypes() {
    if (c.dialect != Dialect::PostgreSQL || c.names.environment != SemanticEnvironment::Sql)
      return false;
    bool changed = false;
    struct Evidence {
      SqlType type;
      bool conflicting = false;
    };
    static constexpr std::string_view comparisons[] = {
        "=", "<>", "!=", "<", "<=", ">", ">=", "IS DISTINCT FROM", "IS NOT DISTINCT FROM"};
    const auto parameter = [](const ModelExpression &e) {
      return e.kind == ExprKind::Parameter && !e.localSymbol &&
             !e.value.empty() && e.value.front() == '$';
    };
    const auto boolean = categoryType(ValueType::Boolean);
    const auto text = catalogTypeFromText(Dialect::PostgreSQL, "text").value_or(SqlType{});
    const auto integer = pgNumericLiteral("0");
    const auto bigint = pgNumericLiteral("2147483648");
    SqlType percentage;
    percentage.family = TypeFamily::Floating;
    percentage.bits = 64;
    // Lowering reserves a root before visiting its subqueries, so contiguous
    // query IDs between roots belong to one SQL statement's parameter scope.
    for (std::size_t root = 0; root < c.model.roots.size(); ++root) {
      const auto first = c.model.roots[root] - 1;
      const auto end = root + 1 == c.model.roots.size() ?
          c.model.queries.size() : c.model.roots[root + 1] - 1;
      std::map<std::string_view, Evidence> candidates;
      for (auto index = std::size_t(first); index < end; ++index) {
        const auto &q = c.model.queries[index];
        const auto typeOf = [&](ExprId id) -> const SqlType & {
          return c.model.types.get(q.expressions.at(id).sqlType);
        };
        const auto observe = [&](const ModelStatement &owner, ExprId id, const SqlType &expectedType) {
          if (!id || id >= owner.expressions.size() || !parameter(owner.expressions[id]) ||
              preparedParameterType(owner, owner.expressions[id])) return;
          auto scalarType = expectedType;
          scalarType.arrayDimensions = 0;
          if (!knownPgCategory(scalarType) && !pgJsonType(scalarType)) return;
          const auto &e = owner.expressions[id];
          auto expected = expectedType;
          // A PostgreSQL parameter identity is a base type OID. Declared
          // modifiers and mandatory nullability belong to its enclosing use.
          expected.nullability = Nullability::Unknown;
          expected.precision.reset();
          expected.scale.reset();
          expected.length.reset();
          expected.collation.clear();
          if (expected.family == TypeFamily::Decimal) expected.unsignedInteger = false;
          if (expected.arrayDimensions) expected.arrayDimensions = 1;
          auto [found, fresh] = candidates.emplace(e.value, Evidence{expected});
          if (!fresh && found->second.type != expected) found->second.conflicting = true;
        };
        const auto here = [&](ExprId id, const SqlType &expected) { observe(q, id, expected); };
        bool localParameters = false;
        for (const auto &e : q.expressions) {
          tick(0);
          localParameters |= parameter(e);
          const auto &args = e.operands;
          if (args.size() == 1 && e.kind == ExprKind::Cast) {
            here(args.front(), c.model.types.get(e.sqlType));
          } else if (e.kind == ExprKind::Binary && args.size() == 2 &&
                     c.options.extension == SqlExtension::AlloyDb && isAlloyDbVectorDistance(e.value)) {
            const auto &left = typeOf(args.front()), &right = typeOf(args.back());
            if (isAlloyDbVector(left)) here(args.back(), left);
            if (isAlloyDbVector(right)) here(args.front(), right);
          } else if (e.kind == ExprKind::Binary && args.size() == 2 && c.options.extension == SqlExtension::None &&
                     (e.value == "&&" || e.value == "@>" || e.value == "<@") &&
                     (typeOf(args.front()).arrayDimensions || typeOf(args.back()).arrayDimensions)) {
            const auto &left = typeOf(args.front()), &right = typeOf(args.back());
            if (left.arrayDimensions) here(args.back(), left);
            if (right.arrayDimensions) here(args.front(), right);
          } else if (e.kind == ExprKind::Binary && args.size() == 2 &&
                     hasFeatureGrammar(c.model.sourceProfile(), SqlFeature::PostgresJsonOperators) &&
                     postgresJsonOperator(e.value)) {
            using Operand = PostgresOperatorOperand;
            const auto op = *postgresJsonOperator(e.value);
            const auto &left = typeOf(args.front()), &right = typeOf(args.back());
            const bool json = postgresNativeType(left, "json"), jsonb = postgresNativeType(left, "jsonb");
            if (jsonb || (json && (op.result == PostgresOperatorResult::Text ||
                                   op.result == PostgresOperatorResult::Document))) {
              SqlType expected;
              if (op.right == Operand::Json || op.right == Operand::JsonPath) {
                expected.opaqueName = {op.right == Operand::Json ? "jsonb" : "jsonpath"};
              } else {
                expected = catalogTypeFromText(Dialect::PostgreSQL, "text").value_or(SqlType{});
                expected.arrayDimensions = op.right == Operand::Keys ? 1 : 0;
              }
              here(args.back(), expected);
            }
            if (op.right == Operand::Json && postgresNativeType(right, "jsonb"))
              here(args.front(), right);
          } else if ((e.kind == ExprKind::Binary || e.kind == ExprKind::LikeEscape) && args.size() >= 2 &&
                     (postgresRegexMatchOperator(e.value) || postgresSimilarMatchOperator(e.value))) {
            for (auto argument : args) here(argument, text);
          } else if (e.kind == ExprKind::Quantified && !args.empty() &&
                     postgresRegexMatchOperator(std::string_view(e.value).substr(0, e.value.find(' ')))) {
            here(args.front(), text);
            if (!e.query && args.size() == 2) {
              auto array = text;
              array.arrayDimensions = 1;
              here(args.back(), array);
            }
          } else if (e.kind==ExprKind::Subscript && !args.empty() && typeOf(args.front()).arrayDimensions) {
            for (auto i=std::next(args.begin());i!=args.end();++i) here(*i,integer);
          } else if (e.kind==ExprKind::In && !e.query && args.size()>1) {
            const auto &left=typeOf(args.front());
            // With an exact integer left side and only untyped parameters
            // and NULLs in the list, no right operand changes type selection.
            if (!left.arrayDimensions && left.opaqueName.empty() &&
                left.family==TypeFamily::Integer && left.unsignedInteger==false &&
                (left.bits==16 || left.bits==32 || left.bits==64) &&
                std::all_of(std::next(args.begin()),args.end(),[&](ExprId id) {
                  tick(0);
                  const auto &item=q.expressions.at(id);
                  return parameter(item) || item.kind==ExprKind::Null;
                }))
              for (auto i=std::next(args.begin());i!=args.end();++i) here(*i,left);
          } else if (e.kind==ExprKind::Quantified && !e.query && args.size()==2) {
            auto array=typeOf(args[1]);
            if (array.arrayDimensions) {
              array.arrayDimensions=0;
              here(args[0],array);
            } else {
              auto element=typeOf(args[0]);
              if (!element.arrayDimensions && knownPgCategory(element)) {
                element.arrayDimensions=1;
                here(args[1],element);
              }
            }
          } else if (e.kind == ExprKind::Binary && args.size() == 2 &&
                     std::find(std::begin(comparisons), std::end(comparisons), e.value) != std::end(comparisons)) {
            here(args[0], typeOf(args[1]));
            here(args[1], typeOf(args[0]));
          } else if (e.kind == ExprKind::Binary && args.size() == 2 && (e.value == "AND" || e.value == "OR")) {
            here(args[0], boolean);
            here(args[1], boolean);
          } else if (e.kind == ExprKind::Binary && args.size() == 2 &&
                     (e.value == "+" || e.value == "-" || e.value == "*" || e.value == "/" || e.value == "%")) {
            // A known native exact operand supplies a same-type
            // operator candidate. This can conflict with a later assignment
            // coercion; do not label that parameter with the target type alone.
            const auto observeExactOperand = [&](ExprId expression, ExprId other) {
              const auto &type = typeOf(other);
              const bool integer=type.family==TypeFamily::Integer && type.unsignedInteger==false &&
                  (type.bits==16 || type.bits==32 || type.bits==64);
              const bool numeric=type.family==TypeFamily::Decimal && type.flavor.empty();
              if ((integer || numeric) && !type.arrayDimensions && type.opaqueName.empty())
                here(expression, type);
            };
            observeExactOperand(args[0], args[1]);
            observeExactOperand(args[1], args[0]);
          } else if (e.kind == ExprKind::Unary && args.size() == 1 && e.value == "NOT") {
            here(args.front(), boolean);
          } else if (e.kind == ExprKind::Case && !args.empty()) {
            const auto expected = c.model.types.get(e.sqlType);
            const bool simple = e.value == "simple";
            for (std::size_t i = simple ? 1 : 0; i + 1 < args.size() - 1; i += 2) {
              tick(0);
              if (!simple) here(args[i], boolean);
              here(args[i + 1], expected);
            }
            here(args.back(), expected);
          } else if (e.kind==ExprKind::Call && !args.empty()) {
            const auto op = builtinOperator(c.model.sourceProfile(), e.name, e.nameQuoted, args.size());
            if (op && op->nativeParameters &&
                (!e.routineResolved || e.routineSchema == "pg_catalog") &&
                (e.name.size() == 2 || postgresCatalogOperatorsFirst(q.context))) {
              const auto &parameters = *op->nativeParameters;
              for (std::size_t i = 0; i < std::min(args.size(), parameters.size()); ++i) {
                const auto &value = q.expressions.at(args[i]);
                here(value.kind == ExprKind::NamedArgument ? value.operands.front() : args[i], parameters[i]);
              }
            }
            if (c.options.extension == SqlExtension::None && op &&
                (op->name == "RANDOM" || op->name == "RANDOM_NORMAL") &&
                (!e.routineResolved || e.routineSchema == "pg_catalog")) {
              const auto &expected = c.model.types.get(e.sqlType);
              for (auto argument : args) {
                const auto &value = q.expressions.at(argument);
                here(value.kind == ExprKind::NamedArgument ? value.operands.front() : argument, expected);
              }
            }
            if (op && op->kind==RoutineKind::Window &&
                (!e.routineResolved || (e.routineSchema=="pg_catalog" && e.routineKind==RoutineKind::Window))) {
              if (op->name=="NTILE") here(args.front(),integer);
              else if (args.size()>=2 && (op->name=="NTH_VALUE" || op->name=="LAG" || op->name=="LEAD"))
                here(args[1],integer);
            }
            if (e.withinGroup && op && op->requiresWithinGroup && args.size()==2 &&
                (!e.routineResolved || e.routineSchema=="pg_catalog")) {
              SqlType fraction;
              fraction.family=TypeFamily::Floating;
              fraction.bits=64;
              here(args.front(),fraction);
            }
            const bool series=op && op->name=="GENERATE_SERIES" &&
                c.model.types.get(e.sqlType).family==TypeFamily::Integer &&
                (!e.routineResolved || e.routineSchema=="pg_catalog");
            if (series || (op && !e.routineResolved &&
                (op->name=="COALESCE" || op->name=="GREATEST" || op->name=="LEAST")))
              for (auto id : args) {
                tick(0);
                here(id, c.model.types.get(e.sqlType));
              }
          }
        }
        here(q.prewhere, boolean);
        here(q.where, boolean);
        here(q.qualify, boolean);
        here(q.having, boolean);
        if (q.hierarchy) {
          here(q.hierarchy->startWith, boolean);
          here(q.hierarchy->connectBy, boolean);
        }
        for (const auto &arm : q.conflicts) {
          here(arm.targetWhere, boolean);
          here(arm.where, boolean);
        }
        here(q.mergeOn, boolean);
        for (const auto &clause : q.mergeClauses) here(clause.condition, boolean);
        if ((localParameters || q.insertSource == InsertSource::Query) && q.catalogChecked &&
            q.targetTable && *q.targetTable < q.tables.size()) {
          const auto &target = q.tables[*q.targetTable];
          if (target.definition && target.definition->complete && target.definition->arityKnown) {
            const auto &columns = target.definition->columns;
            std::map<std::string_view, std::size_t> ordinals;
            std::vector<std::size_t> implicitOrdinals;
            const auto targetType = [&](std::size_t ordinal) {
              return ordinal < columns.size() ? binding({*q.targetTable, ordinal, q.id}, 0) : SqlType{};
            };
            const auto positionType = [&](const auto &names, std::size_t position) {
              if (names.empty()) return position < implicitOrdinals.size() ?
                  targetType(implicitOrdinals[position]) : SqlType{};
              if (position >= names.size()) return SqlType{};
              const auto found = ordinals.find(names[position]);
              return found != ordinals.end() ? targetType(found->second) : SqlType{};
            };
            for (std::size_t i = 0; i < columns.size(); ++i) {
              tick(0);
              ordinals.emplace(columns[i].name, i);
              if (!columns[i].hidden) implicitOrdinals.push_back(i);
            }
            const auto row = [&](const auto &names, const auto &values) {
              for (std::size_t i = 0; i < values.size(); ++i) {
                tick(0);
                here(values[i], positionType(names, i));
              }
            };
            const auto assigned = [&](const std::vector<Assignment> &assignments) {
              const auto observeAssignment = [&](ExprId lhs, ExprId rhs) {
                const auto &column = q.expressions.at(lhs);
                if (column.kind==ExprKind::Subscript && !column.operands.empty()) {
                  const auto &base=q.expressions.at(column.operands.front());
                  if (base.binding && base.binding->scope==q.id && base.binding->table==*q.targetTable)
                    here(rhs,typeOf(lhs));
                } else if (column.binding && column.binding->scope == q.id && column.binding->table == *q.targetTable)
                  here(rhs, targetType(column.binding->column));
              };
              for (const auto &assignment : assignments) {
                tick(0);
                if (!assignment.value || assignment.sqlServerOperation == SqlServerScalarOperator::XmlModify) continue;
                if (assignment.targets.empty()) {
                  if (assignment.sqlServerVariable && assignment.sqlServerOperation == SqlServerScalarOperator::Assign)
                    here(assignment.value, typeOf(assignment.sqlServerVariable));
                  continue;
                }
                if (assignment.targets.size() == 1) {
                  observeAssignment(assignment.targets.front(), assignment.value);
                  continue;
                }
                const auto &tuple = q.expressions.at(assignment.value);
                if (tuple.kind != ExprKind::Row || tuple.operands.size() != assignment.targets.size()) continue;
                for (std::size_t i = 0; i < tuple.operands.size(); ++i) {
                  tick(0);
                  observeAssignment(assignment.targets[i], tuple.operands[i]);
                }
              }
            };
            assigned(q.assignments);
            for (const auto &arm : q.conflicts) assigned(arm.assignments);
            if (q.insertSource == InsertSource::Values)
              for (const auto &values : q.rows) row(q.columns, values);
            if (q.insertSource == InsertSource::Query && q.source > first && q.source <= end) {
              const auto &input = c.model.queries[q.source - 1];
              if (!input.setOperation && !input.valuesQuery)
                for (std::size_t i = 0; i < input.projections.size(); ++i) {
                  tick(0);
                  observe(input, input.projections[i].expression, positionType(q.columns, i));
                }
            }
            for (const auto &clause : q.mergeClauses) {
              assigned(clause.assignments);
              if (clause.action == MergeAction::Insert) row(clause.columns, clause.values);
            }
          }
        }
        here(q.limit, q.limitUnit == RowLimitUnit::Percent ? percentage : bigint);
        here(q.offset, bigint);
        if (q.valuesQuery) {
          for (const auto &row : q.rows)
            for (std::size_t column = 0; column < std::min(row.size(), q.projections.size()); ++column) {
              tick(0);
              here(row[column], typeOf(q.projections[column].expression));
            }
        }
        if (q.setOperation && !q.setOperation->recursive) {
          for (const auto arm : {q.setOperation->left, q.setOperation->right}) {
            if (arm <= first || arm > end) continue;
            const auto &input = c.model.queries[arm - 1];
            if (input.projections.size() != q.projections.size()) continue;
            for (std::size_t column = 0; column < input.projections.size(); ++column) {
              tick(0);
              observe(input, input.projections[column].expression,
                      typeOf(q.projections[column].expression));
            }
          }
        }
      }
      if (candidates.empty()) continue;
      for (auto index = std::size_t(first); index < end; ++index)
        for (auto &e : c.model.queries[index].expressions) {
          tick(0);
          if (!parameter(e)) continue;
          const auto found = candidates.find(e.value);
          if (found != candidates.end() && !found->second.conflicting) {
            e.sqlType = intern(found->second.type);
            changed |= e.sqlType != 0;
          }
        }
    }
    return changed;
  }
  void validateSnowflakeFlatten(const ModelStatement &query) {
    for (const auto &table : query.tables) {
      tick(0);
      if (!table.snowflakeFlatten) continue;
      const auto &flatten = table.snowflakeFlatten->syntax;
      const auto &input = query.expressions.at(flatten.input);
      const auto &inputType = c.model.types.get(input.sqlType);
      if (inputType.family != TypeFamily::Unknown && inputType.family != TypeFamily::Null &&
          !inputType.structured && !inputType.arrayDimensions)
        c.report(DiagnosticCode::InvalidQueryShape, input.origin,
                 "Snowflake FLATTEN INPUT requires a VARIANT, OBJECT or ARRAY value");
      if (!flatten.path) continue;
      const auto &path = query.expressions.at(flatten.path);
      const auto &pathType = c.model.types.get(path.sqlType);
      if (pathType.family != TypeFamily::Unknown && pathType.family != TypeFamily::String &&
          pathType.family != TypeFamily::Character && pathType.family != TypeFamily::VarCharacter)
        c.report(DiagnosticCode::InvalidQueryShape, path.origin,
                 "Snowflake FLATTEN PATH requires a constant string expression");
    }
  }
  void validateSqlServerXmlContextNodes(const ModelSelect &query) {
    const auto contextNode = [&](ExprId id) {
      const auto &expression = query.expressions.at(id);
      return expression.kind == ExprKind::Name &&
          c.model.types.get(expression.sqlType).flavor == sqlServerXmlContextNode;
    };
    if (std::none_of(query.tables.begin(), query.tables.end(), [](const auto &table) {
          return table.sqlServerFunction && table.sqlServerFunction->kind == SqlServerRowFunction::XmlNodes;
        }) && std::none_of(query.expressions.begin(), query.expressions.end(), [&](const auto &expression) {
          return c.model.types.get(expression.sqlType).flavor == sqlServerXmlContextNode;
        })) return;
    std::vector<bool> permitted(query.expressions.size()), materialized(query.expressions.size());
    for (const auto &table : query.tables)
      if (table.sqlServerFunction && table.sqlServerFunction->xmlReceiver) {
        const auto id = table.sqlServerFunction->xmlReceiver;
        permitted[id] = true;
        const auto &receiver = query.expressions.at(id);
        const auto &type = c.model.types.get(receiver.sqlType);
        if (sqlServerMethodOwner(type.opaqueName) != SqlServerMethodOwner::Xml &&
            (type.family != TypeFamily::Unknown || !type.opaqueName.empty()))
          c.report(DiagnosticCode::InvalidQueryShape, receiver.origin, "the nodes method requires an XML receiver");
      }
    for (const auto &parent : query.expressions) {
      tick(0);
      for (std::size_t i = 0; i < parent.operands.size(); ++i) {
        const auto id = parent.operands[i];
        if (!contextNode(id)) continue;
        if (parent.kind == ExprKind::IsNull ||
            (parent.kind == ExprKind::SqlServerTypeMethod && i == 0 && parent.value != "::"))
          permitted[id] = true;
        else
          materialized[id] = true;
      }
    }
    const auto projection = [&](ExprId id) {
      materialized[id] = true;
      const auto &expression = query.expressions[id];
      if (expression.kind != ExprKind::Star) return;
      for (const auto &table : query.tables) {
        if (!table.sqlServerFunction || table.sqlServerFunction->kind != SqlServerRowFunction::XmlNodes) continue;
        if (expression.name.empty() || expression.name.size() == 1 ||
            asciiUpper(expression.name.front()) == asciiUpper(table.alias)) {
          c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
                   "XML nodes context columns cannot appear in a wildcard projection");
          break;
        }
      }
    };
    for (const auto &item : query.projections) projection(item.expression);
    for (const auto &item : query.returning) projection(item.expression);
    for (auto id : query.groupBy) materialized[id] = true;
    for (const auto &item : query.orderBy) materialized[item.expression] = true;
    for (ExprId id = 1; id < query.expressions.size(); ++id)
      if (contextNode(id) && (materialized[id] || !permitted[id]))
        c.report(DiagnosticCode::InvalidQueryShape, query.expressions[id].origin,
                 "an XML nodes context column can only be used by XML methods or a null test");
  }
public:
  explicit Inference(Compilation &context):c(context),states(c.model.queries.size()),nullableTables(c.model.queries.size()){}
  void validateCubridCollectionWrites(const ModelStatement &q) {
    if (q.kind != StatementKind::Insert && q.kind != StatementKind::Update && q.kind != StatementKind::Merge) return;
    const auto check = [&](const SqlType &target, ExprId value) {
      if (!value) return;
      const auto &source = q.expressions.at(value);
      if (cubridCollectionType(target) && cubridKnownScalar(c.model.types.get(source.sqlType)))
        c.report(DiagnosticCode::InvalidQueryShape, source.origin,
                 "CUBRID cannot assign this scalar value to a collection column");
    };
    const auto assigned = [&](const std::vector<Assignment> &assignments) {
      for (const auto &assignment : assignments) {
        tick(0);
        if (assignment.targets.size() == 1) {
          const auto &target = q.expressions.at(assignment.targets.front());
          check(c.model.types.get(target.sqlType), assignment.value);
        }
      }
    };
    assigned(q.assignments);
    for (const auto &conflict : q.conflicts) assigned(conflict.assignments);
    for (const auto &clause : q.mergeClauses) assigned(clause.assignments);
    if (!q.target || !q.target->definition || !q.target->definition->complete) return;

    const auto &fields = q.target->definition->columns;
    std::map<std::string_view, const SqlType *> columns;
    std::vector<const SqlType *> positional;
    for (const auto &field : fields) {
      tick(0);
      columns.emplace(field.name, field.sqlType.get());
      if (!field.hidden) positional.push_back(field.sqlType.get());
    }
    const auto inserted = [&](const std::vector<std::string> &names, const std::vector<ExprId> &values) {
      for (std::size_t index = 0; index < values.size(); ++index) {
        tick(0);
        const SqlType *target = nullptr;
        if (names.empty() && index < positional.size()) target = positional[index];
        if (index < names.size()) {
          const auto found = columns.find(names[index]);
          if (found != columns.end()) target = found->second;
        }
        if (target) check(*target, values[index]);
      }
    };
    for (const auto &row : q.rows) inserted(q.columns, row);
    for (const auto &clause : q.mergeClauses) inserted(clause.columns, clause.values);
  }

  void run(const std::vector<QueryId> &bindingOrder) {
    if(c.names.localSymbols().size()>8192)limit("SQL local type context symbol limit exceeded");
    if (!c.names.localScope) for(const auto &symbol:c.names.locals) {
      auto inserted=localTypes.emplace(symbol.symbol,symbol.sqlType);
      if(!inserted.second && (!symbol.sqlType || !inserted.first->second || *symbol.sqlType!=*inserted.first->second))inserted.first->second.reset();
    }
    for(std::size_t i=0;i<c.model.queries.size();++i) {
      auto &q=c.model.queries[i];states[i].resize(q.expressions.size());
      declarations(q);outerNullable(i);
      for (const auto &table : q.tables) {
        if (!table.spannerChangeRead) continue;
        for (const auto &argument : table.spannerChangeRead->arguments) {
          auto &value = q.expressions.at(argument.expression);
          if (value.kind == ExprKind::Parameter)
            value.sqlType = intern(spannerChangeReadArgumentType(c.dialect, argument.slot));
        }
      }
      if (q.target && q.target->definition && q.target->definition->db2BusinessPeriod) {
        const auto &table = *q.target->definition;
        const auto column = std::find_if(table.columns.begin(), table.columns.end(), [&](const auto &entry) {
          return entry.name == table.db2BusinessPeriod->start;
        });
        if (column != table.columns.end() && column->sqlType) {
          auto timestamp = *column->sqlType;
          timestamp.nullability = Nullability::Unknown;
          const auto seed = [&](const std::optional<Db2BusinessPortion> &portion) {
            if (!portion) return;
            for (auto id : {portion->from, portion->to})
              if (q.expressions.at(id).kind == ExprKind::Parameter) q.expressions.at(id).sqlType = intern(timestamp);
          };
          seed(q.db2BusinessPortion);
          for (const auto &clause : q.mergeClauses) seed(clause.db2BusinessPortion);
        }
      }
      if (c.dialect == Dialect::Netezza) {
        SqlType timestamp;
        timestamp.family = TypeFamily::Timestamp;
        timestamp.timeZone = TimeZoneKind::Without;
        for (const auto &table : q.tables) {
          tick(0);
          if (!table.netezzaTimeTravel) continue;
          for (const auto id : {table.netezzaTimeTravel->lower, table.netezzaTimeTravel->upper}) {
            if (id && q.expressions.at(id).kind == ExprKind::Parameter)
              q.expressions.at(id).sqlType = intern(timestamp);
          }
        }
      }
      if (c.dialect == Dialect::HsqlDb)
        for (const auto &expression : q.expressions) {
          tick(0);
          if (expression.kind != ExprKind::Cast || !expression.castType || expression.operands.size() != 1) continue;
          auto &input = q.expressions.at(expression.operands.front());
          if (input.kind != ExprKind::Parameter) continue;
          const auto declared = resolveDeclaredType(*expression.castType, c.model.sourceProfile(q), TypeUse::Cast);
          if (declared.error.empty()) input.sqlType = intern(declared.type);
        }
      if (isTimesTenFamily(c.options.extension) &&
          (q.limitSyntax == LimitSyntax::TimesTenFirst || q.limitSyntax == LimitSyntax::TimesTenRows)) {
        SqlType integer;
        integer.family = TypeFamily::Integer;
        integer.bits = 32;
        integer.unsignedInteger = false;
        const auto seed = [&](ExprId id) {
          if (id && q.expressions.at(id).kind == ExprKind::Parameter)
            q.expressions.at(id).sqlType = intern(integer);
        };
        seed(q.limit);
        if (q.rowNumberRange) {
          seed(q.rowNumberRange->first);
          seed(q.rowNumberRange->last);
        }
      }
      if (c.dialect == Dialect::Oracle && c.options.extension == SqlExtension::None)
        for (const auto &choice : q.expressions) {
          tick(0);
          if (!choice.oracleAssociativeIteration) continue;
          const auto &iteration = *choice.oracleAssociativeIteration;
          const auto &first = iteration.controls.front();
          const auto add = [&](const auto &binding, bool index) {
            OracleIteratorTypeSource source;
            source.query = q.id;
            source.index = index;
            const auto input = choice.operands.at(first.first);
            if (first.source != OracleIteratorSource::Scalar || isOracleIteratorQuerySource(q.expressions.at(input)))
              source.expression = input;
            if (binding.declaredType) {
              source.declared = resolveDeclaredType(*binding.declaredType, Dialect::Oracle).type;
              source.declaredRecord = oracleIteratorDeclaredRecord(q.context, *binding.declaredType);
            }
            oracleIteratorTypes.emplace(binding.symbol, std::move(source));
          };
          add(iteration.iterand, first.source == OracleIteratorSource::Indices || first.source == OracleIteratorSource::Pairs);
          if (iteration.valueIterand) add(*iteration.valueIterand, false);
        }
      if (c.options.extension == SqlExtension::DuckDb)
        for (const auto &call : q.expressions) {
          tick(0);
          if (call.duckDbColumns && call.duckDbColumns->kind == DuckDbColumnSelectionKind::Lambda) {
            const auto &params = *q.expressions.at(call.operands.front()).duckDbLambda;
            for (std::size_t index = 0; index < params.size(); ++index)
              lambdaTypes.emplace(params[index].symbol, LambdaTypeSource{q.id, 0, 0, index != 0, index == 0});
            continue;
          }
          if (call.kind != ExprKind::Call || call.argumentCount() < 2) continue;
          const auto function = duckDbLambdaFunction(call.name);
          const auto &lambda = q.expressions.at(call.operands[1]);
          if (!function || !lambda.duckDbLambda) continue;
          const bool reduce = *function == DuckDbLambdaFunction::Reduce;
          const std::size_t inputs = reduce ? 2 : 1;
          for (std::size_t index = 0; index < lambda.duckDbLambda->size(); ++index)
            lambdaTypes.emplace(lambda.duckDbLambda->at(index).symbol,
                LambdaTypeSource{q.id, call.operands.front(),
                                 reduce && index == 0 && call.operands.size() == 3 ? call.operands[2] : ExprId{},
                                 index == inputs});
        }
      if (c.dialect==Dialect::PostgreSQL && c.options.extension != SqlExtension::DuckDb)
        for (const auto &value:q.expressions) {
          tick(0);
          if (value.kind!=ExprKind::Cast || !value.castType || !value.castType->arrayDimensions ||
              value.operands.size()!=1 || q.expressions.at(value.operands.front()).kind!=ExprKind::ArrayConstructor ||
              q.expressions.at(value.operands.front()).query)
            continue;
          const auto declared=resolveDeclaredType(*value.castType,c.dialect,TypeUse::Cast);
          if (!declared.error.empty()) continue;
          std::vector<ExprId> arrays{value.operands.front()};
          while (!arrays.empty()) {
            tick(0);
            const auto id=arrays.back();
            arrays.pop_back();
            if (!arrayCastTypes.emplace(std::make_pair(q.id,id),declared.type).second) continue;
            for (auto part:q.expressions.at(id).operands) {
              const auto &child=q.expressions.at(part);
              if (child.kind==ExprKind::ArrayConstructor && !child.query) arrays.push_back(part);
            }
          }
        }
    }
    const auto inferExpressions = [&] {
      // Query IDs are reserved before binding nested queries. Visit in
      // binding completion order so a chain of CTEs reuses inferred types.
      for (auto query : bindingOrder) {
        const auto &q = c.model.queries.at(query - 1);
        for (const auto &binding : q.couchbaseBindings)
          if (binding.value) expression(q.id, binding.value, 0);
        for (ExprId id = 1; id < q.expressions.size(); ++id) expression(q.id,id,0);
      }
    };
    inferExpressions();
    if (c.dialect == Dialect::SQLServer &&
        std::any_of(c.model.queries.begin(), c.model.queries.end(), [](const auto &query) {
          return std::any_of(query.tables.begin(), query.tables.end(), [](const auto &table) {
            return table.sqlServerFunction && table.sqlServerFunction->kind == SqlServerRowFunction::XmlNodes;
          });
        }))
      for (const auto &query : c.model.queries) validateSqlServerXmlContextNodes(query);
    for (auto &q:c.model.queries)
      for (std::size_t i=0;i<q.tables.size();++i)
        if (const auto &unpivot=q.tables[i].unpivot) {
          for (std::size_t field=0;field<unpivot->descriptors.size();++field) unpivotDescriptor(q,i,field,0);
          for (std::size_t field=0;field<unpivot->measures.size();++field) unpivotMeasure(q,i,field,0);
          auto &table=q.tables[i];
          if (c.dialect==Dialect::PostgreSQL && table.definition && table.definition->complete) {
            auto definition=*table.definition;
            const auto offset=unpivot->retainedOrdinals.size()+unpivot->descriptors.size();
            for (std::size_t field=0;field<unpivot->measures.size();++field) {
              auto &column=definition.columns.at(offset+field);
              auto type=unpivotMeasure(q,i,field,0);
              if (column.nonNullKnown) type.nullability=Nullability::NotNull;
              column.type=valueCategory(type);
              column.sqlType=std::make_shared<const SqlType>(std::move(type));
            }
            table.definition=std::make_shared<const TableDefinition>(std::move(definition));
          }
        }
    if (parameterTypes() && c.diagnostics.empty()) {
      // The same constraint can type a parameter in SET and another
      // occurrence inside RETURNING, a CTE or a scalar subquery.
      valuesTypes.clear();
      trinoUnnestTypes.clear();
      googleSqlValueTypes.clear();
      sparkSourceTypes.clear();
      arrayShapes.clear();
      for (auto &queryStates : states) std::fill(queryStates.begin(), queryStates.end(), 0);
      inferExpressions();
    }
    if (c.dialect == Dialect::Cubrid)
      for (const auto &query : c.model.queries) validateCubridCollectionWrites(query);
    if (c.dialect == Dialect::Snowflake)
      for (const auto &query : c.model.queries) validateSnowflakeFlatten(query);
    std::size_t lateTrinoFields = 0;
    for (auto &q : c.model.queries) {
      if (!q.hasCompositeExpansion) continue;
      auto &projections = q.kind == StatementKind::Select ? q.projections : q.returning;
      for (auto &projection : projections) {
        if (!projection.compositeFields) continue;
        auto fields = *projection.compositeFields;
        const auto &wildcard = q.expressions.at(projection.expression);
        if (wildcard.kind == ExprKind::TrinoRowWildcard) {
          const auto &written = projection.trinoWildcardAliases;
          const auto receiver = expression(q.id, wildcard.operands.front(), 0);
          if (receiver.structured && receiver.structured->kind == StructuredTypeKind::Row && !receiver.arrayDimensions) {
            const auto &row = *receiver.structured;
            if (!fields.arityKnown) {
              if (row.fields.size() > c.options.limits.columnsPerQuery ||
                  row.fields.size() > c.options.limits.inferredColumns - lateTrinoFields)
                limit("Trino row expansion exceeds the inferred column budget");
              lateTrinoFields += row.fields.size();
              fields.complete = fields.arityKnown = true;
              for (std::size_t i = 0; i < row.fields.size(); ++i)
                fields.columns.push_back({i < row.names.size() ? row.names[i] : std::string{}});
            } else if (!written.empty() && row.fields.size() != written.size()) {
              const auto hasWidthError = std::any_of(c.diagnostics.begin(), c.diagnostics.end(), [&](const auto &diagnostic) {
                return diagnostic.code == DiagnosticCode::InvalidQueryShape && diagnostic.range.begin == wildcard.origin.begin;
              });
              if (!hasWidthError)
                c.report(DiagnosticCode::InvalidQueryShape, wildcard.origin,
                         "Trino row wildcard output alias count must match the ROW field count");
            }
          }
        }
        if (fields.arityKnown && fields.columns.size() != projection.compositeFields->columns.size())
          projection.compositeFields = std::make_shared<const TableDefinition>(fields);
        for (std::size_t i = 0; i < fields.columns.size(); ++i) {
          tick(0);
          auto type = projectedComposite(q, projection, i, 0);
          fields.columns[i].type = valueCategory(type);
          fields.columns[i].sqlType = std::make_shared<const SqlType>(std::move(type));
        }
        projection.compositeFields = std::make_shared<const TableDefinition>(std::move(fields));
      }
    }
    if (c.dialect == Dialect::GoogleSql)
      for (auto &q : c.model.queries) {
        if (q.googleSqlValueTable) {
          auto output = std::make_shared<ModelGoogleSqlValueTable>(*q.googleSqlValueTable);
          output->rowType = intern(googleSqlValueType(q, 0));
          q.googleSqlValueTable = std::move(output);
        }
        for (std::size_t index = 0; index < q.tables.size(); ++index) {
          auto &table = q.tables[index];
          if (!table.googleSqlUnnest) continue;
          const auto argument = table.googleSqlUnnest->syntax.expression;
          const auto input = expression(q.id, argument, 0);
          if (!input.arrayDimensions) {
            if (input.family != TypeFamily::Unknown || !input.opaqueName.empty() || input.structured)
              c.report(DiagnosticCode::InvalidQueryShape, q.expressions.at(argument).origin,
                       "GoogleSQL UNNEST requires an array argument");
            continue;
          }
          if (!table.definition || !table.definition->complete) continue;
          auto definition = *table.definition;
          for (std::size_t column = 0; column < definition.columns.size(); ++column) {
            tick(0);
            auto type = binding({index, column, q.id}, 0);
            definition.columns[column].type = valueCategory(type);
            definition.columns[column].nonNullKnown = type.nullability == Nullability::NotNull;
            definition.columns[column].sqlType = std::make_shared<const SqlType>(std::move(type));
          }
          table.definition = std::make_shared<const TableDefinition>(std::move(definition));
        }
      }
    if (c.dialect == Dialect::SparkSql)
      for (auto &q : c.model.queries)
        for (std::size_t index = 0; index < q.tables.size(); ++index) {
          auto &table = q.tables[index];
          if (!table.sparkGenerator || table.sparkGenerator->syntax.kind == SparkGeneratorKind::Custom) continue;
          const auto &columns = sparkSourceColumns(q, index, 0);
          if (!columns) continue;
          if (columns->size() > c.options.limits.columnsPerQuery) limit("row generator output column limit exceeded");
          if (!table.columnAliases.empty() && table.columnAliases.size() != columns->size()) {
            c.report(DiagnosticCode::InvalidQueryShape, table.sparkGenerator->syntax.origin,
                     "output alias count does not match its row generator");
            continue;
          }
          auto definition = *table.definition;
          definition.columns = *columns;
          definition.complete = definition.arityKnown = true;
          if (!table.columnAliases.empty())
            for (std::size_t i = 0; i < table.columnAliases.size(); ++i)
              definition.columns[i].name = table.columnAliases[i];
          table.definition = std::make_shared<const TableDefinition>(std::move(definition));
        }
    if (c.dialect == Dialect::Trino)
      for (auto &q : c.model.queries)
        for (std::size_t index = 0; index < q.tables.size(); ++index) {
          auto &table = q.tables[index];
          if (!table.trinoUnnest || !table.definition) continue;
          const auto &columns = trinoUnnestColumns(q, index, 0);
          if (!columns) continue;
          if (!table.columnAliases.empty() && columns->size() != table.columnAliases.size()) {
            if (table.definition->columns.size() == table.columnAliases.size())
              c.report(DiagnosticCode::InvalidQueryShape, table.trinoUnnest->syntax.origin,
                       "Trino UNNEST alias count does not match its output");
            continue;
          }
          auto definition = *table.definition;
          definition.columns = *columns;
          if (!table.columnAliases.empty())
            for (std::size_t i = 0; i < definition.columns.size(); ++i)
              definition.columns[i].name = table.columnAliases[i];
          definition.complete = definition.arityKnown = true;
          table.definition = std::make_shared<const TableDefinition>(std::move(definition));
        }
    if (c.dialect == Dialect::H2)
      for (auto &q : c.model.queries)
        for (auto &table : q.tables) {
          const auto &function = table.h2RowFunction;
          if (!function || function->kind != H2RowFunctionKind::Unnest || !table.definition) continue;
          auto definition = *table.definition;
          for (std::size_t i = 0; i < function->arguments.size(); ++i) {
            auto type = h2UnnestElement(q.id, function->arguments[i], 0);
            definition.columns[i].type = valueCategory(type);
            definition.columns[i].sqlType = std::make_shared<const SqlType>(std::move(type));
          }
          table.definition = std::make_shared<const TableDefinition>(std::move(definition));
        }
    if (c.dialect==Dialect::PostgreSQL)
      for (auto &q:c.model.queries)
        for (auto &t:q.tables)
          if (t.pivot) finalizePostgresPivot(q,t);
    for (const auto &q : c.model.queries) {
      recursiveTypes(q);
      if (c.dialect != Dialect::PostgreSQL || q.kind != StatementKind::Create ||
          !q.ddl || q.ddl->object != ObjectKind::Index) continue;
      for (const auto &key : q.ddl->keys) {
        tick(0);
        if (key.collation.empty()) continue;
        const auto &value = q.expressions.at(key.expression);
        if (definitelyNonCollatable(c.model.types.get(value.sqlType)))
          c.report(DiagnosticCode::InvalidQueryShape, key.collationOrigin,
                   "index COLLATE requires a collatable character expression");
      }
    }
    if (c.dialect==Dialect::PostgreSQL)
      for (const auto &q:c.model.queries)
        for (const auto id:{q.limit,q.offset}) if (id) {
          tick(0);
          const auto &bound=q.expressions.at(id);
          const auto &type=c.model.types.get(bound.sqlType);
          const bool numeric=type.family==TypeFamily::Integer || type.family==TypeFamily::Numeric ||
              type.family==TypeFamily::Decimal || type.family==TypeFamily::Floating;
          if (type.arrayDimensions || bound.kind==ExprKind::Row ||
              (!numeric && type.family!=TypeFamily::Unknown && type.family!=TypeFamily::Null))
            c.report(DiagnosticCode::InvalidQueryShape,bound.origin,
                     "PostgreSQL pagination requires a value coercible to bigint");
        }
    if (c.dialect==Dialect::SQLite)
      for (const auto &q:c.model.queries)
        for (const auto id:{q.limit,q.offset}) if (id) {
          tick(0);
          const auto &bound=q.expressions.at(id);
          if (c.model.types.get(bound.sqlType).family==TypeFamily::Null)
            c.report(DiagnosticCode::InvalidQueryShape,bound.origin,
                     "SQLite pagination requires a non-NULL integer value");
          const auto *literal=&bound;
          while (literal->kind==ExprKind::Unary && literal->operands.size()==1 &&
                 (literal->value=="+" || literal->value=="-"))
            literal=&q.expressions.at(literal->operands.front());
          // Integer-valued REAL bounds are legal. Check only finite, safely
          // represented literal fractions; defer dynamic input/range coercion.
          if (literal->kind==ExprKind::Number && literal->value.size()<=128 &&
              literal->value.find_first_of(".eE")!=std::string::npos) {
            try {
              std::size_t consumed=0;
              const auto number=std::stod(literal->value,&consumed);
              if (consumed==literal->value.size() && std::isfinite(number) &&
                  std::abs(number)<=9007199254740991.0 && std::floor(number)!=number)
                c.report(DiagnosticCode::InvalidQueryShape,bound.origin,
                         "SQLite pagination literal cannot be losslessly converted to an integer");
            } catch (const std::exception &) {
              // Overflow and platform-dependent input parsing need native facts.
            }
          }
        }
    for(const auto &q:c.model.queries)for(const auto &window:q.namedWindows) {
      tick(0);ModelExpression declaration;declaration.window=window.specification;declaration.origin=window.origin;
      declaration.operands.push_back(0);declaration.operands.insert(declaration.operands.end(),window.keys.begin(),window.keys.end());
      windowTypes(q,declaration);
    }
  }
};
}
void inferSqlTypes(Compilation &compilation, const std::vector<QueryId> &bindingOrder) {
  Inference(compilation).run(bindingOrder);
  if (compilation.dialect != Dialect::Trino) return;
  for (const auto &query : compilation.model.queries) {
    checkStop(compilation);
    if (!query.trinoSession || query.trinoSession->action != TrinoSessionAction::SetTimeZone ||
        !query.trinoSession->value) continue;
    const auto &value = query.expressions.at(query.trinoSession->value);
    const auto &type = compilation.model.types.get(value.sqlType);
    const bool dayTime = type.family == TypeFamily::Interval && type.intervalLeading != IntervalField::Year &&
                         type.intervalLeading != IntervalField::Month;
    const bool text = type.family == TypeFamily::VarCharacter || type.family == TypeFamily::String;
    if (type.family != TypeFamily::Unknown && ((!dayTime && !text) || type.arrayDimensions))
      compilation.report(DiagnosticCode::InvalidQueryShape, value.origin,
                         "SET TIME ZONE requires a VARCHAR value or a day-time interval");
  }
}
SqlType postgresCycleMarkType(Compilation &c, const ModelExpression &mark, const ModelExpression &normal) {
  const auto typeOf = [&](const ModelExpression &entry) {
    switch (entry.kind) {
    case ExprKind::Number: return pgNumericLiteral(entry.value);
    case ExprKind::Boolean: return categoryType(ValueType::Boolean, Nullability::NotNull);
    case ExprKind::Null: return categoryType(ValueType::Null, Nullability::Nullable);
    case ExprKind::String: {
      auto type = categoryType(ValueType::String, Nullability::NotNull);
      type.flavor = "untyped-string-literal";
      return type;
    }
    case ExprKind::TypedLiteral:
      if (entry.castType) return resolveDeclaredType(*entry.castType, Dialect::PostgreSQL, TypeUse::Literal).type;
      break;
    case ExprKind::Interval: {
      SqlType type;
      type.family = TypeFamily::Interval;
      return type;
    }
    default: break;
    }
    return SqlType{};
  };
  auto marked = typeOf(mark), unmarked = typeOf(normal);
  const auto markCategory = knownPgCategory(marked), defaultCategory = knownPgCategory(unmarked);
  if (markCategory && defaultCategory && markCategory != defaultCategory) {
    c.report(DiagnosticCode::InvalidQueryShape, normal.origin, "CYCLE mark and default must have a common PostgreSQL type");
    return {};
  }
  auto result = pgCommon({marked, unmarked});
  if (result.opaqueName == std::vector<std::string>{"json"} ||
      result.opaqueName == std::vector<std::string>{"pg_catalog", "json"})
    c.report(DiagnosticCode::InvalidQueryShape, mark.origin, "CYCLE mark type json has no inequality operator");
  if (result.family == TypeFamily::Boolean) {
    for (const auto *value : {&mark, &normal}) {
      if (value->kind != ExprKind::String) continue;
      const auto first = value->value.find_first_not_of(" \t\n\r\f\v");
      const auto last = value->value.find_last_not_of(" \t\n\r\f\v");
      const auto word = first == std::string::npos ? std::string{} :
          asciiUpper(std::string_view(value->value).substr(first, last - first + 1));
      static constexpr std::string_view valid[] = {"1", "0", "T", "TR", "TRU", "TRUE", "F", "FA", "FAL", "FALS", "FALSE",
          "Y", "YE", "YES", "N", "NO", "ON", "OF", "OFF"};
      if (std::find(std::begin(valid), std::end(valid), word) == std::end(valid))
        c.report(DiagnosticCode::InvalidQueryShape, value->origin, "CYCLE mark literal cannot be coerced to PostgreSQL boolean");
    }
  }
  return result;
}
} // namespace quesail::sql::compiler
