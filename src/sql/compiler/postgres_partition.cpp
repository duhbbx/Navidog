#include "postgres_partition.hpp"
#include "parser.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <charconv>
#include <set>

namespace quesail::sql::compiler {
std::string_view pgPartitionStrategyName(PgPartitionStrategy strategy) {
  switch (strategy) {
  case PgPartitionStrategy::Range: return "RANGE";
  case PgPartitionStrategy::List: return "LIST";
  case PgPartitionStrategy::Hash: return "HASH";
  case PgPartitionStrategy::Unpartitioned: return {};
  }
  return {};
}

void Parser::postgresPartitionSpec(DdlSyntax &ddl) {
  auto partition = std::make_shared<BasicPgPartitionSpec<NamePart, QualifiedName>>();
  partition->origin.begin = current().range.begin;
  const auto suggest = [&](std::initializer_list<const char *> keywords) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
  };
  if (!context_.options.postgresAtLeast(10))
    fail("declarative partitioning requires PostgreSQL 10 or later", DiagnosticCode::UnsupportedVersion);
  expect("PARTITION");
  suggest({"BY"});
  expect("BY");
  if (context_.options.postgresAtLeast(11)) suggest({"RANGE", "LIST", "HASH"});
  else suggest({"RANGE", "LIST"});
  if (eat("RANGE")) partition->strategy = PgPartitionStrategy::Range;
  else if (eat("LIST")) partition->strategy = PgPartitionStrategy::List;
  else if (at("HASH")) {
    if (!context_.options.postgresAtLeast(11))
      fail("hash partitioning requires PostgreSQL 11 or later", DiagnosticCode::UnsupportedVersion);
    take();
    partition->strategy = PgPartitionStrategy::Hash;
  } else fail("expected RANGE, LIST or HASH for PostgreSQL PARTITION BY");
  expect("(");
  do {
    syntaxNode();
    if (partition->keys.size() >= std::min<std::size_t>(32, context_.options.limits.columnsPerQuery))
      fail("PostgreSQL partition key count exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
    auto &key = partition->keys.emplace_back();
    key.origin.begin = current().range.begin;
    if (completionNameAhead()) {
      auto &columns = nameCompletionProbe_->partitionKeyColumns.emplace();
      for (const auto &definition : ddl.definitions) {
        const auto spelling = context_.ast.identifier(definition.name.identifier);
        columns.push_back(canonicalIdentifier(context_.dialect, spelling, definition.name.quoted));
      }
    }
    if (eat("(")) {
      key.expression = expression();
      requireScalar(key.expression);
      expect(")");
    } else {
      std::size_t parts = 1;
      while (parts < 8 && at(".", parts)) parts += 2;
      if (at("(", parts)) {
        key.expression = expression(0, true, true);
        requireScalar(key.expression);
        const auto &value = context_.ast.expression(key.expression);
        if (value.kind != ExprKind::Call && value.kind != ExprKind::Extract &&
            value.kind != ExprKind::Cast)
          fail("a PostgreSQL partition key expression needs parentheses");
      } else key.column = namePart();
    }
    if (eat("COLLATE")) key.collation = collationName();
    if (!at(",") && !at(")")) key.operatorClass = qualifiedName();
    key.origin.end = previous().range.end;
  } while (eat(","));
  expect(")");
  partition->origin.end = previous().range.end;
  ddl.postgresPartition = std::move(partition);
}
PgPartitionBounds Parser::postgresPartitionBounds() {
  PgPartitionBounds bounds;
  bounds.origin.begin = current().range.begin;
  const auto suggest = [&](std::initializer_list<const char *> keywords) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
  };
  suggest({"DEFAULT", "FOR VALUES"});
  if (eat("DEFAULT")) {
    if (!context_.options.postgresAtLeast(11))
      fail("default partitions require PostgreSQL 11 or later", DiagnosticCode::UnsupportedVersion);
    bounds.origin.end = previous().range.end;
    return bounds;
  }
  expect("FOR");
  suggest({"VALUES"});
  expect("VALUES");
  suggest({"IN", "FROM", "WITH"});
  const auto expressions = [&](std::vector<PgPartitionDatum> &list, bool range) {
    expect("(");
    do {
      syntaxNode();
      if (list.size() >= context_.options.limits.columnsPerQuery)
        fail("PostgreSQL partition bound exceeds the local analysis limit", DiagnosticCode::ResourceLimit);
      auto &datum = list.emplace_back();
      datum.origin.begin = current().range.begin;
      if (range && eat("MINVALUE")) datum.kind = PgPartitionDatumKind::Minimum;
      else if (range && eat("MAXVALUE")) datum.kind = PgPartitionDatumKind::Maximum;
      else {
        if (range) suggest({"MINVALUE", "MAXVALUE"});
        datum.expression = expression();
        requireScalar(datum.expression);
      }
      datum.origin.end = previous().range.end;
    } while (eat(","));
    expect(")");
  };
  if (eat("IN")) {
    bounds.kind = PgPartitionBoundKind::List;
    expressions(bounds.lower, false);
  } else if (eat("FROM")) {
    bounds.kind = PgPartitionBoundKind::Range;
    expressions(bounds.lower, true);
    suggest({"TO"});
    expect("TO");
    expressions(bounds.upper, true);
  } else if (eat("WITH")) {
    if (!context_.options.postgresAtLeast(11))
      fail("hash partition bounds require PostgreSQL 11 or later", DiagnosticCode::UnsupportedVersion);
    bounds.kind = PgPartitionBoundKind::Hash;
    expect("(");
    std::optional<std::uint32_t> modulus, remainder;
    do {
      suggest({"MODULUS", "REMAINDER"});
      const bool isModulus = eat("MODULUS");
      if (!isModulus) expect("REMAINDER");
      auto &destination = isModulus ? modulus : remainder;
      if (destination) fail("duplicate PostgreSQL hash partition bound option");
      const auto &token = current();
      if (token.kind != TokenKind::Number) fail("a hash partition bound requires an integer");
      std::uint32_t value = 0;
      const auto end = token.value.data() + token.value.size();
      const auto result = std::from_chars(token.value.data(), end, value);
      if (result.ec != std::errc{} || result.ptr != end)
        fail("a hash partition bound requires a nonnegative integer");
      take();
      destination = value;
    } while (eat(","));
    expect(")");
    if (!modulus || !remainder) fail("hash partition bounds require MODULUS and REMAINDER");
    bounds.modulus = *modulus;
    bounds.remainder = *remainder;
  } else fail("expected a PostgreSQL list, range or hash partition bound");
  bounds.origin.end = previous().range.end;
  return bounds;
}

