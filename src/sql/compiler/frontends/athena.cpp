#include "frontends.hpp"
#include "../sql_literal.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <limits>
#include <unordered_map>

namespace quesail::sql::compiler {

std::optional<Statement> AthenaParser::dialectStatement() {
  if (at("MSCK")) return repairTable();
  if (!eat("UNLOAD")) return {};
  auto unload = std::make_shared<BasicAthenaUnload<NamePart>>();
  unload->origin.begin = previous().range.begin;
  expect("(");
  Statement statement;
  statement.kind = StatementKind::AthenaUnload;
  statement.source = storeQuery(select(true, true));
  expect(")");
  expect("TO");
  if (current().kind != TokenKind::String) fail("Athena UNLOAD TO requires an S3 URI string literal");
  auto destination = take();
  unload->destinationOrigin = destination.range;
  unload->destination = std::move(destination.value);
  expect("WITH");
  unload->properties = trinoProperties(true);
  unload->origin.end = previous().range.end;
  statement.athenaUnload = std::move(unload);
  return statement;
}

bool AthenaParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table)
    return TrinoParser::createDialectDdl(statement, ddl);
  if (ddl.athenaTable || at("(")) {
    tableDefinition(ddl);
    return true;
  }
  if (!at("WITH") && !at("AS"))
    fail("expected Athena CREATE TABLE AS or a column definition list");
  if (ddl.ifNotExists || ddl.orReplace || ddl.temporary || ddl.unique || ddl.name.size() > 3)
    fail("invalid Athena CREATE TABLE AS modifier or table name");
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->keywords.assign(words.begin(), words.end());
    nameCompletionProbe_->keywordPunctuation = true;
  };
  auto native = std::make_shared<BasicTrinoDdl<NamePart, QualifiedName>>();
  offer({"WITH (", "AS"});
  if (eat("WITH")) native->properties = trinoProperties(true);
  expect("AS");
  offer({"SELECT", "WITH"});
  statement.source = storeQuery(select(false, true));
  offer({"WITH DATA", "WITH NO DATA"});
  if (eat("WITH")) {
    ddl.withNoData = eat("NO");
    expect("DATA");
    native->withData = !ddl.withNoData;
  }
  ddl.trino = std::move(native);
  return true;
}

namespace {

enum class TableType { Either, Hive, Iceberg };
enum class PropertyType { Text, Boolean, Int, Bigint, TextArray };
struct Rule {
  std::string_view name;
  PropertyType type;
  TableType table;
  bool engine3;

