#include "parser.hpp"
#include <algorithm>
#include <array>
#include <limits>
#include <set>

namespace navidog::sql::compiler {
namespace {
using Action = PostgresStatisticsAction;
using Kind = PostgresStatisticsKind;
constexpr std::array<std::string_view, 3> kinds{"ndistinct", "dependencies", "mcv"};
} // namespace

std::string_view postgresStatisticsKindName(PostgresStatisticsKind kind) {
  return kinds.at(static_cast<std::size_t>(kind));
}

Statement Parser::postgresStatisticsStatement() {
  using Role = RowPolicyRoleKind;
  const bool create = eat("CREATE");
  const bool drop = !create && eat("DROP");
  if (!create && !drop) expect("ALTER");
  expect("STATISTICS");
  if (!context_.options.postgresAtLeast(10))
    fail("extended statistics require PostgreSQL 10 or later", DiagnosticCode::UnsupportedVersion);
  Statement statement;
  statement.kind = StatementKind::PostgresStatistics;
  auto &statistics = statement.postgresStatistics.emplace();
  const auto offer = [&](std::initializer_list<std::string_view> choices) {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    for (auto candidate : choices) nameCompletionProbe_->keywords.emplace_back(candidate);
    nameCompletionProbe_->keywordPunctuation = true;
  };
  const auto objectName = [&] {
    auto name = qualifiedName();
    if (name.size() > 2) fail("a statistics object may have only a schema qualifier");
    statistics.names.push_back(std::move(name));
  };
  if (create) {
    offer({"IF NOT EXISTS", "ON"});
    if (eat("IF")) {
      offer({"NOT EXISTS"});
      expect("NOT");
      offer({"EXISTS"});
      expect("EXISTS");
      statistics.ifNotExists = true;
    }
    if (!at("(") && !at("ON")) {
      objectName();
    } else if (statistics.ifNotExists || !context_.options.postgresAtLeast(16)) {
      fail("this CREATE STATISTICS requires an explicit statistics name");
    }
    offer({"ON"});
    if (eat("(")) {
      do {
        offer({"ndistinct", "dependencies"});
        if (context_.options.postgresAtLeast(12)) offer({"mcv"});
        syntaxNode();
        const auto option = namePart();
        const auto spelling = canonicalIdentifier(context_.dialect,
            context_.ast.identifier(option.identifier), option.quoted);
        const auto selected = std::find(kinds.begin(), kinds.end(), spelling);
        if (selected == kinds.end()) fail("unknown PostgreSQL statistics kind: " + spelling);
        const auto kind = static_cast<Kind>(selected - kinds.begin());
        if (kind == Kind::MostCommonValues && !context_.options.postgresAtLeast(12))
          fail("MCV statistics require PostgreSQL 12 or later", DiagnosticCode::UnsupportedVersion);
        statistics.kinds.push_back(kind);
      } while (eat(","));
      expect(")");
    }
    offer({"ON"});
    expect("ON");
    do {
      syntaxNode();
      PostgresStatisticsElement element;
      element.origin.begin = current().range.begin;
      element.parenthesized = eat("(");
      element.expression = element.parenthesized ? expression() : primary();
      const auto &value = context_.ast.expression(element.expression);
      const bool column = value.kind == ExprKind::Name && value.name.size() == 1;
      if (element.parenthesized) {
        expect(")");
      } else if (!column && value.kind != ExprKind::Call && value.kind != ExprKind::Cast && value.kind != ExprKind::Extract) {
        fail("statistics expressions require parentheses");
      }
      if (!column && !context_.options.postgresAtLeast(14))
        fail("statistics expressions require PostgreSQL 14 or later", DiagnosticCode::UnsupportedVersion);
      requireScalar(element.expression);
      element.origin.end = previous().range.end;
      statistics.elements.push_back(element);
    } while (eat(","));
    offer({"FROM"});
    expect("FROM");
    TableSource source;
    source.range.begin = current().range.begin;
    const bool only = eat("ONLY");
    const bool wrapped = only && eat("(");
    source.name = referencedName(NameCompletionKind::Relation);
    if (wrapped) expect(")");
    if (only) source.inheritance = TableInheritance::Only;
    else if (eat("*")) source.inheritance = TableInheritance::IncludeDescendants;
    statistics.relationAlias = alias(true);
    if (at(",") || at("JOIN") || at("LEFT") || at("RIGHT") || at("FULL") || at("INNER") || at("CROSS"))
      fail("CREATE STATISTICS accepts exactly one source relation");
    source.range.end = previous().range.end;
    Relation leaf;
    leaf.range = source.range;
    statement.tables.push_back(std::move(source));
    statement.from = relation(statement, std::move(leaf));
    return statement;
  }

  if (eat("IF")) {
    offer({"EXISTS"});
    expect("EXISTS");
    statistics.ifExists = true;
  }
  objectName();
  if (drop) {
    statistics.action = Action::Drop;
    while (eat(",")) {
      syntaxNode();
      objectName();
    }
    offer({"CASCADE", "RESTRICT"});
    if (eat("CASCADE")) statistics.dropBehavior = DropBehavior::Cascade;
    else if (eat("RESTRICT")) statistics.dropBehavior = DropBehavior::Restrict;
    return statement;
  }

  offer({"SET STATISTICS", "SET SCHEMA", "RENAME TO", "OWNER TO"});
  if (eat("SET")) {
    offer({"STATISTICS", "SCHEMA"});
    if (eat("SCHEMA")) {
      statistics.action = Action::SetSchema;
      statistics.newName = namePart();
    } else {
      expect("STATISTICS");
      statistics.action = Action::Target;
      statistics.targetOrigin.begin = current().range.begin;
      if (context_.options.postgresAtLeast(17)) offer({"DEFAULT"});
      if (eat("DEFAULT")) {
        if (!context_.options.postgresAtLeast(17))
          fail("DEFAULT statistics target requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
      } else {
        const bool negative = eat("-");
        if (!negative) eat("+");
        const auto magnitude = ddlUnsignedInteger();
        const auto maximum = static_cast<std::uint64_t>(std::numeric_limits<int>::max());
        if (magnitude > maximum + (negative ? 1u : 0u))
          fail("statistics target is outside the PostgreSQL integer range");
        statistics.target = static_cast<int>(negative ? -static_cast<std::int64_t>(magnitude)
                                                      : static_cast<std::int64_t>(magnitude));
      }
      statistics.targetOrigin.end = previous().range.end;
    }
  } else if (eat("RENAME")) {
    expect("TO");
    statistics.action = Action::Rename;
    statistics.newName = namePart();
  } else {
    expect("OWNER");
    expect("TO");
    offer({"CURRENT_ROLE", "CURRENT_USER", "SESSION_USER"});
    statistics.action = Action::Owner;
    if (eat("CURRENT_ROLE")) statistics.owner.kind = Role::CurrentRole;
    else if (eat("CURRENT_USER")) statistics.owner.kind = Role::CurrentUser;
    else if (eat("SESSION_USER")) statistics.owner.kind = Role::SessionUser;
    else statistics.owner.name = namePart();
  }
  if (statistics.ifExists && statistics.action != Action::Target)
    fail("ALTER STATISTICS IF EXISTS is available for setting the statistics target");
  return statement;
}

void validatePostgresStatistics(Compilation &compilation, const ModelStatement &statement) {
  const auto &statistics = *statement.postgresStatistics;
  if (statistics.action == Action::Target && statistics.target && *statistics.target < -1) {
    compilation.report(DiagnosticCode::InvalidQueryShape, statistics.targetOrigin,
                       "a PostgreSQL statistics target cannot be below -1");
  }
  if (statistics.action != Action::Create) return;
  if (statistics.elements.size() > 8)
    compilation.report(DiagnosticCode::InvalidQueryShape, statistics.elements[8].origin,
                       "a PostgreSQL statistics object supports at most eight dimensions");
  if (!statement.tables.empty()) {
    const auto &table = statement.tables.front();
    if (table.definition && table.definition->kind != ObjectKind::Table &&
        table.definition->kind != ObjectKind::MaterializedView)
      compilation.report(DiagnosticCode::InvalidQueryShape, table.sourceNameOrigin,
                         "statistics require a table, foreign table, or materialized view");
  }
  std::set<std::string> columns;
  std::set<std::string_view> expressions;
  for (const auto &element : statistics.elements) {
    checkStop(compilation);
    const auto &value = statement.expressions.at(element.expression);
    const bool column = value.kind == ExprKind::Name && !value.name.empty();
    if (statistics.elements.size() == 1) {
      if (column) {
        compilation.report(DiagnosticCode::InvalidQueryShape, element.origin,
                           "column statistics require at least two columns or expressions");
      } else if (!statistics.kinds.empty()) {
        compilation.report(DiagnosticCode::InvalidQueryShape, element.origin,
                           "statistics kinds cannot be specified for a single expression");
      }
    }
    if (column) {
      if (!columns.insert(value.name.back()).second)
        compilation.report(DiagnosticCode::InvalidQueryShape, element.origin,
                           "column appears more than once in the statistics definition");
    } else if (!expressions.emplace(compilation.source.slice(value.origin)).second) {
      compilation.report(DiagnosticCode::InvalidQueryShape, element.origin,
                         "expression appears more than once in the statistics definition");
    }
    if (value.kind == ExprKind::Null)
      compilation.report(DiagnosticCode::InvalidQueryShape, element.origin,
                         "a NULL statistics expression must have an explicit type");
    constexpr std::array<std::string_view, 6> systemColumns{"tableoid", "ctid", "xmin", "xmax", "cmin", "cmax"};
    std::vector<ExprId> work{element.expression};
    while (!work.empty()) {
      checkStop(compilation);
      const auto &node = statement.expressions.at(work.back());
      work.pop_back();
      if (node.kind == ExprKind::Name && !node.name.empty() &&
          std::find(systemColumns.begin(), systemColumns.end(), node.name.back()) != systemColumns.end())
        compilation.report(DiagnosticCode::InvalidQueryShape, node.origin,
                           "statistics cannot include a PostgreSQL system column");
      work.insert(work.end(), node.operands.begin(), node.operands.end());
    }
  }
}
} // namespace navidog::sql::compiler
