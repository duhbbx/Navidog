#include "mysql_ndb.hpp"
#include "parser.hpp"

#include <algorithm>
#include <array>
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
template<class ReadOption>
bool ndbCommentOptions(std::string_view comment, std::string_view introducer, ReadOption readOption) {
  const auto storage = asciiUpper(comment);
  const auto start = storage.find(introducer);
  if (start == std::string::npos) return true;
  auto options = std::string_view(storage).substr(start + introducer.size());
  options = options.substr(0, options.find(' '));
  if (options.empty()) return false;
  std::vector<std::string_view> seen;
  while (!options.empty()) {
    const auto comma = options.find(',');
    const auto option = options.substr(0, comma);
    const auto equals = option.find('=');
    const auto name = option.substr(0, equals);
    const auto value = equals == std::string_view::npos ? std::nullopt : std::optional{option.substr(equals + 1)};
    if (name.empty() || (value && value->empty()) ||
        std::find(seen.begin(), seen.end(), name) != seen.end() || !readOption(name, value)) return false;
    seen.push_back(name);
    if (comma == std::string_view::npos) break;
    options.remove_prefix(comma + 1);
  }
  return true;
}

bool ndbBoolean(std::optional<std::string_view> value, std::optional<bool> &result) {
  if (!value || *value == "1") result = true;
  else if (*value == "0") result = false;
  else return false;
  return true;
}

std::optional<MySqlNdbPartitionBalance> partitionBalance(std::string_view value) {
  using Balance = MySqlNdbPartitionBalance;
  constexpr std::array<std::pair<std::string_view, Balance>, 7> balances{{
      {"FOR_RP_BY_NODE", Balance::PrimaryByNode}, {"FOR_RA_BY_NODE", Balance::AnyByNode},
      {"FOR_RP_BY_LDM", Balance::PrimaryByLdm}, {"FOR_RA_BY_LDM", Balance::AnyByLdm},
      {"FOR_RA_BY_LDM_X_2", Balance::AnyByLdm2}, {"FOR_RA_BY_LDM_X_3", Balance::AnyByLdm3},
      {"FOR_RA_BY_LDM_X_4", Balance::AnyByLdm4}}};
  for (const auto &[name, strategy] : balances) if (name == value) return strategy;
  return {};
}

bool hasBlobParts(std::string_view type) {
  return type == "BLOB" || type == "MEDIUMBLOB" || type == "LONGBLOB" ||
         type == "TEXT" || type == "MEDIUMTEXT" || type == "LONGTEXT" || type == "JSON";
}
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
bool sizedIndexType(std::string_view type) {
  return type == "CHAR" || type == "VARCHAR" || type == "BINARY" || type == "VARBINARY";
}

struct KeyColumn {
  bool bit = false, virtualGenerated = false;
  std::optional<std::uint64_t> width;
};

KeyColumn indexColumn(const Column &column) {
  const auto type = typeName(column);
  return {type == "BIT", column.generated && !column.stored,
          sizedIndexType(type) && !column.type.arguments.empty()
              ? unsignedInteger(column.type.arguments.front().value) : std::nullopt};
}

KeyColumn indexColumn(const ColumnDefinition &column) {
  std::optional<std::uint64_t> width;
  if (column.sqlType) {
    using Family = TypeFamily;
    switch (column.sqlType->family) {
    case Family::Character: case Family::VarCharacter: case Family::Binary: case Family::VarBinary:
      width = column.sqlType->length;
      break;
    default: break;
    }
  }
  return {column.mysqlNdbBit, column.mysqlNdbVirtual, width};
}

void validateIndexColumn(Compilation &c, SourceRange origin, KeyColumn column) {
  if (column.virtualGenerated) c.report(DiagnosticCode::InvalidQueryShape, origin,
      "NDB does not support indexes on virtual generated columns");
  if (column.bit) c.report(DiagnosticCode::InvalidQueryShape, origin, "NDB does not support BIT columns in indexes");
}

