#include "frontends.hpp"

#include <algorithm>
#include <charconv>
#include <set>
#include <unordered_map>

namespace quesail::sql::compiler {
namespace {
using IndexAction = FireboltPrimaryIndexAction;

std::optional<std::uint64_t> unsignedOption(const ModelExpression &value) {
  if (value.kind != ExprKind::Number || value.value.empty()) return {};
  std::uint64_t result = 0;
  const auto end = value.value.data() + value.value.size();
  const auto parsed = std::from_chars(value.value.data(), end, result);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
  return result;
}

const ModelExpression *partitionColumn(const ModelStatement &query, const ModelExpression &expression) {
  if (expression.kind == ExprKind::Name && expression.name.size() == 1) return &expression;
  std::size_t operand = 0;
  if (expression.kind == ExprKind::Call && expression.name.size() == 1) {
    const auto function = asciiUpper(expression.name.front());
    if (function == "DATE_TRUNC" && expression.operands.size() == 2 &&
        query.expressions.at(expression.operands.front()).kind == ExprKind::String) operand = 1;
    else if ((function != "TO_YYYYMM" && function != "TO_YYYYMMDD") || expression.operands.size() != 1) return nullptr;
  } else if (expression.kind == ExprKind::Extract && expression.operands.size() == 1) {
    const auto &part = expression.value;
    if (part != "YEAR" && part != "MONTH" && part != "DAY" && part != "HOUR") return nullptr;
  } else return nullptr;
  const auto &key = query.expressions.at(expression.operands[operand]);
  return key.kind == ExprKind::Name && key.name.size() == 1 ? &key : nullptr;
}
} // namespace

bool FireboltParser::typeNameToken() const {
  return at("ARRAY") || PostgreSQLParser::typeNameToken();
}

bool FireboltParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  return wrappedArrayType(type);
}

void FireboltParser::tableStorePrefix(DdlSyntax &ddl) {
  if (!at("DIMENSION") && !at("FACT")) return;
  if (context_.options.extension == SqlExtension::FireboltCore)
    fail("Firebolt Core uses CREATE TABLE without a FACT or DIMENSION modifier");
  const bool dimension = at("DIMENSION");
  const auto keyword = take();
  if (!at("TABLE")) fail("Firebolt FACT and DIMENSION describe tables");
  auto &layout = ddl.fireboltTable.emplace();
  layout.kind = dimension ? FireboltTableKind::Dimension : FireboltTableKind::Fact;
  layout.kindOrigin = keyword.range;
}

bool FireboltParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (ddl.temporary || ddl.unlogged || ddl.orReplace || ddl.name.size() > 3)
    fail("Firebolt CREATE TABLE expects a managed table name");
  if (!ddl.fireboltTable) ddl.fireboltTable.emplace();
  if (at("CLONE") && context_.options.extension == SqlExtension::FireboltCore)
    fail("CREATE TABLE CLONE is unavailable in Firebolt Core");
  if (eat("CLONE")) {
    ddl.fireboltTable->clone = true;
    ddl.likeTable = referencedName(NameCompletionKind::Table);
    return true;
  }
  if (eat("(")) {
    const auto tokenKind = current().kind;
    if ((tokenKind == TokenKind::Word || tokenKind == TokenKind::Identifier) && (at(",", 1) || at(")", 1))) {
      do {
        syntaxNode();
        ddl.columns.push_back(namePart());
      } while (eat(","));
    } else {
      do {
        if (constraintStart()) ddl.constraints.push_back(constraintSpec());
        else ddl.definitions.push_back(columnSpec());
      } while (eat(","));
    }
    expect(")");
  }
  tableLayout(ddl);
  if (eat("AS")) {
    if (!ddl.definitions.empty() || !ddl.constraints.empty()) fail("Firebolt CTAS uses names without column definitions");
    statement.source = storeQuery(select(false, true));
  } else if (ddl.definitions.empty()) fail("Firebolt CREATE TABLE requires columns, CLONE or AS SELECT");
  return true;
}

