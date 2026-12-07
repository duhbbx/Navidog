#include "frontends.hpp"

#include <charconv>
#include <limits>
#include <map>
#include <set>

namespace quesail::sql::compiler {
namespace {
using Distribution = SynapseDistribution;
using Storage = SynapseStorage;

bool stringType(const SqlType &type) {
  return type.family == TypeFamily::String || type.family == TypeFamily::Character || type.family == TypeFamily::VarCharacter;
}

std::optional<std::int64_t> fixedInteger(const ModelStatement &query, ExprId id) {
  const auto *value = &query.expressions.at(id);
  bool negative = false;
  if (value->kind == ExprKind::Unary && value->operands.size() == 1 && (value->value == "-" || value->value == "+")) {
    negative = value->value == "-";
    value = &query.expressions.at(value->operands.front());
  }
  if (value->kind != ExprKind::Number) return {};
  const auto written = negative ? "-" + value->value : value->value;
  std::int64_t integer = 0;
  const auto end = written.data() + written.size();
  const auto parsed = std::from_chars(written.data(), end, integer);
  if (parsed.ec != std::errc{} || parsed.ptr != end) return {};
  return integer;
}

bool variablePartitionBoundary(const ModelStatement &query, ExprId root) {
  std::vector<ExprId> pending{root};
  while (!pending.empty()) {
    const auto id = pending.back();
    pending.pop_back();
    const auto &value = query.expressions.at(id);
    if (value.kind == ExprKind::Parameter || value.kind == ExprKind::Variable || value.kind == ExprKind::Name ||
        value.kind == ExprKind::Subquery || value.kind == ExprKind::Exists || value.query) return true;
    pending.insert(pending.end(), value.operands.begin(), value.operands.end());
  }
  return false;
}
} // namespace

std::optional<Statement> SynapseParser::dialectStatement() {
  if (at("RENAME") && at("OBJECT", 1)) {
    Statement result;
    result.kind = StatementKind::Alter;
    auto &ddl = result.ddl.emplace();
    ddl.object = ObjectKind::Table;
    const auto begin = take().range.begin;
    expect("OBJECT");
    eat("::");
    ddl.name = referencedName(NameCompletionKind::Table);
    if (ddl.name.size() > 3 || context_.ast.identifier(ddl.name.back().identifier).compare(0, 1, "#") == 0)
      fail("Synapse RENAME OBJECT requires a permanent user table");
    expect("TO");
    auto &rename = ddl.actions.emplace_back();
    rename.kind = AlterKind::RenameTable;
    rename.newName = namePart();
    rename.origin = {begin, previous().range.end};
    return result;
  }
  if (!at("ALTER") || !at("DATABASE", 1) || !at("SCOPED", 2)) return {};
  const auto begin = take().range.begin;
  expect("DATABASE");
  expect("SCOPED");
  expect("CONFIGURATION");
  expect("SET");
  expect("DW_COMPATIBILITY_LEVEL");
  expect("=");
  const bool automatic = eat("AUTO");
  const auto value = automatic ? 0 : ddlUnsignedInteger();
  if (!automatic && value != 10 && value != 20 && value != 30 && value != 40 && value != 50 && value != 9000)
    fail("invalid Synapse DW_COMPATIBILITY_LEVEL", DiagnosticCode::InvalidQueryShape);
  Statement result;
  result.kind = StatementKind::Alter;
  result.synapseCompatibility = SynapseCompatibility{static_cast<std::uint16_t>(value), {begin, previous().range.end}};
  return result;
}

bool SynapseParser::createDialectDdl(Statement &statement, DdlSyntax &ddl) {
  if (ddl.object != ObjectKind::Table) return false;
  if (ddl.ifNotExists || ddl.orReplace || ddl.name.size() > 3)
    fail("Synapse dedicated pool CREATE TABLE takes a table name with at most two qualifiers");
  auto &layout = ddl.synapseTable.emplace();
  const auto &table = context_.ast.identifier(ddl.name.back().identifier);
  const bool local = !table.empty() && table.front() == '#';
  if (local && (table.compare(0, 2, "##") == 0 || ddl.name.size() != 1))
    fail("Synapse supports only unqualified local temporary table names");
  bool definitionList = false;
  if (eat("(")) {
    definitionList = true;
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
  if (at("WITH")) layoutOptions(layout);
  if (eat("AS")) {
    if (!ddl.definitions.empty() || !ddl.constraints.empty())
      fail("Synapse CTAS accepts output column names without declarations");
    if (layout.distribution == Distribution::Default)
      fail("Synapse CTAS requires an explicit DISTRIBUTION option");
    if (!at("SELECT") && !at("WITH") && !at("(")) fail("expected a Synapse CTAS query");
    statement.source = storeQuery(select(false, true));
    if (eat("OPTION")) {
      const auto begin = previous().range.begin;
      expect("(");
      expect("MAXDOP");
      const auto value = ddlUnsignedInteger();
      if (value > static_cast<std::uint64_t>(std::numeric_limits<std::int32_t>::max()))
        fail("MAXDOP must fit a 32-bit integer", DiagnosticCode::InvalidQueryShape);
      expect(")");
      layout.maxDop = static_cast<std::uint32_t>(value);
      layout.maxDopOrigin = {begin, previous().range.end};
    }
  } else if (!definitionList || ddl.definitions.empty()) {
    fail("Synapse CREATE TABLE requires column definitions or AS SELECT");
  }
  if (local && (layout.partition || layout.distribution == Distribution::Replicate))
    fail("Synapse local temporary tables cannot be partitioned or replicated");
  ddl.temporary = local;
  return true;
}

void SynapseParser::layoutOptions(BasicSynapseTable<NamePart> &layout) {
  const auto begin = current().range.begin;
  expect("WITH");
  expect("(");
  do {
    if (eat("DISTRIBUTION")) {
      if (layout.distribution != Distribution::Default) fail("duplicate Synapse table distribution");
      expect("=");
      if (eat("REPLICATE")) layout.distribution = Distribution::Replicate;
      else if (eat("ROUND_ROBIN")) layout.distribution = Distribution::RoundRobin;
      else {
        expect("HASH");
        layout.distribution = Distribution::Hash;
        expect("(");
        do {
          syntaxNode();
          if (layout.distributionKeys.size() >= 8)
            fail("Synapse HASH distribution supports at most eight columns", DiagnosticCode::InvalidQueryShape);
          const auto column = namePart();
          layout.distributionKeys.push_back(column);
          layout.distributionOrigins.push_back(column.range);
        } while (eat(","));
        expect(")");
      }
    } else if (at("HEAP") || at("CLUSTERED")) {
      if (layout.storage != Storage::Default) fail("duplicate Synapse table storage option");
      if (eat("HEAP")) layout.storage = Storage::Heap;
      else {
        expect("CLUSTERED");
        const bool columnstore = eat("COLUMNSTORE");
        expect("INDEX");
        layout.storage = columnstore ? Storage::Columnstore : Storage::ClusteredIndex;
        if (!columnstore || eat("ORDER")) {
          expect("(");
          do {
            syntaxNode();
            if (layout.indexKeys.size() >= context_.options.limits.columnsPerQuery)
              fail("Synapse index key count exceeds the column limit", DiagnosticCode::ResourceLimit);
            auto &key = layout.indexKeys.emplace_back();
            key.column = namePart();
            key.origin = key.column.range;
            if (!columnstore) {
              if (eat("ASC")) key.descending = false;
              else if (eat("DESC")) key.descending = true;
            }
            key.origin.end = previous().range.end;
          } while (eat(","));
          expect(")");
        }
      }
    } else if (eat("PARTITION")) {
      if (layout.partition) fail("duplicate Synapse table partition option");
      auto &partition = layout.partition.emplace();
      partition.origin.begin = previous().range.begin;
      expect("(");
      partition.column = namePart();
      partition.columnOrigin = partition.column.range;
      expect("RANGE");
      partition.right = eat("RIGHT");
      if (!partition.right) eat("LEFT");
      expect("FOR");
      expect("VALUES");
      expect("(");
      if (!at(")")) do {
        const auto bound = expression();
        requireScalar(bound);
        partition.boundaries.push_back(bound);
      } while (eat(","));
      expect(")");
      expect(")");
      partition.origin.end = previous().range.end;
    } else fail("expected a Synapse DISTRIBUTION, storage or PARTITION option");
  } while (eat(","));
  expect(")");
  layout.origin = {begin, previous().range.end};
}

void SynapseParser::validateColumnType(const BasicTypeSpec<QualifiedName> &type) {
  if (type.name.empty()) return;
  if (type.name.size() > 1) fail("Synapse dedicated pool does not support user-defined column types");
  const auto name = asciiUpper(context_.ast.identifier(type.name.front().identifier));
  static const std::set<std::string_view> unsupported{"GEOGRAPHY", "GEOMETRY", "HIERARCHYID", "IMAGE", "NTEXT",
      "ROWVERSION", "SQL_VARIANT", "TEXT", "TIMESTAMP", "XML"};
  if (unsupported.count(name)) {
    context_.report(DiagnosticCode::ExpectedToken, type.origin, "unsupported Synapse dedicated pool column type: " + name);
    throw ParseFailure{};
  }
}

void SynapseParser::customConstraintTail(BasicConstraint<NamePart, QualifiedName> &constraint) {
  if (constraint.kind != ConstraintKind::PrimaryKey && constraint.kind != ConstraintKind::Unique)
    fail("Synapse dedicated pool supports only non-enforced primary and unique key constraints");
  if (constraint.kind == ConstraintKind::PrimaryKey && constraint.clustering != PrimaryKeyClustering::Nonclustered)
    fail("Synapse PRIMARY KEY requires NONCLUSTERED");
  if (constraint.kind == ConstraintKind::Unique && constraint.clustering == PrimaryKeyClustering::Clustered)
    fail("Synapse UNIQUE NOT ENFORCED cannot declare a clustered index");
  expect("NOT");
  expect("ENFORCED");
  constraint.notEnforced = true;
}

void validateSynapseLayout(Compilation &c, const ModelStatement &query, const TableDefinition *source) {
  const auto &ddl = *query.ddl;
  const auto &layout = *ddl.synapseTable;
  if (layout.distributionKeys.size() > 1) {
    if (query.context.synapseMultiColumnDistribution == false)
      c.report(DiagnosticCode::InvalidQueryShape, layout.distributionOrigins.at(1), "Synapse multi-column distribution requires DW_COMPATIBILITY_LEVEL = 50");
    if (source && layout.storage == Storage::Heap)
      c.report(DiagnosticCode::InvalidQueryShape, layout.origin, "Synapse CTAS cannot populate a multi-column distributed HEAP table");
  }
  std::map<std::string, SqlType> columns;
  const auto key = [&](std::string_view name) {
    return c.options.sqlServerCaseSensitiveIdentifiers == true ? std::string(name) : asciiUpper(name);
  };
  bool complete = true;
  if (source) {
    complete = !ddl.columns.empty() || source->complete;
    if (ddl.columns.empty()) {
      for (const auto &column : source->columns)
        columns.emplace(key(column.name), column.sqlType ? *column.sqlType : SqlType{});
    } else {
      for (std::size_t i = 0; i < ddl.columns.size(); ++i) {
        const auto &name = ddl.columns[i];
        const auto *type = i < source->columns.size() ? source->columns[i].sqlType.get() : nullptr;
        if (!columns.emplace(key(name), type ? *type : SqlType{}).second)
          c.report(DiagnosticCode::DuplicateAlias, query.origin, "duplicate Synapse CTAS output column: " + name);
      }
    }
  } else {
    for (const auto &column : ddl.definitions) {
      const auto type = resolveDeclaredType(column.type, c.model.sourceProfile(), TypeUse::Declaration).type;
      columns.emplace(key(column.name), type);
    }
  }
  const auto find = [&](const std::string &name, SourceRange origin) -> const SqlType * {
    const auto found = columns.find(key(name));
    if (found != columns.end()) return &found->second;
    if (complete) c.report(DiagnosticCode::UnknownColumn, origin, "unknown Synapse layout column: " + name);
    return nullptr;
  };
  std::set<std::string> distribution;
  for (std::size_t i = 0; i < layout.distributionKeys.size(); ++i) {
    const auto &name = layout.distributionKeys[i];
    const auto origin = layout.distributionOrigins[i];
    if (!distribution.insert(key(name)).second)
      c.report(DiagnosticCode::DuplicateAlias, origin, "duplicate Synapse hash distribution column: " + name);
    if (const auto *type = find(name, origin); type && type->flavor == "max")
      c.report(DiagnosticCode::InvalidQueryShape, origin, "Synapse distribution columns cannot use MAX length types");
  }
  std::set<std::string> index;
  for (const auto &column : layout.indexKeys) {
    checkStop(c);
    if (!index.insert(key(column.column)).second)
      c.report(DiagnosticCode::DuplicateAlias, column.origin, "duplicate Synapse index column: " + column.column);
    if (const auto *type = find(column.column, column.origin);
        type && layout.storage == Storage::Columnstore && stringType(*type))
      c.report(DiagnosticCode::InvalidQueryShape, column.origin, "Synapse ordered columnstore keys cannot be strings");
  }
  if (!layout.partition) return;
  const auto &partition = *layout.partition;
  const auto *type = find(partition.column, partition.columnOrigin);
  std::set<std::int64_t> integers;
  for (const auto bound : partition.boundaries) {
    checkStop(c);
    const auto &value = query.expressions.at(bound);
    if (value.kind == ExprKind::Null || variablePartitionBoundary(query, bound))
      c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Synapse partition boundaries require non-NULL constant expressions");
    if (type && type->family == TypeFamily::Integer)
      if (const auto integer = fixedInteger(query, bound); integer && !integers.insert(*integer).second)
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Synapse partition boundary is duplicated");
  }
}
} // namespace quesail::sql::compiler