  constexpr Rule(std::string_view name, PropertyType type, TableType table = TableType::Either,
                 bool engine3 = false)
      : name(name), type(type), table(table), engine3(engine3) {}
};
constexpr std::array rules{
    Rule{"TABLE_TYPE", PropertyType::Text},
    Rule{"IS_EXTERNAL", PropertyType::Boolean},
    Rule{"LOCATION", PropertyType::Text, TableType::Iceberg},
    Rule{"EXTERNAL_LOCATION", PropertyType::Text, TableType::Hive},
    Rule{"FORMAT", PropertyType::Text},
    Rule{"FIELD_DELIMITER", PropertyType::Text, TableType::Hive},
    Rule{"PARTITIONED_BY", PropertyType::TextArray, TableType::Hive},
    Rule{"PARTITIONING", PropertyType::TextArray, TableType::Iceberg},
    Rule{"BUCKETED_BY", PropertyType::TextArray, TableType::Hive},
    Rule{"BUCKET_COUNT", PropertyType::Int, TableType::Hive},
    Rule{"WRITE_COMPRESSION", PropertyType::Text},
    Rule{"PARQUET_COMPRESSION", PropertyType::Text},
    Rule{"ORC_COMPRESSION", PropertyType::Text},
    Rule{"COMPRESSION_LEVEL", PropertyType::Int, TableType::Either, true},
    Rule{"OPTIMIZE_REWRITE_MIN_DATA_FILE_SIZE_BYTES", PropertyType::Bigint, TableType::Iceberg},
    Rule{"OPTIMIZE_REWRITE_MAX_DATA_FILE_SIZE_BYTES", PropertyType::Bigint, TableType::Iceberg},
    Rule{"OPTIMIZE_REWRITE_DATA_FILE_THRESHOLD", PropertyType::Int, TableType::Iceberg},
    Rule{"OPTIMIZE_REWRITE_DELETE_FILE_THRESHOLD", PropertyType::Int, TableType::Iceberg},
    Rule{"VACUUM_MIN_SNAPSHOTS_TO_KEEP", PropertyType::Int, TableType::Iceberg, true},
    Rule{"VACUUM_MAX_SNAPSHOT_AGE_SECONDS", PropertyType::Bigint, TableType::Iceberg, true}
};

struct AthenaProperty {
  const BasicTrinoProperty<std::string> *syntax = nullptr;
  const ModelExpression *value = nullptr;
};
using PropertyIndex = std::unordered_map<std::string, AthenaProperty>;

PropertyIndex indexProperties(Compilation &c, const ModelStatement &query,
                              const std::vector<BasicTrinoProperty<std::string>> &entries) {
  PropertyIndex result;
  for (const auto &property : entries) {
    checkStop(c);
    result.emplace(asciiUpper(property.name), AthenaProperty{
        &property, property.value ? &query.expressions.at(property.value) : nullptr});
  }
  return result;
}

AthenaProperty findProperty(const PropertyIndex &properties, std::string_view name) {
  const auto found = properties.find(std::string(name));
  return found == properties.end() ? AthenaProperty{} : found->second;
}

std::optional<std::int64_t> integralProperty(const ModelStatement &query, const ModelExpression &entry) {
  const ModelExpression *number = &entry;
  bool negative = false;
  if (entry.kind == ExprKind::Unary && (entry.value == "-" || entry.value == "+") && entry.operands.size() == 1) {
    number = &query.expressions.at(entry.operands.front());
    negative = entry.value == "-";
  }
  if (number->kind != ExprKind::Number) return {};
  std::uint64_t magnitude = 0;
  const auto begin = number->value.data();
  const auto end = begin + number->value.size();
  const auto parsed = std::from_chars(begin, end, magnitude);
  const auto max = std::uint64_t{std::numeric_limits<std::int64_t>::max()};
  if (parsed.ec != std::errc{} || parsed.ptr != end || magnitude > max + negative) return {};
  if (magnitude > max) return std::numeric_limits<std::int64_t>::min();
  const auto value = static_cast<std::int64_t>(magnitude);
  return negative ? -value : value;
}

bool couldHaveType(const ModelExpression &value, PropertyType required) {
  switch (value.kind) {
  case ExprKind::String: return required == PropertyType::Text;
  case ExprKind::Boolean: return required == PropertyType::Boolean;
  case ExprKind::Number: return required == PropertyType::Int || required == PropertyType::Bigint;
  case ExprKind::ArrayConstructor: return required == PropertyType::TextArray;
  case ExprKind::Null: return false;
  default: return true; // Constant expressions can be resolved by the service.
  }
}

std::string_view withoutSpaces(std::string_view value) {
  const auto begin = value.find_first_not_of(" \t\r\n");
  if (begin == value.npos) return {};
  return value.substr(begin, value.find_last_not_of(" \t\r\n") - begin + 1);
}

struct PartitionTransform {
  std::string_view function, column;
};

std::optional<PartitionTransform> partitionTransform(std::string_view spelling) {
  const auto open = spelling.find('(');
  if (open == spelling.npos) {
    const auto name = withoutSpaces(spelling);
    if (!name.empty() && name.find_first_of("),") == name.npos) return PartitionTransform{{}, name};
    return {};
  }
  const auto function = withoutSpaces(spelling.substr(0, open));
  auto arguments = withoutSpaces(spelling.substr(open + 1));
  if (arguments.empty() || arguments.back() != ')') return {};
  arguments = withoutSpaces(arguments.substr(0, arguments.size() - 1));
  const auto comma = arguments.find(',');
  const auto column = withoutSpaces(arguments.substr(0, comma));
  if (column.empty() || column.find_first_of("()") != column.npos) return {};
  const auto name = asciiUpper(function);
  if (name == "YEAR" || name == "MONTH" || name == "DAY" || name == "HOUR")
    return comma == arguments.npos ? std::optional<PartitionTransform>{{function, column}} : std::nullopt;
  if (name == "BUCKET" || name == "TRUNCATE") {
    if (comma == arguments.npos) return {};
    const auto width = withoutSpaces(arguments.substr(comma + 1));
    int value = 0;
    if (!width.empty()) {
      const auto end = width.data() + width.size();
      const auto parsed = std::from_chars(width.data(), end, value);
      if (parsed.ec == std::errc{} && parsed.ptr == end && value > 0)
        return PartitionTransform{function, column};
    }
  }
  return {};
}

} // namespace