template<class IndexKeys, class FindColumn>
void validateIndex(Compilation &c, const ModelStatement &query, IndexKeys &keys, bool unique,
                   const std::optional<BasicMySqlSpecialIndex<std::string>> &special, FindColumn findColumn) {
  if (special) c.report(DiagnosticCode::InvalidQueryShape, special->origin,
      "NDB does not support FULLTEXT or SPATIAL indexes");
  for (auto &key : keys) {
    checkStop(c);
    const auto &expression = query.expressions.at(key.expression);
    if (expression.kind != ExprKind::Name || expression.name.size() != 1) continue;
    const auto column = findColumn(asciiUpper(expression.name.front()));
    validateIndexColumn(c, expression.origin, column);
    if (!key.prefixLength) continue;
    const auto &prefix = query.expressions.at(key.prefixLength);
    const auto length = unsignedInteger(prefix.value);
    if (unique || !length || !*length || (column.width && *length > *column.width))
      c.report(DiagnosticCode::InvalidQueryShape, prefix.origin, "this prefix length is not allowed on an NDB index key");
    else key.mysqlNdbIgnoredPrefix = std::exchange(key.prefixLength, 0);
  }
}

void validateCatalogDdl(Compilation &c, ModelStatement &query, const CatalogSnapshot &catalog) {
  auto &ddl = *query.ddl;
  const bool createIndex = query.kind == StatementKind::Create && ddl.object == ObjectKind::Index;
  if (!createIndex && (query.kind != StatementKind::Alter || ddl.object != ObjectKind::Table)) return;
  const auto table = catalog.findTable(query.context, createIndex ? ddl.indexedTable : ddl.name);
  const bool ndb = ddl.engine.empty() ? table && table->mysqlNdbEngine == true : mysqlNdbEngine(ddl.engine);
  if (!ndb) return;

  const auto tableColumn = [&](const std::string &name) {
    if (table)
      if (const auto found = std::find_if(table->columns.begin(), table->columns.end(), [&](const auto &column) {
            return asciiUpper(column.name) == name;
          }); found != table->columns.end()) return indexColumn(*found);
    return KeyColumn{};
  };
  if (createIndex) {
    validateIndex(c, query, ddl.keys, ddl.unique, ddl.mysqlSpecialIndex, tableColumn);
    return;
  }

  if (!ddl.mysqlNdbTable) {
    auto [options, error] = readMySqlNdbTableOptions(ddl.tableComment, ddl.tableCommentOrigin,
        ddl.partition && ddl.partition->method != PartitionMethod::Key);
    if (error) c.report(DiagnosticCode::InvalidQueryShape, ddl.tableCommentOrigin, error);
    ddl.mysqlNdbTable = std::move(options);
    for (auto &action : ddl.actions) {
      if (!action.column || !action.column->comment) continue;
      auto &column = *action.column;
      auto [blob, problem] = readMySqlNdbBlobOptions(*column.comment, column.commentOrigin, typeName(column));
      if (problem) c.report(DiagnosticCode::InvalidQueryShape, column.commentOrigin, problem);
      column.mysqlNdbBlob = std::move(blob);
    }
  }
  if (table && table->sessionTemporary)
    c.report(DiagnosticCode::InvalidQueryShape, query.origin, "the NDB storage engine does not support temporary tables");
  if (ddl.partitionOperation && ddl.partitionOperation->kind == PartitionOperationKind::Drop)
    c.report(DiagnosticCode::InvalidQueryShape, ddl.partitionOperation->origin,
             "NDB does not support ALTER TABLE DROP PARTITION");

  std::unordered_map<std::string, KeyColumn> changedColumns;
  for (const auto &action : ddl.actions) {
    checkStop(c);
    if (action.column) {
      const auto traits = indexColumn(*action.column);
      changedColumns.insert_or_assign(asciiUpper(action.column->name), traits);
      for (const auto &constraint : action.column->constraints)
        if (constraint.kind == ConstraintKind::PrimaryKey || constraint.kind == ConstraintKind::Unique)
          validateIndexColumn(c, constraint.origin, traits);
    }
    const auto expression = action.column && action.column->defaultParenthesized
        ? action.column->defaultValue : action.defaultParenthesized ? action.value : 0;
    if (expression)
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(expression).origin,
               "NDB supports literal column defaults, but not DEFAULT expressions");
  }
  const auto findColumn = [&](const std::string &name) {
    const auto changed = changedColumns.find(name);
    return changed == changedColumns.end() ? tableColumn(name) : changed->second;
  };
  for (auto &action : ddl.actions) {
    if (action.index)
      validateIndex(c, query, action.index->keys, action.index->unique, action.index->mysqlSpecialIndex, findColumn);
    if (action.kind == AlterKind::AddConstraint && action.constraint &&
        (action.constraint->kind == ConstraintKind::PrimaryKey || action.constraint->kind == ConstraintKind::Unique))
      for (const auto &name : action.constraint->columns)
        validateIndexColumn(c, action.constraint->origin, findColumn(asciiUpper(name)));
  }
}
} // namespace

