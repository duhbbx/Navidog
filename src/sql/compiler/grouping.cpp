#include "parser.hpp"
#include "aggregate_functions.hpp"
#include "oracle_grouping.hpp"
#include <algorithm>
#include <map>
#include <set>
#include <sstream>
#include <tuple>

namespace navidog::sql::compiler {
namespace {
// Grouping is a semantic property of the query block. An aggregate inside
// OVER is analytic, whereas an aggregate in its arguments/keys still groups
// the input block. Keep both purposes explicit when traversing expressions.
class Grouping {
  Compilation &c;
  const ModelSelect &q;
  std::size_t visits = 0;
  std::map<std::string, std::size_t> shapes;
  std::map<ExprId, std::optional<std::size_t>> fingerprints;
  std::set<ExprId> active, reported;
  void budget() {
    if (++visits > c.options.limits.nodes * 32) {
      c.report(DiagnosticCode::ResourceLimit, q.origin,
               "grouping analysis visit limit exceeded");
      throw CompilationAborted{};
    }
    if ((visits & 127u) == 0)
      checkStop(c);
  }
  const ModelExpression &expression(ExprId id) { return q.expressions.at(id); }
  bool aggregate(const ModelExpression &e) const {
    return builtinAggregate(e, c.dialect);
  }
  bool knownScalar(const ModelExpression &e) const {
    return e.kind==ExprKind::Call &&
           (callKind(e,c.dialect)==RoutineKind::Scalar || callKind(e,c.dialect)==RoutineKind::Window);
  }