bool athenaS3Location(std::string_view location) {
  if (location.substr(0, 5) != "s3://") return false;
  const auto slash = location.find('/', 5);
  const auto bucket = location.substr(5, slash == location.npos ? slash : slash - 5);
  return !bucket.empty() && bucket.find_first_of(" \t\r\n") == bucket.npos;
}

bool athenaManagedIcebergCatalog(std::string_view catalog) {
  return asciiUpper(catalog).rfind("S3TABLESCATALOG/", 0) == 0;
}

bool athenaIcebergTransformType(std::string_view function, const SqlType &type) {
  if (function.empty() || (type.family == TypeFamily::Unknown && !type.arrayDimensions && !type.structured))
    return true;
  if (type.arrayDimensions || type.structured) return false;
  const auto name = asciiUpper(function);
  if (name == "HOUR") return type.family == TypeFamily::Timestamp;
  if (name == "YEAR" || name == "MONTH" || name == "DAY")
    return type.family == TypeFamily::Date || type.family == TypeFamily::Timestamp;
  const bool numeric = type.family == TypeFamily::Integer || type.family == TypeFamily::Decimal ||
      type.family == TypeFamily::Numeric;
  if (name == "TRUNCATE") return numeric || valueCategory(type) == ValueType::String;
  return numeric || type.family == TypeFamily::Date || type.family == TypeFamily::Timestamp ||
      valueCategory(type) == ValueType::String || valueCategory(type) == ValueType::Binary;
}

