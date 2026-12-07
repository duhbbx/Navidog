#include "frontends.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"

#include <algorithm>
#include <charconv>
#include <limits>
#include <set>

namespace quesail::sql::compiler {
namespace {
using Kind = MonetDbTableKind;
using Strategy = MonetDbPartitionStrategy;
using Bound = MonetDbPartitionBound;
using Action = MonetDbTableAction;

std::optional<std::int64_t> integerConstant(const ModelStatement &query, ExprId id) {
  const auto &expression = query.expressions.at(id);
  const auto negative = expression.kind == ExprKind::Unary && expression.value == "-";
  const auto *literal = &expression;
  if (expression.kind == ExprKind::Unary && (negative || expression.value == "+") &&
      expression.operands.size() == 1)
    literal = &query.expressions.at(expression.operands.front());
  if (literal->kind != ExprKind::Number) return {};
  std::int64_t value = 0;
  const auto end = literal->value.data() + literal->value.size();
  const auto parsed = std::from_chars(literal->value.data(), end, value);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
  if (negative && value == std::numeric_limits<std::int64_t>::min()) return {};
  return negative ? -value : value;
}

bool dateLiteral(const ModelExpression &expression) {
  if (expression.kind != ExprKind::TypedLiteral || !expression.castType ||
      expression.castType->name.size() != 1 || asciiUpper(expression.castType->name.front()) != "DATE")
    return false;
  const std::string_view value(expression.value);
  if (value.size() != 10 || value[4] != '-' || value[7] != '-') return false;
  const auto component = [&](std::size_t start, std::size_t count) {
    int digits = 0;
    const auto end = value.data() + start + count;
    const auto parsed = std::from_chars(value.data() + start, end, digits);
    return parsed.ec == std::errc{} && parsed.ptr == end && value[start] >= '0' && value[start] <= '9'
        ? digits : -1;
  };
  const auto year = component(0, 4), month = component(5, 2), day = component(8, 2);
  if (year <= 0 || month <= 0 || month > 12 || day <= 0) return false;
  constexpr int daysInMonth[]{31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
  const bool leapDay = month == 2 && year % 4 == 0 && (year % 100 != 0 || year % 400 == 0);
  return day <= daysInMonth[month - 1] + leapDay;
}

bool compatibleColumns(const TableDefinition &parent, const TableDefinition &child) {
  if (parent.columns.size() != child.columns.size()) return false;
  for (std::size_t i = 0; i < parent.columns.size(); ++i) {
    const auto &first = parent.columns[i];
    const auto &second = child.columns[i];
    if (first.sqlType && second.sqlType) {
      auto lhs = *first.sqlType, rhs = *second.sqlType;
      lhs.nullability = rhs.nullability = Nullability::Unknown;
      if (lhs != rhs) return false;
    } else if (first.type != ValueType::Unknown && second.type != ValueType::Unknown && first.type != second.type) {
      return false;
    }
  }
  return true;
}
} // namespace

Parser::DmlGrammar MonetDbParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.updateFrom = true;
  return grammar;
}

bool MonetDbParser::customAliasBoundary() const {
  return at("SET") || (at("PARTITION") && at("BY", 1));
}

ExprId MonetDbParser::postfix(ExprId base) {
  if (at("::")) fail("MonetDB uses CAST(expression AS type)");
  return base;
}

void MonetDbParser::tableStorePrefix(DdlSyntax &ddl) {
  if ((at("ORDERED") || at("IMPRINTS")) && at("INDEX", 1)) {
    if (ddl.unique) fail("MonetDB UNIQUE is available only for unqualified CREATE INDEX");
    auto &index = ddl.monetDbIndex.emplace();
    index.kind = at("ORDERED") ? MonetDbIndexKind::Ordered : MonetDbIndexKind::Imprints;
    index.origin = take().range;
    return;
  }
  if (!at("TABLE", 1) || (!at("MERGE") && !at("REPLICA"))) return;
  if (ddl.temporary || ddl.unlogged) fail("MonetDB merge and replica tables cannot be temporary or unlogged");
  auto &layout = ddl.monetDbTable.emplace();
  layout.kind = at("MERGE") ? Kind::Merge : Kind::Replica;
  layout.origin = take().range;
}

bool MonetDbParser::createDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Index) return false;
  if (ddl.name.size() != 1 || ddl.orReplace || ddl.temporary || ddl.unlogged)
    fail("MonetDB index names are unqualified and inherit the table schema");
  auto &index = ddl.monetDbIndex ? *ddl.monetDbIndex : ddl.monetDbIndex.emplace();
  if (index.kind == MonetDbIndexKind::Declared) index.origin = ddl.name.front().range;
  index.uniqueSpelling = ddl.unique;
  ddl.unique = false;
  expect("ON");
  ddl.indexedTable = referencedName(NameCompletionKind::Table);
  if (ddl.indexedTable.size() > 2) fail("MonetDB index tables accept at most one schema qualifier");
  index.tableOrigin = {ddl.indexedTable.front().range.begin, previous().range.end};
  expect("(");
  do {
    if (ddl.keys.size() >= context_.options.limits.columnsPerQuery)
      fail("MonetDB index column limit exceeded", DiagnosticCode::ResourceLimit);
    if (completionNameAhead()) noteTableColumn(ddl.indexedTable);
    const auto name = namePart();
    StandaloneIndexElement<QualifiedName> key;
    Expr from;
    from.kind = ExprKind::Name;
    from.name.push_back(name);
    from.range = name.range;
    key.expression = node(std::move(from));
    ddl.keys.push_back(std::move(key));
  } while (eat(","));
  expect(")");
  index.origin.end = previous().range.end;
  return true;
}

