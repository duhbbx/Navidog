#include "mysql_ndb.hpp"
#include "parser.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <unordered_map>
#include <unordered_set>
#include <utility>

namespace quesail::sql::compiler {
bool mysqlNdbEngine(std::string_view name) {
  const auto engine = asciiUpper(name);
  return engine == "NDB" || engine == "NDBCLUSTER";
}

std::string_view mySqlNdbStorageOptionName(MySqlNdbStorageOption kind) {
  switch (kind) {
  case MySqlNdbStorageOption::InitialSize: return "INITIAL_SIZE";
  case MySqlNdbStorageOption::UndoBufferSize: return "UNDO_BUFFER_SIZE";
  case MySqlNdbStorageOption::RedoBufferSize: return "REDO_BUFFER_SIZE";
  case MySqlNdbStorageOption::ExtentSize: return "EXTENT_SIZE";
  case MySqlNdbStorageOption::NodeGroup: return "NODEGROUP";
  }
  return {};
}

std::string_view mySqlNdbStorageMediumName(MySqlNdbStorageMedium medium) {
  switch (medium) {
  case MySqlNdbStorageMedium::Default: return "DEFAULT";
  case MySqlNdbStorageMedium::Disk: return "DISK";
  case MySqlNdbStorageMedium::Memory: return "MEMORY";
  }
  return {};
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
  bool bit = false, virtualGenerated = false, explicitDisk = false;
  std::optional<std::uint64_t> width;
};

KeyColumn indexColumn(const Column &column) {
  const auto type = typeName(column);
  const bool disk = column.mysqlNdbStorage && column.mysqlNdbStorage->medium == MySqlNdbStorageMedium::Disk;
  return {type == "BIT", column.generated && !column.stored, disk,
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
  return {column.mysqlNdbBit, column.mysqlNdbVirtual, column.mysqlNdbExplicitDisk, width};
}

void validateIndexColumn(Compilation &c, SourceRange origin, KeyColumn column) {
  if (column.explicitDisk)
    c.report(DiagnosticCode::InvalidQueryShape, origin, "NDB cannot index a column explicitly declared STORAGE DISK");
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
  const bool tablespace = ddl.mysqlNdbStorage && ddl.mysqlNdbStorage->tablespace.has_value();
  if (!tablespace && ddl.mysqlNdbStorage && ddl.mysqlNdbStorage->storage &&
      ddl.mysqlNdbStorage->storage->medium == MySqlNdbStorageMedium::Disk)
    report(ddl.mysqlNdbStorage->storage->origin, "NDB table STORAGE DISK requires a TABLESPACE");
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
    if (!tablespace && column.mysqlNdbStorage && column.mysqlNdbStorage->medium == MySqlNdbStorageMedium::Disk)
      report(column.mysqlNdbStorage->origin, "NDB column STORAGE DISK requires a table TABLESPACE");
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

const MySqlNdbDiskCatalog::State *MySqlNdbDiskCatalog::lookup(std::string_view name) const {
  for (const auto *layer = this; layer; layer = layer->parent_)
    if (const auto found = layer->objects_.find(name); found != layer->objects_.end()) return &found->second;
  return nullptr;
}

std::optional<bool> MySqlNdbDiskCatalog::isTablespace(std::string_view name) const {
  if (const auto *state = lookup(name))
    return state->has_value() && state->value().kind == MySqlNdbStorageObject::Tablespace;
  return {};
}

std::vector<std::string> MySqlNdbDiskCatalog::children(std::string_view owner) const {
  std::vector<std::string> result;
  for (const auto *layer = this; layer; layer = layer->parent_)
    for (const auto &[name, entry] : layer->objects_)
      if (entry && entry->owner == owner && lookup(name) == &entry) result.push_back(name);
  return result;
}

std::optional<Diagnostic> MySqlNdbDiskCatalog::observe(const ModelStatement &statement) {
  using Object = MySqlNdbStorageObject;
  using Option = MySqlNdbStorageOption;
  const auto &command = *statement.mysqlNdbDisk;
  const bool group = command.object == Object::LogfileGroup;
  const auto invalid = [](SourceRange origin, std::string message) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, origin, std::move(message)};
  };
  for (const auto &parameter : command.parameters) {
    if (parameter.kind == Option::UndoBufferSize && parameter.value > 600ull * 1024 * 1024)
      return invalid(parameter.origin, "NDB UNDO_BUFFER_SIZE exceeds 600 MiB");
  }
  const auto *existing = lookup(command.name);
  if (command.operation != StatementKind::Create && existing &&
      (!*existing || existing->value().kind != command.object))
    return invalid(command.nameOrigin, "NDB Disk Data object does not exist: " + command.name);
  if (command.operation == StatementKind::Drop) {
    const auto owned = children(command.name);
    for (const auto &name : owned) {
      const auto &entry = lookup(name)->value();
      if (!group || entry.kind == Object::Tablespace)
        return invalid(command.nameOrigin, "remove dependent NDB Disk Data object first: " + name);
    }
    for (const auto &name : owned) objects_.insert_or_assign(name, std::nullopt);
    objects_.insert_or_assign(command.name, std::nullopt);
    return {};
  }

  if (!command.file) return invalid(statement.origin, "NDB Disk Data operation requires a file");
  const auto &file = *command.file;
  const auto *fileEntry = lookup(file);
  const auto fileKind = group ? Object::UndoFile : Object::DataFile;
  if (command.dropFile) {
    if (fileEntry && (!*fileEntry || fileEntry->value().kind != fileKind || fileEntry->value().owner != command.name))
      return invalid(command.fileOrigin, "file does not belong to the NDB tablespace: " + file);
    if (!fileEntry && existing)
      return invalid(command.fileOrigin, "file does not belong to the NDB tablespace: " + file);
    objects_.insert_or_assign(file, std::nullopt);
    return {};
  }
  if ((fileEntry && *fileEntry) || file == command.name)
    return invalid(command.fileOrigin, "NDB Disk Data name already exists: " + file);
  if (command.operation == StatementKind::Create) {
    if (existing && *existing)
      return invalid(command.nameOrigin, "NDB Disk Data name already exists: " + command.name);
    if (group)
      for (const auto *layer = this; layer; layer = layer->parent_)
        for (const auto &[name, entry] : layer->objects_)
          if (entry && entry->kind == Object::LogfileGroup && lookup(name) == &entry)
            return invalid(command.nameOrigin, "NDB Cluster already has a log file group: " + name);
    if (command.logfileGroup)
      if (const auto *owner = lookup(*command.logfileGroup);
          *command.logfileGroup == command.name || *command.logfileGroup == file ||
          (owner && (!*owner || owner->value().kind != Object::LogfileGroup)))
        return invalid(command.logfileGroupOrigin, "NDB log file group does not exist: " + *command.logfileGroup);
    objects_.insert_or_assign(command.name, Entry{command.object, command.logfileGroup.value_or("")});
  }
  objects_.insert_or_assign(file, Entry{fileKind, command.name});
  return {};
}
} // namespace quesail::sql::compiler