void Parser::postgresPartitionLink(DdlSyntax &ddl, bool creating) {
  if (!context_.options.postgresAtLeast(10))
    fail("declarative partitioning requires PostgreSQL 10 or later", DiagnosticCode::UnsupportedVersion);
  auto link = std::make_shared<BasicPgPartitionLink<QualifiedName>>();
  if (creating) {
    expect("PARTITION");
    expect("OF");
  } else {
    link->action = eat("ATTACH") ? PgPartitionLinkAction::Attach : PgPartitionLinkAction::Detach;
    if (link->action == PgPartitionLinkAction::Detach) expect("DETACH");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"PARTITION"};
    expect("PARTITION");
  }
  link->relation = referencedName(NameCompletionKind::Table);
  link->relationOrigin = {link->relation.front().range.begin, link->relation.back().range.end};
  if (creating && eat("(")) {
    do {
      if (!constraintStart())
        fail("partition column options are not implemented", DiagnosticCode::UnsupportedSyntax);
      ddl.constraints.push_back(constraintSpec());
    } while (eat(","));
    expect(")");
  }
  if (link->action == PgPartitionLinkAction::Detach) {
    if (completionNameAhead() && context_.options.postgresAtLeast(14))
      nameCompletionProbe_->keywords = {"CONCURRENTLY", "FINALIZE"};
    if (at("CONCURRENTLY") || at("FINALIZE")) {
      if (!context_.options.postgresAtLeast(14))
        fail("concurrent detach and finalize require PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
      link->action = eat("CONCURRENTLY") ? PgPartitionLinkAction::DetachConcurrently : PgPartitionLinkAction::FinalizeDetach;
      if (link->action == PgPartitionLinkAction::FinalizeDetach) expect("FINALIZE");
    }
  } else {
    link->bounds = postgresPartitionBounds();
    if (link->action == PgPartitionLinkAction::Attach) {
      const auto status = featureStatus(context_.dialect, context_.options, SqlFeature::PolarDbSkipPartitionConstraintValidation);
      if (completionNameAhead() && status == FeatureStatus::Available)
        nameCompletionProbe_->keywords = {"NOCHECK_CONSTRAINT"};
      if (at("NOCHECK_CONSTRAINT")) {
        if (status == FeatureStatus::Unavailable)
          fail("NOCHECK_CONSTRAINT requires the PolarDB PostgreSQL profile", DiagnosticCode::UnsupportedSyntax);
        if (status == FeatureStatus::RequiresNewerVersion)
          fail("NOCHECK_CONSTRAINT requires the verified PolarDB PostgreSQL 17 grammar", DiagnosticCode::UnsupportedVersion);
        link->polarSkipConstraintValidation = take().range;
      }
      if (at("WITHOUT")) fail("PostgreSQL ATTACH PARTITION does not have a WITHOUT VALIDATION option");
    }
  }
  if (link->action != PgPartitionLinkAction::Attach && at("NOCHECK_CONSTRAINT"))
    fail("NOCHECK_CONSTRAINT can only follow an ATTACH PARTITION bound");
  ddl.postgresPartitionLink = std::move(link);
}

