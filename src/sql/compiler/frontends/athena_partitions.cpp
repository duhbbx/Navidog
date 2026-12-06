#include "frontends.hpp"

#include <charconv>
#include <unordered_map>

namespace navidog::sql::compiler {

bool AthenaParser::alterDialectDdl(Statement &statement, DdlSyntax &ddl) {
  const bool add = at("ADD");
  const bool drop = at("DROP");
  const bool guarded = at("IF", 1);
  const std::size_t partitionOffset = guarded ? (add ? 4 : 3) : 1;
  if (ddl.object != ObjectKind::Table || (!add && !drop) || !at("PARTITION", partitionOffset))
    return TrinoParser::alterDialectDdl(statement, ddl);
  if (ddl.name.size() > 2) fail("Athena Hive partition maintenance allows one database qualifier");
  auto change = std::make_shared<BasicAthenaPartitionChange<NamePart>>();
  change->origin.begin = take().range.begin;
  change->action = add ? AthenaPartitionAction::Add : AthenaPartitionAction::Drop;
  change->guarded = eat("IF");
  if (change->guarded) {
    if (add) expect("NOT");
    expect("EXISTS");
  }
  do {
    syntaxNode();
    if (change->partitions.size() >= context_.options.limits.columnsPerQuery)
      fail("Athena partition count limit exceeded", DiagnosticCode::ResourceLimit);
    auto &partition = change->partitions.emplace_back();
    partition.origin.begin = current().range.begin;
    expect("PARTITION");
    expect("(");
    do {
      syntaxNode();
      if (partition.keys.size() >= context_.options.limits.columnsPerQuery)
        fail("Athena partition key limit exceeded", DiagnosticCode::ResourceLimit);
      auto column = namePart();
      expect("=");
      const auto value = expression();
      const SourceRange origin{column.range.begin, previous().range.end};
      partition.keys.push_back({std::move(column), value, origin});
    } while (eat(","));
    expect(")");
    if (add && eat("LOCATION")) {
      auto location = hiveText();
      partition.location = std::move(location.value);
      partition.locationOrigin = location.range;
    }
    partition.origin.end = previous().range.end;
  } while (eat(",") || (add && at("PARTITION")));
  if (drop && at("LOCATION")) fail("Athena DROP PARTITION does not take LOCATION");
  if (drop && at("PARTITION")) fail("expected a comma between Athena DROP PARTITION specifications");
  change->origin.end = previous().range.end;
  ddl.athenaPartitionChange = std::move(change);
  return true;
}

Statement AthenaParser::repairTable() {
  auto change = std::make_shared<BasicAthenaPartitionChange<NamePart>>();
  change->action = AthenaPartitionAction::Repair;
  change->origin.begin = current().range.begin;
  expect("MSCK");
  expect("REPAIR");
  expect("TABLE");
  Statement statement;
  statement.kind = StatementKind::AthenaRepairTable;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Table;
  ddl.name = referencedName(NameCompletionKind::Table);
  if (ddl.name.size() > 2) fail("Athena MSCK REPAIR TABLE allows one database qualifier");
  change->origin.end = previous().range.end;
  ddl.athenaPartitionChange = std::move(change);
  return statement;
}

std::shared_ptr<const AthenaCatalogLayout> athenaCatalogLayout(const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  auto layout = std::make_shared<AthenaCatalogLayout>();
  if (ddl.athenaTable) {
    layout->iceberg = !ddl.athenaTable->external;
    for (const auto &partition : ddl.athenaTable->partitions)
      layout->partitionColumns.push_back(partition.column);
    return layout;
  }
  if (!ddl.trino || !query.source) return {};
  const auto &catalog = ddl.name.size() == 3 ? ddl.name.front() : query.context.database;
  layout->iceberg = athenaManagedIcebergCatalog(catalog);
  const ModelExpression *partitions = nullptr;
  for (const auto &property : ddl.trino->properties) {
    const auto key = asciiUpper(property.name);
    if (key == "TABLE_TYPE") {
      if (!property.value) return {};
      const auto &type = query.expressions.at(property.value);
      if (type.kind != ExprKind::String) return {};
      layout->iceberg = asciiUpper(type.value) == "ICEBERG";
    } else if (key == "PARTITIONED_BY" && property.value) {
      partitions = &query.expressions.at(property.value);
    }
  }
  if (!layout->iceberg && partitions) {
    if (partitions->kind != ExprKind::ArrayConstructor) return {};
    for (const auto id : partitions->operands) {
      const auto &field = query.expressions.at(id);
      if (field.kind != ExprKind::String) return {};
      layout->partitionColumns.push_back(field.value);
    }
  }
  return layout;
}

namespace {

bool partitionLiteral(const ModelStatement &query, const ModelExpression &value) {
  switch (value.kind) {
  case ExprKind::String: case ExprKind::Number: case ExprKind::Boolean: case ExprKind::TypedLiteral:
  case ExprKind::Null:
    return true;
  case ExprKind::Unary:
    return (value.value == "+" || value.value == "-") && value.operands.size() == 1 &&
        query.expressions.at(value.operands.front()).kind == ExprKind::Number;
  default:
    return false;
  }
}

bool integralPartitionText(std::string_view text) {
  if (!text.empty() && text.front() == '+') text.remove_prefix(1);
  if (text.empty()) return false;
  std::int64_t number = 0;
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, number);
  return result.ec == std::errc{} && result.ptr == end;
}

} // namespace

