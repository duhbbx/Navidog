#include "frontends.hpp"
#include "../sql_literal.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <set>
#include <tuple>
#include <unordered_map>

namespace navidog::sql::compiler {
namespace {

AthenaTransformKind transformKind(std::string_view name) {
  if (name == "YEAR") return AthenaTransformKind::Year;
  if (name == "MONTH") return AthenaTransformKind::Month;
  if (name == "DAY") return AthenaTransformKind::Day;
  if (name == "HOUR") return AthenaTransformKind::Hour;
  if (name == "BUCKET") return AthenaTransformKind::Bucket;
  if (name == "TRUNCATE") return AthenaTransformKind::Truncate;
  return AthenaTransformKind::Identity;
}

std::string_view transformName(AthenaTransformKind transform) {
  switch (transform) {
  case AthenaTransformKind::Identity: return {};
  case AthenaTransformKind::Year: return "YEAR";
  case AthenaTransformKind::Month: return "MONTH";
  case AthenaTransformKind::Day: return "DAY";
  case AthenaTransformKind::Hour: return "HOUR";
  case AthenaTransformKind::Bucket: return "BUCKET";
  case AthenaTransformKind::Truncate: return "TRUNCATE";
  }
  return {};
}

} // namespace

void AthenaParser::tableStorePrefix(DdlSyntax &ddl) {
  if (!at("EXTERNAL") || !at("TABLE", 1)) return;
  auto table = std::make_shared<BasicAthenaTable<NamePart>>();
  table->external = true;
  table->origin.begin = take().range.begin;
  ddl.athenaTable = std::move(table);
}

bool AthenaParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (hiveTypeSyntax_) return warehouseAngleTypeArguments(type);
  return TrinoParser::specializedTypeArguments(type);
}

Token AthenaParser::hiveText() {
  if (current().kind != TokenKind::String)
    fail("expected a quoted Athena Hive DDL string");
  return take();
}

std::uint32_t AthenaParser::tableCount() {
  if (current().kind != TokenKind::Number)
    fail("expected an unsigned Athena table count");
  const std::string_view value = current().value;
  std::uint32_t count = 0;
  const auto end = value.data() + value.size();
  const auto parsed = std::from_chars(value.data(), end, count);
  if (parsed.ec != std::errc{} || parsed.ptr != end || count > std::uint32_t(std::numeric_limits<int>::max()))
    fail("Athena table count requires a valid 32-bit integer");
  take();
  return count;
}

std::vector<AthenaTextProperty> AthenaParser::textProperties() {
  expect("(");
  std::vector<AthenaTextProperty> properties;
  std::unordered_set<std::string> keys;
  do {
    if (properties.size() >= context_.options.limits.columnsPerQuery)
      fail("Athena table property limit exceeded", DiagnosticCode::ResourceLimit);
    syntaxNode();
    auto key = hiveText();
    if (!keys.insert(key.value).second) fail("duplicate Athena table property", DiagnosticCode::DuplicateAlias);
    expect("=");
    auto value = hiveText();
    properties.push_back({std::move(key.value), std::move(value.value), {key.range.begin, value.range.end}, value.range});
  } while (eat(","));
  expect(")");
  return properties;
}

