#include "navidog/sql/optimizer/optimizer.hpp"
#include "navidog/sql/optimizer/materialized_view.hpp"
#include "navidog/sql/optimizer/plan_sql.hpp"
#include "navidog/sql/compiler/script_context.hpp"
#include <algorithm>
#include <cmath>
#include <iostream>
#include <random>
#include <set>
#include <stdexcept>
using namespace navidog::sql;
namespace sc = compiler;
namespace opt = optimizer;
void check(bool value, const std::string &message) {
  if (!value)
    throw std::runtime_error(message);
}
sc::ModelProgram parse(const std::string &sql) {
  auto c = sc::compile(sc::Dialect::PostgreSQL, sql);
  check(c->ok(), c->diagnostics.empty()
                     ? "invalid SQL"
                     : c->diagnostics.front().message + " in " + sql);
  return c->model;
}
void materializedViewMatching() {
  sc::SqlType nativeInt;
  nativeInt.family=sc::TypeFamily::Integer;
  nativeInt.bits=32;
  nativeInt.unsignedInteger=false;
  const auto type=std::make_shared<const sc::SqlType>(nativeInt);
  sc::TableDefinition base;
  base.database="fixture";base.schema="public";base.name="source_rows";
  base.columns={{"window_key",sc::ValueType::Integer,type},{"row_value",sc::ValueType::Integer,type},
                {"hidden",sc::ValueType::Integer,type}};
  auto storage=base;
  storage.name="mv_rows";
  storage.kind=sc::ObjectKind::MaterializedView;
  storage.columns={{"stored_value",sc::ValueType::Integer,type},{"stored_key",sc::ValueType::Integer,type}};
  sc::MemoryCatalog catalog;
  catalog.tables={base,storage};
  const sc::NameResolutionContext names{"fixture","public",sc::Dialect::PostgreSQL};
  const auto compile=[&](const std::string &sql) {
    auto result=sc::compile(names.dialect,sql,{},&catalog,names);
    check(result->ok(),result->diagnostics.empty()?"invalid materialization fixture":result->diagnostics.front().message);
    return result->model;
  };
  const auto definition=compile("CREATE MATERIALIZED VIEW public.mv_rows (stored_value,stored_key) AS "
                                "SELECT row_value,window_key FROM public.source_rows WHERE window_key>=5;");
  const auto query=compile("SELECT r.row_value AS output_value FROM public.source_rows r "
                           "WHERE r.window_key>=5 AND r.window_key<9;");
  const auto rewrite=opt::rewriteMaterializedView(query,definition,storage,opt::MaterializationSnapshot::Equivalent);
  check(rewrite.ok(),rewrite.diagnostics.empty()?"missing materialized SQL":rewrite.diagnostics.front().message);
  check(rewrite.sql.find("\"stored_value\" AS \"output_value\"")!=std::string::npos &&
        rewrite.sql.find("\"public\".\"mv_rows\"")!=std::string::npos &&
        rewrite.sql.find("\"stored_key\" < 9")!=std::string::npos &&
        rewrite.sql.find(">= 5")==std::string::npos,
        "view substitution missed name mapping or predicate compensation: "+rewrite.sql);
  check(!opt::rewriteMaterializedView(query,definition,storage).ok(),"unchecked materialization was substituted");
  auto present=base;
  present.kind=sc::ObjectKind::MaterializedView;
  present.name="mv_current";
  auto recent=present;
  recent.name="mv_recent";
  const auto currentDefinition=compile(
      "CREATE MATERIALIZED VIEW public.mv_current AS SELECT window_key,row_value,hidden "
      "FROM public.source_rows WHERE window_key>=5;");
  const auto recentDefinition=compile(
      "CREATE MATERIALIZED VIEW public.mv_recent AS SELECT window_key,row_value,hidden "
      "FROM public.source_rows WHERE window_key>=8;");
  const auto selectAll=compile("SELECT * FROM public.source_rows WHERE window_key>=6;");
  const auto candidates=opt::rewriteMaterializedViews(selectAll,{
      {&recentDefinition,&recent,opt::MaterializationSnapshot::Equivalent},
      {&currentDefinition,&present,opt::MaterializationSnapshot::Equivalent},
      {&currentDefinition,&present,opt::MaterializationSnapshot::Unverified}},
      {},opt::MaterializationCoverage::AllowPartial);
  check(candidates.candidates.size()==2 && candidates.diagnostics.empty(),
        "verified materialization registry did not find both coverage levels");
  const auto &complete=candidates.candidates.front(), &partialMatch=candidates.candidates.back();
  check(complete.registration==1 && !complete.compensates &&
        complete.pattern==opt::MaterializationPattern::FilteredScan &&
        complete.sql.find("\"mv_current\"")!=std::string::npos &&
        complete.sql.find("\"hidden\"")!=std::string::npos &&
        partialMatch.registration==0 && partialMatch.compensates &&
        partialMatch.sql.find("UNION ALL")!=std::string::npos,
        "materialized filtered scan lost columns, NULL compensation, or complete-match preference");
  const auto projectMatch=opt::rewriteMaterializedViews(query,{
      {&definition,&storage,opt::MaterializationSnapshot::Equivalent}});
  check(projectMatch.candidates.size()==1 &&
        projectMatch.candidates.front().pattern==opt::MaterializationPattern::ProjectFilter,
        "project/filter match lost its planner evidence");
  for (const auto *ineligible : {
      "SELECT row_value FROM public.source_rows WHERE window_key>=4;",
      "SELECT row_value FROM public.source_rows WHERE window_key>=6 AND hidden=8;",
      "SELECT row_value FROM public.source_rows WHERE window_key IS NULL;",
      "SELECT row_value FROM ONLY public.source_rows WHERE window_key>=5;",
      "SELECT row_value FROM public.source_rows WHERE window_key>=5 OR hidden=7;",
      "SELECT DISTINCT row_value FROM public.source_rows WHERE window_key>=5;"}) {
    check(!opt::rewriteMaterializedView(compile(ineligible),definition,storage,opt::MaterializationSnapshot::Equivalent).ok(),
          "unsafe materialization was accepted for "+std::string(ineligible));
  }
  const auto partial = [&](const sc::ModelProgram &statement, sc::GenerationOptions options = {}) {
    return opt::rewriteMaterializedView(statement, definition, storage,
        opt::MaterializationSnapshot::Equivalent, std::move(options), opt::MaterializationCoverage::AllowPartial);
  };
  const auto overlap = compile(
      "SELECT s.row_value AS result FROM public.source_rows AS s WHERE s.window_key<9;");
  const auto compensated = partial(overlap);
  check(compensated.ok(), compensated.diagnostics.empty() ?
        "missing compensation" : compensated.diagnostics.front().message);
  check(compensated.sql.find("UNION ALL") != std::string::npos &&
        compensated.sql.find("IS NOT TRUE") != std::string::npos &&
        compensated.sql.find("\"stored_key\" < 9") != std::string::npos &&
        compensated.sql.find("\"public\".\"source_rows\"") != std::string::npos,
        "partial materialization produced an invalid split: "+compensated.sql);
  check(partial(compile("SELECT row_value FROM public.source_rows;")).ok(),
        "an unfiltered query cannot use a partial materialization");
  check(!partial(compile("SELECT row_value FROM public.source_rows WHERE window_key<=4;")).ok(),
        "a disjoint materialization was used");
  check(!partial(compile("SELECT row_value FROM public.source_rows WHERE hidden=1 AND hidden=2;")).ok(),
        "an unsatisfiable query got a materialization split");
  check(!partial(compile("SELECT row_value FROM public.source_rows WHERE hidden=8;")).ok(),
        "missing materialized column was ignored in partial mode");
  sc::GenerationOptions narrowOutput;
  narrowOutput.maxBytes = compensated.sql.size() - 1;
  check(!partial(overlap, narrowOutput).ok(), "combined materialized SQL exceeded the output budget");
  auto missingColumn=storage;
  missingColumn.columns.front().name="different_name";
  check(!opt::rewriteMaterializedView(query,definition,missingColumn,opt::MaterializationSnapshot::Equivalent).ok(),
        "wrong materialization layout was accepted");
  sc::GenerationOptions cancelled;
  cancelled.shouldStop=[] { return true; };
  const auto stopped=opt::rewriteMaterializedView(query,definition,storage,opt::MaterializationSnapshot::Equivalent,cancelled);
  check(!stopped.ok() && stopped.sql.empty() && stopped.diagnostics.front().code==sc::DiagnosticCode::Stopped,
        "materialization cancellation published SQL");

  auto grouped = storage;
  grouped.name = "mv_grouped";
  auto countType = nativeInt;
  countType.bits = 64;
  grouped.columns = {{"bucket",sc::ValueType::Integer,type},
                     {"stored_count",sc::ValueType::Integer,std::make_shared<const sc::SqlType>(countType)},
                     {"stored_min",sc::ValueType::Integer,type}};
  catalog.tables.push_back(grouped);
  const auto groupedDefinition = compile(
      "CREATE MATERIALIZED VIEW public.mv_grouped (bucket,stored_count,stored_min) AS "
      "SELECT window_key,COUNT(*),MIN(row_value) FROM public.source_rows "
      "WHERE hidden IS NOT NULL GROUP BY window_key,hidden;");
  const auto rollup = compile(
      "SELECT window_key AS k,COUNT(*),MIN(row_value) AS v FROM public.source_rows "
      "WHERE hidden IS NOT NULL AND window_key>=6 GROUP BY window_key;");
  const auto summarized = opt::rewriteMaterializedView(
      rollup,groupedDefinition,grouped,opt::MaterializationSnapshot::Equivalent);
  check(summarized.ok(), summarized.diagnostics.empty()?"missing materialized rollup":
        summarized.diagnostics.front().message);
  check(summarized.sql.find("pg_catalog.sum(\"stored_count\")")!=std::string::npos &&
        summarized.sql.find("pg_catalog.min(\"stored_min\")")!=std::string::npos &&
        summarized.sql.find("GROUP BY \"bucket\"")!=std::string::npos &&
        summarized.sql.find("\"bucket\" >= 6")!=std::string::npos,
        "materialized rollup lost count/min state or a grouping-key filter");
  const auto groupedCandidates=opt::rewriteMaterializedViews(rollup,{
      {&groupedDefinition,&grouped,opt::MaterializationSnapshot::Equivalent}});
  check(groupedCandidates.candidates.size()==1 &&
        groupedCandidates.candidates.front().pattern==opt::MaterializationPattern::ProjectAggregate,
        "project/aggregate match lost its planner evidence");
  auto peer=base;
  peer.name="peer_rows";
  auto joined=storage;
  joined.name="mv_joined";
  joined.columns={{"lhs",sc::ValueType::Integer,type},{"rhs",sc::ValueType::Integer,type}};
  catalog.tables.push_back(peer);
  catalog.tables.push_back(joined);
  const auto joinedDefinition=compile(
      "CREATE MATERIALIZED VIEW public.mv_joined(lhs,rhs) AS "
      "SELECT a.row_value,b.row_value FROM public.source_rows a JOIN public.peer_rows b "
      "ON a.window_key=b.window_key WHERE b.row_value>=5;");
  const auto eachSide=compile(
      "SELECT p.row_value AS left_value,q.row_value AS right_value "
      "FROM public.source_rows p JOIN public.peer_rows q ON q.window_key=p.window_key "
      "WHERE p.row_value<50 AND q.row_value>=7;");
  const auto joinedSql=opt::rewriteMaterializedView(
      eachSide,joinedDefinition,joined,opt::MaterializationSnapshot::Equivalent);
  check(joinedSql.ok(),joinedSql.diagnostics.empty()?"missing join rewrite":joinedSql.diagnostics.front().message);
  check(joinedSql.sql.find("\"lhs\" < 50")!=std::string::npos &&
        joinedSql.sql.find("\"rhs\" >= 7")!=std::string::npos && joinedSql.sql.find("JOIN")==std::string::npos,
        "overlapping column names in the two sources changed predicate ownership");

}
void transitiveJoinPredicates() {
  const auto integer = std::make_shared<const sc::SqlType>(
      *sc::catalogTypeFromText(sc::Dialect::PostgreSQL, "integer"));
  const auto table = [&](const char *name) {
    sc::TableDefinition result;
    result.database = "fixture";
    result.schema = "public";
    result.name = name;
    result.columns = {{"key", sc::ValueType::Integer, integer}, {"payload", sc::ValueType::Integer, integer}};
    result.rowSecurityDisabledKnown = result.noDescendantsKnown = true;
    return result;
  };
  sc::MemoryCatalog catalog;
  catalog.tables = {table("left_input"), table("right_input"), table("third_input"), table("fourth_input")};
  const sc::NameResolutionContext names{"fixture", "public", sc::Dialect::PostgreSQL};
  const auto plan = [&](const char *sql, bool enabled = true) {
    auto parsed = sc::compile(names.dialect, sql, {}, &catalog, names);
    check(parsed->ok(), parsed->diagnostics.empty() ? "invalid join fixture" : parsed->diagnostics.front().message);
    opt::PlannerOptions options;
    options.filterPushdown = enabled;
    options.heuristic.rules = {opt::HepRule::JoinPushTransitivePredicates};
    const auto optimized = opt::optimize(parsed->model, nullptr, options);
    check(optimized.ok() && optimized.heuristicComplete, optimized.diagnostics.empty() ?
          "no complete transitive predicate plan" : optimized.diagnostics.front().message);
    return optimized;
  };
  const auto occurrences = [](const auto &plan) {
    return std::count_if(plan.rules.begin(), plan.rules.end(), [](const auto &rule) {
      return rule.rule == "HepJoinPushTransitivePredicates";
    });
  };
  {
    const auto parsed = sc::compile(names.dialect,
        "SELECT payload FROM left_input WHERE key >= 7 AND 7 <= key AND "
        "payload IS NOT NULL AND payload IS NOT NULL AND key < 10 AND random() >= 0 AND random() >= 0",
        {}, &catalog, names);
    check(parsed->ok(), "duplicate predicate fixture did not compile");
    opt::PlannerOptions options;
    options.heuristic.rules = {opt::HepRule::FilterDuplicatePredicates};
    const auto result = opt::optimize(parsed->model, nullptr, options);
    const auto rule = std::find_if(result.rules.begin(), result.rules.end(), [](const auto &item) {
      return item.rule == "HepFilterDuplicatePredicates";
    });
    check(result.ok() && rule != result.rules.end() &&
          result.logical.nodes.at(rule->before).predicates.size() == 7 &&
          result.logical.nodes.at(rule->after).predicates.size() == 5,
          "duplicate filtering lost a distinct or volatile predicate");
  }
  {
    constexpr auto query =
        "SELECT payload FROM left_input WHERE key >= 0 AND 3 < key AND key >= 3 AND "
        "10 > key AND key < 20 AND payload IS NOT NULL AND random() >= 0 AND key > $1";
    const auto parsed = sc::compile(names.dialect, query, {}, &catalog, names);
    check(parsed->ok(), "integer-bound fixture did not compile");
    opt::PlannerOptions options;
    options.heuristic.rules = {opt::HepRule::FilterIntegerBounds};
    const auto result = opt::optimize(parsed->model, nullptr, options);
    const auto rule = std::find_if(result.rules.begin(), result.rules.end(), [](const auto &item) {
      return item.rule == "HepFilterIntegerBounds";
    });
    check(result.ok() && rule != result.rules.end(), "integer bounds were not reduced");
    const auto &before = result.logical.nodes.at(rule->before).predicates;
    const auto &after = result.logical.nodes.at(rule->after).predicates;
    check(before.size() == 8 && after.size() == 5, "integer-bound filtering changed unrelated predicates");
    for (std::size_t i = 0; i < after.size(); ++i) {
      constexpr std::size_t retained[] = {1, 3, 5, 6, 7};
      check(after[i].query == before[retained[i]].query &&
            after[i].expression == before[retained[i]].expression,
            "integer-bound filtering changed strictness, binding or predicate order");
    }
    const auto printable = sc::compile(names.dialect,
        "SELECT key FROM left_input WHERE key >= 0 AND 3 < key AND 10 > key AND key < 20",
        {}, &catalog, names);
    check(printable->ok(), "printable integer-bound fixture did not compile");
    const auto printablePlan = opt::optimize(printable->model, nullptr, options);
    const auto emitted = opt::generatePlanSql(printablePlan.logical, printablePlan.heuristicRoot);
    check(emitted.ok(), emitted.diagnostics.empty() ? "integer-bound plan SQL was empty" : emitted.diagnostics.front().message);
    const auto roundTrip = sc::compile(names.dialect, emitted.sql, {}, &catalog, names);
    check(roundTrip->ok(), roundTrip->diagnostics.empty() ? "integer-bound plan SQL did not reparse" :
          roundTrip->diagnostics.front().message + " in " + emitted.sql);
    auto operatorNamespace = names;
    operatorNamespace.postgresSearchPath = std::make_shared<const std::vector<sc::PgSearchPathEntry>>(
        std::vector<sc::PgSearchPathEntry>{{"custom_operators"}, {"pg_catalog"}});
    const auto shadowed = sc::compile(names.dialect,
        "SELECT key FROM public.left_input WHERE key >= 0 AND key > 3",
        {}, &catalog, operatorNamespace);
    check(shadowed->ok(), "custom operator namespace fixture did not compile");
    const auto unproven = opt::optimize(shadowed->model, nullptr, options);
    check(std::none_of(unproven.rules.begin(), unproven.rules.end(), [](const auto &item) {
      return item.rule == "HepFilterIntegerBounds";
    }), "integer-bound rule assumed built-in operators could not be shadowed");
    options.filterPushdown = false;
    const auto disabled = opt::optimize(parsed->model, nullptr, options);
    check(std::none_of(disabled.rules.begin(), disabled.rules.end(), [](const auto &item) {
      return item.rule == "HepFilterIntegerBounds";
    }), "integer-bound rule ran with filtering disabled");
  }
  {
    opt::PlannerOptions options;
    options.heuristic.rules = {opt::HepRule::FilterIntegerPointSets};
    const auto optimize = [&](std::string_view predicate, const sc::NameResolutionContext &scope) {
      const auto parsed = sc::compile(scope.dialect,
          "SELECT payload FROM public.left_input WHERE " + std::string(predicate), {}, &catalog, scope);
      check(parsed->ok(), "invalid integer IN fixture");
      auto optimized = opt::optimize(parsed->model, nullptr, options);
      check(optimized.ok() && optimized.heuristicComplete, "incomplete integer IN plan");
      return optimized;
    };
    const auto rewritten = optimize("key IN (1, 2, 3, 3, 4, NULL) AND key >= 2 AND key < 4 AND key <> 2", names);
    const auto rule = [](const auto &plan) {
      return std::find_if(plan.rules.begin(), plan.rules.end(), [](const auto &item) {
        return item.rule == "HepFilterIntegerPointSets";
      });
    };
    const auto step = rule(rewritten);
    check(step != rewritten.rules.end(), "integer IN candidates were not narrowed");
    const auto &before = rewritten.logical.nodes.at(step->before).predicates;
    const auto &after = rewritten.logical.nodes.at(step->after).predicates;
    check(before.size() == 4 && after.size() == 4, "IN narrowing dropped other predicates");
    const auto &query = rewritten.logical.program.at(after.front().query - 1);
    const auto &narrowed = query.expressions.at(after.front().expression);
    check(narrowed.operands.size() == 3 &&
          query.expressions.at(narrowed.operands[1]).value == "3" &&
          query.expressions.at(narrowed.operands[2]).kind == sc::ExprKind::Null,
          "IN narrowing lost the surviving integer or NULL");
    const auto emitted = opt::generatePlanSql(rewritten.logical, rewritten.heuristicRoot);
    check(emitted.ok() && sc::compile(names.dialect, emitted.sql, {}, &catalog, names)->ok(),
          "IN narrowing emitted invalid PostgreSQL");

    const auto volatileFilter = optimize("key IN (1, 2, 3) AND key > 1 AND random() > 0.2", names);
    check(rule(volatileFilter) == volatileFilter.rules.end(), "IN narrowing changed a volatile filter");
    const auto nullableNotIn = optimize("key NOT IN (1, 2, NULL) AND key > 1", names);
    check(rule(nullableNotIn) == nullableNotIn.rules.end(), "IN narrowing changed NOT IN with NULL");
    auto custom = names;
    custom.postgresSearchPath = std::make_shared<const std::vector<sc::PgSearchPathEntry>>(
        std::vector<sc::PgSearchPathEntry>{{"custom_operators"}, {"pg_catalog"}});
    const auto shadowed = optimize("key IN (1, 2, 3) AND key > 1", custom);
    check(rule(shadowed) == shadowed.rules.end(), "IN narrowing used unproven operator semantics");
  }
  {
    auto small = table("bounded_input");
    small.columns.front().sqlType = std::make_shared<const sc::SqlType>(
        *sc::catalogTypeFromText(sc::Dialect::PostgreSQL, "smallint"));
    catalog.tables.push_back(std::move(small));
    opt::PlannerOptions options;
    options.heuristic.rules = {opt::HepRule::PruneEmpty};
    const auto checkPruning = [&](const std::string &predicate, bool prune,
                                  const sc::NameResolutionContext &context = {"fixture", "public", sc::Dialect::PostgreSQL}) {
      const auto parsed = sc::compile(context.dialect,
          "SELECT key AS first_key, payload FROM public.bounded_input WHERE " + predicate, {}, &catalog, context);
      check(parsed->ok(), parsed->diagnostics.empty() ? "invalid empty-filter fixture" : parsed->diagnostics.front().message);
      const auto result = opt::optimize(parsed->model, nullptr, options);
      check(result.ok(), result.diagnostics.empty() ? "empty-filter optimization failed" : result.diagnostics.front().message);
      const auto pruned = std::any_of(result.rules.begin(), result.rules.end(), [&](const auto &step) {
        return step.rule == "HepPruneEmpty" && result.logical.nodes.at(step.before).kind == opt::RelKind::Filter;
      });
      check(pruned == prune, "unexpected filter pruning: " + predicate);
      if (prune) {
        const auto emitted = opt::generatePlanSql(result.logical, result.heuristicRoot);
        check(emitted.ok() && emitted.sql.find("bounded_input") == std::string::npos &&
              emitted.sql.find("smallint") != std::string::npos &&
              sc::compile(context.dialect, emitted.sql, {}, &catalog, context)->ok(),
              emitted.diagnostics.empty() ? "empty filter lost its typed output" : emitted.diagnostics.front().message);
      }
    };
    checkPruning("key > 32767", true);
    checkPruning("key = ANY(ARRAY[10,11,NULL]) AND key NOT BETWEEN 10 AND 11", true);
    checkPruning("key BETWEEN 3 AND 5 AND (key < 2 OR key > 8)", true);
    checkPruning("key NOT IN (1,NULL)", true);
    checkPruning("key <> ALL(ARRAY[]::int[]) AND key IS NULL", false);
    checkPruning("key > 32767 AND random() >= 0", false);
    checkPruning("key > 32767 AND payload / 0 > 1", false);
    auto shadowed = names;
    shadowed.postgresSearchPath = std::make_shared<const std::vector<sc::PgSearchPathEntry>>(
        std::vector<sc::PgSearchPathEntry>{{"custom_operators"}, {"pg_catalog"}});
    checkPruning("key > 32767", false, shadowed);
    catalog.tables.back().rowSecurityDisabledKnown = false;
    checkPruning("key NOT IN (1,NULL)", false);
    catalog.tables.pop_back();
  }
  for (const auto *query : {
        "SELECT a.payload,b.payload FROM left_input a JOIN right_input b ON a.key=b.key WHERE -3<a.key;",
        "SELECT a.payload,b.payload FROM left_input a LEFT JOIN right_input b ON a.key=b.key WHERE a.key>=7;",
        "SELECT a.payload,b.payload FROM left_input a RIGHT JOIN right_input b ON a.key=b.key AND b.key<=9;"}) {
    const auto optimized = plan(query);
    check(occurrences(optimized) > 0 && occurrences(optimized) <= 2, "missing or repeated partition of equijoin predicates");
    const auto emitted = opt::generatePlanSql(optimized.logical, optimized.heuristicRoot);
    check(emitted.ok() && sc::compile(names.dialect, emitted.sql, {}, &catalog, names)->ok(),
          emitted.diagnostics.empty() ? "emitted transitive filter did not reparse" : emitted.diagnostics.front().message);
  }
  check(occurrences(plan("SELECT a.payload,b.payload FROM left_input a LEFT JOIN right_input b ON a.key=b.key WHERE b.key>=7;")) == 0,
        "null-extended WHERE propagated to the preserved side of a left join");
  check(occurrences(plan("SELECT a.payload,b.payload FROM left_input a FULL JOIN right_input b ON a.key=b.key WHERE a.key>=7;")) == 0,
        "filter propagated through both preserved sides of a full join");
  check(occurrences(plan("SELECT a.payload,b.payload FROM left_input a JOIN right_input b ON a.key=b.key WHERE abs(a.key)>=7;")) == 0,
        "effectful or potentially throwing key computation was transposed");
  check(occurrences(plan("SELECT a.payload,b.payload FROM left_input a JOIN right_input b ON a.key=b.key WHERE a.key>=7;", false)) == 0,
        "disabled filter pushdown still inferred a join predicate");
  for (const auto &[query, copies] : std::vector<std::pair<const char *, std::size_t>>{
      {"SELECT a.payload,b.payload,c.payload FROM left_input a "
       "JOIN right_input b ON a.key=b.key JOIN third_input c ON c.key=b.key WHERE 7<=a.key;", 3},
      {"SELECT a.payload,d.payload FROM left_input a JOIN right_input b ON a.key=b.key "
       "JOIN third_input c ON c.key=b.key JOIN fourth_input d ON d.key=c.key WHERE 7<=a.key;", 4},
      {"SELECT a.payload,b.payload,c.payload FROM left_input a "
       "JOIN right_input b ON b.key=a.key JOIN third_input c ON c.payload=b.payload WHERE 7<=a.key;", 2}
  }) {
    const auto optimized = plan(query);
    check(occurrences(optimized) > 0 && optimized.heuristicComplete, "transitive graph rule did not converge");
    const auto optimizedSql = opt::generatePlanSql(optimized.logical, optimized.heuristicRoot);
    check(optimizedSql.ok(), optimizedSql.diagnostics.empty() ?
          "no graph SQL" : optimizedSql.diagnostics.front().message);
    std::size_t pushed = 0;
    for (std::size_t pos = 0; (pos = optimizedSql.sql.find(" >= 7", pos)) != std::string::npos; ++pos)
      ++pushed;
    check(pushed == copies, "integer range crossed the wrong equivalence class or was repeated: " + optimizedSql.sql);
    check(sc::compile(names.dialect, optimizedSql.sql, {}, &catalog, names)->ok(), "graph SQL did not reparse");
  }
  check(occurrences(plan("SELECT a.payload,b.payload,c.payload FROM left_input a LEFT JOIN right_input b "
      "ON a.key=b.key JOIN third_input c ON b.key=c.key WHERE 7<=c.key;")) == 0,
        "graph propagated through an outer-join boundary");
  check(occurrences(plan("SELECT a.payload,b.payload,c.payload FROM left_input a JOIN right_input b "
      "ON a.key=b.key JOIN third_input c ON b.key=c.key WHERE abs(a.key)>=7;")) == 0,
        "graph propagated a potentially effectful predicate");
  catalog.tables.front().noDescendantsKnown = false;
  check(occurrences(plan("SELECT a.payload,b.payload FROM left_input a JOIN right_input b ON a.key=b.key WHERE a.key>=7;")) == 0,
        "unverified table inheritance was accepted");
}
void typedUnionProjection() {
  constexpr auto pg = sc::Dialect::PostgreSQL;
  const sc::NameResolutionContext names{"fixture", "public", pg};
  sc::MemoryCatalog catalog;
  for (int i = 1; i <= 10; ++i) {
    sc::TableDefinition table;
    table.database = names.database;
    table.schema = names.schema;
    table.name = "arm_" + std::to_string(i);
    table.noDescendantsKnown = table.rowSecurityDisabledKnown = true;
    for (const auto &[name, declaration] : std::vector<std::pair<const char *, const char *>>{
        {"label", "text"}, {"amount", i == 10 ? "numeric(12,4)" : "numeric(12,3)"}, {"enabled", "boolean"},
        {"recorded", "timestamp(2) with time zone"}, {"day", "date"},
        {"unused", "varchar(17)"}, {"different", i == 9 ? "bigint" : "integer"}}) {
      auto type = sc::catalogTypeFromText(pg, declaration);
      check(type.has_value(), "fixture PostgreSQL type is invalid");
      type->nullability = i == 1 ? sc::Nullability::NotNull : sc::Nullability::Nullable;
      table.columns.push_back({name, sc::valueCategory(*type), std::make_shared<const sc::SqlType>(*type)});
    }
    catalog.tables.push_back(std::move(table));
  }
  opt::PlannerOptions options;
  options.heuristic.rules = {opt::HepRule::ProjectSetOpTranspose};
  const auto optimize = [&](const std::string &sql) {
    const auto parsed = sc::compile(pg, sql, {}, &catalog, names);
    check(parsed->ok(), parsed->diagnostics.empty() ? "invalid projection input" : parsed->diagnostics.front().message);
    auto plan = opt::optimize(parsed->model, nullptr, options);
    check(plan.ok() && plan.heuristicComplete, plan.diagnostics.empty() ? "projection optimization incomplete" :
                                                                    plan.diagnostics.front().message);
    return plan;
  };
  const auto arm = [](int i) {
    return "SELECT label,amount,enabled,recorded,day,unused,different FROM arm_" + std::to_string(i);
  };
  const auto wrap = [](const std::string &body, const std::string &order = " ORDER BY 2 NULLS FIRST,1") {
    return "SELECT label AS caption,amount,enabled,recorded,day,label AS repeated FROM (" + body + ") u" + order;
  };
  const auto fired = [](const auto &plan) {
    return std::find_if(plan.rules.begin(), plan.rules.end(),
        [](const auto &rule) { return rule.rule == "HepProjectSetOpTranspose"; });
  };
  auto body = arm(1);
  for (int i = 2; i <= 8; ++i) {
    body += " UNION ALL " + arm(i);
    const auto plan = optimize(wrap(body));
    const auto event = fired(plan);
    check(event != plan.rules.end(), "matching scalar projection did not move into " + std::to_string(i) + " arms");
    const auto &rename = plan.logical.nodes.at(event->after);
    const auto &united = plan.logical.nodes.at(rename.inputs.front());
    check(united.kind == opt::RelKind::SetOperation && united.inputs.size() == static_cast<std::size_t>(i) &&
          united.outputs.size() == 6 && rename.outputs.front().name == "caption" &&
          rename.outputs.back().name == "repeated", "rewritten projection lost order, aliases or arm count");
    const auto emitted = opt::generatePlanSql(plan.logical, plan.heuristicRoot);
    check(emitted.ok(), emitted.diagnostics.empty() ? "projection SQL missing" : emitted.diagnostics.front().message);
    check(emitted.sql.find("\"unused\"") == std::string::npos &&
          emitted.sql.find("\"different\"") == std::string::npos &&
          sc::compile(pg, emitted.sql, {}, &catalog, names)->ok(), "narrowed UNION ALL SQL did not reparse");
  }
  const auto nested = optimize(wrap("(" + arm(1) + " UNION ALL " + arm(2) + ") UNION ALL (" +
                                   arm(3) + " UNION ALL " + arm(4) + ")"));
  check(fired(nested) != nested.rules.end() && opt::generatePlanSql(nested.logical, nested.heuristicRoot).ok(),
        "nested direct UNION ALL was not narrowed");
  const auto widening = optimize("SELECT different AS a,label,different AS b FROM (" + arm(1) +
      " UNION ALL " + arm(9) + ") u ORDER BY 1,2,3");
  const auto widened = fired(widening);
  check(widened != widening.rules.end(), "lossless signed integer projection was not pushed");
  const auto &rename = widening.logical.nodes.at(widened->after);
  const auto &united = widening.logical.nodes.at(rename.inputs.front());
  const auto &cast = widening.logical.nodes.at(united.inputs.front());
  check(cast.kind == opt::RelKind::Coerce && cast.integerWidenings.size() == 2 &&
        cast.integerWidenings.front().ordinal == 0 && cast.integerWidenings.back().ordinal == 2,
        "projection did not remap repeated integer casts to the narrowed output positions");
  const auto generated = opt::generatePlanSql(widening.logical, widening.heuristicRoot);
  check(generated.ok() && sc::compile(pg, generated.sql, {}, &catalog, names)->ok(),
        "narrowed integer widening did not produce valid SQL");
  for (const auto &sql : {wrap(body + " UNION ALL " + arm(1)),  // Arm budget.
       wrap(arm(1) + " UNION ALL " + arm(10)),               // Incompatible scalar precision.
       wrap(arm(1) + " UNION " + arm(2)),
       wrap(arm(1) + " UNION ALL (" + arm(2) + " LIMIT 1)"),
       wrap(arm(1) + " UNION ALL " + arm(2), " ORDER BY unused"),
       wrap(arm(1) + " UNION ALL SELECT label,amount,enabled,recorded,day,unused,1/different FROM arm_2")}) {
    const auto plan = optimize(sql);
    check(fired(plan) == plan.rules.end(), "projection crossed a UNION ALL barrier: " + sql);
  }
}
void branchUnionExtrema() {
  constexpr auto pg = sc::Dialect::PostgreSQL;
  const auto integer = std::make_shared<const sc::SqlType>(*sc::catalogTypeFromText(pg, "integer"));
  const auto bigint = std::make_shared<const sc::SqlType>(*sc::catalogTypeFromText(pg, "bigint"));
  const auto numeric = std::make_shared<const sc::SqlType>(*sc::catalogTypeFromText(pg, "numeric(24,7)"));
  const auto mismatched = std::make_shared<const sc::SqlType>(*sc::catalogTypeFromText(pg, "numeric(24,6)"));
  const auto unbounded = std::make_shared<const sc::SqlType>(*sc::catalogTypeFromText(pg, "numeric"));
  const sc::NameResolutionContext names{"fixture", "public", pg};
  sc::MemoryCatalog catalog;
  for (int i = 1; i <= 10; ++i) {
    sc::TableDefinition table;
    table.database = names.database;
    table.schema = names.schema;
    table.name = "branch_" + std::to_string(i);
    table.columns = {{"g", sc::ValueType::Integer, integer}, {"a", sc::ValueType::Integer, integer},
                     {"b", sc::ValueType::Integer, i == 10 ? bigint : integer},
                     {"unused", sc::ValueType::Integer, integer}, {"amount", sc::ValueType::Integer, bigint}};
    table.columns.push_back({"price", sc::ValueType::Decimal, i == 10 ? mismatched : numeric});
    table.columns.push_back({"free_amount", sc::ValueType::Decimal, unbounded});
    table.rowSecurityDisabledKnown = table.noDescendantsKnown = true;
    catalog.tables.push_back(std::move(table));
  }
  opt::PlannerOptions options;
  options.heuristic.rules = {opt::HepRule::AggregateUnionTranspose};
  const auto optimize = [&](const std::string &sql) {
    auto model = sc::compile(pg, sql, {}, &catalog, names);
    check(model->ok(), model->diagnostics.empty() ? "invalid union fixture" : model->diagnostics.front().message);
    auto plan = opt::optimize(model->model, nullptr, options);
    check(plan.ok() && plan.heuristicComplete, plan.diagnostics.empty() ? "union optimization incomplete" :
                                                                    plan.diagnostics.front().message);
    return plan;
  };
  const auto arm = [](int i) { return "SELECT g, a, b, unused FROM branch_" + std::to_string(i); };
  const auto fired = [](const auto &plan) {
    return std::count_if(plan.rules.begin(), plan.rules.end(), [](const auto &rule) {
      return rule.rule == "HepAggregateUnionTranspose";
    }) == 1;
  };
  auto compound = arm(1);
  for (int i = 2; i <= 9; ++i) {
    compound += " UNION ALL " + arm(i);
    const auto plan = optimize("SELECT g, MIN(a) AS lo, MAX(b) AS hi FROM (" + compound + ") u GROUP BY g");
    check(fired(plan) == (i <= 8), "unexpected UNION ALL branch limit or missing aggregate pushdown at " + std::to_string(i));
    if (i > 8) continue;
    const auto emitted = opt::generatePlanSql(plan.logical, plan.heuristicRoot);
    check(emitted.ok(), emitted.diagnostics.empty() ? "UNION aggregate SQL missing" : emitted.diagnostics.front().message);
    check(emitted.sql.find("\"unused\"") == std::string::npos, "unused field retained in union SQL: " + emitted.sql);
    check(sc::compile(pg, emitted.sql, {}, &catalog, names)->ok(), "emitted partial aggregates do not reparse");
  }
  const auto ungrouped = optimize("SELECT MIN(a) AS lo FROM ((" + arm(1) + " UNION ALL " + arm(2) +
                                  ") UNION ALL (" + arm(3) + " UNION ALL " + arm(4) + ")) u");
  check(fired(ungrouped) && opt::generatePlanSql(ungrouped.logical, ungrouped.heuristicRoot).ok(),
        "ungrouped nested UNION could not preaggregate");
  for (const auto &select : {
      std::string("SELECT MIN(a) AS lo, MAX(a) AS hi, MIN(a) AS repeated FROM ("),
      std::string("SELECT g, MIN(g) AS lower_group, MAX(g) AS upper_group, MIN(a) AS lo, MAX(a) AS hi FROM (")}) {
    const auto body = arm(1) + " UNION ALL " + arm(2) + " UNION ALL " + arm(3);
    const auto grouped = select.find("SELECT g,") == 0;
    const auto rewritten = optimize(select + body + ") u" + (grouped ? " GROUP BY g" : ""));
    check(fired(rewritten), "extrema that share an input should have independent intermediate states");
    const auto emitted = opt::generatePlanSql(rewritten.logical, rewritten.heuristicRoot);
    check(emitted.ok(), emitted.diagnostics.empty() ? "separate integer extrema did not emit" : emitted.diagnostics.front().message);
    check(sc::compile(pg, emitted.sql, {}, &catalog, names)->ok(), "independent extrema output did not reparse");
  }
  const auto unionBody = arm(1) + " UNION ALL " + arm(2) + " UNION ALL " + arm(3);
  for (const auto *grouping : {"", " GROUP BY g ORDER BY g NULLS FIRST"}) {
    const std::string groupKey = *grouping ? "g, " : "";
    const auto counts = optimize("SELECT " + groupKey + "COUNT(*) AS rows, COUNT(a) AS present, "
                                 "COUNT(a) AS repeated, MIN(a) AS low FROM (" + unionBody + ") u" + grouping);
    check(fired(counts), "COUNT and MIN did not share the bounded UNION ALL rewrite");
    const auto emitted = opt::generatePlanSql(counts.logical, counts.heuristicRoot);
    check(emitted.ok(), emitted.diagnostics.empty() ? "COUNT rollup could not emit SQL" : emitted.diagnostics.front().message);
    check(emitted.sql.find("pg_catalog.sum(") != std::string::npos && emitted.sql.find("AS BIGINT") != std::string::npos &&
          sc::compile(pg, emitted.sql, {}, &catalog, names)->ok(),
          "recombined COUNT needs a checked bigint result and valid SQL");
  }
  for (const auto *argument : {"DISTINCT a", "a + 1"}) {
    check(!fired(optimize("SELECT COUNT(" + std::string(argument) + ") FROM (" + unionBody + ") u")),
          "aggregate preaggregation accepted an unverified COUNT argument");
  }
  const auto filtered = optimize("SELECT g, COUNT(*) FILTER (WHERE a > 0) AS valid, "
      "MIN(a) FILTER (WHERE b IS NULL) AS lowest, COUNT(*) FILTER (WHERE FALSE) AS absent "
      "FROM (" + unionBody + ") u GROUP BY g ORDER BY g NULLS FIRST");
  check(fired(filtered), "total predicates blocked branch aggregate preaggregation");
  const auto filteredSql = opt::generatePlanSql(filtered.logical, filtered.heuristicRoot);
  check(filteredSql.ok() && filteredSql.sql.find("FILTER (WHERE") != std::string::npos &&
        filteredSql.sql.find("\"unused\"") == std::string::npos &&
        sc::compile(pg, filteredSql.sql, {}, &catalog, names)->ok(),
        filteredSql.diagnostics.empty() ? "filtered aggregates lost filters or pruning" : filteredSql.diagnostics.front().message);
  for (const auto *filter : {"a + 1 > 0", "random() > 0.5", "a > 0 OR b > 0"}) {
    const auto plan = optimize("SELECT COUNT(*) FILTER (WHERE " + std::string(filter) +
                               ") AS n FROM (" + unionBody + ") u");
    check(!fired(plan), "aggregate preaggregation crossed an unproven filter");
  }
  const std::string bigRows = "SELECT g,amount,unused FROM branch_1 UNION ALL "
                              "SELECT g,amount,unused FROM branch_2 UNION ALL "
                              "SELECT g,amount,unused FROM branch_3";
  const auto sums = optimize("SELECT g, SUM(amount) AS total, SUM(amount) AS repeated, "
                             "COUNT(amount) AS present FROM (" + bigRows + ") u GROUP BY g ORDER BY g");
  check(fired(sums), "exact bigint SUM did not use per-branch numeric states");
  const auto sumSql = opt::generatePlanSql(sums.logical, sums.heuristicRoot);
  check(sumSql.ok(), sumSql.diagnostics.empty() ? "numeric SUM states did not emit" : sumSql.diagnostics.front().message);
  const auto parsed = sc::compile(pg, sumSql.sql, {}, &catalog, names);
  check(parsed->ok() && sumSql.sql.find("\"unused\"") == std::string::npos,
        "numeric SUM SQL lost type or projection pruning");
  const auto &sumQuery = parsed->model.front();
  const auto &sumType = parsed->model.types.get(sumQuery.expressions.at(sumQuery.projections.at(1).expression).sqlType);
  check(sumType.family == sc::TypeFamily::Decimal, "recombined SUM lost its numeric result");
  check(!fired(optimize("SELECT SUM(a) FROM (" + unionBody + ") u")),
        "fixed-width integer SUM was reassociated without an overflow proof");
  check(!fired(optimize("SELECT SUM(DISTINCT amount) FROM (" + bigRows + ") u")),
        "DISTINCT SUM was moved across UNION ALL duplicates");
  const auto averages = optimize("SELECT g, AVG(amount) AS average, AVG(amount) AS again, COUNT(amount) AS present, "
                                 "SUM(amount) AS total FROM (" + bigRows + ") u GROUP BY g");
  check(fired(averages), "AVG(bigint) did not share sum and count in UNION ALL branches");
  const auto emittedAverage = opt::generatePlanSql(averages.logical, averages.heuristicRoot);
  check(emittedAverage.ok(), emittedAverage.diagnostics.empty() ? "average rollup SQL missing" :
                                                                  emittedAverage.diagnostics.front().message);
  check(emittedAverage.sql.find("pg_catalog.numeric_div(") != std::string::npos &&
        sc::compile(pg, emittedAverage.sql, {}, &catalog, names)->ok(),
        "AVG rewrite must use PostgreSQL exact numeric division");
  check(!fired(optimize("SELECT AVG(a) FROM (" + unionBody + ") u")),
        "unproved fixed-width average was decomposed");
  const std::string typedRows = "SELECT g, price, unused FROM branch_1 UNION ALL "
                               "SELECT g, price, unused FROM branch_2 UNION ALL "
                               "SELECT g, price, unused FROM branch_3";
  const auto decimals = optimize("SELECT g, SUM(price) AS total, AVG(price) AS mean, COUNT(price) AS n "
                                 "FROM (" + typedRows + ") u GROUP BY g ORDER BY g");
  check(fired(decimals), "bounded decimal SUM/AVG did not preaggregate");
  const auto decimalSql = opt::generatePlanSql(decimals.logical, decimals.heuristicRoot);
  check(decimalSql.ok(), decimalSql.diagnostics.empty() ? "decimal rollup SQL missing" :
                                                           decimalSql.diagnostics.front().message);
  check(decimalSql.sql.find("pg_catalog.numeric_div(") != std::string::npos &&
        decimalSql.sql.find("\"unused\"") == std::string::npos &&
        sc::compile(pg, decimalSql.sql, {}, &catalog, names)->ok(), "bounded decimal rollup lost its native types");
  const auto conditions = optimize("SELECT g, SUM(price) FILTER (WHERE unused > 4) AS total, "
      "AVG(price) FILTER (WHERE unused > 4) AS mean, COUNT(price) FILTER (WHERE unused > 4) AS n, "
      "COUNT(price) FILTER (WHERE unused > 8) AS others "
      "FROM (" + typedRows + ") u GROUP BY g ORDER BY g");
  check(fired(conditions), "filtered numeric states could not be pushed into branches");
  const auto conditionsSql = opt::generatePlanSql(conditions.logical, conditions.heuristicRoot);
  check(conditionsSql.ok() && sc::compile(pg, conditionsSql.sql, {}, &catalog, names)->ok(),
        conditionsSql.diagnostics.empty() ? "filtered numeric SQL did not reparse" : conditionsSql.diagnostics.front().message);
  std::size_t filters = 0;
  for (std::size_t i = 0; (i = conditionsSql.sql.find("FILTER (WHERE", i)) != std::string::npos; ++i)
    ++filters;
  check(filters == 9, "same filters should share sum and count; different filters must use separate states");
  const auto different = "SELECT price FROM branch_1 UNION ALL SELECT price FROM branch_10";
  check(!fired(optimize("SELECT SUM(price) FROM (" + std::string(different) + ") u")),
        "incompatible numeric typmods crossed a UNION ALL aggregate boundary");
  const auto freeRows = "SELECT free_amount FROM branch_1 UNION ALL SELECT free_amount FROM branch_2";
  check(!fired(optimize("SELECT AVG(free_amount) FROM (" + std::string(freeRows) + ") u")),
        "unconstrained numeric input preaggregated without an overflow proof");
  check(!fired(optimize("SELECT MIN(free_amount) FROM (" + std::string(freeRows) + ") u")),
        "unconstrained numeric extrema may observe different scales in a tie");
  check(!fired(optimize("SELECT MAX(price) FROM (" + std::string(different) + ") u")),
        "extrema merged differently declared scales");
  const auto extrema = optimize("SELECT g, MIN(price) AS lo, MAX(price) FILTER (WHERE unused > 0) AS hi "
                                "FROM (" + typedRows + ") u GROUP BY g ORDER BY g");
  check(fired(extrema), "fixed numeric precision and scale did not qualify for branch extrema");
  const auto extremaSql = opt::generatePlanSql(extrema.logical, extrema.heuristicRoot);
  check(extremaSql.ok() && sc::compile(pg, extremaSql.sql, {}, &catalog, names)->ok(),
        extremaSql.diagnostics.empty() ? "numeric extrema output did not reparse" : extremaSql.diagnostics.front().message);
  for (auto &branch : catalog.tables) {
    branch.primaryKeyKnown = true;
    branch.primaryKey = {"g"};
  }
  const auto groupedExtrema = "SELECT g, MIN(a) FROM (" + unionBody + ") u GROUP BY g";
  check(!fired(optimize(groupedExtrema)), "local aggregation cannot reduce any proven unique branch");
  catalog.tables[1].primaryKeyKnown = false;
  catalog.tables[1].strictUniqueKeys = {{"g"}};
  check(fired(optimize(groupedExtrema)), "a nullable UNIQUE key cannot prove one row per NULL group");
  check(!fired(optimize("SELECT AVG(DISTINCT price) FROM (" + typedRows + ") u")),
        "bounded numeric DISTINCT was split across branch duplicates");
  check(!fired(optimize("SELECT MIN(a) AS lo FROM (" + arm(1) + " UNION ALL " + arm(2) +
                        ") u ORDER BY MAX(b)")),
        "UNION column pruning removed an unprojected sort aggregate");
  for (const auto &invalid : {
      arm(1) + " UNION ALL " + arm(10),
      "(" + arm(1) + " UNION " + arm(2) + ") UNION ALL " + arm(3),
      arm(1) + " UNION ALL (" + arm(2) + " LIMIT 2)",
      arm(1) + " UNION ALL SELECT g,a+1,b,unused FROM branch_2"}) {
    check(!fired(optimize("SELECT g, MIN(a) AS lo, MAX(b) AS hi FROM (" + invalid + ") u GROUP BY g")),
          "UNION preaggregation crossed a type, DISTINCT, effect or row limit boundary");
  }
}
void operatorNamespaceRules() {
  constexpr auto pg = sc::Dialect::PostgreSQL;
  sc::MemoryCatalog catalog;
  sc::TableDefinition table;
  table.name = "observed_values";
  table.schema = "public";
  table.columns = {{"n", sc::ValueType::Integer}};
  table.columns.front().sqlType = std::make_shared<const sc::SqlType>(
      sc::resolveDeclaredType({{"integer"}}, pg).type);
  table.noDescendantsKnown = table.rowSecurityDisabledKnown = true;
  catalog.tables.push_back(table);
  sc::NameResolutionContext names{"", "public", pg};
  const auto plan = [&](const std::string &sql, const std::vector<sc::PgSearchPathEntry> &path,
                        opt::PlannerOptions options = {}) {
    names.postgresSearchPath = std::make_shared<const std::vector<sc::PgSearchPathEntry>>(path);
    const auto parsed = sc::compile(pg, sql, {}, &catalog, names);
    check(parsed->ok(), parsed->diagnostics.empty() ? "operator fixture did not bind" : parsed->diagnostics.front().message);
    auto result = opt::optimize(parsed->model, nullptr, options);
    check(result.ok(), "operator fixture did not get a plan");
    return result;
  };
  const auto rule = [](const opt::OptimizationResult &result, const std::string &name) {
    return std::any_of(result.rules.begin(), result.rules.end(), [&](const auto &entry) { return entry.rule == name; });
  };
  const std::vector<sc::PgSearchPathEntry> builtins{{"pg_catalog"}, {"app_operators"}};
  const std::vector<sc::PgSearchPathEntry> overloads{{"app_operators"}, {"pg_catalog"}};
  const auto decimal = "SELECT n FROM public.observed_values WHERE CAST(n AS NUMERIC(12,0)) = 5.0";
  check(rule(plan(decimal, builtins), "ReduceDecimals"), "built-in decimal comparison was not available for reduction");
  check(!rule(plan(decimal, overloads), "ReduceDecimals"), "decimal reduction changed an overloadable PostgreSQL comparison");
  for (const auto *predicate : {"1 = 1", "5.0 = 5.0", "2 BETWEEN 1 AND 3", "2 IN (1,2,3)"}) {
    const auto sql = std::string("SELECT n FROM public.observed_values WHERE ") + predicate;
    check(rule(plan(sql, builtins), "FilterRemoveTrue"), "built-in constant predicate did not fold");
    const auto unresolved = plan(sql, overloads);
    check(!rule(unresolved, "FilterRemoveTrue") && !rule(unresolved, "FilterToEmpty"),
          "constant folding assumed the built-in PostgreSQL comparison");
  }
  check(rule(plan("SELECT 1 WHERE NULL IS NULL", overloads), "FilterRemoveTrue"),
        "non-overloadable NULL syntax was disabled by PostgreSQL search_path");

  const std::string contradiction = "SELECT n AS kept FROM public.observed_values WHERE n IS NULL AND n IS NOT NULL";
  opt::PlannerOptions nullTestsOnly;
  nullTestsOnly.heuristic.rules = {opt::HepRule::FilterNullability};
  const auto pruned = plan(contradiction, overloads, nullTestsOnly);
  const auto &output = pruned.logical.nodes.at(pruned.heuristicRoot);
  check(rule(pruned, "HepFilterNullability") && output.outputs.front().name == "kept",
        "mutually exclusive scalar NULL tests did not preserve output identity");
  const auto risky = plan(contradiction + " AND CAST('bad' AS INTEGER) = 10", overloads, nullTestsOnly);
  check(!rule(risky, "HepFilterNullability"), "contradiction skipped a potentially failing conjunct");
  catalog.tables.front().rowSecurityDisabledKnown = false;
  check(!rule(plan(contradiction, overloads, nullTestsOnly), "HepFilterNullability"),
        "contradiction pruning skipped an unverified PostgreSQL row policy");

  catalog.tables.front().postgresForeignServer = "warehouse";
  const auto remote = sc::compile(pg, "SELECT n FROM public.observed_values WHERE n = 4;", {}, &catalog, names);
  check(remote->ok(), "foreign table must remain a valid SQL row source");
  const auto rejected = opt::optimize(remote->model);
  check(!rejected.ok() && rejected.diagnostics.front().message.find("foreign table scans") != std::string::npos,
        "local optimizer assumed a known table shape established remote storage semantics");

  const auto inherited = sc::compile(pg, "CREATE TABLE public.primary_rows (n INTEGER); "
      "CREATE FOREIGN TABLE public.remote_rows () INHERITS (public.primary_rows) SERVER warehouse; "
      "SELECT n FROM public.primary_rows;", {}, nullptr, names);
  check(inherited->ok(), "foreign inheritance fixture did not compile");
  const auto &parent = inherited->model.queries.back().tables.front();
  check(parent.definition && !parent.definition->noDescendantsKnown,
        "foreign child left its parent eligible for local-table-only rewrites");
}
int main() {
  try {
    {
      const auto parsed = sc::compile(sc::Dialect::MySQL, "SELECT (SELECT @saved := 8);");
      const auto plan = opt::optimize(parsed->model);
      check(parsed->ok() && !plan.ok() && !plan.diagnostics.empty() &&
                plan.diagnostics.front().message.find("evaluation order") != std::string::npos,
            "the local optimizer must not plan MySQL session writes from a nested query");
    }
    {
      sc::LanguageOptions duckdb;
      duckdb.extension = sc::SqlExtension::DuckDb;
      const auto parsed = sc::compile(sc::Dialect::PostgreSQL,
          "SELECT 1 AS result WHERE 5 / 2 = 2", duckdb);
      check(parsed->ok(), "DuckDB constant predicate did not parse");
      const auto plan = opt::optimize(parsed->model);
      check(plan.ok() && plan.best.root, "DuckDB no longer has a local cost plan");
      const auto sql = opt::generatePlanSql(plan);
      check(!sql.ok() && sql.sql.empty(), "DuckDB plan reached the PostgreSQL generator");
      const auto reverse = sc::compile(sc::Dialect::PostgreSQL,
          "SELECT 1 AS result WHERE 5 / 2 = 2.5", duckdb);
      const auto reversePlan = opt::optimize(reverse->model);
      check(reverse->ok() && reversePlan.ok() &&
            reversePlan.best.nodes.at(reversePlan.best.root).rows > 0,
            "cost estimator treated DuckDB division as PostgreSQL integer division");
    }
    materializedViewMatching();
    operatorNamespaceRules();
    {
      constexpr auto pg = sc::Dialect::PostgreSQL;
      sc::MemoryCatalog catalog;
      sc::TableDefinition table{"app", "public", "readings",
          {{"raw_value", sc::ValueType::Integer}, {"dynamic_value", sc::ValueType::Integer}}};
      table.columns[1].postgresGenerated = sc::PostgresGeneratedStorage::Virtual;
      table.noDescendantsKnown = table.rowSecurityDisabledKnown = true;
      catalog.tables.push_back(std::move(table));
      const auto plan = [&](const char *sql) {
        const auto parsed = sc::compile(pg, sql, {}, &catalog, {"app", "public", pg});
        check(parsed->ok(), "generated expression planner fixture did not bind");
        auto result = opt::optimize(parsed->model);
        check(result.ok(), "generated expression query needs a readable local plan");
        return result;
      };
      const auto virtualColumn = plan("SELECT dynamic_value FROM readings WHERE raw_value > 0;");
      check(!opt::generatePlanSql(virtualColumn.logical, virtualColumn.logical.root).ok(),
            "alternative plan SQL changed native virtual-column evaluation");
      const auto ordinary = plan("SELECT raw_value FROM readings;");
      check(opt::generatePlanSql(ordinary.logical, ordinary.logical.root).ok(),
            "unused virtual column prevented emitting an ordinary scan");
    }
    {
      const auto dialect = sc::Dialect::PostgreSQL;
      sc::MemoryCatalog catalog;
      catalog.tables.push_back({"app", "public", "sales", {{"id", sc::ValueType::Integer}}, true, true});
      for (const std::string method : {"SYSTEM", "BERNOULLI"}) {
        const auto sampling = "TABLESAMPLE " + method + " (10.25) REPEATABLE (17)";
        const auto source = sc::compile(dialect, "SELECT id FROM sales " + sampling,
                                        {}, &catalog, {"app", "public", dialect});
        check(source->ok(), "sampling fixture failed to bind");
        const auto plan = opt::optimize(source->model);
        check(plan.ok(), "sampling plan failed");
        const auto output = opt::generatePlanSql(plan.logical, plan.logical.root);
        check(output.ok() && output.sql.find(sampling) != std::string::npos,
              "relational SQL changed " + method + " sampling or its repeatable seed");
      }
    }
    {
      const auto zero=opt::optimize(parse("SELECT COUNT(*) AS c WHERE FALSE;"));
      check(zero.ok() && zero.best.nodes.at(zero.best.root).kind==opt::PhysicalKind::Values &&
            zero.best.nodes.at(zero.best.root).rows==1,"empty COUNT lost its singleton output");
      const auto count=zero.logical.nodes.at(zero.best.nodes.at(zero.best.root).logical);
      check(count.outputs.size()==1 && count.outputs.front().name=="c" && count.keys.size()==1 &&
            zero.logical.program.front().expressions.at(count.keys.front().expression).value=="0",
            "empty aggregate fold lost result identity or value");
      const auto distinct=opt::optimize(parse(
          "SELECT DISTINCT v.x,v.y FROM (VALUES (1,NULL),(1,NULL),(1,1),(-2,9),(-2,9)) AS v(x,y);"));
      check(distinct.ok() && distinct.best.nodes.at(distinct.best.root).kind==opt::PhysicalKind::Values &&
            distinct.best.nodes.at(distinct.best.root).rows==3 &&
            std::any_of(distinct.rules.begin(),distinct.rules.end(),[](const auto &event) {
              return event.rule=="AggregateValues";
            }),"bounded typed VALUES did not fold DISTINCT rows and NULL duplicates");
      const auto reordered=opt::optimize(parse(
          "SELECT DISTINCT v.y,v.x FROM (VALUES (1,2),(1,2)) AS v(x,y);"));
      check(reordered.ok(),"reordered VALUES failed to plan");
      const auto &physical=reordered.best.nodes.at(reordered.best.root);
      const auto &literal=reordered.logical.nodes.at(physical.logical);
      const auto literalValue=[&](opt::ExpressionRef ref) {
        return reordered.logical.program.queries.at(ref.query-1).expressions.at(ref.expression).value;
      };
      check(physical.kind==opt::PhysicalKind::Values && physical.rows==1 &&
            literal.outputs.size()==2 && literal.outputs[0].name=="y" && literal.outputs[1].name=="x" &&
            literal.keys.size()==2 && literalValue(literal.keys[0])=="2" && literalValue(literal.keys[1])=="1",
            "projection and DISTINCT lost reordered literal positions");
      for (const auto *sql : {"SELECT DISTINCT v.x FROM (VALUES (1),(2147483648),(1)) AS v(x);",
                              "SELECT DISTINCT v.x FROM (VALUES ('x'),('x')) AS v(x);",
                              "SELECT COUNT(*) FROM unverified_table WHERE FALSE;",
                              "SELECT COUNT(1/0) WHERE FALSE;",
                              "SELECT COUNT(*) WHERE TRUE;"}) {
        const auto guarded=opt::optimize(parse(sql));
        check(guarded.ok() && std::none_of(guarded.rules.begin(),guarded.rules.end(),[](const auto &event) {
          return event.rule=="AggregateValues";
        }),"empty aggregate rule folded an unresolved, effectful or nonempty input");
      }
    }

    {
      auto model=parse("SELECT CAST(NULL AS INTEGER);");
      auto &query=model.queries[0];auto &expression=query.expressions[query.projections[0].expression];
      auto syntax=*expression.castType;syntax.modifiers.push_back(std::string(65536,'x'));
      expression.castType=std::make_shared<const sc::BasicTypeSpec<std::vector<std::string>>>(std::move(syntax));
      opt::PlannerOptions bounded;bounded.maxBytes=32768;
      auto rejected=opt::optimize(model,nullptr,bounded);
      check(!rejected.ok(),"structured type syntax bypassed optimizer memory budget");
    }
    {
      auto model=parse("SELECT COUNT(*) OVER(ROWS UNBOUNDED PRECEDING EXCLUDE TIES);");
      auto &window=*model.queries.front().expressions.at(model.front().projections.front().expression).window;
      window.exclusion=static_cast<sc::WindowExclusion>(99);check(!opt::optimize(model).ok(),"invalid window exclusion accepted in public optimizer IR");
      window.exclusion=sc::WindowExclusion::None;window.ordering.push_back({false,std::string(65536,'x')});opt::PlannerOptions bounded;bounded.maxBytes=32768;
      check(!opt::optimize(model,nullptr,bounded).ok(),"window payload escaped optimizer byte budget");
    }
    auto program =
        parse("SELECT a.id,b.value FROM a JOIN b ON a.id=b.a_id WHERE a.id=1;");
    opt::MemoryStatistics stats;
    opt::TableStatistics a;
    a.name = "a";
    a.rows = 100000;
    a.columns = {{"id", 100000, 0, {}}};
    a.indexes = {{"a_pk", {"id"}, true, true, {}}};
    stats.tables.push_back(a);
    auto b = a;
    b.name = "b";
    b.rows = 1000000;
    b.columns = {{"a_id", 100000, 0, {}}};
    b.indexes.clear();
    stats.tables.push_back(b);
    auto r = opt::optimize(program, &stats);
    check(r.ok(),
          r.diagnostics.empty() ? "no plan" : r.diagnostics.front().message);
    check(r.memo.groups > 1 &&
              r.memo.logicalExpressions > r.logical.program.queries.size(),
          "memo not populated");
    check(!r.rules.empty(), "no transformation rules");
    check(r.best.nodes[r.best.root].total.score() <=
              r.baseline.nodes[r.baseline.root].total.score(),
          "optimized plan costs more");
    check(r.logical.program.queries[0].where == program.queries[0].where,
          "source IR mutated");
    auto text = opt::dumpOptimization(r);
    check(text.find("FilterJoinPushDown") != std::string::npos,
          "filter pushdown trace absent");
    check(text.find("Index Scan") != std::string::npos, "index access absent");
    check(text.find("\"configuration\"") != std::string::npos &&
              text.find("\"statistics\"") != std::string::npos &&
              text.find("\"logical\"") != std::string::npos,
          "report lost provenance/configuration/logical graph");
    check(!r.configuration.shouldStop, "result retained a caller callback");
    auto outer = opt::optimize(
        parse("SELECT a.id FROM a LEFT JOIN b ON a.id=b.a_id WHERE a.id=1;"),
        &stats);
    check(outer.ok(), "outer join not represented");
    for (const auto &rule : outer.rules)
      check(rule.rule != "JoinCommute" && rule.rule != "FilterJoinPushDown",
            "outer join illegally transformed");
    {
      const auto values = opt::optimize(parse("VALUES (1, 'some'), (2, NULL), (3, 'other');"));
      check(values.ok() && values.best.nodes.at(values.best.root).rows == 3,
            "VALUES physical cardinality was not exact");
      check(values.logical.nodes.at(values.logical.root).valueCount == 3 &&
            values.logical.nodes.at(values.logical.root).outputs.size() == 2,
            "VALUES plan lost its row or column shape");
      const auto recursive = parse("WITH RECURSIVE seq(n) AS (SELECT 1 UNION ALL "
                                   "SELECT n+1 FROM seq WHERE n<6) SELECT n FROM seq;");
      auto seedNameStats = stats;
      auto unrelated = a;
      unrelated.name = "seq";
      seedNameStats.tables.push_back(unrelated);
      auto result = opt::optimize(recursive, &seedNameStats);
      check(result.ok(), result.diagnostics.empty() ? "recursive plan missing" : result.diagnostics.front().message);
      check(result.statistics.empty(), "working table borrowed statistics from a base table");
      const auto report = opt::dumpOptimization(result);
      check(report.find("Repeat Union") != std::string::npos &&
            report.find("Working Table Scan") != std::string::npos &&
            report.find("\"assumedIterations\":8") != std::string::npos,
            "recursive operator/report lost working table or iteration assumptions");
      for (const auto &node : result.logical.nodes) {
        if (node.kind == opt::RelKind::WorkingTableScan)
          check(node.inputs.empty() && node.workingSeed && node.workingTableOf,
                "working table estimate created a relational cycle");
      }
      auto emptySeed = opt::optimize(parse("WITH RECURSIVE seq(n) AS ((SELECT 1 LIMIT 0) "
                                          "UNION ALL SELECT n+1 FROM seq) SELECT n FROM seq;"));
      check(emptySeed.ok(), emptySeed.diagnostics.empty() ? "empty seed plan absent" : emptySeed.diagnostics.front().message);
      check(emptySeed.best.nodes.at(emptySeed.best.root).rows == 0 &&
            opt::dumpOptimization(emptySeed).find("recursive step is not entered") != std::string::npos,
            "empty recursive seed did not prove a zero-row output");
    }
    {
      const auto compiled = sc::compile(sc::Dialect::SQLServer,
          "SELECT d.id,d.n FROM (VALUES (1,4),(2,8)) AS d(id,n);");
      check(compiled->ok(), "SQL Server derived VALUES did not compile");
      const auto result = opt::optimize(compiled->model);
      check(result.ok() && result.best.nodes.at(result.best.root).rows == 2,
            "SQL Server constructor lost its hard row count");
    }
    auto assoc = opt::optimize(
        parse(
            "SELECT a.id FROM a JOIN b ON a.id=b.a_id JOIN c ON c.id=b.a_id;"),
        &stats);
    check(assoc.ok(), assoc.diagnostics.empty()
                          ? "association failed"
                          : assoc.diagnostics.front().message);
    check(std::any_of(assoc.rules.begin(), assoc.rules.end(),
                      [](const auto &e) { return e.rule == "JoinAssociate"; }),
          "join association absent");
    for (const auto &sql : {
           "SELECT a.id FROM a STRAIGHT_JOIN b ON a.id=b.a_id;",
           "SELECT STRAIGHT_JOIN a.id FROM a JOIN b ON a.id=b.a_id JOIN c ON c.id=b.a_id;"}) {
      auto compiled=sc::compile(sc::Dialect::MySQL,sql);
      check(compiled->ok(),"fixed-order MySQL join did not compile");
      auto fixed=opt::optimize(compiled->model,&stats);
      check(fixed.ok() && std::any_of(fixed.logical.nodes.begin(),fixed.logical.nodes.end(),
              [](const auto &node) { return node.kind==opt::RelKind::Join && node.fixedOrder; }),
            "fixed join order was lost in relational lowering");
      check(std::none_of(fixed.rules.begin(),fixed.rules.end(),
              [](const auto &event) { return event.rule=="JoinCommute" || event.rule=="JoinAssociate"; }),
            "memo reordered an explicitly ordered join");
      check(std::none_of(fixed.best.nodes.begin(),fixed.best.nodes.end(),
              [](const auto &node) { return node.kind==opt::PhysicalKind::HashJoin; }),
            "physical search switched the fixed join build order");
    }
    {
      const auto compiled=sc::compile(sc::Dialect::MySQL,
          R"(SELECT j.x FROM (SELECT '[]' AS doc) d
             LEFT JOIN JSON_TABLE(d.doc,'$[*]' COLUMNS(x INT PATH '$')) j ON 1=0;)");
      check(compiled->ok(),"JSON_TABLE fixture failed compilation");
      const auto result=opt::optimize(compiled->model);
      check(result.ok(),"JSON_TABLE dependent plan missing");
      check(result.statistics.empty(),"JSON table function was looked up as a server table");
      check(result.best.nodes.at(result.best.root).rows==1,"JSON_TABLE LEFT JOIN did not preserve unmatched row");
      const auto report=opt::dumpOptimization(result);
      check(report.find("Table Function Scan")!=std::string::npos &&
            report.find("Correlated Nested Loop")!=std::string::npos,"JSON table relation lost its dependency");
    }
    for (auto clause : {"CROSS APPLY", "OUTER APPLY"}) {
      const auto sql = "SELECT x.id, r.n FROM (SELECT 1 AS id) x " + std::string(clause) +
                       " (SELECT x.id AS n WHERE 1=0) r;";
      auto compiled = sc::compile(sc::Dialect::SQLServer, sql);
      check(compiled->ok(), "APPLY fixture failed compilation");
      auto applied = opt::optimize(compiled->model);
      check(applied.ok(), applied.diagnostics.empty() ? "APPLY plan missing" : applied.diagnostics.front().message);
      check(applied.best.nodes.at(applied.best.root).rows == (std::string(clause)=="CROSS APPLY" ? 0 : 1),
            "APPLY null extension or empty-right cardinality was incorrect");
      check(opt::dumpOptimization(applied).find("Correlated Nested Loop") != std::string::npos,
            "APPLY lost its dependent physical plan");
      check(std::none_of(applied.rules.begin(), applied.rules.end(),
                         [](const auto &rule) { return rule.rule == "JoinCommute"; }),
            "APPLY was reordered as an ordinary join");
    }
    for (auto sql :
         {"SELECT 1;", "SELECT 1 UNION ALL SELECT 2;",
          "SELECT id FROM a INTERSECT SELECT a_id FROM b;",
          "SELECT id FROM a EXCEPT SELECT a_id FROM b;",
          "SELECT COUNT(*) FROM a;", "SELECT DISTINCT id FROM a;",
          "SELECT id FROM a ORDER BY id LIMIT 5;",
          "SELECT (SELECT MAX(id) FROM a);", "INSERT INTO a(id) VALUES(1),(2);",
          "UPDATE a SET id=2 WHERE id=1;", "DELETE FROM a WHERE id=1;"}) {
      auto result = opt::optimize(parse(sql), &stats);
      check(result.ok(), result.diagnostics.empty()
                             ? std::string("no plan: ") + sql
                             : result.diagnostics.front().message);
    }
    for(auto call:{"pg_catalog.sum(id)","\"pg_catalog\".\"sum\"(id)","pg_catalog.count(*)"}) {
      auto aggregate=opt::optimize(parse(std::string("SELECT ")+call+" FROM a;"),&stats);
      check(aggregate.ok(),"qualified builtin aggregate failed");
      check(aggregate.best.nodes.at(aggregate.best.root).rows==1,"qualified aggregate lost single-row cardinality");
      check(std::any_of(aggregate.logical.nodes.begin(),aggregate.logical.nodes.end(),[](const auto& n){return n.kind==opt::RelKind::Aggregate;}),"qualified aggregate lost relational operator");
    }
    auto ordinalOrder=opt::optimize(parse("SELECT id FROM a ORDER BY 1;"),&stats);
    check(ordinalOrder.ok() && opt::dumpOptimization(ordinalOrder).find("required ordering already provided")!=std::string::npos,
          "positional ORDER BY did not reuse index ordering");
    for(auto predicate:{"1=0","NULL=1","NOT(TRUE OR NULL)","TRUE AND FALSE"}) {
      auto constant=opt::optimize(parse(std::string("SELECT id FROM a WHERE ")+predicate+";"),&stats);
      check(constant.ok(),"constant predicate analysis failed");
      check(constant.best.nodes.at(constant.best.root).rows==0,"constant FALSE/UNKNOWN produced rows");
      check(opt::dumpOptimization(constant).find("FilterToEmpty")!=std::string::npos,"constant filter did not create an empty alternative");
      check(std::any_of(constant.advice.begin(),constant.advice.end(),[](const auto &a){return a.kind==opt::AdviceKind::ConstantPredicate;}),"constant filter advice missing");
    }
    auto tautology=opt::optimize(parse("SELECT id FROM a WHERE 1=1;"),&stats);
    check(tautology.ok() && opt::dumpOptimization(tautology).find("FilterRemoveTrue")!=std::string::npos,"tautology was not removed");
    {
      sc::LanguageOptions language;
      language.extension = sc::SqlExtension::OpenGauss;
      const auto checkFold = [&](const char *predicate, const char *wanted, const char *forbidden) {
        const auto parsed = sc::compile(sc::Dialect::PostgreSQL,
            std::string("SELECT id FROM a WHERE ") + predicate, language);
        check(parsed->ok(), "openGauss empty-string predicate did not compile");
        const auto result = opt::optimize(parsed->model, &stats);
        const auto hasRule = [&](std::string_view name) {
          return std::any_of(result.rules.begin(), result.rules.end(),
                             [&](const auto &rule) { return rule.rule == name; });
        };
        check(result.ok() && (!wanted || hasRule(wanted)) && !hasRule(forbidden),
              "openGauss filter rewrite did not follow the selected empty-string mode");
      };
      for (const bool isNull : {true, false}) {
        const auto *predicate = isNull ? "'' IS NULL" : "'' IS NOT NULL";
        const auto *keep = "FilterRemoveTrue";
        const auto *empty = "FilterToEmpty";
        language.openGaussMode.reset();
        checkFold(predicate, nullptr, empty);
        checkFold(predicate, nullptr, keep);
        language.openGaussMode = sc::OpenGaussMode::Oracle;
        checkFold(predicate, isNull ? keep : empty, isNull ? empty : keep);
        for (const auto mode : {sc::OpenGaussMode::MySql, sc::OpenGaussMode::Teradata,
                                sc::OpenGaussMode::PostgreSql}) {
          language.openGaussMode = mode;
          checkFold(predicate, isNull ? empty : keep, isNull ? keep : empty);
        }
      }
    }
    const auto mySqlFile = sc::compile(sc::Dialect::MySQL,
        "SELECT id FROM a WHERE 1 = 1 INTO OUTFILE 'test.csv';");
    check(mySqlFile->ok() && !opt::optimize(mySqlFile->model, &stats).ok(),
          "the local optimizer treated a MySQL file write as a plain SELECT");
    {
      constexpr auto tsql = sc::Dialect::SQLServer;
      sc::ScriptContext session(tsql, nullptr);
      const auto filtered = [&] {
        const auto statement = sc::compile(tsql, "SELECT id FROM a WHERE NULL = NULL;",
                                           {}, &session);
        check(statement->ok(), "SQL Server NULL equality did not compile");
        const auto analysis = opt::optimize(statement->model, &stats);
        check(analysis.ok(), "SQL Server NULL equality did not produce a cost estimate");
        return opt::dumpOptimization(analysis).find("FilterToEmpty") != std::string::npos;
      };
      check(!filtered(), "SQL Server NULL equality was folded before its mode was established");
      const auto set = [&](const std::string &sql) {
        const auto statement = sc::compile(tsql, sql);
        check(statement->ok() && !session.observe(statement->model, statement->model.roots.front()),
              "SQL Server session setting was not tracked");
      };
      set("SET NOCOUNT, ANSI_NULLS ON;");
      check(filtered(), "explicit ANSI_NULLS ON did not permit standard constant folding");
      session.sqlServerBatchBoundary();
      check(filtered(), "GO dropped the SQL Server null equality setting");
      set("SET ANSI_DEFAULTS OFF;");
      check(!filtered(), "SQL Server NULL equality was changed under ANSI_DEFAULTS OFF");
      sc::LanguageOptions server2022;
      server2022.sqlServerMajor = 16;
      const auto legacy = sc::compile(tsql, "SELECT id FROM a WHERE NULL = NULL AND 1 <> NULL;",
                                    server2022, &session);
      check(legacy->ok(), "SQL Server 2022 ANSI_NULLS OFF predicate did not parse");
      const auto reduced = opt::optimize(legacy->model, &stats);
      check(reduced.ok() && opt::dumpOptimization(reduced).find("FilterRemoveTrue") != std::string::npos,
            "SQL Server 2022 ANSI_NULLS OFF should retain all rows for the tested comparisons");
    }
    for (const auto dialect : {sc::Dialect::MySQL, sc::Dialect::PostgreSQL, sc::Dialect::Oracle,
                               sc::Dialect::SQLServer, sc::Dialect::SQLite}) {
      for (const auto *predicate : {"1 = 1 AND 1 = 1", "id > 4 AND 1 = 1 AND 1 = 1"}) {
        const auto sql = std::string("SELECT id FROM a WHERE ") + predicate + ";";
        const auto parsed = sc::compile(dialect, sql);
        check(parsed->ok(), std::string(sc::dialectName(dialect)) + " duplicate true conditions did not compile");
        const auto result = opt::optimize(parsed->model, &stats);
        check(result.ok() && std::any_of(result.advice.begin(), result.advice.end(),
            [](const auto &a) { return a.kind == opt::AdviceKind::ConstantPredicate; }),
            std::string(sc::dialectName(dialect)) + " advice missing for duplicate true conditions: " + sql);
      }
    }
    {
      auto exact = opt::optimize(parse("SELECT 1 WHERE 2 NOT IN(3,NULL);"));
      check(exact.ok() && exact.best.nodes.at(exact.best.root).rows==0 &&
            opt::dumpOptimization(exact).find("FilterToEmpty")!=std::string::npos,
            "NULL-aware exact IN predicate was not reduced");
      auto mixed = opt::optimize(parse(
          "SELECT id FROM a WHERE id>4 AND (CASE WHEN FALSE THEN 0 ELSE 1+2 END) BETWEEN 2 AND 4;"), &stats);
      const auto reduction = std::find_if(mixed.rules.begin(),mixed.rules.end(),[](const auto &rule) {
        return rule.rule=="FilterRemoveTrueConjunct";
      });
      check(mixed.ok() && reduction!=mixed.rules.end() &&
            mixed.logical.nodes.at(reduction->after).predicates.size()==1,
            "true conjunct was not removed independently of the bound filter");
      for (const auto *sql : {"SELECT 1 WHERE 2147483647+1=1;", "SELECT 1 WHERE NULL IN(1,TRUE);",
                              "SELECT 1 WHERE CASE WHEN random()>0 THEN TRUE ELSE FALSE END;"}) {
        const auto unresolved=opt::optimize(parse(sql));
        const auto report=opt::dumpOptimization(unresolved);
        check(unresolved.ok() && report.find("FilterToEmpty")==std::string::npos &&
              report.find("FilterRemoveTrue")==std::string::npos,
              "an overflowing or volatile condition was treated as exact");
      }
    }
    {
      const auto known = sc::compile(sc::Dialect::SQLite, "SELECT 1 WHERE 2 IS TRUE;");
      const auto unresolved = sc::compile(sc::Dialect::SQLite, "SELECT id FROM a WHERE FALSE;");
      check(known->ok() && unresolved->ok(), "SQLite truth predicates did not compile");
      auto rows = opt::optimize(known->model);
      check(rows.ok() && rows.best.nodes.at(rows.best.root).rows == 1 &&
            opt::dumpOptimization(rows).find("FilterRemoveTrue") != std::string::npos,
            "SQLite IS TRUE used equality to integer 1");
      auto unknown = opt::optimize(unresolved->model, &stats);
      check(unknown.ok() && opt::dumpOptimization(unknown).find("FilterToEmpty") == std::string::npos,
            "SQLite optimizer folded a word which may refer to a column");
    }
    opt::PlannerOptions noReduction;noReduction.filterPushdown=false;
    auto unchanged=opt::optimize(parse("SELECT id FROM a WHERE 1=0;"),&stats,noReduction);
    check(unchanged.ok() && opt::dumpOptimization(unchanged).find("FilterToEmpty")==std::string::npos,"disabled filter rules still reduced constants");
    auto effects=opt::optimize(parse("SELECT id FROM a WHERE random()>0 AND FALSE;"),&stats);
    check(effects.ok() && opt::dumpOptimization(effects).find("FilterToEmpty")==std::string::npos,"unknown/volatile predicate was removed");
    opt::MemoryStatistics oracleStats;auto oracleTable=a;oracleTable.name="A";oracleTable.columns={{"ID",100000,0,{}}};oracleTable.indexes.clear();oracleStats.tables.push_back(oracleTable);
    for(auto predicate:{"'' IS NULL","id NOT IN(1,'')"}) {
      auto oracle=sc::compile(sc::Dialect::Oracle,std::string("SELECT id FROM a WHERE ")+predicate+";");check(oracle->ok(),"Oracle null fixture failed");
      auto nulls=opt::optimize(oracle->model,&oracleStats);check(nulls.ok(),"Oracle null analysis failed");
      check(nulls.best.nodes.at(nulls.best.root).rows==(std::string(predicate)=="'' IS NULL"?a.rows:0),"Oracle empty string did not retain NULL semantics");
    }
    auto ordered =
        opt::optimize(parse("SELECT id FROM a ORDER BY id;"), &stats);
    check(ordered.ok(), "ordered trait optimization failed");
    const auto orderedReport = opt::dumpOptimization(ordered);
    check(orderedReport.find("required ordering already provided") !=
                  std::string::npos &&
              orderedReport.find("Index Scan") != std::string::npos,
          "ordering traits did not consider an index with a higher standalone "
          "cost");
    auto selfEqual =
        opt::optimize(parse("SELECT id FROM a WHERE id=id;"), &stats);
    check(selfEqual.ok() &&
              selfEqual.best.nodes[selfEqual.best.root].rows == a.rows,
          "self equality cardinality was treated like two independent columns");
    opt::PlannerOptions smallMemory;
    smallMemory.maxBytes = 65536;
    auto small = opt::optimize(program, &stats, smallMemory);
    check(small.accountedBytes <= 65536,
          "planner space accounting exceeded its cap");
    for (const auto &sql : {"SELECT id AS renamed FROM a ORDER BY renamed;",
                            "SELECT * FROM a ORDER BY id;"}) {
      auto result = opt::optimize(parse(sql), &stats);
      check(result.ok(), "projection ordering failed");
      check(opt::dumpOptimization(result).find(
                "required ordering already provided") != std::string::npos,
            "projection/star alias did not preserve ordering");
    }
    for(const auto &sql:{"SELECT SUM(SUM(id)) OVER() FROM a;",
                         "SELECT ROW_NUMBER() OVER(ORDER BY SUM(id)) FROM a;",
                         "SELECT COUNT(*) OVER() FROM a ORDER BY SUM(id);"}) {
      auto nested=opt::optimize(parse(sql),&stats);
      check(nested.ok(),"aggregate beneath window failed");
      check(std::any_of(nested.logical.nodes.begin(),nested.logical.nodes.end(),
                        [](const auto &n){return n.kind==opt::RelKind::Aggregate;}),
            "query aggregate was hidden by an analytic function/order clause");
      check(nested.best.nodes.at(nested.best.root).rows==1,
            "global aggregate/window cardinality should be one");
    }
    auto analytic=opt::optimize(parse("SELECT SUM(id) OVER() FROM a;"),&stats);
    check(analytic.ok() && analytic.best.nodes.at(analytic.best.root).rows==a.rows,
          "analytic SUM was incorrectly made a global aggregate");
    for(auto predicate:{"TRUE","FALSE"}) {
      auto grouped=opt::optimize(parse(std::string("SELECT 1 FROM a HAVING ")+predicate+";"),&stats);
      check(grouped.ok(),"implicit HAVING group failed");
      check(grouped.best.nodes.at(grouped.best.root).rows==(std::string(predicate)=="TRUE"?1:0),
            "HAVING was discarded or its implicit group was lost");
    }
    auto mysqlHaving=sc::compile(sc::Dialect::MySQL,"SELECT 1 FROM a HAVING TRUE;");
    check(mysqlHaving->ok(),"MySQL row HAVING did not compile");
    auto rowHaving=opt::optimize(mysqlHaving->model,&stats);
    check(rowHaving.ok() && rowHaving.best.nodes.at(rowHaving.best.root).rows==a.rows,
          "MySQL row HAVING was incorrectly changed into a single group");
    auto expressionSort = opt::optimize(
        parse("SELECT SUM(id) AS total FROM a ORDER BY total;"), &stats);
    check(expressionSort.ok(), "computed alias ordering failed");
    {
      opt::MemoryStatistics nullable;
      auto table = a;
      table.rows = 1000;
      table.columns = {{"id", 100, .2, {}}};
      table.indexes.clear();
      nullable.tables.push_back(table);
      auto rows = [&](const std::string &predicate) {
        auto result = opt::optimize(
            parse("SELECT id FROM a WHERE " + predicate + ";"), &nullable);
        check(result.ok(), "NULL selectivity failed");
        return result.best.nodes.at(result.best.root).rows;
      };
      check(std::abs(rows("id<>1") - 792) < .01,
            "inequality included NULL rows");
      check(std::abs(rows("NOT(id=1)") - 792) < .01, "NOT erased UNKNOWN");
      check(rows("NOT NULL") == 0, "NOT NULL produced true rows");
      check(rows("id NOT IN(1,NULL)") == 0, "NOT IN lost NULL list semantics");
      check(std::abs(rows("id IN(1,2)") - 16) < .01,
            "IN non-null fraction failed");
      check(rows("id<>id") == 0, "self inequality produced true rows");
      check(std::abs(rows("id IS DISTINCT FROM NULL")-800)<.01,"DISTINCT NULL lost non-null rows");
      check(std::abs(rows("id IS NOT DISTINCT FROM NULL")-200)<.01,"NOT DISTINCT NULL lost null rows");
      check(rows("id IS DISTINCT FROM id")==0,"self DISTINCT produced true rows");
      check(rows("id IS NOT DISTINCT FROM id")==1000,"self NOT DISTINCT lost null rows");
      check(rows("NOT(id IS DISTINCT FROM id)")==1000,"NOT DISTINCT introduced UNKNOWN");
      check(std::abs(rows("NOT(id IS NULL)") - 800) < .01,
            "IS NULL complement failed");
      std::string chain = "id=1";
      for (int i = 0; i < 600; ++i)
        chain += " OR id=2";
      check(opt::optimize(parse("SELECT id FROM a WHERE " + chain + ";"),
                          &nullable)
                .ok(),
            "deep selectivity did not fall back safely");
    }
    auto projected =
        opt::optimize(parse("SELECT lower(name),COUNT(*) FROM a GROUP BY lower(name);"), &stats);
    check(projected.ok(), "projection advice analysis failed");
    for (const auto &advice : projected.advice)
      check(advice.kind != opt::AdviceKind::StarProjection &&
                advice.kind != opt::AdviceKind::NonSargablePredicate,
            "projection mistaken for filter/star projection");
    auto candidates = opt::optimize(
        parse("SELECT id FROM b WHERE a_id=1 AND amount>2;"), &stats);
    check(candidates.ok() &&
              std::any_of(candidates.advice.begin(), candidates.advice.end(),
                          [](const auto &a) {
                            return a.kind == opt::AdviceKind::IndexCandidate &&
                                   a.title.find("a_id, amount") !=
                                       std::string::npos;
                          }),
          "composite index candidate missing");
    auto disjunction = opt::optimize(
        parse("SELECT id FROM b WHERE a_id=1 OR amount>2;"), &stats);
    check(disjunction.ok(), "OR advice failed");
    for (const auto &advice : disjunction.advice)
      check(advice.kind != opt::AdviceKind::IndexCandidate,
            "OR branches unsafely combined into an index");
    auto indexed = opt::optimize(parse("SELECT id FROM a WHERE id=1;"), &stats);
    for (const auto &advice : indexed.advice)
      check(advice.kind != opt::AdviceKind::IndexCandidate,
            "existing complete key not recognized");
    {
      std::mt19937 random(20261118);
      for (int iteration = 0; iteration < 80; ++iteration) {
        const int count = 1 + random() % 4;
        std::string text = "SELECT a.id FROM a";
        opt::MemoryStatistics fixtures;
        for (int i = 0; i < count; ++i) {
          opt::TableStatistics table;
          table.name = std::string(1, char('a' + i));
          table.rows = random() % 100000;
          table.averageRowBytes = 8 + random() % 1024;
          table.columns = {{"id",
                            double(std::min(100., table.rows)),
                            double(random() % 5) / 10.,
                            {}}};
          if (random() % 2)
            table.indexes = {{table.name + "_id", {"id"}, false, true, {}}};
          fixtures.tables.push_back(table);
          if (i)
            text += " JOIN " + table.name + " ON a.id=" + table.name + ".id";
        }
        text += " WHERE a.id=" + std::to_string(random() % 50);
        if (random() % 2)
          text += " ORDER BY a.id LIMIT " + std::to_string(1 + random() % 100);
        opt::PlannerOptions settings;
        settings.weights = {double(1 + random() % 10),
                            double(1 + random() % 200),
                            double(random() % 10) / 1000.};
        settings.maxRuleMatches = 512;
        auto result = opt::optimize(parse(text), &fixtures, settings);
        check(result.ok(), result.diagnostics.empty()
                               ? "random planner produced no plan"
                               : result.diagnostics[0].message);
        auto bestCost = result.best.nodes.at(result.best.root)
                            .total.score(settings.weights),
             baseCost = result.baseline.nodes.at(result.baseline.root)
                            .total.score(settings.weights);
        check(bestCost <= baseCost + 1e-6,
              "candidate worse than baseline under effective weights");
        std::vector<opt::PlanId> queue{result.best.root};
        std::set<opt::PlanId> seen;
        while (!queue.empty()) {
          auto id = queue.back();
          queue.pop_back();
          check(id > 0 && id < result.best.nodes.size(),
                "bad physical child reference");
          if (!seen.insert(id).second)
            continue;
          const auto &node = result.best.nodes[id];
          check(std::isfinite(node.rows) && node.rows >= 0 &&
                    std::isfinite(node.total.score(settings.weights)),
                "non-finite cost/cardinality");
          queue.insert(queue.end(), node.inputs.begin(), node.inputs.end());
        }
      }
    }
    auto malformed = program;
    malformed.queries.front().rows = {{}};
    malformed.queries.front().rows[0].resize(70000, 1);
    check(!opt::optimize(malformed).ok(),
          "oversized VALUES payload copied without validation");
    opt::PlannerOptions limited;
    limited.maxRuleMatches = 1;
    auto budget = opt::optimize(program, &stats, limited);
    check(budget.ok() && !budget.searchComplete,
          "search limits not reported with a usable baseline");
    opt::PlannerOptions cancelled;
    cancelled.shouldStop = [] { return true; };
    check(!opt::optimize(program, &stats, cancelled).ok(),
          "cancellation ignored");
    opt::MemoryStatistics invalid;
    auto bad = a;
    bad.rows = -1;
    invalid.tables.push_back(bad);
    check(!opt::optimize(program, &invalid).ok(),
          "invalid statistics accepted");
    {
      opt::MemoryStatistics groupedStats;opt::TableStatistics table;
      table.name="a";table.rows=100;table.columns={{"id",10,0,{}}};groupedStats.tables.push_back(table);
      auto grouped=opt::optimize(parse("SELECT id,COUNT(*) FROM a GROUP BY GROUPING SETS ((id),(id),(),());"),&groupedStats);
      check(grouped.ok(),grouped.diagnostics.empty()?"grouping sets no plan":grouped.diagnostics.front().message);
      check(grouped.best.nodes[grouped.best.root].rows==22,"grouping-set duplicates/cardinality lost");
      sc::MemoryCatalog groupingCatalog;
      groupingCatalog.tables.push_back({"", "", "a", {{"id", sc::ValueType::Integer}}});
      const auto distinct = sc::compile(sc::Dialect::PostgreSQL,
          "SELECT id,COUNT(*) FROM a GROUP BY DISTINCT GROUPING SETS ((id),(a.id),(id,id),(),());",
          {}, &groupingCatalog);
      check(distinct->ok(), "GROUP BY DISTINCT fixture failed compilation");
      const auto distinctPlan = opt::optimize(distinct->model, &groupedStats);
      check(distinctPlan.ok() && distinctPlan.best.nodes.at(distinctPlan.best.root).rows == 11,
            "GROUP BY DISTINCT counted redundant grouping sets");
      check(!opt::optimize(parse("SELECT id+1 FROM a GROUP BY DISTINCT GROUPING SETS ((id+1),(id+1));"),
                           &groupedStats).ok(),
            "local planning guessed the identity of unresolved grouping expressions");
      bool aggregateFound=false;
      for(const auto &node:grouped.logical.nodes)if(node.kind==opt::RelKind::Aggregate && !node.distinct) {
        aggregateFound=true;check(node.groupingSets.size()==4,"logical grouping sets missing");
        check(node.groupingSets[2].empty() && node.groupingSets[3].empty(),"empty grouping sets merged");
      }
      check(aggregateFound,"no grouping aggregate");
      for(const auto &node:grouped.best.nodes)check(node.kind!=opt::PhysicalKind::SortAggregate,"arbitrary sets costed as a single sorted aggregate");
      check(opt::dumpOptimization(grouped).find("groupingSets")!=std::string::npos,"grouping sets not serialized");
      auto nullableSubtotal=opt::optimize(parse("SELECT id,COUNT(*) FROM a GROUP BY ROLLUP(id) HAVING id IS NULL;"),&groupedStats);
      check(nullableSubtotal.ok(),"subtotal HAVING not costed");
      check(nullableSubtotal.best.nodes[nullableSubtotal.best.root].rows>0,"base NULL fraction incorrectly eliminates subtotal rows");
      groupedStats.tables[0].rows=0;groupedStats.tables[0].columns[0].distinct=0;
      auto empty=opt::optimize(parse("SELECT COUNT(*) FROM a GROUP BY CUBE(id);"),&groupedStats);
      check(empty.ok(),empty.diagnostics.empty()?"empty cube no plan":empty.diagnostics.front().message);
      check(empty.best.nodes[empty.best.root].rows==1,"empty cube grand total missing");
      auto duplicateTotals=opt::optimize(parse("SELECT DISTINCT COUNT(*) FROM a GROUP BY GROUPING SETS ((),());"),&groupedStats);
      check(duplicateTotals.ok(),"duplicate totals not planned");
      bool distinctRemains=false;for(const auto &node:duplicateTotals.logical.nodes)if(node.kind==opt::RelKind::Aggregate && node.distinct)distinctRemains=true;
      check(distinctRemains,"DISTINCT over duplicate grand totals lost");
      for(const auto &rule:duplicateTotals.rules)check(rule.rule!="HepDistinctRemove","duplicate totals incorrectly proved unique");
      auto malformed=parse("SELECT id FROM a GROUP BY ROLLUP(id);");malformed.queries[0].groupingSets[0][0]=0;
      check(!opt::optimize(malformed).ok(),"invalid grouping reference accepted");
      malformed=parse("SELECT COUNT(*) FROM a GROUP BY GROUPING SETS(());");malformed.queries[0].groupingSets.resize(257);
      check(!opt::optimize(malformed).ok(),"grouping budget ignored");
    }
    transitiveJoinPredicates();
    typedUnionProjection();
    branchUnionExtrema();
    auto unsupported = opt::optimize(parse("CREATE TABLE t(id INTEGER);"));
    check(!unsupported.ok(), "DDL incorrectly given query cost");
    const auto assigning = sc::compile(sc::Dialect::SQLServer, "SELECT @state = 7;");
    check(assigning->ok() && !opt::optimize(assigning->model).ok(), "variable assignment planned as a read query");
    const auto sequence = sc::compile(sc::Dialect::MariaDB, "SELECT NEXT VALUE FOR invoice_seq;");
    check(sequence->ok() && !opt::optimize(sequence->model).ok(),
          "MariaDB sequence advancement was accepted for local replanning");
    std::cout << "PASS optimizer: relational lowering, memo, rules, costs, "
                 "indexes, barriers, resource limits\n";
    return 0;
  } catch (const std::exception &e) {
    std::cerr << "FAIL optimizer: " << e.what() << '\n';
    return 1;
  }
}
