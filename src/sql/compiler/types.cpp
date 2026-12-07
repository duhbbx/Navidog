#include "parser.hpp"
#include "sqlserver_syntax.hpp"
#include "sql_literal.hpp"
#include "sqlserver_type_methods.hpp"
#include <algorithm>
#include <charconv>
#include <limits>
#include <set>
#include <stdexcept>

namespace quesail::sql::compiler {
namespace {
std::string upper(std::string value) {
  for(auto &c:value)if(c>='a' && c<='z')c-=32;
  return value;
}
std::size_t typeBytes(const SqlType &type, std::size_t depth = 0) {
  constexpr std::size_t byteLimit = 65536;
  if (depth > 32) throw std::length_error("SQL structured type nesting limit exceeded");
  std::size_t bytes=sizeof(type)+type.flavor.size();
  for(const auto *parts:{&type.opaqueName,&type.opaqueArguments,&type.opaqueModifiers,&type.characterSet,&type.collation})
    for(const auto &part:*parts)bytes+=sizeof(part)+part.size();
  if (type.structured) {
    bytes += sizeof(*type.structured);
    for (const auto &name : type.structured->names) bytes += sizeof(name) + name.size();
    for (const auto &field : type.structured->fields) {
      bytes += typeBytes(field, depth + 1);
      if (bytes > byteLimit) break;
    }
  }
  return bytes;
}
bool mysql(Dialect d) { return isMySqlDialect(d); }
std::optional<int> integer(std::string text) {
  if(text.empty() || text.size()>12)return {};
  std::size_t start=text[0]=='-' || text[0]=='+'?1:0;
  if(start==text.size() || text.find_first_not_of("0123456789",start)!=std::string::npos)return {};
  try { const auto value=std::stoll(text);if(value < std::numeric_limits<int>::min() || value > std::numeric_limits<int>::max())return {};return int(value); }
  catch(const std::exception &){return {};}
}
}
SqlType sqlServerNumericLiteral(std::string_view spelling, bool negative) {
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
    const auto max = static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max());
    if (parsed.ec == std::errc{} && parsed.ptr == end && magnitude <= max + negative) {
      type.family = TypeFamily::Integer;
      type.bits = 32;
      type.unsignedInteger = false;
      return type;
    }
  }
  type.family = TypeFamily::Decimal;
  type.unsignedInteger = false;
  const auto whole = spelling.substr(0, dot);
  const auto first = whole.find_first_not_of('0');
  const auto scale = dot == std::string_view::npos ? 0 : spelling.size() - dot - 1;
  const auto precision = scale + (first == std::string_view::npos ? 0 : whole.size() - first);
  if (precision <= 38) {
    type.precision = std::max(1, static_cast<int>(precision));
    type.scale = static_cast<int>(scale);
  }
  return type;
}
const std::vector<std::string> &mysqlCastTypeNames() {
  static const std::vector<std::string> names={"BINARY","CHAR","NCHAR","DATE","DATETIME","DECIMAL","DOUBLE","FLOAT","JSON","REAL","SIGNED","TIME","UNSIGNED","YEAR","POINT","LINESTRING","POLYGON","MULTIPOINT","MULTILINESTRING","MULTIPOLYGON","GEOMETRYCOLLECTION"};
  return names;
}
TypeContext::TypeContext() { intern({}); }
TypeId TypeContext::intern(SqlType type,std::size_t limit) {
  if(static_cast<unsigned>(type.family)>static_cast<unsigned>(TypeFamily::Interval) ||
     static_cast<unsigned>(type.nullability)>static_cast<unsigned>(Nullability::NotNull) ||
     static_cast<unsigned>(type.timeZone)>static_cast<unsigned>(TimeZoneKind::Local) ||
     static_cast<unsigned>(type.lengthUnit)>static_cast<unsigned>(LengthUnit::Utf16CodeUnits) ||
     static_cast<unsigned>(type.intervalLeading)>static_cast<unsigned>(IntervalField::Second) ||
     static_cast<unsigned>(type.intervalTrailing)>static_cast<unsigned>(IntervalField::Second) ||
     static_cast<unsigned>(type.intervalUnit)>static_cast<unsigned>(IntervalUnit::SecondMicrosecond) ||
     (type.intervalLeadingPrecision && (*type.intervalLeadingPrecision<0 || *type.intervalLeadingPrecision>18)) ||
     (type.bits && (*type.bits<1 || *type.bits>128)))throw std::invalid_argument("invalid SQL type descriptor");
  const auto bytes = typeBytes(type);
  if(bytes>65536)throw std::length_error("SQL type descriptor payload limit exceeded");
  if(auto found=ids_.find(type);found!=ids_.end())return found->second;
  if(types_.size()>=std::min<std::size_t>(65536,std::max<std::size_t>(1,limit)))
    throw std::length_error("SQL type context limit exceeded");
  if(type.arrayDimensions<0 || type.arrayDimensions>32)
    throw std::length_error("SQL type descriptor payload limit exceeded");
  if(type.precision && (*type.precision < -1000000 || *type.precision > 1000000))throw std::invalid_argument("invalid type precision");
  if(type.scale && (*type.scale < -1000000 || *type.scale > 1000000))throw std::invalid_argument("invalid type scale");
  const auto charge=2*(bytes+sizeof(TypeId)+64);
  if(charge>8*1024*1024-bytes_)throw std::length_error("SQL type context byte limit exceeded");
  const auto id=TypeId(types_.size());
  // Store both copies before exposing the ID; a failed allocation leaves no dangling handle.
  auto inserted=ids_.emplace(type,id);
  try { types_.push_back(std::move(type)); }
  catch(...) { ids_.erase(inserted.first);throw; }
  bytes_+=charge;
  return id;
}
TypeId TypeContext::withNullability(TypeId id,Nullability nullability,std::size_t limit) {
  auto type=get(id);type.nullability=nullability;return intern(std::move(type),limit);
}
const SqlType &TypeContext::get(TypeId id) const {return types_.at(id);}
const char *structuredTypeKindName(StructuredTypeKind kind) {
  switch (kind) {
  case StructuredTypeKind::Map: return "map";
  case StructuredTypeKind::Row: return "row";
  case StructuredTypeKind::CubridSet: return "set";
  case StructuredTypeKind::CubridMultiset: return "multiset";
  case StructuredTypeKind::CubridSequence: return "sequence";
  }
  return "unknown";
}