void FireboltParser::primaryIndex(BasicFireboltTable<NamePart> &layout, FireboltPrimaryIndexAction action) {
  if (layout.primaryOrigin) fail("duplicate Firebolt PRIMARY INDEX clause");
  const auto begin = current().range.begin;
  expect("PRIMARY");
  expect("INDEX");
  if (action != IndexAction::Drop) {
    const bool wrapped = eat("(");
    if (action == IndexAction::Replace && !wrapped) fail("Firebolt SET PRIMARY INDEX requires a parenthesized column list");
    do {
      syntaxNode();
      if (layout.primaryIndex.size() >= context_.options.limits.columnsPerQuery)
        fail("Firebolt index key count exceeds the column limit", DiagnosticCode::ResourceLimit);
      const auto column = namePart();
      layout.primaryIndex.push_back(column);
      layout.primaryOrigins.push_back(column.range);
    } while (eat(","));
    if (wrapped) expect(")");
  }
  layout.primaryIndexAction = action;
  layout.primaryOrigin = {begin, previous().range.end};
}

void FireboltParser::tableLayout(DdlSyntax &ddl) {
  auto &layout = *ddl.fireboltTable;
  while (at("PRIMARY") || at("PARTITION") || (at("WITH") && at("(", 1))) {
    const auto begin = current().range.begin;
    if (at("PRIMARY")) primaryIndex(layout, IndexAction::Define);
    else if (eat("PARTITION")) {
      if (layout.partitionOrigin) fail("duplicate Firebolt PARTITION BY clause");
      expect("BY");
      do {
        if (layout.partitions.size() >= context_.options.limits.columnsPerQuery)
          fail("Firebolt partition key count exceeds the column limit", DiagnosticCode::ResourceLimit);
        const auto key = expression();
        requireScalar(key);
        layout.partitions.push_back(key);
      } while (eat(","));
      layout.partitionOrigin = {begin, previous().range.end};
    } else {
      if (layout.optionsOrigin) fail("duplicate Firebolt storage option clause");
      expect("WITH");
      expect("(");
      std::set<std::string> seen;
      do {
        syntaxNode();
        if (current().kind != TokenKind::Word && current().kind != TokenKind::Identifier)
          fail("expected a Firebolt table storage option");
        const auto token = take();
        const auto name = canonicalIdentifier(Dialect::PostgreSQL, token.value, false);
        if (!seen.insert(name).second) fail("duplicate Firebolt table option: " + name);
        expect("=");
        if (name == "description") {
          if (current().kind != TokenKind::String) fail("Firebolt DESCRIPTION requires a string");
          ddl.tableComment = take().value;
        } else {
          const auto value = storageParameter();
          layout.options.push_back({name, value, {token.range.begin, previous().range.end}});
        }
      } while (eat(","));
      expect(")");
      layout.optionsOrigin = {begin, previous().range.end};
    }
  }
}

ExprId FireboltParser::storageParameter() {
  const auto token = current();
  if (token.kind == TokenKind::Identifier || token.kind == TokenKind::Word) {
    if (at("NULL")) fail("Firebolt storage options require a non-NULL scalar");
    Expr identifier;
    identifier.kind = ExprKind::Name;
    identifier.range = token.range;
    identifier.name.push_back(namePart(true));
    return node(std::move(identifier));
  }
  if (token.kind == TokenKind::Number || token.kind == TokenKind::String)
    return primary();
  fail("expected a Firebolt storage option literal or identifier");
}

bool FireboltParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("PRIMARY", 1) || !at("INDEX", 2) ||
      (!at("SET") && !at("DROP"))) return false;
  const auto action = eat("SET") ? IndexAction::Replace : IndexAction::Drop;
  if (action == IndexAction::Drop) expect("DROP");
  primaryIndex(ddl.fireboltTable.emplace(), action);
  return true;
}

bool FireboltParser::customColumnOption(BasicColumnSpec<NamePart, QualifiedName> &column) {
  if (at("COMPRESSION") || at("COMPRESSION_LEVEL")) {
    const bool codec = at("COMPRESSION");
    const auto begin = take().range.begin;
    if (!column.fireboltCompression) {
      column.fireboltCompression.emplace();
      column.fireboltCompression->origin.begin = begin;
    }
    auto &compression = *column.fireboltCompression;
    if (codec) {
      if (compression.codec) fail("duplicate Firebolt column compression");
      compression.codec = asciiUpper(context_.ast.identifier(namePart(true).identifier));
    } else {
      if (compression.level) fail("duplicate Firebolt column compression level");
      compression.level = ddlUnsignedInteger();
    }
    compression.origin.end = previous().range.end;
    return true;
  }
  if (at("REFERENCES") || at("PRIMARY") || at("CONSTRAINT"))
    fail("Firebolt column constraints support UNIQUE without a name");
  if (!eat("DESCRIPTION")) return false;
  if (context_.options.extension != SqlExtension::FireboltCore) eat("=");
  if (column.comment || current().kind != TokenKind::String) fail("expected one Firebolt column description string");
  column.comment = take().value;
  return true;
}

