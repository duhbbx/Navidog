#include "parser.hpp"
#include <algorithm>
#include <charconv>
#include <unordered_set>
#include <utility>

namespace quesail::sql::compiler {
std::optional<CatalogObjectDefinition> CatalogSnapshot::findSqlServerType(
    const NameResolutionContext &context, const std::vector<std::string> &name) const {
  if (context.dialect != Dialect::SQLServer || name.empty() || name.size() > 2 || !current()) return {};
  const auto types = listObjects(context, CatalogObjectKind::Type, 4096);
  const auto find = [&](std::string_view owner) -> const CatalogObjectDefinition * {
    for (const auto &entry : types)
      if (relationNameEquals(entry.database, context.database) &&
          relationNameEquals(entry.schema, owner) && relationNameEquals(entry.name, name.back()))
        return &entry;
    return nullptr;
  };
  const auto *match = name.size() == 2 ? find(name.front()) :
      context.schema.empty() ? find("dbo") : find(context.schema);
  if (!match && name.size() == 1 && !context.schema.empty()) match = find("dbo");
  return match ? std::optional{*match} : std::nullopt;
}
bool sqlServerSameTableType(const CatalogSnapshot *catalog, const TableDefinition &left,
                            const TableDefinition &right) {
  const auto same = [&](std::string_view a, std::string_view b) {
    return catalog ? catalog->relationNameEquals(a, b) : a == b;
  };
  return same(left.database, right.database) && same(left.schema, right.schema) && same(left.name, right.name);
}
const NameResolutionContext::LocalTable *sqlServerLocalTableBinding(
    const NameResolutionContext &context, std::string_view name) {
  if (!context.sqlServerTables) return nullptr;
  const NameResolutionContext::LocalTable *match = nullptr;
  bool ambiguous = false;
  const auto folded = asciiUpper(name);
  for (const auto &table : *context.sqlServerTables) {
    if (table.name() == name) return &table;
    if (context.sqlServerScalarCaseSensitive != true && asciiUpper(table.name()) == folded) {
      ambiguous |= bool(match);
      match = &table;
    }
  }
  return ambiguous ? nullptr : match;
}
std::shared_ptr<const TableDefinition> sqlServerLocalTable(const NameResolutionContext &context,
                                                         std::string_view name) {
  const auto *binding = sqlServerLocalTableBinding(context, name);
  return binding ? binding->definition : nullptr;
}
TableDefinition sqlServerTableShape(const ModelStatement &statement) {
  const auto &ddl = *statement.ddl;
  TableDefinition table;
  table.name = ddl.name.back();
  table.primaryKeyKnown = true;
  for (const auto &column : ddl.definitions) {
    auto field = declaredColumn(column, Dialect::SQLServer);
    if (column.generated) field.type = statement.expressions.at(column.generated).type;
    table.columns.push_back(std::move(field));
    for (const auto &constraint : column.constraints)
      if (constraint.kind == ConstraintKind::PrimaryKey) table.primaryKey.push_back(column.name);
  }
  for (const auto &constraint : ddl.constraints)
    if (constraint.kind == ConstraintKind::PrimaryKey) table.primaryKey = constraint.columns;
  for (auto &column : table.columns) {
    const bool primary = std::any_of(table.primaryKey.begin(), table.primaryKey.end(), [&](const auto &name) {
      return name == column.name || (statement.context.sqlServerScalarCaseSensitive == false &&
                                    asciiUpper(name) == asciiUpper(column.name));
    });
    if (primary) {
      column.nonNullKnown = true;
      auto type = std::make_shared<SqlType>(*column.sqlType);
      type->nullability = Nullability::NotNull;
      column.sqlType = std::move(type);
    }
  }
  return table;
}
std::optional<Diagnostic> sqlServerMemoryTypeVersionError(const ModelDdl &type, const LanguageOptions &options) {
  const auto &memory = type.sqlServerMemoryOptimization;
  if (!memory) return {};
  if (!options.sqlServerAtLeast(12))
    return Diagnostic{DiagnosticCode::UnsupportedVersion, memory->origin,
                      "memory-optimized table types require SQL Server 2014 or later"};
  if (!memory->enabled || options.sqlServerAtLeast(14)) return {};
  const auto isIndex = [](const auto &key) { return key.kind == ConstraintKind::PrimaryKey || key.kind == ConstraintKind::Unique; };
  auto indexes = type.sqlServerLocalIndexes.size() + std::count_if(type.constraints.begin(), type.constraints.end(), isIndex);
  for (const auto &column : type.definitions) {
    if (column.generated)
      return Diagnostic{DiagnosticCode::UnsupportedVersion, column.origin,
                        "computed columns on memory-optimized tables require SQL Server 2017 or later"};
    indexes += std::count_if(column.constraints.begin(), column.constraints.end(), isIndex);
  }
  if (indexes > 8)
    return Diagnostic{DiagnosticCode::UnsupportedVersion, memory->origin,
                      "SQL Server 2014 and 2016 allow at most eight indexes on a memory-optimized table type"};
  return {};
}
void validateSqlServerLocalIndexes(Compilation &compiled, const ModelStatement &statement) {
  const auto &ddl = *statement.ddl;
  if (ddl.object != ObjectKind::Type && statement.kind != StatementKind::DeclareTableVariable) return;
  const bool memory = ddl.sqlServerMemoryOptimization && ddl.sqlServerMemoryOptimization->enabled;
  if (auto version = sqlServerMemoryTypeVersionError(ddl, compiled.options))
    compiled.report(version->code, version->range, std::move(version->message));
  const auto caseSensitive = statement.context.sqlServerScalarCaseSensitive;
  const auto key = [&](const std::string &name) { return caseSensitive == false ? asciiUpper(name) : name; };
  std::unordered_set<std::string> fields, foldedFields, names;
  std::size_t clustered = 0, indexCount = ddl.sqlServerLocalIndexes.size();
  const auto checkHash = [&](const auto &buckets, bool orderSpecified) {
    if (!buckets) return;
    if (!memory)
      compiled.report(DiagnosticCode::InvalidQueryShape, buckets->origin,
                      "SQL Server HASH indexes require a memory-optimized table type");
    if (orderSpecified)
      compiled.report(DiagnosticCode::InvalidQueryShape, buckets->origin, "SQL Server HASH indexes do not have ASC or DESC keys");
  };
  const auto constraint = [&](const auto &value) {
    if (value.name) names.emplace(key(*value.name));
    if (value.clustering == PrimaryKeyClustering::Clustered) ++clustered;
    if (value.kind == ConstraintKind::PrimaryKey || value.kind == ConstraintKind::Unique) ++indexCount;
    checkHash(value.sqlServerHashBuckets, !value.sqlServerKeyDescending.empty());
    if (!memory) return;
    if (value.clustering == PrimaryKeyClustering::Clustered ||
        (value.kind == ConstraintKind::PrimaryKey && value.clustering == PrimaryKeyClustering::Unspecified))
      compiled.report(DiagnosticCode::InvalidQueryShape, value.origin, "a memory-optimized key uses a NONCLUSTERED index");
    if (value.sqlServerIgnoreDuplicateKeys)
      compiled.report(DiagnosticCode::InvalidQueryShape, value.origin, "memory-optimized indexes do not support IGNORE_DUP_KEY");
  };
  const auto differentIdentityValue = [&](ExprId id) {
    if (!id) return false;
    const auto &expression = statement.expressions.at(id);
    if (expression.kind == ExprKind::Unary && expression.value == "-") return true;
    if (expression.kind != ExprKind::Number) return false;
    const auto end = expression.value.data() + expression.value.size();
    std::uint64_t number = 0;
    const auto parsed = std::from_chars(expression.value.data(), end, number);
    return parsed.ec == std::errc{} && parsed.ptr == end && number != 1;
  };
  for (const auto &column : ddl.definitions) {
    checkStop(compiled);
    fields.emplace(key(column.name));
    if (!caseSensitive.has_value()) foldedFields.emplace(asciiUpper(column.name));
    for (const auto &value : column.constraints) constraint(value);
    if (!memory) continue;
    if (column.identity == IdentityKind::Identity &&
        (differentIdentityValue(column.identityStart) || differentIdentityValue(column.identityIncrement)))
      compiled.report(DiagnosticCode::InvalidQueryShape, column.origin, "a memory-optimized table type uses IDENTITY(1, 1)");
    if (column.identity == IdentityKind::Identity && column.nullable == true)
      compiled.report(DiagnosticCode::InvalidQueryShape, column.nullabilityOrigin, "an IDENTITY column cannot be declared nullable");
  }
  for (const auto &value : ddl.constraints) constraint(value);
  if (memory && !indexCount)
    compiled.report(DiagnosticCode::InvalidQueryShape, ddl.sqlServerMemoryOptimization->origin,
                    "a memory-optimized table type needs at least one index");
  for (const auto &index : ddl.sqlServerLocalIndexes) {
    checkStop(compiled);
    if (!names.insert(key(index.name)).second)
      compiled.report(DiagnosticCode::DuplicateAlias, index.nameOrigin, "duplicate SQL Server index name: " + index.name);
    if (index.clustering == PrimaryKeyClustering::Clustered) {
      if (++clustered > 1)
        compiled.report(DiagnosticCode::InvalidQueryShape, index.origin, "a SQL Server table can have only one clustered index");
      if (!index.included.empty())
        compiled.report(DiagnosticCode::InvalidQueryShape, index.included.front().origin,
                        "a SQL Server clustered index cannot use INCLUDE");
      if (memory)
        compiled.report(DiagnosticCode::InvalidQueryShape, index.origin, "memory-optimized indexes must be NONCLUSTERED");
    }
    checkHash(index.hashBuckets, std::any_of(index.keys.begin(), index.keys.end(), [](const auto &column) {
      return column.descending.has_value();
    }));
    if (memory && !index.included.empty() && index.clustering != PrimaryKeyClustering::Clustered)
      compiled.report(DiagnosticCode::InvalidQueryShape, index.included.front().origin,
                      "memory-optimized indexes already cover all columns and cannot use INCLUDE");
    std::unordered_set<std::string> used;
    const auto validate = [&](const auto &column) {
      const auto name = key(column.name);
      if (!fields.count(name) && (caseSensitive.has_value() || !foldedFields.count(asciiUpper(column.name))))
        compiled.report(DiagnosticCode::UnknownColumn, column.origin, "index column is not declared: " + column.name);
      if (!used.insert(name).second)
        compiled.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate index column: " + column.name);
    };
    for (const auto &column : index.keys) validate(column);
    for (const auto &column : index.included) validate(column);
  }
}
std::optional<Diagnostic> declareSqlServerLocalTable(NameResolutionContext &context,
                                                      NameResolutionContext::LocalTable entry) {
  if (sqlServerLocalTableBinding(context, entry.name()))
    return Diagnostic{DiagnosticCode::DuplicateAlias, entry.origin,
                      "table variable is already declared in this batch: " + entry.name()};
  const auto count = context.sqlServerTables ? context.sqlServerTables->size() : 0;
  if (count >= 256)
    return Diagnostic{DiagnosticCode::ResourceLimit, entry.origin, "table variable count exceeded"};
  auto tables = context.sqlServerTables
      ? std::make_shared<NameResolutionContext::LocalTables>(*context.sqlServerTables)
      : std::make_shared<NameResolutionContext::LocalTables>();
  tables->push_back(std::move(entry));
  context.sqlServerTables = std::move(tables);
  return {};
}
std::optional<Diagnostic> declareSqlServerLocalTable(NameResolutionContext &context,
                                                      const ModelStatement &statement) {
  if (statement.kind != StatementKind::DeclareTableVariable || !statement.ddl ||
      statement.ddl->name.size() != 1 || statement.ddl->definitions.empty()) return {};
  return declareSqlServerLocalTable(context,
      {std::make_shared<const TableDefinition>(sqlServerTableShape(statement)), statement.origin});
}
bool Parser::sqlServerLocalVariableAhead(std::size_t offset) const {
  if (context_.dialect != Dialect::SQLServer || offset >= tokens_.size() - cursor_) return false;
  const auto &token = tokens_[cursor_ + offset];
  return token.kind == TokenKind::Parameter && !token.value.empty() && token.value.front() == '@';
}
bool Parser::sqlServerTableDeclarationAhead() const {
  return at("DECLARE") && sqlServerLocalVariableAhead(1) &&
         (at("TABLE", 2) || (at("AS", 2) && at("TABLE", 3)));
}
bool Parser::sqlServerTableVariableName(TableSource &source, NameCompletionKind kind) {
  if (!sqlServerLocalVariableAhead()) return false;
  if (kind != NameCompletionKind::None && nameCompletionProbe_ &&
      current().range.begin == nameCompletionProbe_->offset) {
    nameCompletionProbe_->sqlServerTableVariable = true;
    nameCompletionProbe_->kind = kind;
  }
  const auto token = take();
  source.name.push_back({context_.ast.intern(token.value), false, token.range});
  source.sqlServerTableVariable = true;
  return true;
}
Statement Parser::sqlServerTableDeclaration() {
  Statement result;
  result.kind = StatementKind::DeclareTableVariable;
  auto &table = result.ddl.emplace();
  expect("DECLARE");
  TableSource variable;
  if (!sqlServerTableVariableName(variable, NameCompletionKind::None))
    fail("expected a local table variable");
  table.name = std::move(variable.name);
  eat("AS");
  expect("TABLE");
  sqlServerTableDefinition(table, false);
  return result;
}
void Parser::sqlServerTableDefinition(DdlSyntax &table, bool userDefinedType) {
  struct RestoreLocalTableMode {
    bool &active, prior;
    ~RestoreLocalTableMode() { active = prior; }
  } mode{sqlServerLocalTableDefinition_, std::exchange(sqlServerLocalTableDefinition_, true)};
  expect("(");
  const auto constraint = [&](const auto &value) {
    if (value.kind == ConstraintKind::ForeignKey)
      fail("SQL Server table types and variables cannot declare foreign keys", DiagnosticCode::InvalidQueryShape);
    if (userDefinedType && value.name)
      fail("a SQL Server table type cannot name constraints", DiagnosticCode::InvalidQueryShape);
  };
  do {
    if (table.constraints.size() + table.definitions.size() + table.sqlServerLocalIndexes.size() >=
        context_.options.limits.columnsPerQuery)
      fail("local table definition budget exceeded", DiagnosticCode::ResourceLimit);
    if (context_.options.sqlServerAtLeast(12) && completionNameAhead())
      nameCompletionProbe_->keywords.push_back("INDEX");
    if (at("INDEX")) {
      table.sqlServerLocalIndexes.push_back(sqlServerLocalIndex(table));
    } else if (constraintStart()) {
      auto item = constraintSpec();
      constraint(item);
      table.constraints.push_back(std::move(item));
    } else {
      auto item = columnSpec();
      for (const auto &spec : item.constraints) constraint(spec);
      table.definitions.push_back(std::move(item));
      if (context_.options.sqlServerAtLeast(12) && completionNameAhead())
        nameCompletionProbe_->keywords.push_back("INDEX");
      if (at("INDEX")) table.sqlServerLocalIndexes.push_back(sqlServerLocalIndex(table, table.definitions.size() - 1));
      if (at("INDEX"))
        fail("only one inline index clause can be attached to a SQL Server column", DiagnosticCode::InvalidQueryShape);
    }
  } while (eat(","));
  expect(")");
  if (table.definitions.empty())
    fail("a SQL Server table definition requires at least one column");
  if (userDefinedType && context_.options.sqlServerAtLeast(12) && completionNameAhead())
    nameCompletionProbe_->keywords.push_back("WITH (MEMORY_OPTIMIZED = ON)");
  if (at("WITH") && at("(", 1)) {
    if (!userDefinedType)
      fail("a memory-optimized table variable must reference a user-defined table type", DiagnosticCode::InvalidQueryShape);
    if (!context_.options.sqlServerAtLeast(12))
      fail("memory-optimized table types require SQL Server 2014 or later", DiagnosticCode::UnsupportedVersion);
    const auto start = take().range.begin;
    expect("(");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"MEMORY_OPTIMIZED"};
    expect("MEMORY_OPTIMIZED");
    expect("=");
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords = {"ON", "OFF"};
      nameCompletionProbe_->keywordPunctuation = true;
    }
    const bool enabled = eat("ON");
    if (!enabled) expect("OFF");
    expect(")");
    table.sqlServerMemoryOptimization = SqlServerMemoryOptimization{enabled, {start, previous().range.end}};
  }
}

