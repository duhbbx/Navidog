#include "mysql_ndb.hpp"
#include "parser.hpp"

#include <algorithm>
#include <charconv>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace navidog::sql::compiler {
bool mysqlNdbEngine(std::string_view name) {
  const auto engine = asciiUpper(name);
  return engine == "NDB" || engine == "NDBCLUSTER";
}

namespace {
using Column = BasicColumnSpec<std::string, std::vector<std::string>>;
using Constraint = BasicConstraint<std::string, std::vector<std::string>>;
std::string typeName(const Column &column) {
  return column.type.name.empty() ? std::string{} : asciiUpper(column.type.name.back());
}
bool blobColumn(const Column &column) {
  const auto type = typeName(column);
  return type == "BLOB" || type == "TINYBLOB" || type == "MEDIUMBLOB" || type == "LONGBLOB" ||
         type == "TEXT" || type == "TINYTEXT" || type == "MEDIUMTEXT" || type == "LONGTEXT";
}
std::optional<unsigned> unsignedInteger(std::string_view text) {
  unsigned value = 0;
  const auto end = text.data() + text.size();
  const auto result = std::from_chars(text.data(), end, value);
  if (result.ec != std::errc{} || result.ptr != end) return {};
  return value;
}
bool regularNamespace(std::string_view name) {
  return std::all_of(name.begin(), name.end(), [](unsigned char ch) {
    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') ||
           (ch >= '0' && ch <= '9') || ch == '_';
  });
}
bool sameKey(const std::vector<std::string> &left, const std::vector<std::string> &right) {
  return left.size() == right.size() && std::equal(left.begin(), left.end(), right.begin(),
      [](const auto &a, const auto &b) { return asciiUpper(a) == asciiUpper(b); });
}
} // namespace

void validateMySqlNdbDdl(Compilation &c, ModelStatement &query, const CatalogSnapshot &catalog) {
  if (!query.ddl || !query.ddl->mysqlNdbTable || query.kind != StatementKind::Create) return;
  auto &ddl = *query.ddl;
  const auto report = [&](SourceRange origin, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  if (ddl.temporary) report(query.origin, "the NDB storage engine does not support temporary tables");
  if (!ddl.name.empty()) {
    const auto &schema = ddl.name.size() > 1 ? ddl.name[ddl.name.size() - 2] : query.context.database;
    if (regularNamespace(schema) && regularNamespace(ddl.name.back()) && schema.size() + ddl.name.back().size() > 122)
      report(query.origin, "NDB database and table names together may occupy at most 122 characters");
  }
  std::unordered_map<std::string, const Column *> columns;
  std::vector<std::string> primary;
  std::unordered_set<std::string> indexed;
  bool hasBlob = false;
  std::size_t physicalColumns = 0;
  const auto rememberKey = [&](const Constraint &constraint) {
    if (constraint.kind != ConstraintKind::PrimaryKey && constraint.kind != ConstraintKind::Unique) return;
    for (const auto &column : constraint.columns) indexed.insert(asciiUpper(column));
    if (constraint.kind == ConstraintKind::PrimaryKey) primary = constraint.columns;
  };
  for (const auto &column : ddl.definitions) {
    checkStop(c);
    columns.emplace(asciiUpper(column.name), &column);
    hasBlob |= blobColumn(column);
    physicalColumns += !column.generated || column.stored;
    if (column.defaultParenthesized)
      report(query.expressions.at(column.defaultValue).origin, "NDB supports literal column defaults, but not DEFAULT expressions");
    for (const auto &constraint : column.constraints) rememberKey(constraint);
  }
  if (physicalColumns > 512) report(query.origin, "NDB tables support at most 512 stored attributes");
  for (const auto &constraint : ddl.constraints) rememberKey(constraint);

  const auto validateKeyColumn = [&](const Column &column, SourceRange origin) {
    if (column.generated && !column.stored)
      report(origin, "NDB does not support indexes on virtual generated columns");
    if (typeName(column) == "BIT") report(origin, "NDB does not support BIT columns in indexes");
  };
  const auto validateConstraint = [&](const Constraint &constraint) {
    if (constraint.kind == ConstraintKind::PrimaryKey || constraint.kind == ConstraintKind::Unique) {
      for (const auto &name : constraint.columns)
        if (const auto found = columns.find(asciiUpper(name)); found != columns.end())
          validateKeyColumn(*found->second, constraint.origin);
      return;
    }
    if (constraint.kind != ConstraintKind::ForeignKey) return;
    using Action = ReferenceAction;
    if (constraint.onDelete == Action::Cascade && hasBlob)
      report(constraint.origin, "NDB cannot cascade deletes to a child table with TEXT or BLOB columns");
    if (constraint.onUpdate == Action::Cascade) {
      const bool toPrimary = constraint.referencedTable == ddl.name
          ? !primary.empty() && sameKey(primary, constraint.referencedColumns)
          : [&] {
              const auto target = catalog.findTable(query.context, constraint.referencedTable);
              return target && !target->primaryKey.empty() && sameKey(target->primaryKey, constraint.referencedColumns);
            }();
      if (toPrimary) report(constraint.origin, "NDB cannot cascade an update of the referenced primary key");
    }
  };
  for (const auto &constraint : ddl.constraints) validateConstraint(constraint);
  for (const auto &column : ddl.definitions)
    for (const auto &constraint : column.constraints) validateConstraint(constraint);

  for (auto &index : ddl.tableIndexes) {
    if (index.mysqlSpecialIndex)
      report(index.mysqlSpecialIndex->origin, "NDB does not support FULLTEXT or SPATIAL indexes");
    for (auto &key : index.keys) {
      const auto &expression = query.expressions.at(key.expression);
      if (expression.kind != ExprKind::Name || expression.name.size() != 1) continue;
      const auto canonical = asciiUpper(expression.name.front());
      indexed.insert(canonical);
      const auto found = columns.find(canonical);
      if (found == columns.end()) continue;
      const auto &column = *found->second;
      validateKeyColumn(column, expression.origin);
      if (!key.prefixLength) continue;
      const auto &prefix = query.expressions.at(key.prefixLength);
      const auto length = unsignedInteger(prefix.value);
      const auto type = typeName(column);
      const bool sizedString = type == "CHAR" || type == "VARCHAR" || type == "BINARY" || type == "VARBINARY";
      const auto width = sizedString && !column.type.arguments.empty()
          ? unsignedInteger(column.type.arguments.front().value) : std::nullopt;
      if (index.unique || !length || !*length || (width && *length > *width))
        report(prefix.origin, "this prefix length is not allowed on an NDB index key");
      else key.mysqlNdbIgnoredPrefix = std::exchange(key.prefixLength, 0);
    }
  }
  bool seenAutoIncrement = false;
  for (const auto &column : ddl.definitions) {
    if (column.identity != IdentityKind::AutoIncrement) continue;
    if (std::exchange(seenAutoIncrement, true) || primary.empty() || !indexed.count(asciiUpper(column.name)))
      report(column.origin, "NDB requires an explicit primary key and one indexed AUTO_INCREMENT column");
  }
  if (const auto &partition = ddl.partition; partition && !partition->columns.empty()) {
    std::unordered_set<std::string> fields;
    for (const auto &name : primary) fields.insert(asciiUpper(name));
    if (std::any_of(partition->columns.begin(), partition->columns.end(),
                    [&](const auto &name) { return !fields.count(asciiUpper(name)); }))
      report(partition->origin, "every named NDB partition key column must belong to the explicit primary key");
  }
}
} // namespace navidog::sql::compiler