void FireboltParser::customConstraintTail(BasicConstraint<NamePart, QualifiedName> &constraint) {
  if (constraint.name || constraint.deferrable || constraint.initiallyDeferred)
    fail("Firebolt UNIQUE and FOREIGN KEY constraints are unnamed and not deferrable");
  if (constraint.kind == ConstraintKind::ForeignKey) {
    if (constraint.referencedColumns.empty() || constraint.onDelete != ReferenceAction::None ||
        constraint.onUpdate != ReferenceAction::None)
      fail("Firebolt FOREIGN KEY requires a referenced column list without referential actions");
    expect("NOT");
    expect("ENFORCED");
    constraint.notEnforced = true;
  } else if (constraint.kind == ConstraintKind::Unique) {
    constraint.notEnforced = true;
  } else fail("unsupported constraint in a Firebolt managed table");
}

bool FireboltParser::customAliasBoundary() const { return at("PARTITION") || at("PRIMARY"); }

namespace {
bool compatibleForeignKeyTypes(const SqlType &column, const SqlType &reference) {
  const auto text = [](TypeFamily family) {
    return family == TypeFamily::Character || family == TypeFamily::VarCharacter || family == TypeFamily::String;
  };
  if (column.arrayDimensions != reference.arrayDimensions) return false;
  if (column.family == TypeFamily::Unknown || reference.family == TypeFamily::Unknown) return true;
  if (text(column.family) && text(reference.family)) return true;
  return column.family == reference.family && column.bits == reference.bits && column.timeZone == reference.timeZone;
}

void validateFireboltKeys(Compilation &c, const ModelStatement &query, const CatalogSnapshot *catalog) {
  const auto &ddl = *query.ddl;
  std::unordered_map<std::string_view, const BasicColumnSpec<std::string, std::vector<std::string>> *> columns;
  for (const auto &column : ddl.definitions) {
    checkStop(c);
    if (!columns.emplace(column.name, &column).second)
      c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate Firebolt column: " + column.name);
  }
  for (const auto &key : ddl.constraints) {
    checkStop(c);
    std::set<std::string_view> local;
    for (const auto &name : key.columns) {
      if (!local.insert(name).second)
        c.report(DiagnosticCode::DuplicateAlias, key.origin, "duplicate Firebolt constraint column: " + name);
      if (!columns.count(name))
        c.report(DiagnosticCode::UnknownColumn, key.origin, "unknown Firebolt constraint column: " + name);
    }
    if (key.kind != ConstraintKind::ForeignKey) continue;
    if (key.referencedTable == ddl.name) {
      c.report(DiagnosticCode::InvalidQueryShape, key.origin, "Firebolt cannot reference the table being created");
      continue;
    }
    if (!catalog) continue;
    const auto referenced = catalog->findTable(query.context, key.referencedTable);
    if (!referenced) {
      if (catalog->tableLookupComplete(query.context, key.referencedTable))
        c.report(DiagnosticCode::UnknownTable, key.origin, "referenced Firebolt table not found");
      continue;
    }
    if (referenced->kindKnown && referenced->kind != ObjectKind::Table) {
      c.report(DiagnosticCode::InvalidQueryShape, key.origin, "Firebolt foreign keys must reference a managed table");
      continue;
    }
    std::set<std::string_view> remote;
    std::unordered_map<std::string_view, const ColumnDefinition *> remoteColumns;
    for (const auto &field : referenced->columns) remoteColumns.emplace(field.name, &field);
    for (std::size_t i = 0; i < key.referencedColumns.size(); ++i) {
      const auto &name = key.referencedColumns[i];
      if (!remote.insert(name).second)
        c.report(DiagnosticCode::DuplicateAlias, key.origin, "duplicate Firebolt referenced column: " + name);
      const auto found = remoteColumns.find(name);
      if (found == remoteColumns.end()) {
        if (referenced->complete)
          c.report(DiagnosticCode::UnknownColumn, key.origin, "unknown Firebolt referenced column: " + name);
        continue;
      }
      const auto own = columns.find(key.columns[i]);
      if (own == columns.end() || !found->second->sqlType) continue;
      const auto type = declaredColumn(*own->second, {c.dialect, c.options.extension}).sqlType;
      if (type && !compatibleForeignKeyTypes(*type, *found->second->sqlType))
        c.report(DiagnosticCode::InvalidQueryShape, key.origin, "Firebolt foreign-key column types differ: " + key.columns[i] + " and " + name);
    }
    if (referenced->fireboltAdvisoryKeys &&
        std::none_of(referenced->fireboltAdvisoryKeys->begin(), referenced->fireboltAdvisoryKeys->end(), [&](const auto &candidate) {
          return candidate.size() == remote.size() && std::all_of(candidate.begin(), candidate.end(),
              [&](const auto &column) { return remote.count(column); });
        }))
      c.report(DiagnosticCode::InvalidQueryShape, key.origin, "Firebolt foreign key must reference a full UNIQUE key");
  }
}

void checkCompression(Compilation &c, std::string_view codec, std::optional<std::uint64_t> level, SourceRange where) {
  if (codec != "ZSTD" && codec != "LZ4" && codec != "LZ4HC" && codec != "NONE")
    c.report(DiagnosticCode::InvalidQueryShape, where, "unsupported Firebolt compression algorithm");
  else if (level && codec == "ZSTD" && (*level < 1 || *level > 22))
    c.report(DiagnosticCode::InvalidQueryShape, where, "Firebolt ZSTD compression level must be between 1 and 22");
  else if (level && codec == "LZ4HC")
    c.report(DiagnosticCode::InvalidQueryShape, where, "Firebolt LZ4HC does not take an explicit compression level");
}
} // namespace