void MonetDbParser::validateDialectStatement(const Statement &statement) {
  if (!statement.ddl || statement.ddl->object != ObjectKind::Index ||
      (statement.kind != StatementKind::Create && statement.kind != StatementKind::Drop))
    return;
  const auto &ddl = *statement.ddl;
  if ((ddl.ifExists || ddl.ifNotExists) &&
      featureStatus(context_.dialect, context_.options, SqlFeature::MonetDbIndexExistenceGuard) != FeatureStatus::Available)
    context_.report(DiagnosticCode::UnsupportedVersion, statement.range, "MonetDB index existence guards require 11.55 or later");
  if (statement.kind == StatementKind::Drop &&
      (ddl.name.size() > 2 || ddl.names.size() != 1 || ddl.dropBehavior != DropBehavior::Default))
    context_.report(DiagnosticCode::ExpectedToken, statement.range, "MonetDB DROP INDEX accepts one name with an optional schema");
}

bool MonetDbParser::customTableOption(DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table || !at("PARTITION")) return false;
  if (!ddl.monetDbTable || ddl.monetDbTable->kind != Kind::Merge)
    fail("MonetDB PARTITION BY requires CREATE MERGE TABLE");
  auto &layout = *ddl.monetDbTable;
  if (layout.strategy != Strategy::None) fail("duplicate MonetDB partition definition");
  expect("PARTITION");
  expect("BY");
  if (eat("RANGE")) layout.strategy = Strategy::Range;
  else if (eat("VALUES")) layout.strategy = Strategy::Values;
  else fail("expected RANGE or VALUES for MonetDB partitioning");
  const bool column = eat("ON");
  if (!column) expect("USING");
  layout.namedColumn = column;
  expect("(");
  if (column) {
    auto name = namePart();
    layout.key = node({ExprKind::Name, name.range, {}, {name}, {}});
  } else {
    layout.key = expression();
    requireScalar(layout.key);
  }
  expect(")");
  layout.origin.end = previous().range.end;
  return true;
}

void MonetDbParser::createTableQueryTail(DdlSyntax &ddl) {
  if (at("WITH") && (at("DATA", 1) || at("NO", 1))) {
    take();
    ddl.withNoData = eat("NO");
    expect("DATA");
  }
  customTableOption(ddl);
}