std::pair<std::shared_ptr<const MySqlNdbTableOptions>, const char *> readMySqlNdbTableOptions(
    const std::optional<std::string> &comment, SourceRange origin, bool deprecatedPartitioning) {
  auto table = std::make_shared<MySqlNdbTableOptions>();
  table->deprecatedPartitioning = deprecatedPartitioning;
  if (!comment) return {std::move(table), nullptr};
  table->origin = origin;
  const auto valid = ndbCommentOptions(*comment, "NDB_TABLE=", [&](auto name, auto value) {
    if (name == "NOLOGGING") return ndbBoolean(value, table->noLogging);
    if (name == "READ_BACKUP") return ndbBoolean(value, table->readBackup);
    if (name == "FULLY_REPLICATED") return ndbBoolean(value, table->fullyReplicated);
    if (name != "PARTITION_BALANCE" || !value) return false;
    // The engine issues a warning and uses its default for an unknown strategy.
    table->partitionBalance = partitionBalance(*value);
    return true;
  });
  if (!valid) return {std::move(table), "invalid NDB_TABLE options in table COMMENT"};
  if (table->fullyReplicated == true && table->readBackup == false)
    return {std::move(table), "fully replicated NDB tables require READ_BACKUP to be enabled"};
  return {std::move(table), nullptr};
}

std::pair<std::shared_ptr<const MySqlNdbBlobOptions>, const char *> readMySqlNdbBlobOptions(
    std::string_view comment, SourceRange origin, std::string_view spelling) {
  const auto type = asciiUpper(spelling);
  MySqlNdbBlobOptions blob;
  blob.origin = origin;
  const auto valid = ndbCommentOptions(comment, "NDB_COLUMN=", [&](auto name, auto value) {
    if (name == "MAX_BLOB_PART_SIZE") return ndbBoolean(value, blob.maximumPartSize);
    if (name != "BLOB_INLINE_SIZE" || !value) return false;
    auto bytes = hasBlobParts(type) ? unsignedInteger(*value).value_or(0) : 0;
    if (bytes > 29980) return false;
    blob.inlineBytes = bytes;
    return true;
  });
  if (!valid) return {nullptr, "invalid NDB_COLUMN options in column COMMENT"};
  if (type == "JSON") blob.maximumPartSize.reset();
  if (hasBlobParts(type) && (blob.inlineBytes || blob.maximumPartSize))
    return {std::make_shared<const MySqlNdbBlobOptions>(std::move(blob)), nullptr};
  return {nullptr, nullptr};
}

void validateMySqlNdbDdl(Compilation &c, ModelStatement &query, const CatalogSnapshot &catalog) {
  if (!query.ddl) return;
  if (query.kind != StatementKind::Create || !query.ddl->mysqlNdbTable) {
    validateCatalogDdl(c, query, catalog);
    return;
  }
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

  const auto validateConstraint = [&](const Constraint &constraint) {
    if (constraint.kind == ConstraintKind::PrimaryKey || constraint.kind == ConstraintKind::Unique) {
      for (const auto &name : constraint.columns)
        if (const auto found = columns.find(asciiUpper(name)); found != columns.end())
          validateIndexColumn(c, constraint.origin, indexColumn(*found->second));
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

  for (auto &index : ddl.tableIndexes)
    validateIndex(c, query, index.keys, index.unique, index.mysqlSpecialIndex, [&](const auto &name) {
      indexed.insert(name);
      const auto found = columns.find(name);
      return found == columns.end() ? KeyColumn{} : indexColumn(*found->second);
    });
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