void validateAthenaCtas(Compilation &c, const ModelStatement &query, const TableDefinition &output) {
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  const auto properties = indexProperties(c, query, query.ddl->trino->properties);
  const auto get = [&](std::string_view name) { return findProperty(properties, name); };
  const auto &target = query.ddl->name;
  const auto catalog = target.size() == 3 ? target.front() : query.context.database;
  const bool managedS3 = athenaManagedIcebergCatalog(catalog);
  const auto table = get("TABLE_TYPE");
  TableType tableType = managedS3 ? TableType::Iceberg : TableType::Hive;
  if (table.syntax) {
    tableType = TableType::Either;
    if (table.value && table.value->kind == ExprKind::String) {
      const auto value = asciiUpper(table.value->value);
      if (value == "HIVE") tableType = TableType::Hive;
      else if (value == "ICEBERG") tableType = TableType::Iceberg;
      else report(table.value->origin, "Athena CTAS table_type must be HIVE or ICEBERG");
    }
  }
  const auto location = get("LOCATION");
  const auto external = get("IS_EXTERNAL");
  if (managedS3) {
    if (tableType == TableType::Hive) report(table.syntax->origin, "Athena S3 Tables CTAS requires the Iceberg table type");
    if (location.syntax) report(location.syntax->origin, "Athena S3 Tables manages the CTAS location");
  }
  if (tableType == TableType::Iceberg) {
    if (!managedS3 && !location.syntax)
      report(query.origin, "Athena Iceberg CTAS requires a location");
    if ((!managedS3 && !external.syntax) || (external.value && external.value->kind == ExprKind::Boolean &&
                                             asciiUpper(external.value->value) == "TRUE"))
      report(external.syntax ? external.syntax->origin : query.origin, "Athena Iceberg CTAS requires is_external = false");
  }

  for (const auto &rule : rules) {
    const auto found = properties.find(std::string(rule.name));
    if (found == properties.end()) continue;
    const auto &property = found->second;
    const auto &syntax = *property.syntax;
    const auto &version = c.options.nativeProductVersion;
    if (rule.engine3 && version && !version->couldMeet(3, 0))
      c.report(DiagnosticCode::UnsupportedVersion, syntax.origin, "this Athena CTAS property requires engine version 3");
    if (tableType != TableType::Either && rule.table != TableType::Either && tableType != rule.table)
      report(syntax.origin, std::string(rule.name) +
          (rule.table == TableType::Hive ? " applies only to Athena Hive CTAS" : " applies only to Athena Iceberg CTAS"));
    if (!property.value || !couldHaveType(*property.value, rule.type)) {
      report(syntax.origin, "invalid value type for Athena CTAS property " + syntax.name);
      continue;
    }
    const auto &value = *property.value;
    if ((rule.type == PropertyType::Int || rule.type == PropertyType::Bigint) &&
        (value.kind == ExprKind::Number || value.kind == ExprKind::Unary)) {
      const auto number = integralProperty(query, value);
      const bool literal = value.kind == ExprKind::Number ||
          (value.operands.size() == 1 && query.expressions.at(value.operands.front()).kind == ExprKind::Number);
      if (literal && (!number || (rule.type == PropertyType::Int &&
          (*number > std::numeric_limits<std::int32_t>::max() || *number < std::numeric_limits<std::int32_t>::min()))))
        report(value.origin, "Athena CTAS property requires an integer in range");
      else if (number && rule.name == "COMPRESSION_LEVEL" && (*number < 1 || *number > 22))
        report(value.origin, "Athena ZSTD compression_level must be between 1 and 22");
      else if (number && (rule.name == "BUCKET_COUNT" || rule.name == "VACUUM_MIN_SNAPSHOTS_TO_KEEP") && *number <= 0)
        report(value.origin, "Athena CTAS property requires a positive integer");
    }
  }

  const auto format = get("FORMAT");
  std::string fileFormat = "PARQUET";
  if (format.syntax) {
    auto text = c.source.slice(format.syntax->origin);
    const bool lowercase = text.substr(0, 6) == "format" || text.substr(0, 8) == "\"format\"";
    if (!lowercase) report(format.syntax->origin, "Athena CTAS requires the property name format to be lowercase");
    if (format.value && format.value->kind == ExprKind::String) {
      fileFormat = asciiUpper(format.value->value);
      const bool common = fileFormat == "PARQUET" || fileFormat == "ORC" || fileFormat == "AVRO";
      if (!common && (tableType == TableType::Iceberg ||
          (fileFormat != "JSON" && fileFormat != "ION" && fileFormat != "TEXTFILE")))
        report(format.value->origin, "storage format is unsupported for this Athena CTAS table type");
    } else {
      fileFormat.clear();
    }
  }
  for (const auto property : {location, get("EXTERNAL_LOCATION")})
    if (property.value && property.value->kind == ExprKind::String && !athenaS3Location(property.value->value))
      report(property.value->origin, "Athena CTAS location must be an S3 URI");
  const auto delimiter = get("FIELD_DELIMITER");
  if (delimiter.value && delimiter.value->kind == ExprKind::String &&
      (utf8LiteralCharacters(delimiter.value->value) != 1 ||
       (!fileFormat.empty() && fileFormat != "TEXTFILE" && fileFormat != "CSV" && fileFormat != "TSV")))
    report(delimiter.value->origin, "Athena CTAS field_delimiter requires one character and a text format");
  const auto parquet = get("PARQUET_COMPRESSION").syntax;
  const auto orc = get("ORC_COMPRESSION").syntax;
  const auto generic = get("WRITE_COMPRESSION").syntax;
  if ((parquet && orc) || (generic && (parquet || orc)))
    report(query.origin, "Athena CTAS accepts only one compression property");
  if (!fileFormat.empty() && ((parquet && fileFormat != "PARQUET") || (orc && fileFormat != "ORC")))
    report(parquet && fileFormat != "PARQUET" ? parquet->origin : orc->origin,
           "Athena CTAS compression property does not match the storage format");

  if (const auto level = get("COMPRESSION_LEVEL"); level.syntax) {
    const auto codec = get(generic ? "WRITE_COMPRESSION" : parquet ? "PARQUET_COMPRESSION" : "ORC_COMPRESSION");
    if ((codec.value && codec.value->kind == ExprKind::String && asciiUpper(codec.value->value) != "ZSTD") ||
        (!codec.syntax && tableType == TableType::Hive && !fileFormat.empty()))
      report(level.syntax->origin, "Athena compression_level requires ZSTD compression");
  }

  const auto bucketed = get("BUCKETED_BY").syntax;
  const auto buckets = get("BUCKET_COUNT").syntax;
  if (bool(bucketed) != bool(buckets))
    report((bucketed ? bucketed : buckets)->origin, "Athena CTAS bucketing requires both bucketed_by and bucket_count");

  std::unordered_map<std::string, const ColumnDefinition *> columns;
  for (const auto &column : output.columns) {
    checkStop(c);
    if (column.name.empty()) {
      if (output.arityKnown) report(query.origin, "Athena CTAS requires named output columns");
    } else if (!columns.emplace(asciiUpper(column.name), &column).second) {
      c.report(DiagnosticCode::DuplicateAlias, query.origin, "duplicate Athena CTAS output column: " + column.name);
    }
  }
  const auto checkLayout = [&](const AthenaProperty &property, bool iceberg, bool ordered) {
    if (!property.value || property.value->kind != ExprKind::ArrayConstructor) return;
    const auto &elements = property.value->operands;
    std::unordered_set<std::string> seen;
    for (std::size_t i = 0; i < elements.size(); ++i) {
      checkStop(c);
      const auto &entry = query.expressions.at(elements[i]);
      if (entry.kind != ExprKind::String) {
        if (entry.kind == ExprKind::Number || entry.kind == ExprKind::Boolean || entry.kind == ExprKind::Null)
          report(entry.origin, "Athena CTAS partition and bucket lists require strings");
        continue;
      }
      const auto field = iceberg ? partitionTransform(entry.value) :
          std::optional<PartitionTransform>{{{}, entry.value}};
      if (!field || field->column.empty()) {
        report(entry.origin, "invalid Athena CTAS partition transform or column name");
        continue;
      }
      const auto name = asciiUpper(field->column);
      const auto key = iceberg ? asciiUpper(entry.value) : name;
      if (!seen.insert(key).second)
        c.report(DiagnosticCode::DuplicateAlias, entry.origin, "duplicate Athena CTAS partition or bucket entry");
      const auto found = columns.find(name);
      if (found == columns.end()) {
        if (output.complete)
          c.report(DiagnosticCode::UnknownColumn, entry.origin, "Athena CTAS layout refers to an unknown output column");
      } else if (found->second->sqlType && !athenaIcebergTransformType(field->function, *found->second->sqlType)) {
        report(entry.origin, "column type is incompatible with the Athena Iceberg partition transform");
      }
      if (ordered && output.complete) {
        if (elements.size() <= output.columns.size() &&
            asciiUpper(output.columns[output.columns.size() - elements.size() + i].name) == name) continue;
        report(entry.origin, "Athena CTAS partitioned_by columns must appear last, in the same order as the property");
      }
    }
  };
  checkLayout(get("PARTITIONED_BY"), false, true);
  checkLayout(get("BUCKETED_BY"), false, false);
  checkLayout(get("PARTITIONING"), true, false);
}