bool MonetDbParser::alterDialectDdl(Statement &, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (at("SET") && (at("READ", 1) || at("INSERT", 1))) {
    const auto begin = take().range.begin;
    MonetDbAccessMode mode;
    if (eat("INSERT")) {
      expect("ONLY");
      mode = MonetDbAccessMode::InsertOnly;
    } else {
      expect("READ");
      if (eat("ONLY")) mode = MonetDbAccessMode::ReadOnly;
      else {
        expect("WRITE");
        mode = MonetDbAccessMode::ReadWrite;
      }
    }
    ddl.monetDbTableAccess = {mode, {begin, previous().range.end}};
    return true;
  }
  if (!at("TABLE", 1)) return false;
  if (!at("ADD") && !at("SET") && !at("DROP")) return false;
  auto &link = ddl.monetDbLink.emplace();
  link.action = at("ADD") ? Action::Add : at("SET") ? Action::Set : Action::Drop;
  link.origin.begin = take().range.begin;
  expect("TABLE");
  link.relation = referencedName(NameCompletionKind::Table);
  link.relationOrigin = {link.relation.front().range.begin, previous().range.end};
  if (link.action == Action::Drop) {
    link.cascade = eat("CASCADE");
    if (!link.cascade) link.restrict = eat("RESTRICT");
  } else if (eat("AS")) {
    expect("PARTITION");
    if (eat("FOR")) {
      expect("NULL");
      expect("VALUES");
      link.bound = Bound::NullOnly;
    } else if (eat("IN")) {
      link.bound = Bound::Values;
      expect("(");
      do {
        if (link.values.size() >= context_.options.limits.columnsPerQuery)
          fail("MonetDB partition value limit exceeded", DiagnosticCode::ResourceLimit);
        auto value = expression();
        requireScalar(value);
        link.values.push_back(value);
      } while (eat(","));
      expect(")");
    } else {
      expect("FROM");
      link.bound = Bound::Range;
      if (eat("RANGE")) {
        expect("MINVALUE");
      } else {
        link.lower = expression();
        requireScalar(link.lower);
      }
      expect("TO");
      if (eat("RANGE")) {
        expect("MAXVALUE");
      } else {
        link.upper = expression();
        requireScalar(link.upper);
      }
    }
    if (link.bound != Bound::NullOnly && eat("WITH")) {
      expect("NULL");
      expect("VALUES");
      link.withNullValues = true;
    }
  } else if (link.action == Action::Set) {
    fail("MonetDB SET TABLE requires AS PARTITION");
  }
  link.origin.end = previous().range.end;
  return true;
}