void AthenaParser::tableDefinition(DdlSyntax &ddl) {
  auto table = ddl.athenaTable ? std::make_shared<BasicAthenaTable<NamePart>>(*ddl.athenaTable)
                              : std::make_shared<BasicAthenaTable<NamePart>>();
  const bool external = table->external;
  if (!external) table->origin.begin = current().range.begin;
  if (ddl.temporary || ddl.orReplace || ddl.unique || ddl.name.size() > (external ? 2u : 3u))
    fail("invalid modifier or name for Athena CREATE TABLE with columns");

  struct HiveTypes {
    bool &active;
    explicit HiveTypes(bool &value) : active(value) { active = true; }
    ~HiveTypes() { active = false; }
  } hiveTypes(hiveTypeSyntax_);
  const auto column = [&] {
    if (ddl.definitions.size() >= context_.options.limits.columnsPerQuery)
      fail("Athena table column limit exceeded", DiagnosticCode::ResourceLimit);
    syntaxNode();
    const auto begin = current().range.begin;
    auto &definition = ddl.definitions.emplace_back();
    definition.name = namePart();
    definition.type = typeSpec();
    if (eat("COMMENT")) definition.comment = hiveText().value;
    definition.origin = {begin, previous().range.end};
  };
  if (eat("(")) {
    do { column(); } while (eat(","));
    expect(")");
  }
  table->dataColumns = ddl.definitions.size();
  if (eat("COMMENT")) ddl.tableComment = hiveText().value;
  if (eat("PARTITIONED")) {
    expect("BY");
    expect("(");
    do {
      if (table->partitions.size() >= context_.options.limits.columnsPerQuery)
        fail("Athena table partition key limit exceeded", DiagnosticCode::ResourceLimit);
      syntaxNode();
      const auto begin = current().range.begin;
      using Partition = BasicAthenaTable<NamePart>::Partition;
      Partition entry;
      if (external) {
        column();
        entry.column = ddl.definitions.back().name;
      } else if (at("(", 1) && current().kind == TokenKind::Word) {
        entry.transform = transformKind(asciiUpper(take().value));
        if (entry.transform == AthenaTransformKind::Identity) fail("unknown Athena Iceberg partition transform");
        expect("(");
        if (entry.transform == AthenaTransformKind::Bucket || entry.transform == AthenaTransformKind::Truncate) {
          entry.width = tableCount();
          expect(",");
        }
        entry.column = namePart();
        expect(")");
      } else {
        entry.column = namePart();
      }
      entry.origin = {begin, previous().range.end};
      table->partitions.push_back(std::move(entry));
    } while (eat(","));
    expect(")");
  }
  if (external && eat("CLUSTERED")) {
    expect("BY");
    columnList(table->bucketColumns);
    expect("INTO");
    table->bucketCount = tableCount();
    expect("BUCKETS");
  }
  if (external && eat("ROW")) {
    expect("FORMAT");
    if (eat("DELIMITED")) {
      table->rowFormat = AthenaRowFormat::Delimited;
      const auto delimiter = [&](std::string label, std::size_t begin) {
        auto value = hiveText();
        table->delimiters.push_back({std::move(label), std::move(value.value), {begin, value.range.end}, value.range});
      };
      if (eat("FIELDS")) {
        const auto begin = previous().range.begin;
        expect("TERMINATED"); expect("BY");
        delimiter("fields", begin);
        if (eat("ESCAPED")) {
          const auto escape = previous().range.begin;
          expect("BY");
          delimiter("escape", escape);
        }
      }
      if (eat("COLLECTION")) {
        const auto begin = previous().range.begin;
        expect("ITEMS"); expect("TERMINATED"); expect("BY");
        delimiter("collection", begin);
      }
      if (eat("MAP")) {
        const auto begin = previous().range.begin;
        expect("KEYS"); expect("TERMINATED"); expect("BY");
        delimiter("mapKeys", begin);
      }
      if (eat("LINES")) {
        const auto begin = previous().range.begin;
        expect("TERMINATED"); expect("BY");
        delimiter("lines", begin);
      }
      if (eat("NULL")) {
        const auto begin = previous().range.begin;
        expect("DEFINED"); expect("AS");
        delimiter("null", begin);
      }
    } else {
      expect("SERDE");
      table->rowFormat = AthenaRowFormat::Serde;
      table->serde = hiveText().value;
      if (at("WITH") && at("SERDEPROPERTIES", 1)) {
        take();
        take();
        table->serdeProperties = textProperties();
      }
    }
  }
  if (external && eat("STORED")) {
    expect("AS");
    if (eat("INPUTFORMAT")) {
      table->storageFormat = "INPUTFORMAT";
      table->inputFormat = hiveText().value;
      expect("OUTPUTFORMAT");
      table->outputFormat = hiveText().value;
    } else {
      static constexpr std::string_view supported[]{"SEQUENCEFILE", "TEXTFILE", "RCFILE", "ORC", "PARQUET", "AVRO", "ION"};
      const auto format = asciiUpper(current().value);
      if (current().kind != TokenKind::Word || std::find(std::begin(supported), std::end(supported), format) == std::end(supported))
        fail("unknown Athena external table storage format");
      take();
      table->storageFormat = format;
    }
  }
  if (external && at("WITH") && at("SERDEPROPERTIES", 1)) {
    if (!table->serdeProperties.empty()) fail("duplicate Athena WITH SERDEPROPERTIES clause");
    take();
    take();
    table->serdeProperties = textProperties();
  }
  if (eat("LOCATION")) {
    auto location = hiveText();
    table->location = std::move(location.value);
    table->locationOrigin = location.range;
  }
  if (eat("TBLPROPERTIES")) table->tableProperties = textProperties();
  if (at("AS")) fail("Athena CREATE TABLE AS cannot use an external table header or declared columns");
  table->origin.end = previous().range.end;
  ddl.athenaTable = std::move(table);
}