const char *typeFamilyName(TypeFamily type) {
  switch(type) {
  case TypeFamily::Unknown:return "unknown";case TypeFamily::Null:return "null";
  case TypeFamily::Boolean:return "boolean";case TypeFamily::Integer:return "integer";
  case TypeFamily::Numeric:return "numeric-unknown-exactness";
  case TypeFamily::String:return "string";case TypeFamily::Bytes:return "bytes";
  case TypeFamily::Decimal:return "decimal";case TypeFamily::Floating:return "floating";
  case TypeFamily::Character:return "character";case TypeFamily::VarCharacter:return "varchar";
  case TypeFamily::Binary:return "binary";case TypeFamily::VarBinary:return "varbinary";
  case TypeFamily::Date:return "date";case TypeFamily::Time:return "time";
  case TypeFamily::Timestamp:return "timestamp";case TypeFamily::Interval:return "interval";
  }
  return "unknown";
}
const char *nullabilityName(Nullability n) {
  return n==Nullability::Nullable?"nullable":n==Nullability::NotNull?"not-null":"unknown";
}
const char *timeZoneName(TimeZoneKind zone) {
  switch(zone){case TimeZoneKind::Without:return "without";case TimeZoneKind::With:return "with";
  case TimeZoneKind::Local:return "local";default:return "unknown";}
}
const char *lengthUnitName(LengthUnit unit) {
  switch(unit){case LengthUnit::Characters:return "characters";case LengthUnit::Bytes:return "bytes";
  case LengthUnit::Utf16CodeUnits:return "utf16-code-units";default:return "unknown";}
}
SqlType categoryType(ValueType value,Nullability nullable) {
  SqlType type;type.nullability=nullable;
  switch(value) {
  case ValueType::Null:type.family=TypeFamily::Null;type.nullability=Nullability::Nullable;break;
  case ValueType::Boolean:type.family=TypeFamily::Boolean;break;
  case ValueType::Integer:type.family=TypeFamily::Integer;break;
  case ValueType::Decimal:type.family=TypeFamily::Numeric;break;
  case ValueType::String:type.family=TypeFamily::String;break;
  case ValueType::Binary:type.family=TypeFamily::Bytes;break;
  default:break;
  }
  return type;
}
ValueType valueCategory(const SqlType &type) {
  if(type.arrayDimensions || type.structured)return ValueType::Unknown;
  switch(type.family) {
  case TypeFamily::Null:return ValueType::Null;
  case TypeFamily::Boolean:return ValueType::Boolean;
  case TypeFamily::Integer:return ValueType::Integer;
  case TypeFamily::Numeric:case TypeFamily::Decimal:case TypeFamily::Floating:return ValueType::Decimal;
  case TypeFamily::String:case TypeFamily::Character:case TypeFamily::VarCharacter:return ValueType::String;
  case TypeFamily::Bytes:case TypeFamily::Binary:case TypeFamily::VarBinary:return ValueType::Binary;
  default:return ValueType::Unknown;
  }
}
TypeResolution resolveDeclaredType(const BasicTypeSpec<std::vector<std::string>> &syntax,
                                   Dialect dialect,TypeUse use) {
  TypeResolution result;auto &type=result.type;
  type.arrayDimensions=dialect==Dialect::PostgreSQL && syntax.arrayDimensions>0?1:syntax.arrayDimensions;
  if (dialect == Dialect::Cassandra) type.opaqueModifiers = syntax.modifiers;
  if(syntax.name.empty())return result;
  if (dialect == Dialect::Pinot && (use == TypeUse::Declaration || use == TypeUse::Catalog))
    return resolvePinotType(syntax, use);
  if (dialect == Dialect::KsqlDb && syntax.name.size() == 1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted.front())) {
    const auto name = upper(syntax.name.front());
    if (name == "STRING" || name == "VARCHAR" || name == "BYTES") {
      type.family = name == "BYTES" ? TypeFamily::Bytes : TypeFamily::String;
      if (!syntax.arguments.empty()) result.error = "ksqlDB string and byte types have no declared length";
      return result;
    }
  }
  if (dialect == Dialect::VoltDb && syntax.name.size() == 1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted.front())) {
    const auto name = upper(syntax.name.front());
    if (name == "TIMESTAMP") {
      type.family = TypeFamily::Timestamp;
      type.precision = 6;
      type.timeZone = TimeZoneKind::Without;
      if (!syntax.arguments.empty()) {
        const auto precision = integer(syntax.arguments.front().value);
        if (syntax.arguments.size() != 1 || !precision || *precision < 0 || *precision > 9)
          result.error = "VoltDB TIMESTAMP accepts a precision between 0 and 9";
      }
      return result;
    }
    if (name == "DECIMAL") {
      type.family = TypeFamily::Decimal;
      type.precision = 38;
      type.scale = 12;
      if (!syntax.arguments.empty()) {
        const auto precision = integer(syntax.arguments.front().value);
        const auto scale = syntax.arguments.size() == 2 ? integer(syntax.arguments.back().value) : std::optional{0};
        if (syntax.arguments.size() > 2 || !precision || *precision <= 0 || !scale || *scale < 0)
          result.error = "invalid VoltDB DECIMAL facets";
      }
      return result;
    }
    if (name == "VARCHAR" || name == "VARBINARY") {
      type.family = name == "VARCHAR" ? TypeFamily::VarCharacter : TypeFamily::VarBinary;
      type.lengthUnit = name == "VARBINARY" || syntax.lengthSemantics == "BYTE"
          ? LengthUnit::Bytes : LengthUnit::Characters;
      if (!syntax.arguments.empty()) {
        const auto length = integer(syntax.arguments.front().value);
        if (!length || *length <= 0 || *length > 1'048'576) {
          result.error = "VoltDB variable-length column size is outside its supported range";
        } else {
          type.length = *length;
          if (*length > 262'144) type.lengthUnit = LengthUnit::Bytes;
        }
      }
      return result;
    }
  }
  if (dialect == Dialect::Ydb && syntax.name.size() == 1) {
    const auto name = upper(syntax.name.front());
    const bool unsignedInteger = name.compare(0, 4, "UINT") == 0;
    const auto prefixLength = unsignedInteger ? 4u : 3u;
    if (unsignedInteger || name.compare(0, prefixLength, "INT") == 0) {
      const auto bits = integer(name.substr(prefixLength));
      if (bits == 8 || bits == 16 || bits == 32 || bits == 64) {
        type.family = TypeFamily::Integer;
        type.bits = bits;
        type.unsignedInteger = unsignedInteger;
        return result;
      }
    }
    if (name == "STRING" || name == "UTF8") {
      type.family = name == "STRING" ? TypeFamily::Bytes : TypeFamily::String;
      type.flavor = name;
      return result;
    }
    if (name == "DATE" || name == "DATE32" || name == "DATETIME" || name == "DATETIME64" ||
        name == "TIMESTAMP" || name == "TIMESTAMP64") {
      type.family = name == "DATE" || name == "DATE32" ? TypeFamily::Date : TypeFamily::Timestamp;
      type.flavor = name;
      return result;
    }
    if (name == "BOOL" || name == "FLOAT" || name == "DOUBLE") {
      type.family = name == "BOOL" ? TypeFamily::Boolean : TypeFamily::Floating;
      if (name != "BOOL") type.bits = name == "FLOAT" ? 32 : 64;
      return result;
    }
    if (name == "YSON" || name == "JSON" || name == "JSONDOCUMENT" || name == "UUID" || name == "DYNUMBER" || name == "VOID" || name == "NULL") {
      type.opaqueName = {name};
      return result;
    }
  }
  if (dialect == Dialect::Firebird && !syntax.firebirdArrayBounds.empty()) {
    if (syntax.name.size() == 1 && (syntax.nameQuoted.empty() || !syntax.nameQuoted.front()) &&
        upper(syntax.name.front()) == "BLOB") {
      result.error = "Firebird arrays cannot contain BLOB elements";
      return result;
    }
    for (const auto &bounds : syntax.firebirdArrayBounds)
      if (bounds.first >= bounds.second) {
        result.error = "Firebird array lower bound must be smaller than the upper bound";
        return result;
      }
  }
  if (syntax.structured) {
    const auto &input = *syntax.structured;
    if (dialect == Dialect::Cubrid && isCubridCollection(input.kind)) {
      auto domains = std::make_shared<StructuredSqlType>();
      domains->kind = input.kind;
      for (const auto &item : input.fields) {
        auto field = resolveDeclaredType(item, dialect, use);
        if (!field.error.empty()) return field;
        const auto equivalent = std::find(domains->fields.begin(), domains->fields.end(), field.type);
        if (equivalent == domains->fields.end()) domains->fields.push_back(std::move(field.type));
      }
      type.structured = std::move(domains);
      return result;
    }
    const bool map = input.kind == StructuredTypeKind::Map;
    const bool supported = dialect == Dialect::Trino || dialect == Dialect::SparkSql || dialect == Dialect::Flink || dialect == Dialect::Cassandra ||
        dialect == Dialect::GoogleSql || dialect == Dialect::Impala || dialect == Dialect::KsqlDb;
    if (!supported || (map && (input.fields.size() != 2 || !input.names.empty())) ||
        (!map && (input.fields.size() != input.names.size() ||
                  (input.fields.empty() && dialect != Dialect::GoogleSql)))) {
      result.error = "invalid structured SQL type";
      return result;
    }
    auto fields = std::make_shared<StructuredSqlType>();
    fields->kind = input.kind;
    for (const auto &item : input.fields) {
      auto field = resolveDeclaredType(item, dialect, use);
      if (!field.error.empty()) return field;
      if (dialect == Dialect::KsqlDb && map && fields->fields.empty() &&
          (field.type.family != TypeFamily::String || field.type.arrayDimensions || field.type.structured)) {
        result.error = "ksqlDB MAP keys must be STRING";
        return result;
      }
      fields->fields.push_back(std::move(field.type));
    }
    for (const auto &name : input.names)
      fields->names.push_back(name.empty() ? std::string{} : name.front());
    type.structured = std::move(fields);
    return result;
  }
  if (syntax.sqlServerXml && (dialect != Dialect::SQLServer ||
      sqlServerMethodOwner(syntax.name) != SqlServerMethodOwner::Xml)) {
    result.error = "XML schema collection facets require the SQL Server XML type";
    return result;
  }
  if (dialect == Dialect::SQLServer)
    if (const auto owner = sqlServerMethodOwner(syntax.name)) {
      const auto name = sqlServerMethodOwnerName(*owner);
      if (!syntax.arguments.empty() || !syntax.modifiers.empty() || syntax.arrayDimensions)
        result.error = std::string(name) + " does not accept these type modifiers";
      else {
        type.opaqueName = {std::string(name)};
        if (syntax.sqlServerXml) {
          const auto &xml = *syntax.sqlServerXml;
          if (xml.collection.empty() || xml.collection.size() > 2)
            result.error = "typed XML requires a valid schema collection name";
          else {
            type.opaqueModifiers = {xml.mode == SqlServerXmlMode::Document ? "DOCUMENT" : "CONTENT"};
            type.opaqueArguments = xml.collection;
          }
        }
      }
      return result;
    }
  if (dialect == Dialect::SQLServer && syntax.name.size() == 2 && upper(syntax.name.front()) == "SYS") {
    static const std::set<std::string> nativeTypes{
        "BIGINT", "BINARY", "BIT", "CHAR", "DATE", "DATETIME", "DATETIME2", "DATETIMEOFFSET",
        "DECIMAL", "FLOAT", "IMAGE", "INT", "MONEY", "NCHAR", "NTEXT", "NUMERIC", "NVARCHAR",
        "REAL", "SMALLDATETIME", "SMALLINT", "SMALLMONEY", "TEXT", "TIME", "TINYINT",
        "UNIQUEIDENTIFIER", "VARBINARY", "VARCHAR"};
    if (nativeTypes.count(upper(syntax.name.back()))) {
      auto plain = syntax;
      plain.name.erase(plain.name.begin());
      if (!plain.nameQuoted.empty()) plain.nameQuoted.erase(plain.nameQuoted.begin());
      return resolveDeclaredType(plain, dialect, use);
    }
  }
  if (dialect == Dialect::H2)
    for (const auto maximum : syntax.h2ArrayCardinalities)
      if (maximum && *maximum > 65536) {
        result.error = "H2 array cardinality cannot exceed 65536";
        return result;
      }
  if(dialect==Dialect::SQLite) {
    type.sqliteAffinity=true;type.opaqueName=syntax.name;type.opaqueModifiers=syntax.modifiers;
    for(const auto &arg:syntax.arguments)type.opaqueArguments.push_back(std::to_string(int(arg.kind))+":"+arg.value);
    return result;
  }
  if(use==TypeUse::Signature && dialect==Dialect::PostgreSQL) {
    auto checked=resolveDeclaredType(syntax,dialect,TypeUse::Declaration);
    if(!checked.error.empty())return checked;
    auto plain=syntax;
    const bool floatAlias=plain.name.size()==1 && upper(plain.name.front())=="FLOAT" &&
                         (plain.nameQuoted.empty() || !plain.nameQuoted.front());
    if(!floatAlias)plain.arguments.clear();
    plain.intervalType.reset(); // PostgreSQL signatures discard interval typmods too.
    auto result=resolveDeclaredType(plain,dialect,TypeUse::Declaration);
    if(result.type.family==TypeFamily::Decimal || result.type.family==TypeFamily::Time || result.type.family==TypeFamily::Timestamp) {result.type.precision.reset();result.type.scale.reset();}
    result.type.length.reset();
    return result;
  }
  if(use==TypeUse::Signature && dialect==Dialect::Oracle && (!syntax.arguments.empty() || (syntax.intervalType && (syntax.intervalType->leadingPrecision || syntax.intervalType->fractionalPrecision)))) {
    result.error="Oracle formal parameter / return types cannot include inline length, precision or scale constraints";
    return result;
  }
  // Qualified pg_catalog names designate actual catalog type names, not SQL
  // aliases (pg_catalog.integer is not pg_catalog.int4). Quoted names must
  // match their lower-case catalog spelling exactly. Keep original AST/IR.
  if(dialect==Dialect::PostgreSQL && syntax.name.size()==2) {
    const auto quoted=[&](std::size_t i){return i<syntax.nameQuoted.size() && syntax.nameQuoted[i];};
    const auto schema=quoted(0)?syntax.name[0]:canonicalIdentifier(dialect,syntax.name[0],false);
    const auto native=quoted(1)?syntax.name[1]:canonicalIdentifier(dialect,syntax.name[1],false);
    static const std::map<std::string,std::string> names={
      {"int2","SMALLINT"},{"int4","INTEGER"},{"int8","BIGINT"},{"float4","REAL"},{"float8","DOUBLE"},
      {"numeric","NUMERIC"},{"varchar","VARCHAR"},{"bpchar","CHAR"},{"text","TEXT"},{"bool","BOOLEAN"},
      {"bytea","BYTEA"},{"date","DATE"},{"time","TIME"},{"timetz","TIMETZ"},{"timestamp","TIMESTAMP"},{"timestamptz","TIMESTAMPTZ"}};
    const auto found=names.find(native);
    if(schema=="pg_catalog" && found!=names.end()) {
      static const std::set<std::string> modifiers={"numeric","varchar","bpchar","time","timetz","timestamp","timestamptz"};
      if(!syntax.arguments.empty() && !modifiers.count(native)) {
        result.error="this PostgreSQL native catalog type does not accept type modifiers";return result;
      }
      auto plain=syntax;plain.name={found->second};plain.nameQuoted={false};
      auto resolved=resolveDeclaredType(plain,dialect,use);
      if(native=="bpchar" && syntax.arguments.empty())resolved.type.length.reset();
      return resolved;
    }
  }
  const auto name=upper(syntax.name.back());
  if (dialect == Dialect::Derby && syntax.name.size() == 1 &&
      std::find(syntax.modifiers.begin(), syntax.modifiers.end(), "FOR BIT DATA") != syntax.modifiers.end()) {
    auto plain = syntax;
    plain.name = {name == "VARCHAR" ? "VARBINARY" : "BINARY"};
    plain.modifiers.erase(std::remove(plain.modifiers.begin(), plain.modifiers.end(), "FOR BIT DATA"), plain.modifiers.end());
    auto resolved = resolveDeclaredType(plain, dialect, use);
    if (resolved.type.length && *resolved.type.length > (name == "VARCHAR" ? 32672u : 254u))
      resolved.error = "Derby binary column length exceeds the supported limit";
    resolved.type.flavor = "derby-for-bit-data";
    return resolved;
  }
  if (dialect == Dialect::Access && syntax.name.size() == 1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted.front())) {
    if (name == "CURRENCY") {
      if (!syntax.arguments.empty()) result.error = "Access CURRENCY has a fixed precision and scale";
      result.type.family = TypeFamily::Decimal;
      result.type.precision = 19;
      result.type.scale = 4;
      result.type.flavor = "access-currency";
      return result;
    }
    const char *alias = name == "LONGTEXT" || name == "MEMO" ? "TEXT" :
        name == "TEXT" && !syntax.arguments.empty() ? "VARCHAR" :
        name == "YESNO" ? "BOOLEAN" : name == "COUNTER" || name == "AUTOINCREMENT" ? "INTEGER" : nullptr;
    if (alias) {
      auto plain = syntax;
      plain.name = {alias};
      return resolveDeclaredType(plain, dialect, use);
    }
  }
  if (dialect==Dialect::TiDB && syntax.name.size()==1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted[0])) {
    static const std::map<std::string,std::string> aliases{
        {"MIDDLEINT","MEDIUMINT"},{"INT1","TINYINT"},{"INT2","SMALLINT"},{"INT3","MEDIUMINT"},
        {"INT4","INT"},{"INT8","BIGINT"},{"FIXED","DECIMAL"},{"FLOAT4","FLOAT"},{"FLOAT8","DOUBLE"},
        {"VARCHARACTER","VARCHAR"},{"SQL_TSI_YEAR","YEAR"}};
    if (const auto found=aliases.find(name);found!=aliases.end()) {
      auto plain=syntax;plain.name={found->second};plain.nameQuoted={false};
      return resolveDeclaredType(plain,dialect,use);
    }
  }
  if(dialect==Dialect::PostgreSQL && syntax.name.size()==1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted[0]) && (name=="FLOAT4" || name=="FLOAT8")) {
    if(!syntax.arguments.empty()){result.error="PostgreSQL float4 / float8 do not accept type modifiers";return result;}
    auto plain=syntax;plain.name={name=="FLOAT4"?"REAL":"DOUBLE"};plain.nameQuoted={false};
    return resolveDeclaredType(plain,dialect,use);
  }
  if (dialect == Dialect::TiDB && syntax.name.size() == 1) {
    static const std::set<std::string> spatial = {"GEOMETRY", "POINT", "LINESTRING", "POLYGON",
        "MULTIPOINT", "MULTILINESTRING", "MULTIPOLYGON", "GEOMETRYCOLLECTION"};
    if (spatial.count(name)) {
      result.error = "TiDB does not support spatial types";
      return result;
    }
  }
  if((dialect==Dialect::MySQL || dialect==Dialect::TiDB) && use==TypeUse::Cast) {
    static const std::set<std::string> declarationOnly={"INT","INTEGER","BIGINT","SMALLINT","TINYINT","MEDIUMINT","VARCHAR","NVARCHAR","VARBINARY","BOOLEAN","BOOL","TEXT","BLOB","TIMESTAMP"};
    if(syntax.name.size()!=1 || (!syntax.nameQuoted.empty() && syntax.nameQuoted[0]) || declarationOnly.count(name)) {
      result.error="This dialect does not accept this CAST target; integer casts use SIGNED / UNSIGNED (64-bit)";return result;
    }
    for(const auto &modifier:syntax.modifiers)if(modifier=="UNSIGNED" || modifier=="ZEROFILL" || modifier=="VARYING") {
      result.error="MySQL CAST does not accept this column type modifier";return result;
    }
    if(!syntax.arguments.empty() && (name=="DATE" || name=="DOUBLE" || name=="REAL" || name=="JSON" || name=="SIGNED" || name=="UNSIGNED" || name=="YEAR" || name=="POINT" || name=="LINESTRING" || name=="POLYGON" || name=="MULTIPOINT" || name=="MULTILINESTRING" || name=="MULTIPOLYGON" || name=="GEOMETRYCOLLECTION")) {
      result.error="this MySQL CAST type does not accept parameters";return result;
    }
  }
  if (dialect==Dialect::MariaDB && use==TypeUse::Cast && syntax.name.size()==1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted.front())) {
    static const std::set<std::string> declarationOnly={
        "BIGINT","SMALLINT","BOOLEAN","BOOL","TIMESTAMP","YEAR","JSON"};
    if (declarationOnly.count(name)) {
      result.error="MariaDB CAST does not support this declaration type";
      return result;
    }
    if (name=="INT" || name=="INTEGER") {
      auto signedType=syntax;
      signedType.name={"SIGNED"};
      return resolveDeclaredType(signedType,dialect,use);
    }
  }
  auto opaque=[&] {
    type.opaqueName=syntax.name;type.opaqueModifiers=syntax.modifiers;
    for(std::size_t i=0;i<type.opaqueName.size();++i)type.opaqueName[i]=canonicalIdentifier(dialect,type.opaqueName[i],i<syntax.nameQuoted.size() && syntax.nameQuoted[i]);
    for(const auto &arg:syntax.arguments)type.opaqueArguments.push_back(std::to_string(int(arg.kind))+":"+arg.value);
  };
  const bool postgresType = name=="BYTEA" || name=="TIMESTAMPTZ" || name=="TIMETZ" ||
      ((name=="INT2" || name=="INT4" || name=="INT8") && dialect!=Dialect::TiDB && dialect!=Dialect::Databend && dialect!=Dialect::Informix);
  if((postgresType && dialect!=Dialect::PostgreSQL) ||
     ((name=="VARCHAR2" || name=="NVARCHAR2" || (name=="NUMBER" && dialect!=Dialect::Snowflake) ||
       name=="RAW" || name=="PLS_INTEGER" || name=="BINARY_INTEGER" || name=="BINARY_FLOAT" || name=="BINARY_DOUBLE") && dialect!=Dialect::Oracle) ||
     ((name=="DATETIME2" || name=="DATETIMEOFFSET") && dialect!=Dialect::SQLServer) ||
     (name=="TINYINT" && !mysql(dialect) && dialect!=Dialect::SQLServer && dialect!=Dialect::H2 &&
      dialect!=Dialect::Trino && dialect!=Dialect::Snowflake && !isLakehouseSql(dialect) &&
      dialect!=Dialect::Kylin && dialect!=Dialect::SapHana && dialect!=Dialect::Phoenix && dialect!=Dialect::VoltDb) ||
     (name=="MEDIUMINT" && !mysql(dialect))) {opaque();return result;}
  if(syntax.name.size()!=1 || (!syntax.nameQuoted.empty() && syntax.nameQuoted.front())) {opaque();return result;}
  auto has=[&](const char *modifier){return std::find(syntax.modifiers.begin(),syntax.modifiers.end(),modifier)!=syntax.modifiers.end();};
  auto arg=[&](std::size_t index)->std::optional<int>{return index<syntax.arguments.size() && syntax.arguments[index].kind==TokenKind::Number?integer(syntax.arguments[index].value):std::nullopt;};
  auto error=[&](std::string text){if(result.error.empty())result.error=std::move(text);};
  auto count=[&](std::size_t max){if(syntax.arguments.size()>max)error("too many arguments for type "+name);};
  if (dialect == Dialect::Snowflake) {
    if (name == "VARIANT" || name == "OBJECT" || name == "ARRAY") {
      count(0);
      opaque();
      type.flavor = "snowflake-semi-structured";
      return result;
    }
    const bool numeric = name == "NUMBER" || name == "NUMERIC" || name == "DECIMAL" || name == "DEC";
    const bool integral = name == "INT" || name == "INTEGER" || name == "BIGINT" || name == "SMALLINT" ||
                          name == "TINYINT" || name == "BYTEINT";
    if (numeric || integral) {
      count(numeric ? 2 : 0);
      type.family = TypeFamily::Decimal;
      type.precision = syntax.arguments.empty() ? std::optional<int>(38) : arg(0);
      type.scale = syntax.arguments.size() < 2 ? std::optional<int>(0) : arg(1);
      if (!type.precision || *type.precision < 1 || *type.precision > 38 || !type.scale ||
          *type.scale < 0 || *type.scale > 37 || *type.scale > *type.precision)
        error("invalid Snowflake NUMBER precision or scale");
      return result;
    }
    if (name == "TIMESTAMP_NTZ" || name == "TIMESTAMP_LTZ" || name == "TIMESTAMP_TZ") {
      count(1);
      type.family = TypeFamily::Timestamp;
      type.timeZone = name == "TIMESTAMP_NTZ" ? TimeZoneKind::Without :
                      name == "TIMESTAMP_LTZ" ? TimeZoneKind::Local : TimeZoneKind::With;
      type.precision = syntax.arguments.empty() ? std::optional<int>(9) : arg(0);
      if (!type.precision || *type.precision < 0 || *type.precision > 9)
        error("Snowflake timestamp precision must be between 0 and 9");
      return result;
    }
  }
  if (dialect == Dialect::GoogleSql) {
    if (name == "NUMERIC" || name == "DECIMAL" || name == "BIGNUMERIC" || name == "BIGDECIMAL") {
      count(2);
      const bool big = name == "BIGNUMERIC" || name == "BIGDECIMAL";
      const int maxScale = big ? 38 : 9;
      const int maxWhole = big ? 38 : 29;
      type.family = TypeFamily::Decimal;
      type.flavor = big ? "bignumeric" : "numeric";
      type.precision = maxScale + maxWhole;
      type.scale = maxScale;
      type.unsignedInteger = false;
      if (!syntax.arguments.empty()) {
        const auto scale = syntax.arguments.size() == 2 ? arg(1) : std::optional<int>{0};
        const auto precision = arg(0);
        if (!scale || !precision || *scale < 0 || *scale > maxScale ||
            *precision < std::max(1, *scale) || *precision > *scale + maxWhole)
          error("GoogleSQL decimal precision or scale is outside its declared type limits");
        else {
          type.precision = *precision;
          type.scale = *scale;
        }
      }
      return result;
    }
    if (name == "INT64" || name == "FLOAT64") {
      count(0);
      type.family = name == "INT64" ? TypeFamily::Integer : TypeFamily::Floating;
      type.bits = 64;
      if (name == "INT64") type.unsignedInteger = false;
      return result;
    }
    if (name == "STRING" || name == "BYTES") {
      count(1);
      type.family = name == "STRING" ? TypeFamily::String : TypeFamily::Bytes;
      if (!syntax.arguments.empty()) {
        const auto &argument = syntax.arguments.front();
        const bool maximum = argument.kind == TokenKind::Word && upper(argument.value) == "MAX";
        if (!maximum) {
          const auto length = googleSqlInteger(argument.value);
          if (argument.kind != TokenKind::Number || !length || *length < 1 || *length > std::numeric_limits<int>::max())
            error("GoogleSQL type length must be a positive integer or MAX");
          else type.length = static_cast<int>(*length);
        }
      }
      type.lengthUnit = name == "STRING" ? LengthUnit::Characters : LengthUnit::Bytes;
      return result;
    }
    if (name == "TIMESTAMP" || name == "DATETIME") {
      count(0);
      type.family = TypeFamily::Timestamp;
      type.timeZone = name == "TIMESTAMP" ? TimeZoneKind::With : TimeZoneKind::Without;
      return result;
    }
  }
  if ((dialect == Dialect::SparkSql || dialect == Dialect::Flink || isLakehouseSql(dialect) || dialect == Dialect::QuestDb ||
       dialect == Dialect::CnosDb || dialect == Dialect::IoTDbTable || dialect == Dialect::IoTDbTree) && name == "STRING") {
    count(0);
    type.family = TypeFamily::String;
    return result;
  }
  if (dialect == Dialect::Cassandra) {
    if (name == "UUID" || name == "TIMEUUID" || name == "INET") {
      count(0);
      type.opaqueName = syntax.name;
      return result;
    }
    if (name == "ASCII" || name == "VARINT" || name == "COUNTER") {
      count(0);
      type.family = name == "ASCII" ? TypeFamily::String : name == "VARINT" ? TypeFamily::Numeric : TypeFamily::Integer;
      if (name == "COUNTER") type.bits = 64;
      return result;
    }
  }
  if (dialect == Dialect::Flink && (name == "TIMESTAMP" || name == "TIMESTAMP_LTZ" || name == "TIMESTAMP_WITH_LOCAL_TIME_ZONE")) {
    count(1);
    type.family = TypeFamily::Timestamp;
    type.timeZone = name == "TIMESTAMP" && !has("WITH LOCAL TIME ZONE") ? TimeZoneKind::Without : TimeZoneKind::Local;
    type.precision = syntax.arguments.empty() ? std::optional<int>(6) : arg(0);
    if (!type.precision || *type.precision < 0 || *type.precision > 9)
      error("Flink timestamp precision must be between 0 and 9");
    return result;
  }
  if (dialect == Dialect::QuestDb && (name == "TIMESTAMP" || name == "TIMESTAMP_NS")) {
    count(0);
    type.family = TypeFamily::Timestamp;
    type.timeZone = TimeZoneKind::Without;
    type.precision = name == "TIMESTAMP_NS" ? 9 : 6;
    return result;
  }
  if (dialect == Dialect::QuestDb && name == "SYMBOL") {
    count(0);
    type.family = TypeFamily::String;
    type.flavor = "questdb-symbol";
    return result;
  }
  if (dialect == Dialect::QuestDb && name == "LONG") {
    count(0);
    type.family = TypeFamily::Integer;
    type.bits = 64;
    type.unsignedInteger = false;
    return result;
  }
  if ((dialect == Dialect::IoTDbTable || dialect == Dialect::IoTDbTree) && (name == "INT32" || name == "INT64")) {
    count(0);
    type.family = TypeFamily::Integer;
    type.bits = name == "INT32" ? 32 : 64;
    type.unsignedInteger = false;
    return result;
  }
  if (dialect == Dialect::CnosDb && name == "BIGINT") {
    count(0);
    type.family = TypeFamily::Integer;
    type.bits = 64;
    type.unsignedInteger = has("UNSIGNED");
    return result;
  }
  if (dialect == Dialect::Informix && (name == "SERIAL" || name == "SERIAL8" || name == "BIGSERIAL" || name == "INT8")) {
    count(name == "INT8" ? 0 : 1);
    type.family = TypeFamily::Integer;
    type.bits = name == "SERIAL" ? 32 : 64;
    type.unsignedInteger = false;
    type.flavor = name == "INT8" ? "informix-int8" : "informix-generated-serial";
    return result;
  }
  if (dialect == Dialect::SapHana && name == "SECONDDATE") {
    count(0);
    type.family = TypeFamily::Timestamp;
    type.timeZone = TimeZoneKind::Without;
    type.precision = 0;
    type.flavor = "hana-seconddate";
    return result;
  }
  if (dialect == Dialect::Phoenix) {
    static constexpr std::pair<std::string_view, int> unsignedIntegers[] = {
        {"UNSIGNED_TINYINT", 8}, {"UNSIGNED_SMALLINT", 16},
        {"UNSIGNED_INT", 32}, {"UNSIGNED_LONG", 64}};
    for (const auto &[spelling, bits] : unsignedIntegers) {
      if (name != spelling) continue;
      count(0);
      type.family = TypeFamily::Integer;
      type.bits = bits;
      // Phoenix reserves the sign bit for these nonnegative Java integer types.
      type.flavor = "phoenix-nonnegative";
      type.unsignedInteger = false;
      return result;
    }
  }
  if (dialect == Dialect::Databend) {
    const bool unsignedName = name.compare(0, 4, "UINT") == 0;
    const bool signedName = name.compare(0, 3, "INT") == 0;
    if (signedName || unsignedName) {
      const auto width = std::string_view(name).substr(unsignedName ? 4 : 3);
      if (width == "8" || width == "16" || width == "32" || width == "64") {
        count(0);
        type.family = TypeFamily::Integer;
        type.bits = integer(std::string(width));
        type.unsignedInteger = unsignedName;
        return result;
      }
    }
  }
  if ((dialect == Dialect::Databend || dialect == Dialect::Dremio) && name == "VARIANT") {
    count(0);
    opaque();
    type.flavor = dialect == Dialect::Databend ? "databend-variant" : "dremio-variant";
    return result;
  }
  if (dialect == Dialect::Firebird && name == "INT128") {
    count(0);
    type.family = TypeFamily::Integer;
    type.bits = 128;
    type.unsignedInteger = false;
  } else if (dialect == Dialect::Firebird && name == "DECFLOAT") {
    count(1);
    const auto digits = syntax.arguments.empty() ? std::optional<int>{34} : arg(0);
    if (digits != 16 && digits != 34) error("Firebird DECFLOAT precision must be 16 or 34");
    type.family = TypeFamily::Floating;
    type.flavor = "firebird-decfloat";
    type.precision = digits;
    if (digits == 16 || digits == 34) type.bits = digits == 16 ? 64 : 128;
  } else if (dialect == Dialect::Db2 && name == "DECFLOAT") {
    count(1);
    const auto digits = syntax.arguments.empty() ? std::optional<int>{34} : arg(0);
    if (digits != 16 && digits != 34) error("Db2 DECFLOAT precision must be 16 or 34");
    type.opaqueName = {"DECFLOAT"};
    if (digits) type.opaqueArguments = {std::to_string(int(TokenKind::Number)) + ":" + std::to_string(*digits)};
  } else if(name=="DECIMAL" || name=="DEC" || name=="NUMERIC" || name=="NUMBER") {
    type.family=TypeFamily::Decimal;count(2);
    type.unsignedInteger=mysql(dialect) && (has("UNSIGNED") || has("ZEROFILL"));
    if(has("ZEROFILL"))type.opaqueModifiers.push_back("ZEROFILL");
    if(dialect==Dialect::SQLite){type.sqliteAffinity=true;opaque();return result;}
    if(!syntax.arguments.empty()) {
      type.precision=arg(0);
      if(!type.precision && !(dialect==Dialect::Oracle && syntax.arguments[0].value=="*"))error("type precision must be an integer");
      type.scale=syntax.arguments.size()>1?arg(1):std::optional<int>{0};
      if(!type.scale)error("type scale must be an integer");
    } else if(mysql(dialect)) {type.precision=10;type.scale=0;}
    else if(dialect==Dialect::SQLServer){type.precision=18;type.scale=0;}
    else if(dialect==Dialect::Db2){type.precision=5;type.scale=0;}
    else if(dialect==Dialect::Firebird){type.precision=9;type.scale=0;}
    else if(dialect==Dialect::Oracle && name!="NUMBER"){type.precision=38;type.scale=0;}
    const int maxPrecision=mysql(dialect)?65:dialect==Dialect::PostgreSQL?1000:dialect==Dialect::Db2?31:38;
    if(type.precision && (*type.precision<1 || *type.precision>maxPrecision))error("type precision is outside this dialect's supported range");
    if(type.scale) {
      if(dialect==Dialect::PostgreSQL) {if(*type.scale < -1000 || *type.scale>1000)error("PostgreSQL numeric scale must be between -1000 and 1000");}
      else if(dialect==Dialect::Oracle){if(*type.scale < -84 || *type.scale>127)error("Oracle NUMBER scale must be between -84 and 127");}
      else if(*type.scale<0 || *type.scale>(dialect==Dialect::MariaDB?38:mysql(dialect)?30:38) || (type.precision && *type.scale>*type.precision))
        error("decimal scale is outside this dialect's supported range");
    }
    if (dialect == Dialect::Firebird && type.precision) {
      const auto precision = *type.precision;
      if (name == "NUMERIC" && precision <= 4) type.bits = 16;
      else if (precision <= 9) type.bits = 32;
      else type.bits = precision <= 18 ? 64 : 128;
    }
  } else if(dialect == Dialect::Oracle && name == "SIMPLE_INTEGER" &&
            (use == TypeUse::Declaration || use == TypeUse::Signature)) {
    count(0);
    type.family = TypeFamily::Integer;
    type.bits = 32;
    type.nullability = Nullability::NotNull;
    type.flavor = name;
  } else if(mysql(dialect) && (name=="SIGNED" || name=="UNSIGNED")) {type.family=TypeFamily::Integer;type.bits=64;type.unsignedInteger=name=="UNSIGNED";}
  else if(name=="INT" || name=="INTEGER" || name=="INT4" || name=="SMALLINT" || name=="INT2" || name=="BIGINT" || name=="INT8" || name=="TINYINT" || name=="MEDIUMINT" || name=="PLS_INTEGER" || name=="BINARY_INTEGER") {
    if(dialect==Dialect::Oracle && name!="PLS_INTEGER" && name!="BINARY_INTEGER") {
      type.family=TypeFamily::Decimal;type.precision=38;type.scale=0;
    } else {
      type.family=TypeFamily::Integer;
      type.bits=name=="SMALLINT" || name=="INT2"?16:name=="BIGINT" || name=="INT8"?64:name=="TINYINT"?8:name=="MEDIUMINT"?24:32;
      type.unsignedInteger=(mysql(dialect) && (has("UNSIGNED") || has("ZEROFILL"))) || (dialect==Dialect::SQLServer && name=="TINYINT");
    }
    if(!mysql(dialect) && !syntax.arguments.empty())error("integer type does not accept a length here");
  } else if(name=="FLOAT" || name=="REAL" || name=="DOUBLE" || name=="BINARY_FLOAT" || name=="BINARY_DOUBLE") {
    type.family=TypeFamily::Floating;
    type.bits=name=="DOUBLE" || name=="BINARY_DOUBLE"?64:32;
    if (name == "FLOAT" && dialect == Dialect::Firebird) {
      count(1);
      if (!syntax.arguments.empty()) {
        const auto precision = arg(0);
        const auto &spelling = syntax.arguments.front().value;
        const bool unsignedSpelling = spelling.find_first_not_of("0123456789") == std::string::npos;
        if (syntax.firebirdLegacyFloatPrecision) {
          if (!precision || !unsignedSpelling || *precision > 32767)
            error("Firebird 3 FLOAT decimal precision must be an integer from 0 through 32767");
          else type.bits = *precision <= 7 ? 32 : 64;
        } else if (!precision || !unsignedSpelling || *precision < 1 || *precision > 53) {
          error("Firebird FLOAT binary precision must be between 1 and 53");
        } else type.bits = *precision <= 24 ? 32 : 64;
      }
    } else if(name=="FLOAT" && (dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer)) {
      count(1);const auto precision=syntax.arguments.empty()?std::optional<int>{53}:arg(0);
      if(!precision || *precision<1 || *precision>53)error("FLOAT binary precision must be between 1 and 53");
      else type.bits=*precision<=24?32:64;
    } else if(dialect==Dialect::Oracle && (name=="FLOAT" || name=="REAL" || name=="DOUBLE")) {
      type.family=TypeFamily::Decimal;type.bits.reset();type.flavor="oracle-float";opaque();
      if(name=="FLOAT" && !syntax.arguments.empty()) {count(1);auto p=arg(0);if(!p || *p<1 || *p>126)error("Oracle FLOAT binary precision must be between 1 and 126");}
    } else if(mysql(dialect) && name=="REAL") {type.bits.reset();type.flavor="mysql-real-sql-mode";opaque();}
    else if(mysql(dialect) && name=="FLOAT" && syntax.arguments.size()==1) {
      auto p=arg(0);if(!p || *p<0 || *p>53)error("MySQL FLOAT binary precision must be between 0 and 53");else type.bits=*p<=24?32:64;
    } else if(!syntax.arguments.empty()) {
      if(dialect==Dialect::PostgreSQL || dialect==Dialect::SQLServer || dialect==Dialect::Firebird)error("this floating type does not accept precision arguments");
      opaque();
    }
  } else if(name=="BOOL" || name=="BOOLEAN") {type.family=TypeFamily::Boolean;if(mysql(dialect)){type.family=TypeFamily::Integer;type.bits=8;type.unsignedInteger=false;}}
  else if(name=="BIT" && dialect==Dialect::SQLServer){type.family=TypeFamily::Integer;type.bits=1;type.unsignedInteger=true;}
  else if(name=="INTERVAL" && (dialect==Dialect::PostgreSQL || dialect==Dialect::Oracle || dialect==Dialect::H2)) {
    type.family=TypeFamily::Interval;
    if(syntax.intervalType) {
      const auto &s=*syntax.intervalType;
      if(const auto invalid=validateIntervalSpec(s,dialect);!invalid.empty())error(invalid);
      type.intervalLeading=s.leading;type.intervalTrailing=s.trailing;type.precision=s.fractionalPrecision;
      type.intervalLeadingPrecision=s.leadingPrecision;
      if(dialect==Dialect::Oracle) {
        if(!((s.leading==IntervalField::Year && s.trailing==IntervalField::Month) || (s.leading==IntervalField::Day && s.trailing==IntervalField::Second)))error("invalid Oracle interval type qualifier");
        type.intervalLeadingPrecision=s.leadingPrecision.value_or(2);
        if(s.leading==IntervalField::Day && !type.precision)type.precision=6;
        type.flavor=s.leading==IntervalField::Year?"oracle-interval-year-month":"oracle-interval-day-second";
      }
    }
    count(1);
    if(!syntax.arguments.empty()) {type.precision=arg(0);if(!type.precision || *type.precision<0 || *type.precision>6)error("interval precision must be between 0 and 6");}
  }
  else if(name=="DATE") {count(0);type.family=dialect==Dialect::Oracle?TypeFamily::Timestamp:TypeFamily::Date;if(dialect==Dialect::Oracle)type.flavor="oracle-date";}
  else if(name=="SMALLDATETIME" && dialect==Dialect::SQLServer) {
    count(0);type.family=TypeFamily::Timestamp;type.timeZone=TimeZoneKind::Without;type.flavor="smalldatetime";
  }
  else if(name=="TIME" || name=="TIMESTAMP" || name=="DATETIME" || name=="DATETIME2" || name=="TIMESTAMPTZ" || name=="TIMETZ" || name=="DATETIMEOFFSET") {
    if(dialect==Dialect::SQLServer && name=="TIMESTAMP"){type.family=TypeFamily::Binary;type.length=8;type.lengthUnit=LengthUnit::Bytes;type.flavor="rowversion";}
    else {
      type.family=name=="TIME" || name=="TIMETZ"?TypeFamily::Time:TypeFamily::Timestamp;
      const auto maxPrecision = dialect == Dialect::SQLServer ? 7 :
          (dialect == Dialect::Oracle || dialect == Dialect::H2 || dialect == Dialect::HsqlDb) ? 9 :
          dialect == Dialect::Db2 && name == "TIMESTAMP" ? 12 : 6;
      count(1);if(!syntax.arguments.empty()){type.precision=arg(0);if(!type.precision || *type.precision<0 || *type.precision>maxPrecision)error("fractional-second precision is outside this dialect's supported range");}
      if (dialect == Dialect::H2 && !type.precision)
        type.precision = use == TypeUse::Literal ? 9 : type.family == TypeFamily::Time ? 0 : 6;
      if (dialect == Dialect::HsqlDb && use != TypeUse::Literal && !type.precision)
        type.precision = type.family == TypeFamily::Time ? 0 : 6;
      type.timeZone=name=="TIMESTAMPTZ" || name=="TIMETZ" || name=="DATETIMEOFFSET" || has("WITH TIME ZONE")?TimeZoneKind::With:has("WITH LOCAL TIME ZONE")?TimeZoneKind::Local:TimeZoneKind::Without;
      type.flavor=name=="DATETIME" || (mysql(dialect) && use==TypeUse::Literal && name=="TIMESTAMP")?"datetime":std::string{};
      if (dialect == Dialect::Firebird && (name == "TIME" || name == "TIMESTAMP")) {
        if (!syntax.arguments.empty()) error("Firebird TIME and TIMESTAMP have fixed fractional precision");
        if (type.timeZone == TimeZoneKind::Local) error("Firebird does not support WITH LOCAL TIME ZONE types");
        type.precision = 4;
        if (use == TypeUse::Literal && syntax.modifiers.empty())
          type.timeZone = TimeZoneKind::Unknown; // The literal text can select a zoned type.
      }
      if(use==TypeUse::Literal && dialect==Dialect::Oracle && name=="TIMESTAMP" && syntax.modifiers.empty())
        type.timeZone=TimeZoneKind::Unknown; // Oracle may derive a zone from literal text.
    }
  } else if(name=="CHAR" || name=="CHARACTER" || name=="NCHAR" || name=="VARCHAR" || name=="VARCHAR2" || name=="NVARCHAR" || name=="NVARCHAR2" || name=="TEXT" || name=="NTEXT" || name=="CLOB" || name=="NCLOB" || name=="BYTEA" || name=="BINARY" || name=="VARBINARY" || name=="BLOB" || name=="RAW") {
    const bool binary=name=="BYTEA" || name=="BINARY" || name=="VARBINARY" || name=="BLOB" || name=="RAW";
    const bool fixed=((name=="CHAR" || name=="CHARACTER") && !has("VARYING")) || name=="NCHAR" || name=="BINARY";
    type.family=binary?(fixed?TypeFamily::Binary:TypeFamily::VarBinary):(fixed?TypeFamily::Character:TypeFamily::VarCharacter);
    type.lengthUnit=binary?LengthUnit::Bytes:dialect==Dialect::PostgreSQL || mysql(dialect)?LengthUnit::Characters:LengthUnit::Unknown;
    if (dialect == Dialect::H2 && !binary) type.lengthUnit = LengthUnit::Utf16CodeUnits;
    if(dialect==Dialect::SQLServer && !binary)type.lengthUnit=name=="NCHAR" || name=="NVARCHAR" || name=="NTEXT"?LengthUnit::Utf16CodeUnits:LengthUnit::Bytes;
    if(dialect==Dialect::Oracle && !binary)type.lengthUnit=name=="NCHAR" || name=="NVARCHAR2"?LengthUnit::Characters:
        syntax.lengthSemantics==std::optional<std::string>{"CHAR"}?LengthUnit::Characters:
        syntax.lengthSemantics==std::optional<std::string>{"BYTE"}?LengthUnit::Bytes:LengthUnit::Unknown;
    if(use==TypeUse::Cast && mysql(dialect)) {
      if(name=="CHAR" || name=="NCHAR" || name=="CHARACTER") {type.family=TypeFamily::VarCharacter;type.flavor="mysql-cast-character";}
      if(name=="BINARY") {type.family=TypeFamily::Bytes;type.flavor="mysql-cast-binary";}
    }
    if(!binary)type.nationalCharacter=name=="NCHAR" || name=="NVARCHAR" || name=="NVARCHAR2" || name=="NTEXT" || name=="NCLOB";
    if(name=="TEXT" || name=="NTEXT" || name=="CLOB" || name=="NCLOB" || name=="BLOB" || name=="BYTEA")type.flavor=name;
    count(1);
    if (dialect == Dialect::Trino && name == "VARBINARY" && !syntax.arguments.empty())
      error("Trino VARBINARY does not accept a length");
    if((name=="TEXT" || name=="NTEXT" || name=="CLOB" || name=="NCLOB" || name=="BYTEA" || name=="BLOB") && !syntax.arguments.empty()) {
      if(!mysql(dialect))error("this large-object type does not accept a length");
      else {opaque();return result;}
    }
    if(!syntax.arguments.empty()) {
      auto length=arg(0);
      if(length && *length>=0)type.length=std::uint64_t(*length);
      else if(upper(syntax.arguments[0].value)=="MAX" && dialect==Dialect::SQLServer &&
              (name=="VARCHAR" || name=="NVARCHAR" || name=="VARBINARY"))type.flavor="max";
      else error("character / binary length must be a nonnegative integer or a supported MAX length");
      if(type.length && !mysql(dialect) && *type.length==0)error("character / binary length must be positive in this dialect");
    } else if((fixed && !(use==TypeUse::Cast && mysql(dialect))) || (dialect==Dialect::SQLServer && (name=="VARCHAR" || name=="NVARCHAR" || name=="VARBINARY"))) type.length=use==TypeUse::Cast && dialect==Dialect::SQLServer?30:1;
    if(type.length) {
      const auto length=*type.length;
      if(dialect==Dialect::SQLServer && length>((name=="NCHAR" || name=="NVARCHAR")?4000:8000))error("character / binary length exceeds the SQL Server bounded type limit; use a supported MAX type");
      if(dialect==Dialect::PostgreSQL && !binary && length>10485760)error("PostgreSQL character length cannot exceed 10485760");
      if(mysql(dialect) && use!=TypeUse::Cast && length>(fixed?255:65535))error("character / binary length exceeds the MySQL-family declaration limit");
      if(dialect==Dialect::Oracle && length>(fixed?2000:32767))error("character length exceeds the maximum Oracle declaration limit");
    }
    if(syntax.lengthSemantics)type.flavor=*syntax.lengthSemantics;
  } else {opaque();}
  if(dialect==Dialect::SQLite){type.sqliteAffinity=true;type.precision.reset();type.scale.reset();type.bits.reset();type.length.reset();type.unsignedInteger.reset();opaque();}
  if(use==TypeUse::Catalog && syntax.arguments.empty()) {
    if(type.family==TypeFamily::Decimal && (mysql(dialect) || dialect==Dialect::SQLServer)) {type.precision.reset();type.scale.reset();}
    if(type.family==TypeFamily::Character || type.family==TypeFamily::VarCharacter || type.family==TypeFamily::VarBinary || (type.family==TypeFamily::Binary && type.flavor!="rowversion"))type.length.reset();
    if(dialect==Dialect::SQLServer && name=="FLOAT")type.bits.reset();
  }
  return result;
}
std::optional<TypeResolution> resolveIvorySqlType(
    const BasicTypeSpec<std::vector<std::string>> &syntax, IvorySqlMode mode, TypeUse use) {
  if (syntax.name.empty() || syntax.name.size() > 2 ||
      (syntax.name.size() == 1 && mode != IvorySqlMode::Oracle) ||
      (syntax.name.size() == 2 && syntax.name.front() != "sys") ||
      (!syntax.nameQuoted.empty() && syntax.nameQuoted.back())) return {};
  const auto name = upper(syntax.name.back());
  if (name != "NUMBER" && name != "VARCHAR2" && name != "NVARCHAR2") return {};
  auto canonical = syntax;
  canonical.name = {name == "NUMBER" ? "NUMERIC" : name};
  canonical.nameQuoted.clear();
  return resolveDeclaredType(canonical, name == "NUMBER" ? Dialect::PostgreSQL : Dialect::Oracle, use);
}
namespace {

TypeResolution yellowbrickType(const BasicTypeSpec<std::vector<std::string>> &syntax, TypeUse use) {
  const auto baseline = [&] { return resolveDeclaredType(syntax, Dialect::PostgreSQL, use); };
  if (syntax.name.size() != 1 || (!syntax.nameQuoted.empty() && syntax.nameQuoted.front())) return baseline();
  const auto name = upper(syntax.name.front());
  if (use == TypeUse::Declaration &&
      (syntax.arrayDimensions || name == "TEXT" || name == "NAME" || name == "INTERVAL" ||
       name == "TIMETZ" || name == "SERIAL" || name == "SMALLSERIAL" || name == "BIGSERIAL"))
    return {{}, "Yellowbrick table columns do not support this type"};
  if (syntax.arrayDimensions) return baseline();

  const bool varying = std::find(syntax.modifiers.begin(), syntax.modifiers.end(),
                                 "VARYING") != syntax.modifiers.end();
  const bool varchar = name == "VARCHAR" || ((name == "CHAR" || name == "CHARACTER") && varying);
  const bool character = name == "CHAR" || name == "CHARACTER" || name == "BPCHAR" || varchar;
  const bool binary = name == "BYTEA" || name == "VARBINARY" || name == "VARBYTE";
  if (character || binary) {
    TypeResolution result;
    auto &type = result.type;
    type.family = binary ? TypeFamily::VarBinary : varchar ? TypeFamily::VarCharacter : TypeFamily::Character;
    type.lengthUnit = LengthUnit::Bytes;
    if (binary) type.flavor = "BYTEA";
    if (syntax.arguments.size() > 1 || (name == "BYTEA" && !syntax.arguments.empty())) {
      result.error = "invalid Yellowbrick character or binary type parameters";
    } else if (syntax.arguments.empty()) {
      if (use != TypeUse::Catalog) type.length = binary ? 64'000 : varchar ? 256 : 1;
    } else {
      const auto &argument = syntax.arguments.front();
      const auto spelling = upper(argument.value);
      const auto length = integer(argument.value);
      if (varchar && (spelling == "MAX" || spelling == "ANY") && argument.kind == TokenKind::Word)
        type.length = 64'000;
      else if (!length || *length < 1 || *length > 64'000 || argument.kind != TokenKind::Number)
        result.error = "Yellowbrick character or binary length must be between 1 and 64000 bytes";
      else
        type.length = static_cast<std::uint64_t>(*length);
    }
    return result;
  }
  if (name == "NUMERIC" || name == "DECIMAL" || name == "DEC") {
    auto normalized = syntax;
    normalized.name.front() = "NUMERIC";
    auto result = resolveDeclaredType(normalized, Dialect::PostgreSQL, use);
    if (result.error.empty()) {
      auto &type = result.type;
      if (syntax.arguments.empty() && use != TypeUse::Catalog) type.precision = 18;
      if (type.precision.has_value()) {
        type.scale = type.scale.value_or(0);
        if (*type.precision > 38 || *type.scale < 0 || *type.scale > *type.precision)
          result.error = "Yellowbrick DECIMAL requires precision 1 to 38 and scale 0 to precision";
      }
    }
    return result;
  }
  if (name == "TIME" && std::find(syntax.modifiers.begin(), syntax.modifiers.end(),
                                  "WITH TIME ZONE") != syntax.modifiers.end())
    return {{}, "Yellowbrick does not support TIME WITH TIME ZONE"};
  return baseline();
}

std::optional<TypeResolution> sapAseType(const BasicTypeSpec<std::vector<std::string>> &syntax, TypeUse use) {
  if (syntax.name.size() != 1 || (!syntax.nameQuoted.empty() && syntax.nameQuoted.front())) return {};
  const auto name = upper(syntax.name.front());
  const bool unsignedInteger = std::find(syntax.modifiers.begin(), syntax.modifiers.end(),
                                        "UNSIGNED") != syntax.modifiers.end();
  TypeResolution result;
  auto &type = result.type;
  if (unsignedInteger) {
    type.family = TypeFamily::Integer;
    if (name == "SMALLINT") type.bits = 16;
    else if (name == "INT" || name == "INTEGER") type.bits = 32;
    else if (name == "BIGINT") type.bits = 64;
    else return TypeResolution{{}, "SAP ASE UNSIGNED requires SMALLINT, INT, INTEGER or BIGINT"};
    type.unsignedInteger = true;
    if (syntax.modifiers.size() != 1 || !syntax.arguments.empty() || syntax.arrayDimensions)
      result.error = "SAP ASE unsigned types do not take size parameters";
    return result;
  }
  if (name == "BIGTIME" || name == "BIGDATETIME" || name == "TIME" || name == "DATETIME" ||
      name == "SMALLDATETIME") {
    type.family = name == "BIGTIME" || name == "TIME" ? TypeFamily::Time : TypeFamily::Timestamp;
    type.timeZone = TimeZoneKind::Without;
    type.precision = name == "BIGTIME" || name == "BIGDATETIME" ? 6 : (name == "SMALLDATETIME" ? 0 : 3);
    type.flavor = name;
    if (!syntax.arguments.empty() || !syntax.modifiers.empty() || syntax.arrayDimensions)
      result.error = "SAP ASE temporal types have fixed precision and do not take time zones";
    return result;
  }
  if (name == "UNICHAR" || name == "UNIVARCHAR" || name == "UNITEXT") {
    const bool largeObject = name == "UNITEXT";
    type.family = name == "UNICHAR" ? TypeFamily::Character : TypeFamily::VarCharacter;
    type.nationalCharacter = true;
    type.lengthUnit = LengthUnit::Utf16CodeUnits;
    if (largeObject) type.flavor = "UNITEXT";
    if ((!syntax.arguments.empty() && largeObject) || syntax.modifiers.size() ||
        syntax.arguments.size() > 1 || syntax.arrayDimensions)
      result.error = "invalid SAP ASE Unicode type modifiers";
    else if (!largeObject && syntax.arguments.empty()) {
      if (use != TypeUse::Catalog) type.length = use == TypeUse::Cast ? 30 : 1;
    } else if (!largeObject) {
      const auto length = integer(syntax.arguments.front().value);
      if (!length || *length <= 0 || syntax.arguments.front().kind != TokenKind::Number)
        result.error = "SAP ASE Unicode type length must be a positive integer";
      else type.length = static_cast<std::uint64_t>(*length);
    }
    return result;
  }
  return {};
}

} // namespace

namespace {

constexpr std::uint64_t mariaDbStorageWidth = 4294967295ULL;

std::optional<std::uint64_t> mariaDbWidth(const TypeArgument &argument) {
  std::uint64_t size = 0;
  const auto *end = argument.value.data() + argument.value.size();
  const auto parsed = std::from_chars(argument.value.data(), end, size);
  if (argument.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end ||
      size > mariaDbStorageWidth) return {};
  return size;
}

SqlType mariaDbLargeObject(bool binary, std::uint64_t minimumBytes) {
  SqlType type;
  type.family = binary ? TypeFamily::VarBinary : TypeFamily::VarCharacter;
  type.lengthUnit = LengthUnit::Bytes;
  if (minimumBytes && minimumBytes <= 255) {
    type.flavor = binary ? "TINYBLOB" : "TINYTEXT";
    type.length = 255;
  } else if (minimumBytes <= 65535) {
    type.flavor = binary ? "BLOB" : "TEXT";
    type.length = 65535;
  } else if (minimumBytes <= 16777215) {
    type.flavor = binary ? "MEDIUMBLOB" : "MEDIUMTEXT";
    type.length = 16777215;
  } else {
    type.flavor = binary ? "LONGBLOB" : "LONGTEXT";
    type.length = mariaDbStorageWidth;
  }
  return type;
}

std::optional<TypeResolution> mariaDbOracleType(
    const BasicTypeSpec<std::vector<std::string>> &syntax, bool oracleMode, TypeUse use) {
  if (syntax.name.size() != 1 || (!syntax.nameQuoted.empty() && syntax.nameQuoted.front()))
    return {};
  const auto name = upper(syntax.name.front());
  const bool oracleAlias = name == "NUMBER" || name == "VARCHAR2" || name == "RAW" || name == "CLOB";
  if (!oracleMode) {
    if (oracleAlias)
      return TypeResolution{{}, name + " requires MariaDB Oracle mode"};
    return {};
  }
  if (name == "NVARCHAR2" || name == "NCLOB" || name == "BFILE" || name == "BINARY_FLOAT" ||
      name == "BINARY_DOUBLE" || name == "PLS_INTEGER" || name == "BINARY_INTEGER" || name == "SIMPLE_INTEGER")
    return TypeResolution{{}, "MariaDB Oracle mode does not have type " + name};
  if (use == TypeUse::Cast && (name == "NUMBER" || name == "RAW" || name == "CLOB" || name == "BLOB"))
    return TypeResolution{{}, "MariaDB Oracle mode does not support " + name + " as a CAST target"};
  if (name == "DATE") {
    if (use == TypeUse::Cast || use == TypeUse::Literal) return {};
    if (!syntax.arguments.empty())
      return TypeResolution{{}, "MariaDB Oracle mode DATE does not accept a precision"};
    auto canonical = syntax;
    canonical.name.front() = "DATETIME";
    return resolveDeclaredType(canonical, Dialect::MariaDB, use);
  }
  if (name == "NUMBER") {
    auto canonical = syntax;
    canonical.name.front() = syntax.arguments.empty() ? "DOUBLE" : "DECIMAL";
    if (!syntax.arguments.empty() && integer(syntax.arguments.front().value) == 0) {
      if (syntax.arguments.size() > 1 && integer(syntax.arguments[1].value) != 0)
        return TypeResolution{{}, "MariaDB NUMBER scale cannot exceed its declared precision"};
      canonical.arguments.front().value = "10";
    }
    auto result = resolveDeclaredType(canonical, Dialect::MariaDB, use);
    if (syntax.arguments.empty()) {
      result.type.unsignedInteger = std::find(syntax.modifiers.begin(), syntax.modifiers.end(), "UNSIGNED") != syntax.modifiers.end() ||
          std::find(syntax.modifiers.begin(), syntax.modifiers.end(), "ZEROFILL") != syntax.modifiers.end();
    }
    return result;
  }
  if (name == "VARCHAR2" || name == "RAW") {
    if (syntax.arguments.empty() && (use == TypeUse::Declaration || use == TypeUse::Cast))
      return TypeResolution{{}, name + " requires a length in this MariaDB type position"};
    if (syntax.lengthSemantics)
      return TypeResolution{{}, name + " does not use Oracle BYTE or CHAR length qualifiers in MariaDB"};
    if (syntax.arguments.size() == 1 && use != TypeUse::Cast) {
      const auto width = mariaDbWidth(syntax.arguments.front());
      if (!width) return TypeResolution{{}, "MariaDB " + name + " width must be between 0 and 4294967295"};
      // ORACLE alone does not enable strict mode. Wide declarations can
      // select a LOB storage class instead of failing the VARCHAR limit.
      if (*width > 65535) return TypeResolution{mariaDbLargeObject(name == "RAW", *width), {}};
    }
    auto canonical = syntax;
    canonical.name.front() = name == "RAW" ? "VARBINARY" : "VARCHAR";
    return resolveDeclaredType(canonical, Dialect::MariaDB, use);
  }
  if (name == "CLOB" || name == "BLOB") {
    if (syntax.arguments.size() > (name == "BLOB" ? 1u : 0u))
      return TypeResolution{{}, name + " has too many type arguments in MariaDB Oracle mode"};
    const auto width = syntax.arguments.empty() ? std::optional<std::uint64_t>{mariaDbStorageWidth}
                                                 : mariaDbWidth(syntax.arguments.front());
    if (!width) return TypeResolution{{}, "MariaDB BLOB size must be between 0 and 4294967295 bytes"};
    return TypeResolution{mariaDbLargeObject(name == "BLOB", *width), {}};
  }
  return {};
}

std::optional<TypeResolution> h2Type(const BasicTypeSpec<std::vector<std::string>> &syntax,
                                     DialectProfile profile, TypeUse use) {
  if (syntax.name.size() != 1 || (!syntax.nameQuoted.empty() && syntax.nameQuoted.front())) return {};
  const bool oracle = profile.extension == SqlExtension::H2Oracle;
  const bool postgres = profile.extension == SqlExtension::H2Postgres;
  const auto original = upper(syntax.name.front());
  const auto feature = [&](H2ModeFeature f) { return supportsH2ModeFeature(profile.extension, f); };
  if (feature(H2ModeFeature::BitData) &&
      std::find(syntax.modifiers.begin(), syntax.modifiers.end(), "FOR BIT DATA") != syntax.modifiers.end()) {
    auto canonical = syntax;
    canonical.name.front() = original == "VARCHAR" ? "VARBINARY" : "BINARY";
    canonical.modifiers.erase(std::remove(canonical.modifiers.begin(), canonical.modifiers.end(), "FOR BIT DATA"),
                              canonical.modifiers.end());
    return resolveDeclaredType(canonical, Dialect::H2, use);
  }
  if (feature(H2ModeFeature::LegacyTimestampTypes)) {
    auto canonical = syntax;
    if (profile.extension == SqlExtension::H2MsSqlServer && (original == "MONEY" || original == "SMALLMONEY")) {
      if (!syntax.arguments.empty()) return TypeResolution{{}, original + " does not take type arguments in H2"};
      canonical.name.front() = "NUMERIC";
      canonical.arguments = {{TokenKind::Number, original == "MONEY" ? "19" : "10"}, {TokenKind::Number, "4"}};
      return resolveDeclaredType(canonical, Dialect::H2, use);
    }
    if (profile.extension == SqlExtension::H2MsSqlServer && original == "UNIQUEIDENTIFIER") {
      if (!syntax.arguments.empty()) return TypeResolution{{}, "UNIQUEIDENTIFIER does not take type arguments"};
      canonical.name.front() = "UUID";
      return resolveDeclaredType(canonical, Dialect::H2, use);
    }
    if (original == "DATETIME" || original == "SMALLDATETIME" || original == "DATETIME2" ||
        original == "DATETIMEOFFSET") {
      const bool fixed = original == "DATETIME" || original == "SMALLDATETIME";
      const int defaultScale = original == "DATETIME" ? 3 : original == "SMALLDATETIME" ? 0 : 7;
      if (fixed && !syntax.arguments.empty()) return TypeResolution{{}, original + " does not take type arguments in H2"};
      const auto scale = syntax.arguments.empty() ? std::optional<int>{defaultScale}
                                                  : integer(syntax.arguments.front().value);
      if (syntax.arguments.size() > 1 || !scale || *scale < 0 || *scale > 7)
        return TypeResolution{{}, "H2 datetime precision must be between zero and seven"};
      canonical.name.front() = "TIMESTAMP";
      canonical.arguments = {{TokenKind::Number, std::to_string(*scale)}};
      if (original == "DATETIMEOFFSET") canonical.modifiers.emplace_back("WITH TIME ZONE");
      return resolveDeclaredType(canonical, Dialect::H2, use);
    }
  }
  if (h2MySqlFamilyMode(profile.extension) &&
      std::find(syntax.modifiers.begin(), syntax.modifiers.end(), "UNSIGNED") != syntax.modifiers.end()) {
    auto canonical = syntax;
    canonical.modifiers.erase(std::remove(canonical.modifiers.begin(), canonical.modifiers.end(), "UNSIGNED"),
                              canonical.modifiers.end());
    if (auto resolution = h2Type(canonical, profile, use)) return resolution;
    return resolveDeclaredType(canonical, Dialect::H2, use);
  }
  if (h2MySqlFamilyMode(profile.extension) &&
      (original == "TINYINT" || original == "SMALLINT" || original == "INT" || original == "INTEGER" ||
       original == "BIGINT" || original == "MEDIUMINT" || original == "BOOL" || original == "BOOLEAN")) {
    const auto width = syntax.arguments.empty() ? std::optional<int>{0} : integer(syntax.arguments.front().value);
    if (syntax.arguments.size() > 1 || !width || *width < 0)
      return TypeResolution{{}, "H2 display width must be a nonnegative integer"};
    auto canonical = syntax;
    canonical.arguments.clear();
    if (original == "MEDIUMINT") canonical.name.front() = "INTEGER";
    if (original == "BOOL") canonical.name.front() = "BOOLEAN";
    return resolveDeclaredType(canonical, Dialect::H2, use);
  }
  if (h2MySqlFamilyMode(profile.extension) && (original == "DATETIME" || original == "YEAR")) {
    auto canonical = syntax;
    canonical.name.front() = original == "DATETIME" ? "TIMESTAMP" : "SMALLINT";
    if (original == "YEAR") {
      const auto width = syntax.arguments.empty() ? std::optional<int>{4} : integer(syntax.arguments.front().value);
      if (syntax.arguments.size() > 1 || !width || *width < 1 || *width > 4)
        return TypeResolution{{}, "H2 YEAR display width must be between one and four"};
      canonical.arguments.clear();
    }
    return resolveDeclaredType(canonical, Dialect::H2, use);
  }
  if (postgres) {
    if (original == "NUMBER" || original == "TINYINT" || original == "BLOB" ||
        original == "VARCHAR_IGNORECASE" || original == "IDENTITY")
      return TypeResolution{{}, "type is unavailable in H2 PostgreSQL mode: " + original};
    if ((original == "NUMERIC" || original == "DECIMAL" || original == "DEC") &&
        syntax.arguments.empty()) {
      auto canonical = syntax;
      canonical.name.front() = "DECFLOAT";
      canonical.arguments = {{TokenKind::Number, "100000"}};
      return h2Type(canonical, profile, use);
    }
    if (original == "MONEY" || original == "OID" || original == "JSONB") {
      if (!syntax.arguments.empty())
        return TypeResolution{{}, original + " does not accept type arguments in H2 PostgreSQL mode"};
      auto canonical = syntax;
      if (original == "MONEY") {
        canonical.name.front() = "NUMERIC";
        canonical.arguments = {{TokenKind::Number, "19"}, {TokenKind::Number, "2"}};
      } else canonical.name.front() = original == "OID" ? "INTEGER" : "JSON";
      return resolveDeclaredType(canonical, Dialect::H2, use);
    }
  }
  if (((original == "SERIAL" || original == "BIGSERIAL") && !feature(H2ModeFeature::SerialTypes)) ||
      (original == "IDENTITY" && !feature(H2ModeFeature::IdentityType)))
    return TypeResolution{{}, "legacy identity types are unavailable in this H2 mode"};
  if (original == "DATE") {
    if (!syntax.arguments.empty())
      return TypeResolution{{}, "H2 DATE does not accept type arguments"};
    if (!oracle || use == TypeUse::Literal) return {};
    auto canonical = syntax;
    canonical.name.front() = "TIMESTAMP";
    canonical.arguments = {{TokenKind::Number, "0"}};
    return resolveDeclaredType(canonical, Dialect::H2, use);
  }
  if (original == "DECFLOAT" || (original == "NUMBER" && syntax.arguments.empty())) {
    const auto precision = syntax.arguments.empty() ? std::optional<int>{40} : integer(syntax.arguments.front().value);
    if (syntax.arguments.size() > 1 || !precision || *precision < 1 || *precision > 100000)
      return TypeResolution{{}, "H2 DECFLOAT precision must be between 1 and 100000"};
    auto result = resolveDeclaredType(syntax, Dialect::H2, use);
    if (!result.error.empty()) return result;
    auto &type = result.type;
    type.opaqueName.clear();
    type.opaqueArguments.clear();
    type.family = TypeFamily::Floating;
    type.flavor = "decfloat";
    type.precision = *precision;
    return result;
  }
  auto canonical = syntax;
  if (original == "NUMBER") canonical.name.front() = "NUMERIC";
  else if (original == "SERIAL" || original == "BIGSERIAL" || original == "IDENTITY")
    canonical.name.front() = original == "SERIAL" ? "INTEGER" : "BIGINT";
  else if (original == "VARCHAR2") canonical.name.front() = "VARCHAR";
  else if (original == "NVARCHAR2") canonical.name.front() = "NVARCHAR";
  else if (original == "RAW") canonical.name.front() = "VARBINARY";
  else if (original == "LONG") {
    const bool raw = canonical.modifiers == std::vector<std::string>{"RAW"};
    canonical.name.front() = raw ? "VARBINARY" : "BIGINT";
    if (raw) canonical.modifiers.clear();
  } else if (original == "BINARY_FLOAT" || original == "BINARY_DOUBLE") {
    if (!oracle) return TypeResolution{{}, "this binary floating type requires H2 Oracle mode"};
    canonical.name.front() = original == "BINARY_FLOAT" ? "REAL" : "DOUBLE";
  }
  if (syntax.lengthSemantics) {
    const bool character = original == "CHAR" || original == "CHARACTER" || original == "VARCHAR" ||
        original == "VARCHAR2" || original == "NCHAR" || original == "NVARCHAR" || original == "NVARCHAR2";
    if (!oracle || !character)
      return TypeResolution{{}, "H2 Oracle length semantics apply only to character types"};
    canonical.lengthSemantics.reset();
  }
  if (canonical.name != syntax.name || syntax.lengthSemantics) {
    auto result = resolveDeclaredType(canonical, Dialect::H2, use);
    if (!result.type.length && (result.type.family == TypeFamily::VarCharacter ||
                               result.type.family == TypeFamily::VarBinary))
      result.type.length = 1000000000;
    return result;
  }
  return {};
}

std::optional<TypeResolution> edbType(const BasicTypeSpec<std::vector<std::string>> &syntax, TypeUse use) {
  if (syntax.name.size() != 1 || (!syntax.nameQuoted.empty() && syntax.nameQuoted.front())) return {};
  const auto original = upper(syntax.name.front());
  auto canonical = syntax;
  auto &name = canonical.name.front();
  if (original == "ROWID") {
    if (!syntax.arguments.empty() || !syntax.modifiers.empty())
      return TypeResolution{{}, "EDB ROWID does not take type arguments or modifiers"};
    SqlType type;
    type.opaqueName = {"rowid"};
    type.arrayDimensions = syntax.arrayDimensions;
    return TypeResolution{type, {}};
  }
  if (original == "NUMBER") name = "NUMERIC";
  else if (original == "BINARY_INTEGER" || original == "PLS_INTEGER") name = "INTEGER";
  else if (original == "VARCHAR2" || original == "NVARCHAR2") name = "VARCHAR";
  else if (original == "CLOB" || original == "NCLOB") name = "TEXT";
  else if (original == "XMLTYPE") name = "XML";
  else if (original == "BLOB" || original == "RAW" || original == "LONG") {
    name = original == "LONG" && canonical.modifiers != std::vector<std::string>{"RAW"} ? "TEXT" : "BYTEA";
    const bool raw = original == "RAW";
    if ((!raw && !syntax.arguments.empty()) || (raw && syntax.arguments.size() > 1))
      return TypeResolution{{}, "invalid length specification for EDB " + original};
    std::optional<int> width;
    if (raw && !syntax.arguments.empty()) {
      width = integer(syntax.arguments.front().value);
      if (!width || *width < 1) return TypeResolution{{}, "EDB RAW requires a positive length"};
    }
    canonical.modifiers.clear();
    canonical.arguments.clear();
    auto native = resolveDeclaredType(canonical, Dialect::PostgreSQL, use);
    if (width) native.type.length = *width;
    return native;
  } else if (original == "DATE" && use != TypeUse::Declaration && use != TypeUse::Catalog) {
    if (!syntax.arguments.empty() || !syntax.modifiers.empty())
      return TypeResolution{{}, "EDB DATE does not take precision or time zone modifiers"};
    name = "TIMESTAMP";
    canonical.arguments = {{TokenKind::Number, "0"}};
  } else return {};
  if ((original == "CLOB" || original == "NCLOB" || original == "XMLTYPE") && !syntax.arguments.empty())
    return TypeResolution{{}, "EDB " + original + " does not take type arguments"};
  auto native = resolveDeclaredType(canonical, Dialect::PostgreSQL, use);
  if (original == "NVARCHAR2" || original == "NCLOB") native.type.nationalCharacter = true;
  return native;
}
} // namespace

TypeResolution resolveDeclaredType(const BasicTypeSpec<std::vector<std::string>> &syntax,
                                   DialectProfile profile, TypeUse use) {
  if (profile.extension == SqlExtension::Redshift && syntax.name.size() == 1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted.front())) {
    const auto name = upper(syntax.name.front());
    if (name == "SUPER") {
      SqlType type;
      type.opaqueName = {"super"};
      type.flavor = "redshift-super";
      return {std::move(type), !syntax.arguments.empty() || !syntax.modifiers.empty() || syntax.arrayDimensions
          ? "Redshift SUPER does not accept type modifiers" : ""};
    }
    const bool binaryVarying = name == "BINARY" && syntax.modifiers == std::vector<std::string>{"VARYING"};
    if (name == "VARBYTE" || name == "VARBINARY" || binaryVarying) {
      SqlType type;
      type.family = TypeFamily::VarBinary;
      type.lengthUnit = LengthUnit::Bytes;
      type.flavor = "redshift-varbyte";
      if (syntax.arguments.size() > 1 || syntax.arrayDimensions ||
          (!syntax.modifiers.empty() && !binaryVarying))
        return {std::move(type), "Redshift VARBYTE accepts only one length modifier"};
      const auto length = syntax.arguments.empty() ? std::optional<int>(64000)
          : syntax.arguments.front().kind == TokenKind::Number ? integer(syntax.arguments.front().value) : std::nullopt;
      if (!length || *length < 1 || *length > 16777216)
        return {std::move(type), "Redshift VARBYTE length must be between 1 and 16777216 bytes"};
      type.length = static_cast<std::uint64_t>(*length);
      return {std::move(type), {}};
    }
  }
  if (profile.extension == SqlExtension::SpannerPostgres && syntax.name.size() == 2 &&
      canonicalIdentifier(profile.dialect, syntax.name[0], !syntax.nameQuoted.empty() && syntax.nameQuoted[0]) == "spanner" &&
      canonicalIdentifier(profile.dialect, syntax.name[1], syntax.nameQuoted.size() > 1 && syntax.nameQuoted[1]) == "commit_timestamp") {
    TypeResolution result;
    auto &type = result.type;
    if (!syntax.arguments.empty() || syntax.arrayDimensions)
      result.error = "Spanner COMMIT_TIMESTAMP does not accept type or array modifiers";
    type.family = TypeFamily::Timestamp;
    type.timeZone = TimeZoneKind::With;
    type.flavor = "spanner-commit-timestamp";
    return result;
  }
  if (profile.extension == SqlExtension::EdbAdvancedServer)
    if (auto type = edbType(syntax, use)) return *type;
  if (profile.dialect == Dialect::H2)
    if (auto type = h2Type(syntax, profile, use)) return *type;
  if (profile.dialect == Dialect::MariaDB)
    if (auto type = mariaDbOracleType(syntax, profile.extension == SqlExtension::MariaDbOracle, use)) return *type;
  if (profile.extension == SqlExtension::Babelfish && !syntax.name.empty() &&
      (syntax.name.size() == 1 || (syntax.name.size() == 2 && upper(syntax.name.front()) == "SYS"))) {
    const auto name = upper(syntax.name.back());
    if (name == "ROWVERSION" || name == "TIMESTAMP") {
      if (!syntax.arguments.empty() || !syntax.modifiers.empty() || syntax.arrayDimensions)
        return {{}, "Babelfish ROWVERSION and TIMESTAMP do not accept type modifiers"};
      SqlType type;
      type.family = TypeFamily::Binary;
      type.length = 8;
      type.lengthUnit = LengthUnit::Bytes;
      type.flavor = "rowversion";
      return {std::move(type), {}};
    }
  }
  if (profile.extension == SqlExtension::SapIq) return resolveSapIqType(syntax, use);
  if (profile.extension == SqlExtension::Yellowbrick) return yellowbrickType(syntax, use);
  if (profile.extension == SqlExtension::SapAse)
    if (auto type = sapAseType(syntax, use)) return *type;
  if (profile.extension == SqlExtension::Athena && use == TypeUse::Declaration)
    return resolveDeclaredType(syntax, Dialect::SparkSql, use);
  if (profile.extension == SqlExtension::Spanner && syntax.name.size() == 1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted.front())) {
    const auto name = upper(syntax.name.front());
    if (name == "BIGNUMERIC" || name == "BIGDECIMAL")
      return {{}, "Spanner GoogleSQL does not support BIGNUMERIC"};
    if (syntax.structured) {
      if (use == TypeUse::Declaration) return {{}, "Spanner table columns cannot use STRUCT"};
      auto result = resolveDeclaredType(syntax, profile.dialect, use);
      if (!result.error.empty()) return result;
      auto fields = std::make_shared<StructuredSqlType>(*result.type.structured);
      for (std::size_t i = 0; i < syntax.structured->fields.size(); ++i) {
        auto field = resolveDeclaredType(syntax.structured->fields[i], profile, use);
        if (!field.error.empty()) return field;
        fields->fields[i] = std::move(field.type);
      }
      result.type.structured = std::move(fields);
      return result;
    }
    if (name == "FLOAT32") {
      SqlType type;
      type.family = TypeFamily::Floating;
      type.bits = 32;
      type.arrayDimensions = syntax.arrayDimensions;
      return {type, syntax.arguments.empty() ? "" : "Spanner FLOAT32 does not accept type parameters"};
    }
    if (use == TypeUse::Declaration) {
      if (name == "TIME" || name == "DATETIME" || name == "INTERVAL" || name == "GEOGRAPHY" ||
          name == "DECIMAL" || name == "BIGINT" || name == "INTEGER" || name == "BOOLEAN")
        return {{}, "unsupported Spanner column type: " + name};
      if (name == "NUMERIC" && !syntax.arguments.empty())
        return {{}, "Spanner NUMERIC has fixed precision and scale"};
      if (name == "STRING" || name == "BYTES") {
        if (syntax.arguments.empty()) return {{}, "Spanner " + name + " columns require a length or MAX"};
        auto result = resolveDeclaredType(syntax, profile.dialect, use);
        const int limit = name == "STRING" ? 2'621'440 : 10'485'760;
        if (result.type.length && *result.type.length > limit)
          result.error = "Spanner " + name + " length must not exceed " + std::to_string(limit);
        return result;
      }
    }
  }
  if (isTimesTenFamily(profile.extension) && syntax.name.size() == 1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted.front())) {
    const auto &name = syntax.name.front();
    const std::pair<std::string_view, int> integers[]{
        {"TT_TINYINT", 8}, {"TT_SMALLINT", 16}, {"TT_INTEGER", 32}, {"TT_BIGINT", 64}};
    const auto integerType = std::find_if(std::begin(integers), std::end(integers),
        [&](const auto &candidate) { return name == candidate.first; });
    TypeResolution result;
    if (integerType != std::end(integers)) {
      result.type.family = TypeFamily::Integer;
      result.type.bits = integerType->second;
      result.type.unsignedInteger = integerType->second == 8;
    } else if (name == "TT_DATE" || name == "TT_TIME" || name == "TIME" || name == "TT_TIMESTAMP") {
      result.type.family = name == "TT_DATE" ? TypeFamily::Date :
          name == "TT_TIMESTAMP" ? TypeFamily::Timestamp : TypeFamily::Time;
      if (result.type.family != TypeFamily::Date) result.type.timeZone = TimeZoneKind::Without;
      if (name == "TT_TIMESTAMP") result.type.precision = 6;
    }
    if (result.type.family != TypeFamily::Unknown) {
      result.type.flavor = "timesten";
      result.type.opaqueName = syntax.name;
      const bool fixedTimestampPrecision = name == "TT_TIMESTAMP" && syntax.arguments.size() == 1 &&
          syntax.arguments.front().kind == TokenKind::Number && integer(syntax.arguments.front().value) == 6;
      if ((!syntax.arguments.empty() && !fixedTimestampPrecision) || syntax.arrayDimensions || !syntax.modifiers.empty())
        result.error = "TimesTen native type does not support these modifiers";
      return result;
    }
  }
  if (profile.extension == SqlExtension::AlloyDb && !syntax.name.empty() &&
      syntax.name.size() <= 2 && syntax.name.back() == "vector") {
    TypeResolution result;
    auto &type = result.type;
    type.opaqueName = syntax.name;
    type.flavor = "alloydb-vector";
    type.arrayDimensions = syntax.arrayDimensions ? 1 : 0;
    if (!syntax.arguments.empty()) {
      const auto dimension = integer(syntax.arguments.front().value);
      if (syntax.arguments.size() != 1 || syntax.arguments.front().kind != TokenKind::Number ||
          !dimension || *dimension < 1 || *dimension > 16'000)
        result.error = "AlloyDB vector dimension must be an integer between 1 and 16000";
      else type.length = *dimension;
    }
    return result;
  }
  if (isFireboltFamily(profile.extension) && syntax.name.size() == 1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted.front())) {
    auto input = syntax;
    const auto name = upper(syntax.name.front());
    if (name == "TIMESTAMPNTZ") input.name.front() = "TIMESTAMP";
    else if (name == "DOUBLE") input.name.front() = "FLOAT8";
    auto result = resolveDeclaredType(input, profile.dialect, use);
    result.type.arrayDimensions = syntax.arrayDimensions;
    return result;
  }
  if (profile.extension == SqlExtension::CrateDb && syntax.name.size() == 1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted.front())) {
    const auto name = upper(syntax.name.front());
    if (name == "OBJECT") {
      TypeResolution result;
      auto &type = result.type;
      type.arrayDimensions = syntax.arrayDimensions;
      type.flavor = "crate-object";
      type.opaqueName = {"OBJECT"};
      type.opaqueModifiers = syntax.modifiers;
      if (!syntax.structured) return result;
      auto fields = std::make_shared<StructuredSqlType>();
      fields->kind = StructuredTypeKind::Row;
      for (const auto &item : syntax.structured->fields) {
        auto field = resolveDeclaredType(item, profile, use);
        if (!field.error.empty()) return field;
        fields->fields.push_back(std::move(field.type));
      }
      for (const auto &field : syntax.structured->names)
        fields->names.push_back(field.empty() ? std::string{} : field.front());
      type.structured = std::move(fields);
      return result;
    }
    auto input = syntax;
    if (name == "STRING") input.name.front() = "TEXT";
    auto result = resolveDeclaredType(input, profile.dialect, use);
    result.type.arrayDimensions = syntax.arrayDimensions;
    return result;
  }
  if (profile.extension == SqlExtension::Vastbase && syntax.name.size() == 1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted.front())) {
    const auto type = upper(syntax.name.front());
    auto canonical = syntax;
    if (type == "NUMBER") canonical.name.front() = "NUMERIC";
    else if (type == "VARCHAR2" || type == "NVARCHAR2") canonical.name.front() = "VARCHAR";
    else if (type == "CLOB") canonical.name.front() = "TEXT";
    auto result = resolveDeclaredType(canonical, Dialect::PostgreSQL, use);
    if ((type == "NUMBER" || type == "NUMERIC" || type == "DECIMAL") && result.error.empty() &&
        result.type.scale && (*result.type.scale < 0 ||
                              (result.type.precision && *result.type.scale > *result.type.precision)))
      result.error = "Vastbase decimal scale must be between zero and the declared precision";
    if (result.type.family == TypeFamily::Character || result.type.family == TypeFamily::VarCharacter)
      result.type.lengthUnit = LengthUnit::Bytes;
    if (type == "NVARCHAR2") result.type.nationalCharacter = true;
    return result;
  }
  if (profile.extension == SqlExtension::IvorySql)
    if (auto ivory = resolveIvorySqlType(syntax, IvorySqlMode::PostgreSQL, use)) return *ivory;
  if (profile.dialect == Dialect::PostgreSQL && profile.extension == SqlExtension::DuckDb)
    if (auto native = resolveDuckDbNumericType(syntax)) return *native;
  if (profile.extension == SqlExtension::Dameng && syntax.name.size() == 1 &&
      (syntax.nameQuoted.empty() || !syntax.nameQuoted.front())) {
    const auto name = upper(syntax.name.front());
    const auto width = [&]() -> int {
      if (name == "BIT" || name == "BOOLEAN") return 1;
      if (name == "BYTE" || name == "TINYINT") return 8;
      if (name == "SMALLINT") return 16;
      if (name == "INT" || name == "INTEGER" || name == "PLS_INTEGER") return 32;
      if (name == "BIGINT") return 64;
      return 0;
    }();
    if (width) {
      TypeResolution result;
      result.type.family = TypeFamily::Integer;
      result.type.bits = width;
      result.type.unsignedInteger = width == 1;
      if (!syntax.arguments.empty() || !syntax.modifiers.empty() || syntax.arrayDimensions)
        result.error = "Dameng integer types do not accept length or precision modifiers";
      return result;
    }
    if (name == "NUMBER" || name == "NUMERIC" || name == "DECIMAL" || name == "DEC") {
      auto result = resolveDeclaredType(syntax, profile.dialect, TypeUse::Declaration);
      if (syntax.arguments.empty()) {
        result.type.precision = 38;
        // An unconstrained numeric declaration retains the input scale.
        result.type.scale.reset();
      }
      return result;
    }
  }
  return resolveDeclaredType(syntax, profile.dialect, use);
}
std::optional<SqlType> catalogTypeFromText(Dialect dialect, std::string text) {
  return catalogTypeFromText(DialectProfile{dialect}, std::move(text));
}
std::optional<SqlType> catalogTypeFromText(DialectProfile profile, std::string text) {
  if(text.empty() || text.size()>4096)return {};
  LanguageOptions options;options.limits.sourceBytes=4096;options.limits.tokens=256;
  options.limits.nodes=256;options.limits.nesting=16;options.limits.types=32;
  options.extension = profile.extension;
  Compilation parsed(profile.dialect,std::move(text),options,"<catalog type>");
  try {
    lex(parsed);
    if(!parsed.diagnostics.empty())return {};
    auto parser=createParser(parsed);
    const auto syntax=parser->parseTypeAt(0);
    for(const auto &token:parsed.tokens)
      if(token.range.begin>=syntax.origin.end && token.kind!=TokenKind::End && token.kind!=TokenKind::Comment)return {};
    const auto resolved=resolveDeclaredType(lowerTypeSpec(parsed,syntax),profile,TypeUse::Catalog);
    if(!resolved.error.empty())return {};
    return resolved.type;
  }catch(const ParseFailure &){return {};}catch(const CompilationAborted &){return {};}

}
} // namespace quesail::sql::compiler