void validatePgPartition(Compilation &compilation, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  const auto &partition = *ddl.postgresPartition;
  if (partition.strategy == PgPartitionStrategy::List && partition.keys.size() != 1)
    compilation.report(DiagnosticCode::InvalidQueryShape, partition.origin,
                       "PostgreSQL LIST partitioning requires exactly one key");
  std::vector<std::string_view> keyColumns;
  std::vector<bool> visited(query.expressions.size());
  const auto hasColumn = [&](std::string_view name) {
    if (ddl.postgresPartitionLink) {
      const auto table = query.tables.empty() ? nullptr : query.tables.front().definition;
      if (!table || !table->complete || !table->arityKnown) return true;
      return std::any_of(table->columns.begin(), table->columns.end(), [&](const auto &column) {
        return column.name == name;
      });
    }
    return std::any_of(ddl.definitions.begin(), ddl.definitions.end(), [&](const auto &column) {
      return column.name == name;
    });
  };
  for (const auto &key : partition.keys) {
    checkStop(compilation);
    if (key.column) {
      if (!hasColumn(*key.column))
        compilation.report(DiagnosticCode::UnknownColumn, key.origin, "partition key column is not declared: " + *key.column);
      keyColumns.push_back(*key.column);
      continue;
    }
    const auto &root = query.expressions.at(key.expression);
    if (root.kind == ExprKind::Name && root.binding && !root.name.empty()) keyColumns.push_back(root.name.back());
    if (root.kind == ExprKind::Number || root.kind == ExprKind::String ||
        root.kind == ExprKind::Boolean || root.kind == ExprKind::Null)
      compilation.report(DiagnosticCode::InvalidQueryShape, key.origin, "a partition key cannot be constant");
    std::vector<ExprId> work{key.expression};
    while (!work.empty()) {
      checkStop(compilation);
      const auto id = work.back();
      work.pop_back();
      if (visited[id]) continue;
      visited[id] = true;
      const auto &value = query.expressions.at(id);
      const auto kind = callKind(value, Dialect::PostgreSQL);
      const auto volatility = value.kind == ExprKind::Call ? callVolatility(value, Dialect::PostgreSQL) :
          FunctionVolatility::Unknown;
      if (value.query || value.kind == ExprKind::Window || value.kind == ExprKind::Parameter ||
          kind == RoutineKind::Aggregate || kind == RoutineKind::Window || kind == RoutineKind::TableFunction ||
          volatility == FunctionVolatility::Volatile || volatility == FunctionVolatility::Stable) {
        compilation.report(DiagnosticCode::InvalidQueryShape, value.origin,
                           "partition keys require immutable scalar expressions over table columns");
        break;
      }
      work.insert(work.end(), value.operands.begin(), value.operands.end());
    }
  }
  const auto validateUnique = [&](const auto &constraint, std::string_view inlineColumn) {
    if (constraint.kind != ConstraintKind::PrimaryKey && constraint.kind != ConstraintKind::Unique) return;
    if (keyColumns.size() != partition.keys.size()) {
      compilation.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                         "a unique or primary key cannot use an expression-based PostgreSQL partition key");
      return;
    }
    const auto includes = [&](std::string_view key) {
      if (constraint.columns.empty()) return key == inlineColumn;
      return std::any_of(constraint.columns.begin(), constraint.columns.end(),
                         [&](const auto &column) { return column == key; });
    };
    if (!std::all_of(keyColumns.begin(), keyColumns.end(), includes))
      compilation.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
                         "a unique or primary key must include every PostgreSQL partition key column");
  };
  for (const auto &constraint : ddl.constraints) validateUnique(constraint, {});
  for (const auto &column : ddl.definitions)
    for (const auto &constraint : column.constraints) validateUnique(constraint, column.name);
}

