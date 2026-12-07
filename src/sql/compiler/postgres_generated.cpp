#include "parser.hpp"
#include "quesail/sql/compiler/operator_catalog.hpp"
#include <algorithm>
#include <array>
#include <map>
#include <set>

namespace quesail::sql::compiler {
namespace {
using Storage = PostgresGeneratedStorage;
using ColumnSpec = BasicColumnSpec<std::string, std::vector<std::string>>;
using GeneratedColumns = std::map<std::string_view, Storage>;

bool refersTo(const std::vector<std::string> &parts, const std::vector<std::string> &relation) {
  return !parts.empty() && parts.size() <= relation.size() + 1 &&
      std::equal(parts.rbegin() + 1, parts.rend(), relation.rbegin());
}

template<class Visitor>
void visitExpression(Compilation *c, const ModelStatement &q, ExprId root, Visitor visit) {
  if (!root) return;
  std::vector<ExprId> work{root};
  while (!work.empty()) {
    if (c) checkStop(*c);
    const auto &expression = q.expressions.at(work.back());
    work.pop_back();
    visit(expression);
    work.insert(work.end(), expression.operands.begin(), expression.operands.end());
  }
}

bool foreignType(const std::vector<std::string> &name) {
  return name.size() > 1 && name[name.size() - 2] != "pg_catalog";
}

const ColumnDefinition *boundColumn(const ModelStatement &query, const ModelExpression &expression) {
  if (!expression.binding || expression.binding->scope != query.id) return nullptr;
  const auto &binding = *expression.binding;
  const auto &table = query.tables.at(binding.table);
  if (!table.definition || binding.column >= table.definition->columns.size()) return nullptr;
  return &table.definition->columns[binding.column];
}

Storage boundStorage(const ModelStatement &query, const ModelExpression &expression) {
  const auto *column = boundColumn(query, expression);
  return column ? column->postgresGenerated : Storage::Unknown;
}

TypeFamily spannerStorageFamily(TypeFamily family) {
  switch (family) {
  case TypeFamily::Character:
  case TypeFamily::VarCharacter: return TypeFamily::String;
  case TypeFamily::Binary:
  case TypeFamily::VarBinary: return TypeFamily::Bytes;
  case TypeFamily::Decimal: return TypeFamily::Numeric;
  default: return family;
  }
}

void validateSpannerGenerationType(Compilation &c, const ModelStatement &query, const ColumnSpec &column) {
  const auto &expression = query.expressions.at(column.generated);
  const auto &actual = c.model.types.get(expression.sqlType);
  const auto expected = resolveDeclaredType(column.type, c.model.sourceProfile()).type;
  const auto source = expression.kind == ExprKind::String || expression.kind == ExprKind::Null
      ? TypeFamily::String : spannerStorageFamily(actual.family);
  const auto target = spannerStorageFamily(expected.family);
  if (source == TypeFamily::Unknown || source == TypeFamily::Null || target == TypeFamily::Unknown) return;
  const bool promotesInteger = !actual.arrayDimensions && source == TypeFamily::Integer &&
                               target == TypeFamily::Floating;
  if (actual.arrayDimensions != expected.arrayDimensions || (source != target && !promotesInteger))
    c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
             "Spanner generated expression type does not match column " + column.name);
}

void validateExpression(Compilation &c, const ModelStatement &q, ExprId root, bool virtualColumn,
                        std::string_view target, const GeneratedColumns &generated) {
  const auto &ddl = *q.ddl;
  const bool spanner = c.options.extension == SqlExtension::SpannerPostgres;
  visitExpression(&c, q, root, [&](const ModelExpression &expression) {
    const auto error = [&](std::string message) {
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin, std::move(message));
    };
    if (expression.kind == ExprKind::Name) {
      const auto *column = boundColumn(q, expression);
      if (spanner && column && column->sqlType && column->sqlType->flavor == "spanner-commit-timestamp")
        error("Spanner generated expressions cannot reference a commit-timestamp column");
      const auto system = postgresGenerationSystemColumn(ddl, expression);
      if (!system.empty() && system != "tableoid")
        error("only tableoid can be used as a PostgreSQL system column in a generation expression");
      if ((column && postgresGeneratedColumn(column->postgresGenerated)) ||
          (refersTo(expression.name, ddl.name) &&
           (expression.name.back() == target || generated.count(expression.name.back()))))
        error(spanner ? "Spanner generation expressions cannot reference a generated column"
                      : "PostgreSQL generation expressions cannot reference a generated column");
    }
    if (expression.kind == ExprKind::Parameter || expression.kind == ExprKind::Variable ||
        expression.kind == ExprKind::Default || expression.localSymbol)
      error("PostgreSQL generation expressions cannot use parameters, variables or DEFAULT");
    if (expression.kind == ExprKind::Call) {
      const auto volatility = callVolatility(expression, Dialect::PostgreSQL);
      if (volatility == FunctionVolatility::Stable || volatility == FunctionVolatility::Volatile)
        error(spanner ? "Spanner generation expressions require immutable functions"
                      : "PostgreSQL generation expressions require IMMUTABLE functions");
      else if (spanner && expression.name == std::vector<std::string>{"spanner", "pending_commit_timestamp"})
        error("Spanner generation expressions cannot use PENDING_COMMIT_TIMESTAMP");
      else if (!spanner && virtualColumn && ((!expression.routineSchema.empty() && expression.routineSchema != "pg_catalog") ||
                                  foreignType(expression.name)))
        error("PostgreSQL virtual generated columns require built-in functions");
    }
    if (!spanner && virtualColumn && expression.castType && foreignType(expression.castType->name))
      error("PostgreSQL virtual generated columns cannot cast to a user-defined data type");
  });
}