void AthenaParser::validateDialectStatement(const Statement &statement) {
  const bool hiveDdl = statement.ddl && !statement.source &&
      (statement.ddl->object == ObjectKind::Table || statement.ddl->object == ObjectKind::Database ||
       statement.ddl->object == ObjectKind::Schema);
  if (hiveDdl) return;
  auto token = std::lower_bound(tokens_.begin(), tokens_.end(), statement.range.begin,
      [](const Token &entry, std::size_t offset) { return entry.range.begin < offset; });
  for (; token != tokens_.end() && token->range.begin < statement.range.end; ++token) {
    checkStop(context_);
    if (token->kind == TokenKind::Identifier && context_.source.slice(token->range).substr(0, 1) == "\x60") {
      context_.report(DiagnosticCode::ExpectedToken, token->range, "Athena queries require double quotes for quoted identifiers");
      throw ParseFailure{};
    }
  }
}

namespace {

void validateType(Compilation &c, const BasicTypeSpec<std::vector<std::string>> &type, std::size_t depth = 0) {
  checkStop(c);
  if (depth >= 32) return;
  const auto report = [&](SourceRange origin, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  if (type.structured) {
    const auto &shape = *type.structured;
    if (shape.kind == StructuredTypeKind::Map && !shape.fields.empty() &&
        (shape.fields.front().structured || shape.fields.front().arrayDimensions))
      report(shape.fields.front().origin, "Athena Hive MAP keys require primitive types");
    std::unordered_set<std::string> fields;
    for (const auto &field : shape.names)
      if (!field.empty() && !fields.insert(asciiUpper(field.front())).second)
        c.report(DiagnosticCode::DuplicateAlias, type.origin, "duplicate Athena Hive STRUCT field " + field.front());
    for (const auto &field : shape.fields) validateType(c, field, depth + 1);
    return;
  }
  static constexpr std::string_view types[]{"BOOLEAN","TINYINT","SMALLINT","INT","INTEGER","BIGINT","FLOAT",
      "DOUBLE","DECIMAL","CHAR","STRING","VARCHAR","BINARY","DATE","TIMESTAMP"};
  const auto name = type.name.size() == 1 ? asciiUpper(type.name.front()) : std::string{};
  const auto resolved = resolveDeclaredType(type, DialectProfile{Dialect::Trino, SqlExtension::Athena});
  if (std::find(std::begin(types), std::end(types), name) == std::end(types) ||
      (!type.nameQuoted.empty() && type.nameQuoted.front()))
    report(type.origin, "unsupported Athena Hive column type");
  else if (!resolved.error.empty())
    report(type.origin, resolved.error);
  else if (name == "TIMESTAMP" && (!type.arguments.empty() || !type.modifiers.empty()))
    report(type.origin, "Athena Hive column TIMESTAMP has implicit precision and no time zone clause");
  else if (name == "VARCHAR" && (!resolved.type.length || *resolved.type.length > 65535))
    report(type.origin, "Athena Hive VARCHAR requires a length from 1 to 65535");
  else if (name == "CHAR" && resolved.type.length && *resolved.type.length > 255)
    report(type.origin, "Athena Hive CHAR length cannot exceed 255");
  else if (name == "DECIMAL" && resolved.type.precision && *resolved.type.precision > 38)
    report(type.origin, "Athena Hive DECIMAL precision cannot exceed 38");
}

} // namespace

void validateAthenaTable(Compilation &c, const ModelDdl &ddl) {
  const auto &table = *ddl.athenaTable;
  const auto report = [&](SourceRange origin, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  const bool managed = ddl.name.size() == 3 && athenaManagedIcebergCatalog(ddl.name.front());
  const auto iceberg = std::find_if(table.tableProperties.begin(), table.tableProperties.end(), [](const auto &property) {
    return asciiUpper(property.key) == "TABLE_TYPE" && asciiUpper(property.value) == "ICEBERG";
  });
  if (table.external && iceberg != table.tableProperties.end())
    report(iceberg->origin, "Athena Iceberg tables use CREATE TABLE without EXTERNAL");
  if (!table.external && !managed && iceberg == table.tableProperties.end())
    report(table.origin, "Athena CREATE TABLE with columns requires EXTERNAL or the Iceberg table type");
  if (!table.external && !managed && !table.location)
    report(table.origin, "Athena Iceberg CREATE TABLE requires an S3 location");
  if (table.location && (managed || !athenaS3Location(*table.location)))
    report(table.locationOrigin, managed ? "S3 Tables manages the Athena table location"
                                        : "Athena table location must be an S3 URI");
  if (table.rowFormat == AthenaRowFormat::Delimited && table.storageFormat.value_or("TEXTFILE") != "TEXTFILE")
    report(table.origin, "Athena ROW FORMAT DELIMITED requires TEXTFILE storage");
  for (const auto &delimiter : table.delimiters)
    if (delimiter.key != "null" && utf8LiteralCharacters(delimiter.value) != 1)
      report(delimiter.valueOrigin, "Athena delimiter must be one character");

  std::unordered_map<std::string, const BasicColumnSpec<std::string, std::vector<std::string>> *> columns;
  for (const auto &column : ddl.definitions) {
    validateType(c, column.type);
    if (!columns.emplace(asciiUpper(column.name), &column).second)
      c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate Athena table column " + column.name);
  }
  std::unordered_set<std::string> seen;
  for (const auto &column : table.bucketColumns) {
    checkStop(c);
    const auto folded = asciiUpper(column);
    if (!seen.insert(folded).second)
      c.report(DiagnosticCode::DuplicateAlias, table.origin, "duplicate Athena table bucket column " + column);
    if (table.dataColumns && !columns.count(folded))
      c.report(DiagnosticCode::UnknownColumn, table.origin, "Athena bucket column is not declared: " + column);
  }
  if (table.external) return;
  std::set<std::tuple<std::string, AthenaTransformKind, std::optional<std::uint32_t>>> partitions;
  for (const auto &partition : table.partitions) {
    checkStop(c);
    const auto key = asciiUpper(partition.column);
    if (!partitions.emplace(key, partition.transform, partition.width).second)
      c.report(DiagnosticCode::DuplicateAlias, partition.origin, "duplicate Athena Iceberg partition transform");
    if (partition.width == 0) report(partition.origin, "Athena Iceberg bucket and truncate arguments must be positive");
    const auto column = columns.find(key);
    if (column == columns.end()) {
      c.report(DiagnosticCode::UnknownColumn, partition.origin, "Athena Iceberg partition column is not declared: " + partition.column);
    } else {
      const auto type = resolveDeclaredType(column->second->type, DialectProfile{Dialect::Trino, SqlExtension::Athena});
      if (!athenaIcebergTransformType(transformName(partition.transform), type.type))
        report(partition.origin, "column type is incompatible with the Athena Iceberg partition transform");
    }
  }
}

} // namespace navidog::sql::compiler