  std::optional<std::string> column(const ModelExpression &e) {
    if (e.binding) {
      if (e.binding->scope != q.id)
        return {}; // Outer constants are not local columns.
      const auto &table = q.tables.at(e.binding->table);
      if (table.definition &&
          e.binding->column < table.definition->columns.size())
        return std::to_string(e.binding->table) + ":" +
               table.definition->columns[e.binding->column].name;
      return {};
    }
    if (e.name.empty() || q.tables.empty())
      return {};
    std::optional<std::size_t> table;
    if (e.name.size() == 1 && q.tables.size() == 1)
      table = 0;
    else if (e.name.size() > 1) {
      const auto &qualifier = e.name[e.name.size() - 2];
      for (std::size_t i = 0; i < q.tables.size(); ++i) {
        const auto &t = q.tables[i];
        if ((!t.alias.empty() && t.alias == qualifier) ||
            (t.alias.empty() && !t.name.empty() &&
             t.name.back() == qualifier)) {
          if (table)
            return {};
          table = i;
        }
      }
    }
    if (!table)
      return {};
    return std::to_string(*table) + ":" + e.name.back();
  }
  struct DocumentPath {
    CouchbaseNameBinding binding;
    std::vector<std::string_view> fields;
  };
  std::optional<DocumentPath> documentPath(const ModelExpression &value) {
    std::vector<std::string_view> suffix;
    const auto *base = &value;
    while (base->kind == ExprKind::CouchbaseField) {
      budget();
      suffix.push_back(base->name.front());
      base = &expression(base->operands.front());
    }
    if (!base->couchbaseName) return {};
    const auto &binding = *base->couchbaseName;
    DocumentPath path{binding, {}};
    for (auto field = base->name.begin() + binding.firstField; field != base->name.end(); ++field)
      path.fields.push_back(*field);
    path.fields.insert(path.fields.end(), suffix.rbegin(), suffix.rend());
    return path;
  }
  std::size_t documentShape(const CouchbaseNameBinding &binding,
                            const std::vector<std::string_view> &fields) {
    std::string key = "couchbase:" + std::to_string(static_cast<int>(binding.kind)) + ':' +
        std::to_string(binding.scope) + ':' + std::to_string(binding.index);
    for (const auto field : fields) {
      budget();
      key += ':' + std::to_string(field.size()) + ':';
      key += field;
    }
    return shapes.emplace(std::move(key), shapes.size() + 1).first->second;
  }
  std::size_t unaryNotShape(std::size_t child) {
    const auto key = "boolean-not:" + std::to_string(child);
    return shapes.emplace(key, shapes.size() + 1).first->second;
  }
  std::optional<std::size_t> positiveJsonPredicateShape(const ModelExpression &e, std::size_t depth) {
    const auto child = fingerprint(e.operands.front(), depth + 1);
    if (!child) return {};
    const auto &predicate = *e.postgresJsonPredicate;
    const auto kind = predicate.kind == PostgresJsonPredicateKind::Default
        ? PostgresJsonPredicateKind::Value : predicate.kind;
    const auto key = "postgres-json-predicate:" + std::to_string(int(kind)) + ':' +
        std::to_string(predicate.keys == PostgresJsonKeys::WithUnique) + ':' + std::to_string(*child);
    return shapes.emplace(key, shapes.size() + 1).first->second;
  }
  std::optional<std::size_t> fingerprint(ExprId id, std::size_t depth = 0) {
    budget();
    if (auto found = fingerprints.find(id); found != fingerprints.end())
      return found->second;
    if (depth > c.options.limits.nesting || !active.insert(id).second) {
      c.report(DiagnosticCode::ResourceLimit, expression(id).origin,
               "grouping expression depth/cycle limit exceeded");
      throw CompilationAborted{};
    }
    const auto &e = expression(id);
    // Cast identities, routine OIDs/search paths and structurally identical
    // subqueries require richer type/catalog facts. Their arena IDs or raw
    // spellings alone cannot prove that two expressions differ.
    if (e.expandedOutputField || e.query || (e.postgresJson && e.castType) ||
        e.kind == ExprKind::Cast || e.kind == ExprKind::Convert ||
        (e.kind == ExprKind::Call && e.name.size() != 1)) {
      active.erase(id);
      fingerprints[id] = std::nullopt;
      return {};
    }
    std::optional<std::size_t> result;
    if (e.outputColumn && *e.outputColumn < q.projections.size())
      result =
          fingerprint(q.projections[*e.outputColumn].expression, depth + 1);
    else if (const auto path = documentPath(e))
      result = documentShape(path->binding, path->fields);
    else if (e.postgresJsonPredicate) {
      result = positiveJsonPredicateShape(e, depth);
      if (result && e.postgresJsonPredicate->negated) result = unaryNotShape(*result);
    } else if (e.kind == ExprKind::Unary && e.value == "NOT") {
      if (const auto child = fingerprint(e.operands.front(), depth + 1)) result = unaryNotShape(*child);
    } else {
      std::ostringstream key;
      key << int(e.kind) << ':' << e.localSymbol << ':' << e.distinct << ':'
          << e.query << ':';
      if (e.firebirdLiteralCharset)
        key << "firebird-charset:" << e.firebirdLiteralCharset->name << ':';
      if (e.withinGroup) key << "within:" << e.withinGroup->descending << ':' << e.withinGroup->nulls << ':';
      if (e.oracleListAgg) {
        const auto &list = *e.oracleListAgg;
        key << "listagg:" << list.arguments << ':' << list.indicator << ':' << int(list.overflow) << ':' << int(list.count) << ':';
        for (const auto &order : list.ordering) key << order.descending << ':' << order.nulls << ':';
      }
      if (e.mysqlGroupConcat) {
        const auto &aggregate = *e.mysqlGroupConcat;
        key << "group_concat:" << aggregate.arguments << ':' << int(aggregate.separator) << ':'
            << aggregate.hexSeparator << ':' << int(aggregate.limit) << ':';
        for (const auto &order : aggregate.ordering)
          key << order.descending << ':' << order.parenthesizedLiteral << ':';
      }
      if (e.aggregateInputOrder) {
        key << "aggregate-order:" << int(e.aggregateInputOrder->placement) << ':' << e.argumentCount() << ':';
        for (const auto &order : e.aggregateInputOrder->ordering)
          key << order.descending << ':' << order.nulls << ':';
      }
      if (e.jsonConstructor) {
        const auto &json = *e.jsonConstructor;
        key << "json:" << int(json.nullPolicy) << ':' << json.returningJson << ':' << json.aggregate << ':';
        if (json.ordering)
          for (const auto &order : *json.ordering) key << order.descending << ':';
      }
      if (e.postgresJson) {
        const auto &json = *e.postgresJson;
        key << "postgres-json:" << int(json.function) << ':' << int(json.inputFormat) << ':'
            << int(json.outputFormat) << ':' << int(json.wrapper) << ':' << int(json.quotes) << ':'
            << int(json.onEmpty) << ':' << int(json.onError) << ':';
        for (const auto &argument : json.passing)
          key << argument.name.size() << ':' << argument.name << ':' << int(argument.format) << ':';
      }
      bool complete = true;
      if (e.kind == ExprKind::Name && !e.localSymbol) {
        if (auto name = column(e))
          key << name->size() << ':' << *name;
        else
          complete = false;
      } else {
        auto value = e.value;
        if (e.kind == ExprKind::Number && !value.empty() &&
            value.find_first_not_of("0123456789") == std::string::npos) {
          auto start = value.find_first_not_of('0');
          value = start == std::string::npos ? "0" : value.substr(start);
        }
        key << value.size() << ':' << value << ':';
        for (const auto &name : e.name)
          key << name.size() << ':' << name;
      }
      for (auto child : e.operands) {
        auto shape = fingerprint(child, depth + 1);
        if (!shape) {
          complete = false;
          break;
        }
        key << '/' << *shape;
      }
      if (complete) {
        const auto value = key.str();
        result = shapes.emplace(value, shapes.size() + 1).first->second;
      }
    }
    active.erase(id);
    fingerprints[id] = result;
    return result;
  }
  struct Work {
    ExprId id;
    bool covered;
  };
  std::vector<Work> roots() {
    std::vector<Work> work;
    for (const auto &p : q.projections)
      work.push_back({p.expression, false});
    for (const auto &o : q.orderBy)
      work.push_back({o.expression, false});
    for (const auto key : q.distinctOn)
      work.push_back({key, false});
    if (q.having)
      work.push_back({q.having, false});
    for(const auto &window:q.namedWindows)
      for(auto key:window.keys) work.push_back({key,false});
    return work;
  }
  void children(std::vector<Work> &work, const ModelExpression &e,
                bool covered) {
    if (e.outputColumn && *e.outputColumn < q.projections.size()) {
      work.push_back({q.projections[*e.outputColumn].expression, covered});
      return;
    }
    for (std::size_t i = 0; i < e.operands.size(); ++i)
      work.push_back(
          {e.operands[i],
           i == 0 && (e.kind == ExprKind::Window ||
                      (covered && e.kind == ExprKind::AggregateFilter))});
  }
  std::vector<ExprId> inferredGroupingKeys(bool &incompleteGroups) {
    std::vector<ExprId> keys;
    for (const auto &projection : q.projections) {
      const auto id = projection.expression;
      bool hasAggregate = false, hasWindow = false, hasColumn = false;
      std::vector<ExprId> pending{id};
      while (!pending.empty()) {
        budget();
        const auto current = pending.back();
        pending.pop_back();
        const auto &e = expression(current);
        if (e.kind == ExprKind::Window && !e.operands.empty()) {
          hasWindow = true;
          const auto &call = expression(e.operands.front());
          pending.insert(pending.end(), call.operands.begin(), call.operands.end());
          pending.insert(pending.end(), std::next(e.operands.begin()), e.operands.end());
          continue;
        }
        if (aggregate(e)) {
          hasAggregate = true;
          continue;
        }
        hasColumn |= e.kind == ExprKind::Name && !e.localSymbol &&
                     (!e.binding || e.binding->scope == q.id);
        pending.insert(pending.end(), e.operands.begin(), e.operands.end());
      }
      const auto &value = expression(id);
      if (value.kind == ExprKind::Star) {
        incompleteGroups = true;
      } else if (hasColumn && (hasAggregate || hasWindow)) {
        if (c.options.extension == SqlExtension::DuckDb)
          c.report(DiagnosticCode::InvalidQueryShape, value.origin,
                   "DuckDB GROUP BY ALL cannot infer a grouping key from a projection "
                   "that combines input columns with an aggregate or a window");
      } else if (hasColumn) {
        keys.push_back(id);
      }
    }
    return keys;
  }
  void distinctOrder() {
    if (c.dialect != Dialect::PostgreSQL || !q.distinct || q.orderBy.empty())
      return;
    if (!q.distinctOn.empty()) {
      std::map<std::size_t, ExprId> keys;
      for (const auto key : q.distinctOn) {
        // '*' expansion does not assign an AST expression to every output position.
        if (expression(key).kind == ExprKind::Number && !expression(key).outputColumn)
          return;
        const auto shape = fingerprint(key);
        if (!shape) return;
        keys.emplace(*shape, key);
      }
      std::set<std::size_t> matched;
      for (const auto &order : q.orderBy) {
        const auto &value = expression(order.expression);
        if (value.kind == ExprKind::Number && !value.outputColumn) return;
        const auto shape = fingerprint(order.expression);
        if (!shape) return;
        if (keys.count(*shape)) {
          matched.insert(*shape);
          if (matched.size() == keys.size()) return;
        } else {
          const auto missing = std::find_if(q.distinctOn.begin(), q.distinctOn.end(),
              [&](const auto key) { return !matched.count(*fingerprint(key)); });
          c.report(DiagnosticCode::InvalidQueryShape, expression(*missing).origin,
                   "DISTINCT ON expressions must match the initial ORDER BY expressions");
          return;
        }
      }
      return;
    }
    if (q.hasCompositeExpansion || std::any_of(q.projections.begin(), q.projections.end(),
                    [&](const auto &p) {
                      return expression(p.expression).kind == ExprKind::Star;
                    }))
      return;
    std::set<std::size_t> outputs;
    for (const auto &p : q.projections) {
      auto shape = fingerprint(p.expression);
      if (!shape)
        return;
      outputs.insert(*shape);
    }
    for (const auto &order : q.orderBy)
      if (auto shape = fingerprint(order.expression);
          shape && !outputs.count(*shape))
        c.report(DiagnosticCode::InvalidQueryShape,
                 expression(order.expression).origin,
                 "SELECT DISTINCT requires ORDER BY expressions to appear in "
                 "the SELECT list");
  }
  void couchbaseGrouping(bool hasAggregate) {
    auto work = roots();
    bool hasLetting = false;
    for (const auto &declaration : q.couchbaseBindings) {
      if (declaration.kind != CouchbaseBindingKind::Letting) continue;
      work.push_back({declaration.value, false});
      hasLetting = true;
    }
    if (!hasAggregate && !hasLetting && q.groupBy.empty()) return;
    std::set<std::size_t> grouped;
    bool unresolvedKey = false;
    for (const auto key : q.groupBy) {
      if (const auto shape = fingerprint(key)) grouped.insert(*shape);
      else unresolvedKey = true;
    }
    std::set<ExprId> seen;
    while (!work.empty()) {
      budget();
      const auto current = work.back().id;
      work.pop_back();
      if (!seen.insert(current).second) continue;
      const auto &e = expression(current);
      if (aggregate(e)) continue;
      if (const auto shape = fingerprint(current); shape && grouped.count(*shape)) continue;
      if (auto path = documentPath(e)) {
        const auto &binding = path->binding;
        if (binding.scope != q.id) continue;
        if (binding.kind == CouchbaseNameBinding::Kind::Variable &&
            q.couchbaseBindings.at(binding.index).kind != CouchbaseBindingKind::Let) continue;
        bool groupedPath = false;
        while (!path->fields.empty()) {
          path->fields.pop_back();
          if (grouped.count(documentShape(binding, path->fields))) {
            groupedPath = true;
            break;
          }
        }
        if (!groupedPath && !unresolvedKey) report(e, current);
        continue;
      }
      if (e.kind == ExprKind::Star && !unresolvedKey) report(e, current);
      children(work, e, false);
    }
  }
  void report(const ModelExpression &e, ExprId id) {
    if (reported.insert(id).second)
      c.report(DiagnosticCode::InvalidQueryShape, e.origin,
               "column must appear in GROUP BY or be used inside an aggregate "
               "function");
  }

public:
  Grouping(Compilation &context, const ModelSelect &query)
      : c(context), q(query) {}
  void run() {
    if (c.dialect == Dialect::PostgreSQL)
      for (const auto &call : q.expressions) {
        budget();
        if (!call.aggregateInputOrder || !call.distinct) continue;
        auto arguments = std::set<std::size_t>{};
        bool resolved = true;
        for (std::size_t i = 0; i < call.argumentCount(); ++i) {
          const auto key = fingerprint(call.operands[i]);
          if (!key) {
            resolved = false;
            break;
          }
          arguments.insert(*key);
        }
        if (!resolved) continue;
        for (std::size_t i = call.argumentCount(); i < call.operands.size(); ++i) {
          const auto key = fingerprint(call.operands[i]);
          if (key && !arguments.count(*key))
            c.report(DiagnosticCode::InvalidQueryShape, expression(call.operands[i]).origin,
                     "aggregate ORDER BY expression must appear among DISTINCT arguments");
        }
      }
    if (q.kind != StatementKind::Select || q.setOperation ||
        (c.dialect != Dialect::PostgreSQL && c.dialect != Dialect::Oracle &&
         c.dialect != Dialect::SQLServer && c.dialect != Dialect::SQLite &&
         c.dialect != Dialect::Db2 && c.dialect != Dialect::SqlAnywhere &&
         c.dialect != Dialect::CouchbaseSql && !q.questDbSample &&
         (c.dialect != Dialect::H2 || q.rowLocks.empty())))
      return;
    distinctOrder();
    const auto features = inspectQueryFeatures(
        q, c.dialect, std::min<std::size_t>(c.options.limits.nodes, 250000) * 4,
        c.options.shouldStop);
    if (!features) {
      const bool stopped = c.options.shouldStop && c.options.shouldStop();
      c.report(stopped ? DiagnosticCode::Stopped
                       : DiagnosticCode::ResourceLimit,
               q.origin,
               "query-block feature inspection stopped or exceeded limits");
      throw CompilationAborted{};
    }
    if (c.dialect == Dialect::CouchbaseSql) {
      couchbaseGrouping(features->aggregate);
      return;
    }
    if (c.dialect == Dialect::H2) {
      if (q.distinct || !q.groupBy.empty() || !q.groupingSets.empty() || q.having ||
          features->aggregate)
        c.report(DiagnosticCode::InvalidQueryShape, q.rowLocks.front().origin,
                 "H2 FOR UPDATE is unavailable in DISTINCT or grouped queries");
      return;
    }
    if (c.dialect == Dialect::PostgreSQL && !q.rowLocks.empty()) {
      if (q.distinct || !q.groupBy.empty() || !q.groupingSets.empty() || q.having ||
          features->aggregate || features->window || features->tableFunction)
        c.report(DiagnosticCode::InvalidQueryShape, q.rowLocks.front().origin,
                 "PostgreSQL row locking requires a query without DISTINCT, grouping, aggregates, window functions, or set-returning projection functions");
      for (const auto &lock : q.rowLocks)
        if (q.limitWithTies && lock.wait == RowLockWait::SkipLocked)
          c.report(DiagnosticCode::InvalidQueryShape, lock.origin, "SKIP LOCKED cannot be used with WITH TIES");
    }
    if (c.dialect == Dialect::Oracle && !q.rowLocks.empty() &&
        (q.distinct || !q.groupBy.empty() || !q.groupingSets.empty() || q.having || features->aggregate))
      c.report(DiagnosticCode::InvalidQueryShape, q.rowLocks.front().origin,
               "Oracle FOR UPDATE requires a query without DISTINCT, grouping, or aggregates");
    if (c.dialect == Dialect::SQLite) {
      const bool unknownCall = std::any_of(
          q.expressions.begin(), q.expressions.end(), [&](const auto &e) {
            return e.kind == ExprKind::Call && !knownScalar(e) && !aggregate(e);
          });
      if (q.having && q.groupBy.empty() && !features->aggregate && !unknownCall)
        c.report(DiagnosticCode::InvalidQueryShape, expression(q.having).origin,
                 "SQLite HAVING requires an aggregate/grouped query");
      return;
    }
    if (q.questDbSample) {
      const bool possibleAggregate = features->aggregate ||
          std::any_of(q.expressions.begin(), q.expressions.end(), [&](const auto &value) {
            return value.kind == ExprKind::Call && !knownScalar(value);
          });
      if (!possibleAggregate)
        c.report(DiagnosticCode::InvalidQueryShape, q.questDbSample->origin,
                 "QuestDB SAMPLE BY requires an aggregate in the SELECT list");
      // SAMPLE BY supplies a time bucket and implicitly groups unaggregated
      // projection expressions, including terms inside a mixed projection.
      if (q.groupBy.empty() && q.groupingSets.empty()) return;
    }
    if (q.groupBy.empty() && q.groupingSets.empty() && (!q.groupByAll || q.oracleGroupingKeysResolved) &&
        !q.having && !features->aggregate)
      return;
    std::set<std::size_t> grouped;
    const bool unresolvedOracleGrouping = q.groupByAll && c.dialect == Dialect::Oracle && !q.oracleGroupingKeysResolved;
    bool incompleteGroups = unresolvedOracleGrouping;
    std::map<std::size_t, std::set<std::string>> groupedColumns;
    const bool duckDbInference = q.groupByAll && c.options.extension == SqlExtension::DuckDb;
    const bool inferKeys = duckDbInference || (q.groupByAll && c.options.extension == SqlExtension::FabricWarehouse);
    auto groupingKeys = inferKeys ? inferredGroupingKeys(incompleteGroups) : q.groupBy;
    for (auto id : groupingKeys) {
      const auto &reference = expression(id);
      if (reference.kind == ExprKind::Number && !reference.outputColumn &&
          (c.dialect == Dialect::PostgreSQL || c.dialect == Dialect::SQLite ||
           isMySqlDialect(c.dialect)))
        incompleteGroups = true;
      if (c.dialect == Dialect::Oracle && q.context.oracleGroupByPositionEnabled &&
          !reference.outputColumn && oracleGroupingPosition(q, id))
        incompleteGroups = true;
      if (reference.outputColumn &&
          *reference.outputColumn < q.projections.size())
        id = q.projections[*reference.outputColumn].expression;
      const auto &group = expression(id);
      if (group.kind == ExprKind::Name && group.binding &&
          group.binding->scope == q.id) {
        const auto &table = q.tables.at(group.binding->table);
        if (table.definition &&
            group.binding->column < table.definition->columns.size())
          {
            const bool everySet=std::all_of(q.groupingSets.begin(),q.groupingSets.end(),[&](const auto &set){
              return std::any_of(set.begin(),set.end(),[&](auto id){
                const auto &ref=expression(id);const auto &value=ref.outputColumn?expression(q.projections.at(*ref.outputColumn).expression):ref;
                return value.binding && value.binding->scope==group.binding->scope && value.binding->table==group.binding->table && value.binding->column==group.binding->column;
              });
            });
            if(everySet)groupedColumns[group.binding->table].insert(table.definition->columns[group.binding->column].name);
          }
      }
      if (auto shape = fingerprint(id))
        grouped.insert(*shape);
      else
        incompleteGroups = true;
    }
    auto work = roots();
    if (duckDbInference) {
      work.clear();
      if (!q.having)
        for (const auto &order : q.orderBy)
          work.push_back({order.expression, false});
    }
    std::set<std::pair<ExprId, bool>> seen;
    while (!work.empty()) {
      budget();
      auto current = work.back();
      work.pop_back();
      if (!seen.insert({current.id, current.covered}).second)
        continue;
      const auto &e = expression(current.id);
      if(e.kind==ExprKind::Call && !e.routineResolved) {
        auto op=builtinOperator(c.dialect,e.name,e.nameQuoted,e.operands.size());
        if(op && op->name=="GROUPING")for(auto argument:e.operands) {
          auto shape=fingerprint(argument);
          if(shape && !grouped.count(*shape))c.report(DiagnosticCode::InvalidQueryShape,expression(argument).origin,"GROUPING argument must match a GROUP BY expression");
        }
      }
      if (!current.covered && aggregate(e)) {
        const auto &call=e.kind==ExprKind::AggregateFilter?expression(e.operands.front()):e;
        if (call.withinGroup && call.operands.size()==2)
          work.push_back({call.operands.front(),false});
        continue;
      }
      // Unresolved / ambiguously classified UDFs can still be aggregates.
      if (!current.covered && e.kind == ExprKind::Call && !knownScalar(e))
        continue;
      if (auto shape = fingerprint(current.id); shape && grouped.count(*shape))
        continue;
      if (e.postgresJsonPredicate && e.postgresJsonPredicate->negated)
        if (const auto shape = positiveJsonPredicateShape(e, 0); shape && grouped.count(*shape))
          continue;
      if (e.kind == ExprKind::Star) {
        // Do not expand unknown table shapes into invented columns.
        if (!unresolvedOracleGrouping && !inferKeys && q.groupBy.empty() && !q.tables.empty() &&
            std::any_of(
                q.projections.begin(), q.projections.end(),
                [&](const auto &p) { return p.expression == current.id; }))
          report(e, current.id);
      } else if (e.kind == ExprKind::Name && !e.localSymbol &&
                 !e.outputColumn && (!e.binding || e.binding->scope == q.id)) {
        if (groupingKeys.empty() && !incompleteGroups)
          report(e, current.id);
        else if (!incompleteGroups && column(e)) {
          // PostgreSQL permits functional dependency only for actual table
          // primary keys. Until key metadata is known, defer base-table
          // cases; derived tables/CTEs never inherit that exception.
          bool defer = false;
          if (c.dialect == Dialect::PostgreSQL && !inferKeys) {
            defer = true;
            if (e.binding && e.binding->table < q.tables.size()) {
              const auto &table = q.tables[e.binding->table];
              defer = !table.query &&
                      (!table.definition ||
                       (table.definition->kind == ObjectKind::Table &&
                        !table.definition->primaryKeyKnown));
              if (!table.query && table.definition &&
                  table.definition->primaryKeyKnown &&
                  !table.definition->primaryKey.empty()) {
                const auto &groupedNames = groupedColumns[e.binding->table];
                defer = std::all_of(
                    table.definition->primaryKey.begin(),
                    table.definition->primaryKey.end(),
                    [&](const auto &key) { return groupedNames.count(key); });
              }
            }
          }
          if (!defer)
            report(e, current.id);
        }
      }
      children(work, e, current.covered);
    }
  }
};
void resolveGroupingSetMultiplicity(Compilation &c, ModelSelect &q) {
  if (!q.groupQuantifier) return;
  if (q.groupQuantifier->value == GroupingQuantifier::All || q.groupingSets.empty()) {
    q.groupingSetMultiplicityResolved = true;
    return;
  }
  using Column = std::pair<std::size_t, std::size_t>;
  std::set<std::vector<Column>> seen;
  std::vector<std::vector<ExprId>> normalized;
  normalized.reserve(q.groupingSets.size());
  for (const auto &set : q.groupingSets) {
    checkStop(c);
    std::set<Column> columns;
    std::vector<ExprId> keys;
    keys.reserve(set.size());
    for (auto id : set) {
      if (const auto output = q.expressions.at(id).outputColumn) {
        if (*output >= q.projections.size()) return;
        id = q.projections[*output].expression;
      }
      const auto &e = q.expressions.at(id);
      if (e.kind != ExprKind::Name || !e.binding || e.binding->scope != q.id ||
          e.localSymbol || e.outputColumn || !e.coalescedBindings.empty())
        return; // Server expression identity is required for this grouping key.
      if (columns.emplace(e.binding->table, e.binding->column).second)
        keys.push_back(id);
    }
    if (seen.emplace(columns.begin(), columns.end()).second)
      normalized.push_back(std::move(keys));
  }
  q.groupingSets = std::move(normalized);
  q.groupingSetMultiplicityResolved = true;
}
} // namespace
void validateGroupingSemantics(Compilation &c) {
  for (auto &q : c.model.queries) {
    checkStop(c);
    resolveOracleGroupingAll(c, q);
    resolveGroupingSetMultiplicity(c, q);
    Grouping(c, q).run();
  }
}
} // namespace navidog::sql::compiler