void validateConstraints(Compilation &c, const ModelStatement &q) {
  const auto &ddl = *q.ddl;
  const bool spanner = c.options.extension == SqlExtension::SpannerPostgres;
  GeneratedColumns generated;
  const auto table = std::find_if(q.tables.rbegin(), q.tables.rend(), [&](const auto &candidate) {
    return candidate.definition && candidate.name == ddl.name;
  });
  if (table != q.tables.rend())
    for (const auto &column : table->definition->columns)
      if (postgresGeneratedColumn(column.postgresGenerated))
        generated.emplace(column.name, column.postgresGenerated);
  const auto remember = [&](const ColumnSpec &column) {
    if (column.generated)
      generated.insert_or_assign(column.name, column.stored ? Storage::Stored : Storage::Virtual);
  };
  for (const auto &column : ddl.definitions) remember(column);
  for (const auto &action : ddl.actions)
    if (action.column) remember(*action.column);
  const auto check = [&](const auto &constraint) {
    if (constraint.kind == ConstraintKind::Check || (spanner && constraint.kind != ConstraintKind::PrimaryKey)) return;
    const auto isVirtual = [&](const auto &name) {
      const auto field = generated.find(name);
      return field != generated.end() && field->second == Storage::Virtual;
    };
    if (std::any_of(constraint.columns.begin(), constraint.columns.end(), isVirtual))
      c.report(DiagnosticCode::InvalidQueryShape, constraint.origin,
               spanner ? "Spanner primary-key generated columns must be STORED"
                       : "PostgreSQL virtual generated columns cannot be used in primary, unique or foreign keys");
  };
  const auto column = [&](const ColumnSpec &spec) {
    if (spec.generated) {
      if (spanner) {
        validateSpannerGenerationType(c, q, spec);
        if (!spec.stored && spec.nullable == false)
          c.report(DiagnosticCode::InvalidQueryShape, spec.origin,
                   "Spanner virtual generated columns cannot be NOT NULL");
        if (resolveDeclaredType(spec.type, c.model.sourceProfile()).type.flavor == "spanner-commit-timestamp")
          c.report(DiagnosticCode::InvalidQueryShape, spec.type.origin,
                   "Spanner generated columns cannot have the COMMIT_TIMESTAMP type");
      } else if (!spec.stored && foreignType(spec.type.name))
        c.report(DiagnosticCode::InvalidQueryShape, spec.type.origin,
                 "PostgreSQL virtual generated columns require a built-in data type");
      validateExpression(c, q, spec.generated, !spec.stored, spec.name, generated);
    }
    for (const auto &constraint : spec.constraints) check(constraint);
  };
  for (const auto &spec : ddl.definitions) column(spec);
  for (const auto &constraint : ddl.constraints) check(constraint);
  for (const auto &action : ddl.actions) {
    if (action.kind == AlterKind::SetGenerationExpression && action.name) {
      const auto target = generated.find(*action.name);
      validateExpression(c, q, action.value, target != generated.end() && target->second == Storage::Virtual,
                         *action.name, generated);
    }
    if (action.column) column(*action.column);
    if (action.constraint) check(*action.constraint);
  }
}