void validateAthenaUnload(Compilation &c, const ModelStatement &query, const TableDefinition &output) {
  const auto &unload = *query.athenaUnload;
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  if (!athenaS3Location(unload.destination))
    report(unload.destinationOrigin, "Athena UNLOAD destination must be an S3 URI");
  const auto properties = indexProperties(c, query, unload.properties);
  const auto get = [&](std::string_view name) { return findProperty(properties, name); };
  const std::array expected{
      Rule{"FORMAT", PropertyType::Text}, Rule{"COMPRESSION", PropertyType::Text},
      Rule{"COMPRESSION_LEVEL", PropertyType::Int}, Rule{"FIELD_DELIMITER", PropertyType::Text},
      Rule{"PARTITIONED_BY", PropertyType::TextArray}};
  for (const auto &rule : expected) {
    const auto property = get(rule.name);
    if (property.syntax && (!property.value || !couldHaveType(*property.value, rule.type)))
      report(property.syntax->origin, "invalid value type for Athena UNLOAD property " + property.syntax->name);
  }
  const auto format = get("FORMAT");
  std::string fileFormat;
  if (!format.syntax) report(unload.origin, "Athena UNLOAD requires a format property");
  if (format.value && format.value->kind == ExprKind::String) {
    fileFormat = asciiUpper(format.value->value);
    if (fileFormat != "ORC" && fileFormat != "PARQUET" && fileFormat != "AVRO" &&
        fileFormat != "JSON" && fileFormat != "TEXTFILE")
      report(format.value->origin, "Athena UNLOAD format must be ORC, PARQUET, AVRO, JSON or TEXTFILE");
  }
  const auto compression = get("COMPRESSION");
  if (compression.syntax && fileFormat == "AVRO")
    report(compression.syntax->origin, "Athena UNLOAD does not accept compression for AVRO output");
  if (const auto level = get("COMPRESSION_LEVEL"); level.syntax) {
    const auto &version = c.options.nativeProductVersion;
    if (version && !version->couldMeet(3, 0))
      c.report(DiagnosticCode::UnsupportedVersion, level.syntax->origin, "Athena UNLOAD compression_level requires engine version 3");
    if (!compression.syntax || (compression.value && compression.value->kind == ExprKind::String &&
                                 asciiUpper(compression.value->value) != "ZSTD"))
      report(level.syntax->origin, "Athena UNLOAD compression_level requires ZSTD compression");
    if (level.value && (level.value->kind == ExprKind::Number || (level.value->kind == ExprKind::Unary &&
        level.value->operands.size() == 1 && query.expressions.at(level.value->operands.front()).kind == ExprKind::Number))) {
      const auto value = integralProperty(query, *level.value);
      if (!value || *value < 1 || *value > 22)
        report(level.value->origin, "Athena ZSTD compression_level must be between 1 and 22");
    }
  }
  const auto delimiter = get("FIELD_DELIMITER");
  if (delimiter.value && delimiter.value->kind == ExprKind::String &&
      (utf8LiteralCharacters(delimiter.value->value) != 1 || (!fileFormat.empty() && fileFormat != "TEXTFILE")))
    report(delimiter.value->origin, "Athena UNLOAD field_delimiter requires one character and TEXTFILE output");

  const auto partitions = get("PARTITIONED_BY");
  if (!partitions.value || partitions.value->kind != ExprKind::ArrayConstructor) return;
  const auto &elements = partitions.value->operands;
  std::unordered_set<std::string> seen;
  std::unordered_set<std::string> names;
  for (const auto &column : output.columns) {
    checkStop(c);
    if (!column.name.empty()) names.insert(asciiUpper(column.name));
  }
  for (std::size_t i = 0; i < elements.size(); ++i) {
    checkStop(c);
    const auto &entry = query.expressions.at(elements[i]);
    if (entry.kind != ExprKind::String) {
      if (entry.kind == ExprKind::Number || entry.kind == ExprKind::Boolean || entry.kind == ExprKind::Null)
        report(entry.origin, "Athena UNLOAD partitioned_by requires an array of strings");
      continue;
    }
    const auto name = asciiUpper(entry.value);
    if (!seen.insert(name).second)
      c.report(DiagnosticCode::DuplicateAlias, entry.origin, "duplicate Athena UNLOAD partition column");
    if (!names.count(name)) {
      if (output.complete)
        c.report(DiagnosticCode::UnknownColumn, entry.origin, "Athena UNLOAD partitioned_by refers to an unknown output column");
    } else if (output.arityKnown && (elements.size() > output.columns.size() ||
               asciiUpper(output.columns[output.columns.size() - elements.size() + i].name) != name)) {
      report(entry.origin, "Athena UNLOAD partitioned_by columns must appear last, in the same order as the property");
    }
  }
}

} // namespace quesail::sql::compiler
