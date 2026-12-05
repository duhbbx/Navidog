#include "frontends.hpp"

#include <algorithm>
#include <charconv>
#include <set>

namespace navidog::sql::compiler {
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
        const auto name = canonicalIdentifier(Dialect::PostgreSQL, token.value, token.kind == TokenKind::Identifier);
        if (!seen.insert(name).second) fail("duplicate Firebolt table option: " + name);
        expect("=");
        if (name == "description") {
          if (current().kind != TokenKind::String) fail("Firebolt DESCRIPTION requires a string");
          ddl.tableComment = take().value;
        } else {
          const auto value = expression();
          requireScalar(value);
          layout.options.push_back({name, value, {token.range.begin, previous().range.end}});
        }
      } while (eat(","));
      expect(")");
      layout.optionsOrigin = {begin, previous().range.end};
    }
  }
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
  if (!eat("DESCRIPTION")) return false;
  eat("=");
  if (column.comment || current().kind != TokenKind::String) fail("expected one Firebolt column description string");
  column.comment = take().value;
  return true;
}

void FireboltParser::customConstraintTail(BasicConstraint<NamePart, QualifiedName> &constraint) {
  if (constraint.kind == ConstraintKind::ForeignKey) {
    expect("NOT");
    expect("ENFORCED");
    constraint.notEnforced = true;
  } else if (constraint.kind == ConstraintKind::Unique || constraint.kind == ConstraintKind::PrimaryKey) {
    constraint.notEnforced = true;
  } else fail("unsupported constraint in a Firebolt managed table");
}

bool FireboltParser::customAliasBoundary() const { return at("PARTITION") || at("PRIMARY"); }

void validateFireboltTable(Compilation &c, const ModelStatement &query, const TableDefinition *source, const TableDefinition *target) {
  const auto &ddl = *query.ddl;
  const auto &layout = *ddl.fireboltTable;
  std::set<std::string_view> columns;
  bool complete = !ddl.columns.empty() || !ddl.definitions.empty();
  if (!ddl.columns.empty()) {
    for (const auto &column : ddl.columns) {
      if (!columns.insert(column).second)
        c.report(DiagnosticCode::DuplicateAlias, query.origin, "duplicate Firebolt CTAS column: " + column);
    }
  } else if (source || target) {
    const auto &known = source ? *source : *target;
    complete = known.complete;
    for (const auto &column : known.columns) columns.insert(column.name);
  } else for (const auto &column : ddl.definitions) columns.insert(column.name);
  const auto checkColumn = [&](const std::string &name, SourceRange origin) {
    if (complete && !columns.count(name))
      c.report(DiagnosticCode::UnknownColumn, origin, "unknown Firebolt layout column: " + name);
  };
  std::set<std::string_view> indexed;
  for (std::size_t i = 0; i < layout.primaryIndex.size(); ++i) {
    checkStop(c);
    const auto &name = layout.primaryIndex[i];
    const auto origin = layout.primaryOrigins[i];
    if (!indexed.insert(name).second)
      c.report(DiagnosticCode::DuplicateAlias, origin, "duplicate Firebolt primary index column: " + name);
    checkColumn(name, origin);
  }
  for (const auto id : layout.partitions) {
    checkStop(c);
    const auto &expression = query.expressions.at(id);
    const auto *column = partitionColumn(query, expression);
    if (!column) c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "unsupported Firebolt partition key expression");
    else checkColumn(column->name.front(), column->origin);
  }
  const auto hasCompression = std::any_of(layout.options.begin(), layout.options.end(),
      [](const auto &option) { return option.name == "compression"; });
  for (const auto &option : layout.options) {
    checkStop(c);
    const auto &value = query.expressions.at(option.expression);
    if (option.name == "index_granularity") {
      const auto count = unsignedOption(value);
      if (!count || *count < 128 || *count > 8192 || (*count & (*count - 1)) != 0)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Firebolt index_granularity must be a power of two between 128 and 8192");
    } else if (option.name == "compression_level" && !hasCompression) {
      c.report(DiagnosticCode::InvalidQueryShape, option.origin, "Firebolt compression_level requires compression in the same clause");
    }
  }
}
} // namespace navidog::sql::compiler