void validateAthenaPartitionChange(Compilation &c, const ModelStatement &query, const CatalogSnapshot *catalog) {
  const auto &ddl = *query.ddl;
  const auto &change = *ddl.athenaPartitionChange;
  const auto report = [&](SourceRange range, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  const auto relation = catalog ? catalog->findTable(query.context, ddl.name) : std::nullopt;
  if (!relation && catalog && catalog->tableLookupComplete(query.context, ddl.name))
    c.report(DiagnosticCode::UnknownTable, change.origin, "unknown Athena partition maintenance table: " + ddl.name.back());
  if (relation && relation->kindKnown && relation->kind != ObjectKind::Table)
    report(change.origin, "Athena partition maintenance requires a table");
  const auto layout = relation ? relation->athenaLayout : nullptr;
  std::unordered_map<std::string, const SqlType *> keys;
  const bool knownPartitioned = layout && !layout->iceberg && !layout->partitionColumns.empty();
  if (layout && layout->iceberg) {
    report(change.origin, "legacy Hive partition maintenance is unavailable on Athena Iceberg tables");
  } else if (layout && !knownPartitioned) {
    report(change.origin, "Athena partition maintenance requires a partitioned table");
  } else if (knownPartitioned) {
    for (const auto &name : layout->partitionColumns) keys.emplace(asciiUpper(name), nullptr);
    for (const auto &column : relation->columns)
      if (auto key = keys.find(asciiUpper(column.name)); key != keys.end()) key->second = column.sqlType.get();
  }
  for (const auto &partition : change.partitions) {
    checkStop(c);
    if (partition.location && !athenaS3Location(*partition.location))
      report(partition.locationOrigin, "Athena partition LOCATION must be an S3 URI");
    std::unordered_map<std::string, const BasicAthenaPartitionChange<std::string>::Key *> values;
    for (const auto &key : partition.keys) {
      checkStop(c);
      const auto &value = query.expressions.at(key.value);
      if (!partitionLiteral(query, value)) report(value.origin, "Athena partition values must be scalar literals");
      values[asciiUpper(key.column)] = &key;
    }
    if (!knownPartitioned) continue;
    std::size_t bound = 0;
    for (const auto &key : partition.keys) {
      const auto name = asciiUpper(key.column);
      if (values.at(name) != &key) continue;
      const auto type = keys.find(name);
      if (type == keys.end()) {
        c.report(DiagnosticCode::UnknownColumn, key.origin, "unknown Athena partition column: " + key.column);
        continue;
      }
      ++bound;
      const auto &value = query.expressions.at(key.value);
      if (type->second && type->second->family == TypeFamily::Integer && value.kind == ExprKind::String &&
          !integralPartitionText(value.value))
        report(value.origin, "partition value cannot be converted to the Athena integer partition type");
    }
    if (change.action == AthenaPartitionAction::Add && bound != keys.size())
      report(partition.origin, "Athena ADD PARTITION requires a value for every partition column");
  }
}

} // namespace navidog::sql::compiler