void validateIndex(Compilation &c, const ModelStatement &query) {
  const auto &ddl = *query.ddl;
  const auto check = [&](const ModelExpression &expression) {
    if (expression.kind == ExprKind::Name && boundStorage(query, expression) == Storage::Virtual)
      c.report(DiagnosticCode::InvalidQueryShape, expression.origin,
               "PostgreSQL indexes cannot reference virtual generated columns");
  };
  for (const auto &key : ddl.keys) visitExpression(&c, query, key.expression, check);
  visitExpression(&c, query, ddl.predicate, check);
  for (const auto &table : query.tables) {
    if (!table.definition || table.name != ddl.indexedTable) continue;
    for (const auto &column : table.definition->columns)
      if (column.postgresGenerated == Storage::Virtual &&
          std::find(ddl.includeColumns.begin(), ddl.includeColumns.end(), column.name) != ddl.includeColumns.end())
        c.report(DiagnosticCode::InvalidQueryShape, query.origin,
                 "PostgreSQL indexes cannot include a virtual generated column: " + column.name);
  }
}
} // namespace

std::optional<Diagnostic> checkSpannerGeneratedColumnChange(
    const TableDefinition &table, const BasicAlterAction<std::string, std::vector<std::string>> &action) {
  if (!action.name) return {};
  const auto issue = [&](std::string message) {
    return Diagnostic{DiagnosticCode::InvalidQueryShape, action.origin, std::move(message)};
  };
  const auto &name = *action.name;
  const auto column = std::find_if(table.columns.begin(), table.columns.end(),
                                  [&](const auto &field) { return field.name == name; });
  if (column == table.columns.end()) return {};
  if (postgresGeneratedColumn(column->postgresGenerated)) {
    if (action.kind == AlterKind::AlterType)
      return issue("Spanner cannot alter the type of generated column " + name);
    if (action.kind == AlterKind::SetDefault)
      return issue("Spanner generated columns cannot have a default value");
    if (action.kind == AlterKind::SetNotNull && column->postgresGenerated == Storage::Virtual)
      return issue("Spanner virtual generated columns cannot be NOT NULL");
  }
  if (!table.spannerGeneratedDependencies) return {};
  const bool drop = action.kind == AlterKind::DropColumn;
  bool changesType = false;
  if (action.kind == AlterKind::AlterType && column->sqlType && action.type) {
    const auto &before = *column->sqlType;
    const auto after = resolveDeclaredType(*action.type,
        DialectProfile{Dialect::PostgreSQL, SqlExtension::SpannerPostgres}).type;
    const auto first = spannerStorageFamily(before.family), second = spannerStorageFamily(after.family);
    if (first != TypeFamily::Unknown && second != TypeFamily::Unknown)
      changesType = first != second || before.arrayDimensions != after.arrayDimensions ||
          (first == TypeFamily::Floating && before.bits && after.bits && before.bits != after.bits) ||
          (first == TypeFamily::Timestamp && before.flavor != after.flavor);
  }
  if (!drop && !changesType) return {};
  for (const auto &[generated, sources] : *table.spannerGeneratedDependencies)
    if (std::binary_search(sources.begin(), sources.end(), name))
      return issue("Spanner column " + name + " is referenced by generated column " + generated);
  return {};
}

void updateSpannerGeneratedDependencies(TableDefinition &table, const ModelStatement &query) {
  using Dependencies = TableDefinition::SpannerGeneratedDependencies;
  std::shared_ptr<Dependencies> changed;
  const auto edit = [&]() -> Dependencies & {
    if (!changed) changed = table.spannerGeneratedDependencies
        ? std::make_shared<Dependencies>(*table.spannerGeneratedDependencies)
        : std::make_shared<Dependencies>();
    return *changed;
  };
  const auto add = [&](const ColumnSpec &column) {
    if (!column.generated) return;
    std::set<std::string> sources;
    visitExpression(nullptr, query, column.generated, [&](const ModelExpression &expression) {
      if (const auto *field = boundColumn(query, expression); expression.kind == ExprKind::Name && field)
        sources.insert(field->name);
    });
    edit().insert_or_assign(column.name, std::vector<std::string>{sources.begin(), sources.end()});
  };
  for (const auto &column : query.ddl->definitions) add(column);
  for (const auto &action : query.ddl->actions) {
    if (action.kind == AlterKind::DropColumn && action.name && table.spannerGeneratedDependencies &&
        table.spannerGeneratedDependencies->count(*action.name))
      edit().erase(*action.name);
    if (action.kind == AlterKind::AddColumn && action.column &&
        std::none_of(table.columns.begin(), table.columns.end(),
                     [&](const auto &field) { return field.name == action.column->name; }))
      add(*action.column);
  }
  if (changed) table.spannerGeneratedDependencies = std::move(changed);
}

std::string_view postgresGenerationSystemColumn(const ModelDdl &ddl, const ModelExpression &expression) {
  if (expression.kind != ExprKind::Name || !refersTo(expression.name, ddl.name)) return {};
  constexpr std::array<std::string_view, 6> names{"tableoid", "ctid", "xmin", "xmax", "cmin", "cmax"};
  const auto found = std::find(names.begin(), names.end(), expression.name.back());
  return found == names.end() ? std::string_view{} : *found;
}