void validateFireboltTable(Compilation &c, const ModelStatement &query, const TableDefinition *target, const CatalogSnapshot *catalog) {
  const auto &ddl = *query.ddl;
  const auto &layout = *ddl.fireboltTable;
  std::set<std::string_view> columns;
  const bool complete = target ? target->complete : !ddl.definitions.empty();
  if (target)
    for (const auto &column : target->columns) columns.insert(column.name);
  else
    for (const auto &column : ddl.definitions) columns.insert(column.name);
  const auto checkColumn = [&](const std::string &name, SourceRange origin) {
    if (complete && !columns.count(name))
      c.report(DiagnosticCode::UnknownColumn, origin, "unknown Firebolt layout column: " + name);
  };
  for (std::size_t i = 0; i < layout.primaryIndex.size(); ++i) {
    checkStop(c);
    checkColumn(layout.primaryIndex[i], layout.primaryOrigins[i]);
  }
  for (const auto id : layout.partitions) {
    checkStop(c);
    const auto &expression = query.expressions.at(id);
    const auto *column = partitionColumn(query, expression);
    if (!column) c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "unsupported Firebolt partition key expression");
    else checkColumn(column->name.front(), column->origin);
  }
  std::optional<std::string> compression;
  std::optional<std::uint64_t> level;
  for (const auto &option : layout.options) {
    checkStop(c);
    const auto &value = query.expressions.at(option.expression);
    if (option.name == "index_granularity") {
      const auto count = unsignedOption(value);
      if (!count || *count < 128 || *count > 8192 || (*count & (*count - 1)) != 0)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Firebolt index_granularity must be a power of two between 128 and 8192");
    } else if (option.name == "compression") {
      if (value.kind != ExprKind::Name || value.name.size() != 1)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Firebolt compression requires a codec identifier");
      else compression = asciiUpper(value.name.front());
    } else if (option.name == "compression_level") {
      level = unsignedOption(value);
      if (!level) c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Firebolt compression_level requires an integer");
    } else {
      c.report(DiagnosticCode::InvalidQueryShape, option.origin, "unknown Firebolt table option: " + option.name);
    }
  }
  const auto where = layout.optionsOrigin.value_or(query.origin);
  if (level && !compression)
    c.report(DiagnosticCode::InvalidQueryShape, where, "Firebolt compression_level requires compression in the same clause");
  if (compression) checkCompression(c, *compression, level, where);
  for (const auto &column : ddl.definitions) {
    if (!column.fireboltCompression) continue;
    const auto &written = *column.fireboltCompression;
    if (written.codec)
      checkCompression(c, *written.codec, written.level, written.origin);
  }
  if (!ddl.definitions.empty()) validateFireboltKeys(c, query, catalog);
}
} // namespace quesail::sql::compiler