SqlServerHashBuckets Parser::sqlServerHashBuckets() {
  if (!context_.options.sqlServerAtLeast(12))
    fail("hash indexes require SQL Server 2014 or later", DiagnosticCode::UnsupportedVersion);
  if (completionNameAhead()) nameCompletionProbe_->keywords.push_back("WITH (BUCKET_COUNT = ");
  expect("WITH");
  expect("(");
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"BUCKET_COUNT"};
  expect("BUCKET_COUNT");
  expect("=");
  const auto value = current().range;
  const auto count = ddlUnsignedInteger();
  if (!count || count > 1073741824) {
    context_.report(DiagnosticCode::InvalidQueryShape, value, "BUCKET_COUNT must be between 1 and 1073741824");
    throw ParseFailure{};
  }
  expect(")");
  return {count, value};
}

BasicSqlServerLocalIndex<NamePart> Parser::sqlServerLocalIndex(const DdlSyntax &table, std::optional<std::size_t> column) {
  syntaxNode();
  if (!context_.options.sqlServerAtLeast(12))
    fail("inline indexes require SQL Server 2014 or later", DiagnosticCode::UnsupportedVersion);
  BasicSqlServerLocalIndex<NamePart> index;
  index.origin.begin = current().range.begin;
  index.inlineColumn = column;
  expect("INDEX");
  index.name = namePart();
  index.nameOrigin = index.name.range;
  const auto offer = [&](std::initializer_list<const char *> candidates) {
    if (completionNameAhead())
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), candidates.begin(), candidates.end());
  };
  if (context_.options.sqlServerAtLeast(13)) offer({"UNIQUE"});
  if (at("UNIQUE") && !context_.options.sqlServerAtLeast(13))
    fail("unique inline indexes require SQL Server 2016 or later", DiagnosticCode::UnsupportedVersion);
  index.unique = eat("UNIQUE");
  offer({"CLUSTERED", "NONCLUSTERED"});
  if (eat("CLUSTERED")) index.clustering = PrimaryKeyClustering::Clustered;
  else if (eat("NONCLUSTERED")) index.clustering = PrimaryKeyClustering::Nonclustered;
  if (index.clustering != PrimaryKeyClustering::Clustered) offer({"HASH"});
  const bool hash = eat("HASH");
  if (hash && index.clustering == PrimaryKeyClustering::Clustered)
    fail("a SQL Server HASH index is nonclustered", DiagnosticCode::InvalidQueryShape);
  const auto columns = [&](auto &list, bool ordered) {
    expect("(");
    do {
      if (list.size() >= context_.options.limits.columnsPerQuery)
        fail("SQL Server inline index column limit exceeded", DiagnosticCode::ResourceLimit);
      syntaxNode();
      if (completionNameAhead()) {
        std::unordered_set<std::string_view> used;
        for (const auto &item : index.keys) used.emplace(context_.ast.identifier(item.name.identifier));
        for (const auto &item : index.included) used.emplace(context_.ast.identifier(item.name.identifier));
        auto &available = nameCompletionProbe_->sqlServerLocalIndexColumns.emplace();
        for (const auto &field : table.definitions) {
          checkStop(context_);
          const auto &name = context_.ast.identifier(field.name.identifier);
          if (!used.count(name)) available.push_back(name);
        }
      }
      const auto name = namePart();
      auto &key = list.emplace_back(BasicSqlServerLocalIndex<NamePart>::Column{name, {}, name.range});
      if (ordered) {
        if (!hash) offer({"ASC", "DESC"});
        if (eat("ASC")) key.descending = false;
        else if (eat("DESC")) key.descending = true;
      }
    } while (eat(","));
    expect(")");
  };
  index.explicitKeys = !column || at("(");
  if (index.explicitKeys) {
    columns(index.keys, true);
  } else {
    const auto &name = table.definitions.at(*column).name;
    index.keys.push_back({name, {}, name.range});
  }
  if (hash) index.hashBuckets = sqlServerHashBuckets();
  if (!hash && !column && context_.options.sqlServerAtLeast(15) && index.clustering != PrimaryKeyClustering::Clustered)
    offer({"INCLUDE"});
  if (at("INCLUDE")) {
    if (!context_.options.sqlServerAtLeast(15))
      fail("INCLUDE on an inline index requires SQL Server 2019 or later", DiagnosticCode::UnsupportedVersion);
    if (column) fail("INCLUDE requires a table-level inline index", DiagnosticCode::InvalidQueryShape);
    expect("INCLUDE");
    columns(index.included, false);
  }
  if (at("WHERE"))
    fail("SQL Server table types and variables do not support filtered inline indexes", DiagnosticCode::InvalidQueryShape);
  index.origin.end = previous().range.end;
  return index;
}
} // namespace quesail::sql::compiler