void validatePgPartitionLink(Compilation &compilation, const ModelStatement &query, const CatalogSnapshot *catalog) {
  const auto &ddl = *query.ddl;
  const auto &link = *ddl.postgresPartitionLink;
  const auto issue = [&](SourceRange range, std::string message) {
    compilation.report(DiagnosticCode::InvalidQueryShape, range, std::move(message));
  };
  const bool creating = link.action == PgPartitionLinkAction::CreateChild;
  const auto &parentName = creating ? link.relation : ddl.name;
  const auto &childName = creating ? ddl.name : link.relation;
  if (parentName == childName) issue(link.relationOrigin, "a partition cannot be its own parent");
  std::optional<TableDefinition> parent;
  if (catalog && catalog->current()) {
    parent = catalog->findTable(query.context, parentName);
    if (parent && (parent->kind != ObjectKind::Table || parent->postgresPartitionStrategy == PgPartitionStrategy::Unpartitioned))
      issue(link.relationOrigin, "this PostgreSQL partition parent is not a partitioned table");
    if (!parent && !ddl.ifExists && catalog->tableLookupComplete(query.context, parentName))
      compilation.report(DiagnosticCode::UnknownTable, link.relationOrigin, "unknown PostgreSQL partition parent");
    if (!creating && (!ddl.ifExists || parent)) {
      const auto child = catalog->findTable(query.context, childName);
      if (!child && catalog->tableLookupComplete(query.context, childName))
        compilation.report(DiagnosticCode::UnknownTable, link.relationOrigin, "unknown PostgreSQL partition child");
      if (link.action == PgPartitionLinkAction::Attach && parent && child &&
          parent->complete && parent->arityKnown && child->complete && child->arityKnown) {
        std::set<std::string_view> childColumns;
        for (const auto &column : child->columns) {
          checkStop(compilation);
          childColumns.insert(column.name);
        }
        const auto missingParentColumn = std::any_of(parent->columns.begin(), parent->columns.end(),
            [&](const auto &column) {
              checkStop(compilation);
              return childColumns.count(column.name) == 0;
            });
        if (missingParentColumn || parent->columns.size() != child->columns.size())
          issue(link.relationOrigin, "the child and its PostgreSQL partition parent must have the same columns");
      }
    }
  }
  if (!link.bounds) return;
  const auto &bounds = *link.bounds;
  using Kind = PgPartitionBoundKind;
  if (parent && parent->postgresPartitionStrategy && parent->postgresPartitionStrategy != PgPartitionStrategy::Unpartitioned) {
    const auto strategy = *parent->postgresPartitionStrategy;
    if ((strategy == PgPartitionStrategy::Range && bounds.kind != Kind::Range && bounds.kind != Kind::Default) ||
        (strategy == PgPartitionStrategy::List && bounds.kind != Kind::List && bounds.kind != Kind::Default) ||
        (strategy == PgPartitionStrategy::Hash && bounds.kind != Kind::Hash))
      issue(bounds.origin, "partition boundary does not match the parent's partitioning strategy");
    if (bounds.kind == Kind::Range && parent->postgresPartitionArity &&
        (bounds.lower.size() != parent->postgresPartitionArity || bounds.upper.size() != parent->postgresPartitionArity))
      issue(bounds.origin, "partition range endpoint width must equal the number of parent keys");
  }
  if (bounds.kind == Kind::Range && bounds.lower.size() != bounds.upper.size())
    issue(bounds.origin, "partition range endpoints require the same number of values");
  if (bounds.kind == Kind::Hash &&
      (!bounds.modulus || bounds.modulus > 2147483647u || bounds.remainder >= bounds.modulus))
    issue(bounds.origin, "hash partition bounds require 1 <= MODULUS <= 2147483647 and 0 <= REMAINDER < MODULUS");
  const auto checkValues = [&](const std::vector<PgPartitionDatum> &values) {
    auto unbounded = PgPartitionDatumKind::Expression;
    for (const auto &datum : values) {
      if (unbounded != PgPartitionDatumKind::Expression && unbounded != datum.kind)
        issue(datum.origin, "partition values after MINVALUE or MAXVALUE must use the same sentinel");
      if (datum.kind != PgPartitionDatumKind::Expression) {
        if (unbounded == PgPartitionDatumKind::Expression) unbounded = datum.kind;
        continue;
      }
      std::vector<ExprId> work{datum.expression};
      while (!work.empty()) {
        checkStop(compilation);
        const auto id = work.back();
        work.pop_back();
        const auto &value = query.expressions.at(id);
        const auto kind = callKind(value, Dialect::PostgreSQL);
        if (value.query || value.kind == ExprKind::Window || value.kind == ExprKind::Name ||
            value.kind == ExprKind::Star || value.kind == ExprKind::Parameter || kind == RoutineKind::Aggregate ||
            kind == RoutineKind::Window || kind == RoutineKind::TableFunction) {
          issue(value.origin, "partition bounds require variable-free scalar expressions");
          break;
        }
        if (id == datum.expression && bounds.kind == Kind::Range && value.kind == ExprKind::Null)
          issue(value.origin, "NULL is unavailable as a range partition bound");
        work.insert(work.end(), value.operands.begin(), value.operands.end());
      }
    }
  };
  checkValues(bounds.lower);
  checkValues(bounds.upper);
}
} // namespace quesail::sql::compiler