void validateMonetDbDdl(Compilation &c, const ModelStatement &query, const TableDefinition *table,
                         const CatalogSnapshot *catalog) {
  const auto &ddl = *query.ddl;
  if (ddl.monetDbIndex) {
    const auto &index = *ddl.monetDbIndex;
    if (!table) {
      if (catalog && catalog->tableLookupComplete(query.context, ddl.indexedTable))
        c.report(DiagnosticCode::UnknownTable, index.tableOrigin, "MonetDB index target table does not exist");
    } else if ((table->kindKnown && table->kind != ObjectKind::Table) ||
               (table->monetDbTableKind && *table->monetDbTableKind != Kind::Regular)) {
      c.report(DiagnosticCode::InvalidQueryShape, index.tableOrigin, "MonetDB indexes require a regular table");
    } else if (index.kind == MonetDbIndexKind::Imprints) {
      for (const auto &key : ddl.keys) {
        checkStop(c);
        const auto &written = query.expressions.at(key.expression);
        const auto column = std::find_if(table->columns.begin(), table->columns.end(),
                                        [&](const auto &entry) { return entry.name == written.name.front(); });
        if (column == table->columns.end()) continue;
        if (const auto &type = column->sqlType; type &&
            (type->arrayDimensions || type->structured || type->family == TypeFamily::Binary ||
             type->family == TypeFamily::VarBinary || type->family == TypeFamily::Bytes)) {
          c.report(DiagnosticCode::InvalidQueryShape, written.origin, "MonetDB imprints cannot index binary or structured columns");
        } else if (column->type == ValueType::String &&
                   table->monetDbAccessMode && *table->monetDbAccessMode != MonetDbAccessMode::ReadOnly) {
          c.report(DiagnosticCode::InvalidQueryShape, written.origin, "MonetDB string imprints require SET READ ONLY");
        }
      }
    }
  }
  if (query.kind == StatementKind::Truncate && catalog) {
    for (const auto &target : ddl.truncateTargets) {
      checkStop(c);
      const auto known = catalog->findTable(query.context, target.name);
      if (known && known->monetDbAccessMode && *known->monetDbAccessMode != MonetDbAccessMode::ReadWrite)
        c.report(DiagnosticCode::InvalidQueryShape, query.origin, "MonetDB TRUNCATE requires a read-write table");
    }
  }
  if (!ddl.monetDbLink) return;
  const auto &link = *ddl.monetDbLink;
  if (link.lower && link.upper) {
    const auto lower = integerConstant(query, link.lower), upper = integerConstant(query, link.upper);
    const auto &left = query.expressions.at(link.lower), &right = query.expressions.at(link.upper);
    const bool invalidRange = (lower && upper && *lower >= *upper) ||
                              (dateLiteral(left) && dateLiteral(right) && left.value >= right.value);
    if (invalidRange)
      c.report(DiagnosticCode::InvalidQueryShape, link.origin, "MonetDB partition lower bound must be less than its upper bound");
  }
  std::set<std::int64_t> integerValues;
  std::set<std::string_view> literalDates, literalStrings;
  for (const auto value : link.values) {
    checkStop(c);
    const auto &expression = query.expressions.at(value);
    if (expression.kind == ExprKind::Null) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "MonetDB list values use a separate WITH NULL VALUES clause");
      continue;
    }
    const auto integer = integerConstant(query, value);
    const bool duplicate = (integer && !integerValues.insert(*integer).second) ||
                           (dateLiteral(expression) && !literalDates.insert(expression.value).second) ||
                           (expression.kind == ExprKind::String && !literalStrings.insert(expression.value).second);
    if (duplicate)
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "duplicate MonetDB list partition value");
  }
  if (table && table->monetDbTableKind) {
    if (*table->monetDbTableKind != Kind::Merge && *table->monetDbTableKind != Kind::Replica) {
      c.report(DiagnosticCode::InvalidQueryShape, link.origin, "MonetDB table memberships require a merge or replica table");
    } else if (link.action != Action::Drop && table->monetDbPartitionStrategy) {
      const auto strategy = *table->monetDbPartitionStrategy;
      const bool supported = strategy == Strategy::None ? link.bound == Bound::None
          : link.bound == Bound::NullOnly || (strategy == Strategy::Range && link.bound == Bound::Range) ||
            (strategy == Strategy::Values && link.bound == Bound::Values);
      if (!supported)
        c.report(DiagnosticCode::InvalidQueryShape, link.origin, "MonetDB partition bounds must match the parent table strategy");
    }
  }
  if (!catalog || !catalog->current()) return;
  const auto child = catalog->findTable(query.context, link.relation);
  if (!child) {
    if (catalog->tableLookupComplete(query.context, link.relation))
      c.report(DiagnosticCode::UnknownTable, link.relationOrigin, "MonetDB member table is not in the catalog");
    return;
  }
  if (!table || link.action == Action::Drop) return;
  if (child->database == table->database && child->schema == table->schema && child->name == table->name)
    c.report(DiagnosticCode::InvalidQueryShape, link.relationOrigin, "MonetDB table cannot be a member of itself");
  else if (table->complete && child->complete && !compatibleColumns(*table, *child))
    c.report(DiagnosticCode::InvalidQueryShape, link.relationOrigin, "MonetDB member columns must match the parent table");
}

} // namespace quesail::sql::compiler
