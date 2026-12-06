#include "frontends.hpp"

#include <algorithm>
#include <unordered_map>
#include <unordered_set>

namespace navidog::sql::compiler {
namespace {
CqlIndexImplementation indexImplementation(std::string_view name) {
  if (name == "legacy_local_table") return CqlIndexImplementation::LocalTable;
  if (name == "sai" || name == "StorageAttachedIndex" ||
      name == "org.apache.cassandra.index.sai.StorageAttachedIndex")
    return CqlIndexImplementation::StorageAttached;
  return CqlIndexImplementation::Custom;
}

struct CollectionShape {
  bool known = false, collection = false, map = false, frozen = false;
};

CollectionShape collectionShape(const SqlType *type) {
  if (!type) return {};
  CollectionShape shape;
  shape.known = type->family != TypeFamily::Unknown || type->structured || type->arrayDimensions > 0;
  auto it = type->opaqueModifiers.rbegin(), end = type->opaqueModifiers.rend();
  if (it != end && *it == "FROZEN") {
    shape.frozen = true;
    ++it;
  }
  const bool sequence = it != end && (*it == "LIST" || *it == "SET");
  shape.map = !sequence && type->structured && type->structured->kind == StructuredTypeKind::Map;
  shape.collection = sequence || shape.map;
  if (type->arrayDimensions && !sequence) shape.known = false;
  return shape;
}
} // namespace

Statement CqlParser::indexStatement() {
  Statement statement;
  auto &ddl = statement.ddl.emplace();
  ddl.object = ObjectKind::Index;
  auto &index = ddl.cqlIndex.emplace();
  index.origin.begin = current().range.begin;
  if (eat("DROP")) {
    statement.kind = StatementKind::Drop;
    expect("INDEX");
    if (eat("IF")) {
      expect("EXISTS");
      ddl.ifExists = true;
    }
    ddl.name = qualifiedName();
    if (ddl.name.size() > 2) fail("CQL index names allow one keyspace qualifier");
    index.origin.end = previous().range.end;
    return statement;
  }
  expect("CREATE");
  statement.kind = StatementKind::Create;
  index.custom = eat("CUSTOM");
  expect("INDEX");
  ifNotExists(ddl);
  if (!at("ON")) ddl.name.push_back(namePart());
  expect("ON");
  ddl.indexedTable = referencedName(NameCompletionKind::Table);
  if (ddl.indexedTable.size() > 2) fail("CQL index tables allow one keyspace qualifier");
  expect("(");
  if (eat("(")) {
    if (context_.options.extension != SqlExtension::ScyllaDb)
      fail("only ScyllaDB supports local secondary index syntax");
    do {
      syntaxNode();
      noteTableColumn(ddl.indexedTable, {});
      index.localPartition.push_back(namePart());
    } while (eat(","));
    expect(")");
    expect(",");
  }
  do {
    syntaxNode();
    const auto begin = current().range.begin;
    auto selector = CqlIndexSelector::Column;
    if (at("(", 1)) {
      if (eat("KEYS")) selector = CqlIndexSelector::Keys;
      else if (eat("VALUES")) selector = CqlIndexSelector::Values;
      else if (eat("ENTRIES")) selector = CqlIndexSelector::Entries;
      else if (eat("FULL")) selector = CqlIndexSelector::Full;
    }
    if (selector != CqlIndexSelector::Column) expect("(");
    noteTableColumn(ddl.indexedTable, {});
    const auto field = namePart();
    if (selector != CqlIndexSelector::Column) expect(")");
    index.targets.push_back({field, selector, {begin, previous().range.end}});
    if (index.targets.size() >= context_.options.limits.columnsPerQuery && at(","))
      fail("CQL index target count exceeds the column limit", DiagnosticCode::ResourceLimit);
  } while (eat(","));
  expect(")");
  if (eat("USING")) {
    if (current().kind != TokenKind::String) fail("CQL index USING requires a class-name string");
    index.className = take().value;
    index.implementation = indexImplementation(*index.className);
  }
  if (eat("WITH")) {
    expect("OPTIONS");
    expect("=");
    index.options = keyspaceProperties();
    index.optionsSpecified = true;
  }
  index.origin.end = previous().range.end;
  return statement;
}

void validateCqlIndex(Compilation &c, const ModelStatement &query, const TableDefinition *table, const CatalogSnapshot *catalog) {
  const auto &ddl = *query.ddl;
  const auto &index = *ddl.cqlIndex;
  const auto dialect = c.options.extension;
  const auto version = c.options.nativeProductVersion;
  const bool scylla = dialect == SqlExtension::ScyllaDb;
  const bool cassandra5 = !scylla && (!version || version->couldMeet(5));
  const bool storageAttached = index.implementation == CqlIndexImplementation::StorageAttached;
  const auto error = [&](SourceRange where, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, where, std::move(message));
  };
  if (index.custom && !index.className)
    error(index.origin, "CQL CUSTOM INDEX requires a class name");
  else if (index.className && !index.custom &&
           (!cassandra5 || index.implementation == CqlIndexImplementation::Custom))
    error(index.origin, "CQL USING with this index class requires CREATE CUSTOM INDEX");
  else if (storageAttached && !cassandra5)
    c.report(DiagnosticCode::UnsupportedVersion, index.origin, "storage-attached indexes require Cassandra 5 or later");
  else if (scylla && index.custom && (!version || !version->couldMeet(2025, 4)))
    error(index.origin, "ScyllaDB 6.2 does not support custom index classes");
  if (index.optionsSpecified && !index.custom && !(storageAttached && cassandra5))
    error(index.origin, "CQL WITH OPTIONS requires a custom or storage-attached index");
  if (index.targets.size() > 1 && (!index.custom || storageAttached))
    error(index.origin, "this CQL index implementation supports only one target");