void validatePostgresGeneratedColumns(Compilation &c) {
  for (const auto &query : c.model.queries) {
    checkStop(c);
    if (!query.ddl) continue;
    const auto &ddl = *query.ddl;
    if (ddl.object == ObjectKind::Table && (query.kind == StatementKind::Create || query.kind == StatementKind::Alter))
      validateConstraints(c, query);
    if (ddl.object == ObjectKind::Index && query.kind == StatementKind::Create &&
        c.options.extension != SqlExtension::SpannerPostgres)
      validateIndex(c, query);
  }
}

void validateGeneratedColumnWrites(Compilation &c, const ModelStatement &q,
                                    std::optional<std::size_t> sourceWidth) {
  if ((q.kind != StatementKind::Insert && q.kind != StatementKind::Update && q.kind != StatementKind::Merge) ||
      !q.targetTable || !q.target || !q.target->definition || q.target->definition->kind != ObjectKind::Table)
    return;
  const auto &table = *q.target->definition;
  std::map<std::string_view, std::size_t> generated;
  for (std::size_t i = 0; i < table.columns.size(); ++i) {
    checkStop(c);
    const auto &column = table.columns[i];
    if (postgresGeneratedColumn(column.postgresGenerated) || column.derbyGeneratedExpression || column.derbyIdentityAlways)
      generated.emplace(column.name, i);
  }
  if (generated.empty()) return;
  const bool spanner = c.options.extension == SqlExtension::SpannerPostgres;
  const std::string_view dialect = spanner ? "Spanner" : c.dialect == Dialect::Derby ? "Derby" : "PostgreSQL";
  const auto reject = [&](SourceRange origin, std::string_view column) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, std::string(dialect) + " generated column " +
        std::string(column) + (spanner ? " is not directly writable" : " accepts only DEFAULT"));
  };
  const auto positions = [&](const std::vector<std::string> &names) {
    std::vector<std::pair<std::size_t, std::string_view>> result;
    if (names.empty()) {
      // A partial catalog can describe named columns without proving ordinals.
      if (table.complete && table.arityKnown)
        for (const auto &[name, index] : generated)
          result.emplace_back(index, name);
    } else {
      for (std::size_t i = 0; i < names.size(); ++i) {
        checkStop(c);
        if (const auto known = generated.find(names[i]); known != generated.end())
          result.emplace_back(i, known->first);
      }
    }
    return result;
  };
  const auto values = [&](const auto &destinations, const std::vector<ExprId> &row) {
    for (const auto &[ordinal, name] : destinations) {
      checkStop(c);
      if (ordinal >= row.size()) continue;
      const auto &expression = q.expressions.at(row[ordinal]);
      if (expression.kind != ExprKind::Default) reject(expression.origin, name);
    }
  };
  const auto assignments = [&](const std::vector<Assignment> &entries) {
    for (const auto &entry : entries) {
      const auto &expression = q.expressions.at(entry.value);
      for (std::size_t i = 0; i < entry.targets.size(); ++i) {
        checkStop(c);
        const auto &lvalue = q.expressions.at(entry.targets[i]);
        const auto &field = lvalue.kind == ExprKind::Subscript
            ? q.expressions.at(lvalue.operands.front()) : lvalue;
        if (field.name.empty() || !field.binding || field.binding->scope != q.id ||
            field.binding->table != *q.targetTable || !generated.count(field.name.back()))
          continue;
        const auto &value = expression.kind == ExprKind::Row && expression.operands.size() == entry.targets.size()
            ? q.expressions.at(expression.operands[i]) : expression;
        if (spanner || value.kind != ExprKind::Default) reject(value.origin, field.name.back());
      }
    }
  };
  if (q.kind == StatementKind::Insert) {
    const auto targets = positions(q.columns);
    for (const auto &row : q.rows) values(targets, row);
    if (q.insertSource == InsertSource::Query && q.source) {
      const auto width = sourceWidth.value_or(q.columns.size());
      for (const auto &[ordinal, name] : targets)
        if (ordinal < width) reject(c.model.queries.at(q.source - 1).origin, name);
    }
    for (const auto &conflict : q.conflicts) assignments(conflict.assignments);
  } else if (q.kind == StatementKind::Update) {
    assignments(q.assignments);
  } else {
    for (const auto &clause : q.mergeClauses) {
      if (clause.action == MergeAction::Update) assignments(clause.assignments);
      if (clause.action == MergeAction::Insert) values(positions(clause.columns), clause.values);
    }
  }
}
} // namespace quesail::sql::compiler