  if (storageAttached && cassandra5)
    for (const auto &option : index.options) {
      if (option.name != "case_sensitive" && option.name != "normalize" && option.name != "ascii") continue;
      const auto value = asciiUpper(option.value.value);
      if (value != "TRUE" && value != "FALSE")
        error(option.origin, "Cassandra SAI option " + option.name + " requires true or false");
    }

  if (!table) {
    if (catalog && catalog->tableLookupComplete(query.context, ddl.indexedTable))
      c.report(DiagnosticCode::UnknownTable, query.origin, "CQL index target table not found");
    return;
  }
  if (table->kindKnown && table->kind != ObjectKind::Table) {
    error(query.origin, "CQL indexes require a base table");
    return;
  }
  std::unordered_map<std::string_view, const ColumnDefinition *> columns;
  for (const auto &entry : table->columns) columns.emplace(entry.name, &entry);
  if (!index.localPartition.empty()) {
    for (const auto &entry : index.localPartition)
      if (table->complete && !columns.count(entry))
        c.report(DiagnosticCode::UnknownColumn, index.origin, "unknown ScyllaDB local-index partition column: " + entry);
    if (table->cqlPartitionKeyCount && *table->cqlPartitionKeyCount <= table->primaryKey.size() &&
        (index.localPartition.size() != *table->cqlPartitionKeyCount ||
         !std::equal(index.localPartition.begin(), index.localPartition.end(), table->primaryKey.begin())))
      error(index.origin, "ScyllaDB local index must use the complete partition key in declaration order");
  }
  std::unordered_set<std::string_view> seen;
  for (const auto &entry : index.targets) {
    checkStop(c);
    if (!seen.insert(entry.column).second)
      error(entry.origin, "duplicate CQL index target: " + entry.column);
    const auto found = columns.find(entry.column);
    if (found == columns.end()) {
      if (table->complete)
        c.report(DiagnosticCode::UnknownColumn, entry.origin, "unknown CQL index target column: " + entry.column);
      continue;
    }
    const auto &column = *found->second;
    const auto shape = collectionShape(column.sqlType.get());
    if (!index.localPartition.empty()) {
      if (std::find(index.localPartition.begin(), index.localPartition.end(), entry.column) != index.localPartition.end())
        error(entry.origin, "ScyllaDB local-index target cannot be a partition key column");
      else if (column.cqlStatic)
        error(entry.origin, "ScyllaDB local indexes cannot target a static column");
      else if (shape.collection)
        error(entry.origin, "ScyllaDB local indexes cannot target a collection");
    } else if (table->cqlPartitionKeyCount == 1 && !table->primaryKey.empty() &&
               entry.column == table->primaryKey.front()) {
      error(entry.origin, "CQL secondary index cannot target the only partition key column");
    }
    if (!shape.known) continue;
    using Selector = CqlIndexSelector;
    if (entry.selector == Selector::Full) {
      if (!shape.collection || !shape.frozen) error(entry.origin, "CQL FULL indexes require a frozen collection");
    } else if (shape.frozen && shape.collection) {
      error(entry.origin, "CQL frozen collections must use FULL for indexing");
    } else if ((entry.selector == Selector::Keys || entry.selector == Selector::Entries) && !shape.map) {
      error(entry.origin, "CQL KEYS and ENTRIES index selectors require a mutable MAP");
    } else if (entry.selector == Selector::Values && !shape.collection) {
      error(entry.origin, "CQL VALUES index selector requires a mutable collection");
    }
    if (storageAttached && entry.selector != Selector::Full) {
      const auto *analyzed = column.sqlType.get();
      if (shape.map && analyzed->structured->fields.size() == 2)
        analyzed = &analyzed->structured->fields[entry.selector == Selector::Keys ? 0 : 1];
      const auto family = analyzed->family;
      if (family == TypeFamily::Unknown || family == TypeFamily::Character ||
          family == TypeFamily::VarCharacter || family == TypeFamily::String) continue;
      for (const auto &option : index.options)
        if (option.name == "case_sensitive" || option.name == "normalize" || option.name == "ascii")
          error(option.origin, "Cassandra SAI text analysis options require a text index target");
    }
  }
}
} // namespace navidog::sql::compiler
