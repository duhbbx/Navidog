#include "parser.hpp"
#include <algorithm>

namespace navidog::sql::compiler {
TableSource Parser::dialectRowSource() {
  fail("unsupported dialect row source", DiagnosticCode::UnsupportedSyntax);
}

RelationId Parser::relation(Statement &s, Relation r) {
  if (syntaxNodes_ + context_.ast.size() + context_.ast.queryCount() >=
      context_.options.limits.nodes)
    fail("relation node limit exceeded", DiagnosticCode::ResourceLimit);
  ++syntaxNodes_;
  s.relations.push_back(std::move(r));
  return static_cast<RelationId>(s.relations.size());
}
bool Parser::derivedTableAhead() {
  if (context_.dialect == Dialect::SQLServer && at("VALUES", 1))
    return true;
  if (!queryAhead(1))
    return false;
  if (!at("(", 1))
    return true;

  // A joined table group may start with a parenthesized SELECT as its
  // first table. Only tokens following its closing parenthesis can
  // distinguish that group from a parenthesized set operand.
  std::size_t prefix = 1;
  while (at("(", prefix))
    ++prefix;
  std::size_t depth = prefix;
  for (std::size_t ahead = prefix; cursor_ + ahead < tokens_.size(); ++ahead) {
    if (ahead % 256 == 0)
      checkStop(context_);
    if (at("(", ahead)) {
      ++depth;
    } else if (at(")", ahead)) {
      if (--depth == 0)
        return true;
      if (depth < prefix) {
        prefix = depth;
        const auto next = ahead + 1;
        if (!at(")", next) && !at("UNION", next) && !at("EXCEPT", next) &&
            !at("INTERSECT", next) && !at("MINUS", next) && !at("ORDER", next) &&
            !at("LIMIT", next) && !at("OFFSET", next) && !at("FETCH", next))
          return false;
      }
    }
  }
  return true; // Let the query parser diagnose missing closing tokens.
}
PostgresRowFunction Parser::postgresRowFunctionAhead() const {
  if (context_.dialect!=Dialect::PostgreSQL) return PostgresRowFunction::None;
  const auto name=at("PG_CATALOG") && at(".",1)?2u:0u;
  if (at("(",name+1)) {
    if (at("UNNEST",name)) return PostgresRowFunction::Unnest;
    if (at("GENERATE_SERIES",name)) return PostgresRowFunction::GenerateSeries;
  }
  return PostgresRowFunction::None;
}
TableSource Parser::postgresFunctionSource(PostgresRowFunction kind) {
  const auto start=current().range.begin;
  const auto call=primary();
  const auto &expression=context_.ast.expression(call);
  const auto location=expression.range;
  const bool unnest=kind==PostgresRowFunction::Unnest;
  const auto count=expression.operands.size();
  if (unnest && postgresMultiUnnest(call)) {
    TableSource source;
    source.name = expression.name;
    auto function = std::make_shared<PostgresTableFunctionSyntax>();
    function->members.push_back({call, {}});
    return finishPostgresTableFunction(std::move(source), std::move(function), start);
  }
  if (expression.kind!=ExprKind::Call || expression.distinct || count<(unnest?1u:2u) ||
      count>(unnest?1u:4u) || std::any_of(expression.operands.begin(),expression.operands.end(),[&](auto operand) {
        return context_.ast.expression(operand).kind==ExprKind::Star;
      }))
    fail(unnest?"UNNEST relation requires one array expression":"GENERATE_SERIES relation requires two to four arguments",
         DiagnosticCode::UnsupportedSyntax);
  TableSource source;
  source.postgresFunction=kind;
  if (at("WITH") && at("ORDINALITY",1)) {
    take();
    const auto ordinal=take().range;
    source.ordinalityColumn=NamePart{context_.ast.intern("ordinality"),false,ordinal};
  }
  source.alias=alias(true);
  source.inferredFunctionAlias=!source.alias;
  const NamePart defaultName{context_.ast.intern(unnest?"unnest":"generate_series"),false,location};
  auto field=source.alias.value_or(defaultName);
  if (source.alias && eat("(")) {
    field=namePart();
    source.functionColumnAliases=1;
    if (source.ordinalityColumn && eat(",")) {
      source.ordinalityColumn=namePart();
      source.functionColumnAliases=2;
    }
    expect(")");
  }
  if (!source.alias) source.alias=defaultName;
  Statement rows;
  rows.range=location;
  rows.projections={{call,field}};
  source.query=storeQuery(std::move(rows));
  source.range={start,previous().range.end};
  return source;
}
bool Parser::postgresTableFunctionAhead() const {
  if (context_.dialect != Dialect::PostgreSQL) return false;
  if (at("ROWS") && at("FROM", 1) && at("(", 2)) return true;
  if (!nameToken()) return false;
  std::size_t name = 0;
  while (name < 6 && at(".", name + 1)) name += 2;
  return at("(", name + 1);
}
bool Parser::postgresMultiUnnest(ExprId call) {
  auto &expression = context_.ast.mutableExpression(call);
  if (!usesCoreSqlGrammar(context_.options.extension) || expression.kind != ExprKind::Call ||
      expression.name.size() != 1 || expression.operands.size() < 2 || expression.distinct ||
      expression.aggregateInputOrder || expression.withinGroup || expression.window) return false;
  const auto &part = expression.name.front();
  if (canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted) != "unnest")
    return false;
  if (expression.operands.size() > std::min<std::size_t>(64, context_.options.limits.columnsPerQuery))
    fail("UNNEST array count exceeds the local limit", DiagnosticCode::ResourceLimit);
  for (const auto id : expression.operands) {
    const auto &argument = context_.ast.expression(id);
    if (argument.kind == ExprKind::Star || argument.kind == ExprKind::NamedArgument)
      fail("multiple-array UNNEST requires positional array expressions");
  }
  expression.kind = ExprKind::PostgresMultiUnnest;
  return true;
}
void Parser::postgresFunctionColumns(std::vector<PostgresTableFunctionSyntax::Column> &columns, NamePart name) {
  for (;;) {
    if (columns.size() >= context_.options.limits.columnsPerQuery)
      fail("function output column limit exceeded", DiagnosticCode::ResourceLimit);
    auto type = typeSpec();
    const SourceRange origin{name.range.begin, type.origin.end};
    columns.push_back({std::move(name), std::move(type), origin});
    if (!eat(",")) break;
    name = namePart();
  }
  expect(")");
}
TableSource Parser::postgresTableFunctionSource() {
  const auto start = current().range.begin;
  auto function = std::make_shared<PostgresTableFunctionSyntax>();
  function->rowsFrom = at("ROWS") && at("FROM", 1);
  if (function->rowsFrom) {
    take();
    take();
    expect("(");
  }
  TableSource source;
  do {
    if (function->members.size() >=
        std::min<std::size_t>(64, context_.options.limits.columnsPerQuery))
      fail("ROWS FROM function limit exceeded", DiagnosticCode::ResourceLimit);
    noteReferencedName(NameCompletionKind::RowFunction);
    const auto call = primary();
    const auto &expression = context_.ast.expression(call);
    if (expression.kind != ExprKind::Call || expression.name.empty() ||
        expression.distinct || expression.withinGroup || expression.window ||
        std::any_of(expression.operands.begin(), expression.operands.end(), [&](auto arg) {
          return context_.ast.expression(arg).kind == ExprKind::Star;
        }))
      fail("expected an ordinary function call at this PostgreSQL row source");
    if (source.name.empty()) source.name = expression.name;
    const bool multiUnnest = postgresMultiUnnest(call);
    auto &member = function->members.emplace_back();
    member.call = call;
    if (function->rowsFrom && eat("AS")) {
      if (multiUnnest) fail("multiple-array UNNEST takes output aliases, not typed record columns");
      expect("(");
      postgresFunctionColumns(member.columns, namePart());
    }
  } while (function->rowsFrom && eat(","));
  if (function->rowsFrom) expect(")");
  return finishPostgresTableFunction(std::move(source), std::move(function), start);
}
TableSource Parser::finishPostgresTableFunction(TableSource source,
    std::shared_ptr<PostgresTableFunctionSyntax> function, std::size_t start) {
  const bool multiUnnest = context_.ast.expression(function->members.front().call).kind == ExprKind::PostgresMultiUnnest;
  if (at("WITH") && at("ORDINALITY", 1)) {
    take();
    take();
    function->withOrdinality = true;
  }
  if (at("AS") && at("(", 1)) {
    take();
    take();
    if (multiUnnest || function->members.size() != 1 || function->withOrdinality ||
        !function->members.front().columns.empty())
      fail("put typed column definitions on the individual ROWS FROM member");
    postgresFunctionColumns(function->members.front().columns, namePart());
  } else {
    source.alias = alias(true);
    if (source.alias && eat("(")) {
      auto first = namePart();
      if (!at(",") && !at(")")) {
        if (multiUnnest || function->members.size() != 1 || function->withOrdinality ||
            !function->members.front().columns.empty())
          fail("put typed column definitions on the individual ROWS FROM member");
        postgresFunctionColumns(function->members.front().columns, std::move(first));
      } else {
        source.columnAliases.push_back(std::move(first));
        while (eat(",")) {
          if (source.columnAliases.size() >= context_.options.limits.columnsPerQuery)
            fail("function output column alias limit exceeded", DiagnosticCode::ResourceLimit);
          source.columnAliases.push_back(namePart());
        }
        expect(")");
      }
    }
  }
  source.inferredFunctionAlias = !source.alias;
  if (!source.alias) source.alias = source.name.back();
  source.range = {start, previous().range.end};
  source.postgresTableFunction = std::move(function);
  return source;
}
RelationId Parser::tableFactor(Statement &s, RelationId preceding, std::unordered_set<std::string> *aliases) {
  if (at("(") && !derivedTableAhead() && !dialectRowSourceAhead()) {
    if (depth_ >= context_.options.limits.nesting)
      fail("join nesting limit exceeded", DiagnosticCode::ResourceLimit);
    struct Guard {
      std::size_t &d;
      Guard(std::size_t &n) : d(n) { ++d; }
      ~Guard() { --d; }
    } guard(depth_);
    take();
    std::unordered_set<std::string> groupAliases;
    const auto root = joinedTable(s, aliases ? 0 : preceding, aliases ? &groupAliases : nullptr);
    if (aliases) aliases->merge(groupAliases);
    expect(")");
    if (!historicalReadAhead() && (at("AS") || nameToken()))
      fail("aliases on joined table groups require a separate namespace",
           DiagnosticCode::UnsupportedSyntax);
    return root;
  }
  const auto lateralBegin = current().range.begin;
  const bool lateralKeyword = context_.dialect == Dialect::PostgreSQL && eat("LATERAL");
  const bool lateralDerived = lateralKeyword && derivedTableAhead();
  if (lateralKeyword && !lateralDerived) noteReferencedName(NameCompletionKind::RowFunction);
  const bool json = at("JSON_TABLE") && at("(", 1);
  const bool pgJson = json && context_.dialect == Dialect::PostgreSQL &&
                      usesCoreSqlGrammar(context_.options.extension);
  if (json && !pgJson && (context_.dialect != Dialect::MySQL || s.kind != StatementKind::Select))
    fail("JSON_TABLE is unavailable in this statement or dialect", DiagnosticCode::UnsupportedSyntax);
  const bool productSource = dialectRowSourceAhead();
  const auto function = productSource ? PostgresRowFunction::None : postgresRowFunctionAhead();
  const bool builtin = function != PostgresRowFunction::None && s.kind == StatementKind::Select;
  const bool postgresFunction = builtin || (!productSource && postgresTableFunctionAhead());
  if (context_.options.extension == SqlExtension::Redshift && completionNameAhead())
    nameCompletionProbe_->expressionKeywords = {"UNNEST", "UNPIVOT"};
  if (lateralKeyword && !lateralDerived && !postgresFunction && !pgJson)
    fail("LATERAL requires a PostgreSQL table function or a parenthesized query");
  auto source = pgJson ? postgresJsonTableSource() : json ? jsonTableSource()
      : builtin ? postgresFunctionSource(function)
      : postgresFunction ? postgresTableFunctionSource()
      : sqlServerTableFunctionAhead() ? sqlServerTableFunctionSource()
      : sqliteJsonWalkAhead() ? sqliteJsonWalkSource()
      : productSource ? dialectRowSource()
      : table(JoinKind::First, false, false, SqlServerHintSite::From, true);
  if (aliases) {
    implicitRowSource(source, *aliases);
    if (source.alias || !source.name.empty()) {
      const auto &name = source.alias ? *source.alias : source.name.back();
      aliases->insert(asciiUpper(context_.ast.identifier(name.identifier)));
    }
  }
  source.sourceLateralKeyword |= lateralKeyword;
  if (lateralDerived) source.range.begin = lateralBegin;
  if (postgresFunction || pgJson || lateralDerived || source.oracleRowSource || source.trinoUnnest ||
      source.googleSqlUnnest || source.firebirdProcedure || source.derbyTableFunction ||
      source.snowflakeFlatten || source.redshiftSuperSource ||
      (source.sparkGenerator && source.sourceLateralKeyword) ||
      (source.couchbaseSource && source.couchbaseSource->expression))
    source.lateralOuter = preceding;
  Relation r;
  r.table = s.tables.size();
  r.range = source.range;
  s.tables.push_back(std::move(source));
  return relation(s, std::move(r));
}
RelationId Parser::joinedTable(Statement &s, RelationId preceding, std::unordered_set<std::string> *aliases) {
  auto left = tableFactor(s, preceding, aliases);
  auto &head = s.relations[left - 1];
  if (s.kind == StatementKind::Select && !head.left) {
    auto &source = s.tables.at(head.table);
    fromPrimarySuffix(source);
    head.range = source.range;
  }
  const bool sqlite = context_.dialect == Dialect::SQLite;
  while (true) {
    const auto begin = s.relations[left - 1].range.begin;
    if (auto source = dialectLateralJoin()) {
      source->lateralLeft = left;
      source->lateralOuter = preceding;
      Relation leaf;
      leaf.table = s.tables.size();
      leaf.range = source->range;
      Relation joined;
      joined.left = left;
      joined.right = relation(s, std::move(leaf));
      joined.join = source->join;
      joined.lateral = joined.implicitLateral = true;
      joined.range = {begin, source->range.end};
      s.tables.push_back(std::move(*source));
      left = relation(s, std::move(joined));
      continue;
    }
    Relation r;
    JoinKind kind;
    bool apply = false;
    bool fixedOrder = false;
    bool natural = false;
    bool comma = false;
    if (sqlite) {
      if (!sqliteJoinOperator(kind, natural, comma)) break;
      fixedOrder = kind == JoinKind::Cross && !comma;
    } else if (const auto native = dialectJoinOperator(r)) {
      kind = *native;
    } else {
      natural = eat("NATURAL");
      if (natural && (!dmlGrammar().naturalUsing || context_.dialect == Dialect::Trino))
        fail("NATURAL JOIN is unavailable in this dialect",
             DiagnosticCode::UnsupportedSyntax);
      if (eat("STRAIGHT_JOIN")) {
        if (!dmlGrammar().mysql || natural)
          fail("STRAIGHT_JOIN requires a non-NATURAL MySQL-family join", DiagnosticCode::UnsupportedSyntax);
        kind = JoinKind::Inner;
        fixedOrder = true;
      } else if (eat("JOIN"))
        kind = JoinKind::Inner;
      else if (eat("INNER")) {
        if (natural && context_.dialect==Dialect::TiDB)
          fail("TiDB NATURAL JOIN does not accept an explicit INNER keyword");
        expect("JOIN");
        kind = JoinKind::Inner;
      } else if (eat("CROSS")) {
        if (natural)
          fail("NATURAL CROSS JOIN is not supported");
        apply = eat("APPLY");
        if (!apply) expect("JOIN");
        kind = JoinKind::Cross;
      } else if (eat("OUTER")) {
        expect("APPLY");
        apply = true;
        kind = JoinKind::Left;
      } else if (eat("LEFT")) {
        eat("OUTER");
        expect("JOIN");
        kind = JoinKind::Left;
      } else if (eat("RIGHT")) {
        eat("OUTER");
        expect("JOIN");
        kind = JoinKind::Right;
      } else if (eat("FULL")) {
        if (!fullJoin())
          fail("FULL JOIN is unavailable in this dialect",
               DiagnosticCode::UnsupportedSyntax);
        eat("OUTER");
        expect("JOIN");
        kind = JoinKind::Full;
      } else {
        if (natural)
          fail("expected JOIN after NATURAL");
        break;
      }
    }
    const bool lateralKeyword = context_.dialect == Dialect::PostgreSQL && eat("LATERAL");
    const bool lateral = apply || lateralKeyword;
    if (lateral && (context_.dialect == Dialect::SQLServer || context_.dialect == Dialect::PostgreSQL))
      noteReferencedName(NameCompletionKind::RowFunction);
    if (apply && context_.dialect != Dialect::SQLServer && context_.dialect != Dialect::Oracle)
      fail("APPLY is unavailable in this dialect", DiagnosticCode::UnsupportedSyntax);
    const bool pgJsonAhead = context_.dialect == Dialect::PostgreSQL &&
        usesCoreSqlGrammar(context_.options.extension) && at("JSON_TABLE") && at("(", 1);
    const bool genericPostgresAhead = pgJsonAhead || (postgresTableFunctionAhead() &&
        (s.kind != StatementKind::Select || postgresRowFunctionAhead() == PostgresRowFunction::None));
    if (lateral && !genericPostgresAhead && (s.kind != StatementKind::Select || natural ||
        (!(at("(") && derivedTableAhead()) && !postgresTableFunctionAhead() &&
         !sqlServerTableFunctionAhead() && !dialectRowSourceAhead()) ||
        (kind != JoinKind::Cross && kind != JoinKind::Inner && kind != JoinKind::Left)))
      fail("lateral joins require a supported table function or derived query and a CROSS, INNER or LEFT join",
           DiagnosticCode::UnsupportedSyntax);
    r.left = left;
    r.right = tableFactor(s, preceding, aliases);
    const auto &rightRelation = s.relations[r.right - 1];
    const auto *rightTable = rightRelation.left ? nullptr : &s.tables[rightRelation.table];
    const bool genericPostgresFunction = rightTable &&
        (rightTable->postgresTableFunction || rightTable->postgresJsonTable);
    const bool postgresFunction = rightTable &&
        (genericPostgresFunction || rightTable->postgresFunction != PostgresRowFunction::None);
    const bool unnest = rightTable && (rightTable->trinoUnnest || rightTable->googleSqlUnnest);
    const bool snowflakeFlatten = rightTable && rightTable->snowflakeFlatten;
    const bool redshiftSuper = rightTable && rightTable->redshiftSuperSource;
    if (redshiftSuper && (kind == JoinKind::Right || kind == JoinKind::Full))
      fail("Redshift SUPER row sources do not support RIGHT or FULL joins", DiagnosticCode::InvalidQueryShape);
    if (snowflakeFlatten && (natural || (kind != JoinKind::Cross && kind != JoinKind::Inner) ||
                            at("ON") || at("USING")))
      fail("Snowflake FLATTEN joins cannot use ON, USING, NATURAL or outer join syntax",
           DiagnosticCode::UnsupportedSyntax);
    const bool sparkLateral = rightTable && rightTable->sparkGenerator && rightTable->sourceLateralKeyword;
    const bool couchbaseLateral = rightTable && rightTable->couchbaseSource &&
        rightTable->couchbaseSource->kind == CouchbaseSourceKind::Expression &&
        (kind == JoinKind::Inner || kind == JoinKind::Left);
    if (sparkLateral && (natural || kind == JoinKind::Right || kind == JoinKind::Full))
      fail("Spark LATERAL table functions require a non-NATURAL CROSS, INNER or LEFT join");
    const bool postgresLateral = lateralKeyword || postgresFunction;
    r.implicitLateral = couchbaseLateral || (!rightRelation.left && s.tables[rightRelation.table].jsonTable != nullptr);
    if (r.implicitLateral && (natural ||
        (kind != JoinKind::Cross && kind != JoinKind::Inner && kind != JoinKind::Left)))
      fail("JSON_TABLE requires a CROSS, INNER or LEFT join to the preceding relation",
           DiagnosticCode::UnsupportedSyntax);
    if (postgresFunction && !genericPostgresFunction &&
        (natural || (kind!=JoinKind::Cross && kind!=JoinKind::Inner && kind!=JoinKind::Left)))
      fail("PostgreSQL set-returning function requires CROSS, INNER or LEFT join in this subset",DiagnosticCode::UnsupportedSyntax);
    r.join = kind;
    r.natural = natural;
    const bool forbidsLeftReference = (genericPostgresFunction || unnest) &&
        (kind == JoinKind::Right || kind == JoinKind::Full);
    r.lateral = !forbidsLeftReference && (lateral || r.implicitLateral || postgresFunction || unnest || sparkLateral || snowflakeFlatten || redshiftSuper);
    r.explicitLateral = lateralKeyword || sparkLateral || (snowflakeFlatten && rightTable->sourceLateralKeyword);
    r.fixedOrder = fixedOrder;
    r.comma = comma;
    beforeJoinCondition(r);
    const bool mergeOwnsOn = context_.dialect == Dialect::Db2 &&
        s.kind == StatementKind::Merge && kind == JoinKind::Cross;
    if (dialectJoinCondition(r)) {
      // The frontend owns the condition and any native trailing clauses.
    } else if (!mergeOwnsOn && eat("ON")) {
      if (apply || natural || (kind == JoinKind::Cross && !dmlGrammar().mysql && !sqlite))
        fail("ON is invalid on this join");
      r.condition = expression();
      requireScalar(r.condition);
      if (postgresLateral && !genericPostgresFunction) {
        const auto &on = context_.ast.expression(r.condition);
        if (on.kind != ExprKind::Boolean || asciiUpper(on.value) != "TRUE")
          fail("lateral joins with a nontrivial ON condition require dependent predicate lowering",
               DiagnosticCode::UnsupportedSyntax);
      }
    } else if (eat("USING")) {
      if (sparkLateral) fail("Spark LATERAL joins require ON in place of USING");
      if (postgresLateral && !genericPostgresFunction)
        fail("lateral joins with USING require correlated column coalescing", DiagnosticCode::UnsupportedSyntax);
      if (r.implicitLateral)
        fail("JSON_TABLE JOIN USING requires implicit lateral column coalescing", DiagnosticCode::UnsupportedSyntax);
      if (apply || natural || (!sqlite && !dmlGrammar().mysql && kind == JoinKind::Cross) ||
          !dmlGrammar().naturalUsing)
        fail("USING is invalid on this join");
      expect("(");
      do {
        r.usingColumns.push_back(namePart());
      } while (eat(","));
      expect(")");
    } else if (!sqlite && !apply && !natural && kind != JoinKind::Cross &&
               !snowflakeFlatten && !(dmlGrammar().mysql && kind == JoinKind::Inner))
      fail("expected ON or USING join condition");
    r.range = {begin, previous().range.end};
    if (s.relations[r.right - 1].left == 0) {
      auto &leaf = s.tables[s.relations[r.right - 1].table];
      if (r.lateral || leaf.trinoUnnest || leaf.googleSqlUnnest || leaf.firebirdProcedure ||
          (leaf.oracleRowSource && kind != JoinKind::Right && kind != JoinKind::Full))
        leaf.lateralLeft = left;
      leaf.join = r.join;
      leaf.condition = r.condition;
    }
    left = relation(s, std::move(r));
  }
  return left;
}
void Parser::fromClause(Statement &s) {
  std::unordered_set<std::string> rangeAliases;
  auto *aliases = context_.dialect == Dialect::GoogleSql || context_.options.extension == SqlExtension::Redshift
      ? &rangeAliases : nullptr;
  auto left = joinedTable(s, 0, aliases);
  while (eat(",")) {
    Relation r;
    r.left = left;
    const auto firstRightTable = s.tables.size();
    r.right = joinedTable(s, left, aliases);
    r.join = JoinKind::Cross;
    r.comma = true;
    r.range = {s.relations[left - 1].range.begin, previous().range.end};
    if (context_.dialect == Dialect::PostgreSQL || context_.dialect == Dialect::Trino ||
        context_.dialect == Dialect::GoogleSql || context_.dialect == Dialect::SparkSql ||
        context_.dialect == Dialect::CouchbaseSql || context_.dialect == Dialect::Snowflake)
      r.lateral = std::any_of(s.tables.begin() + firstRightTable, s.tables.end(),
                             [&](const auto &table) { return table.lateralOuter == left; });
    if (!s.relations[r.right - 1].left) {
      auto &leaf = s.tables[s.relations[r.right - 1].table];
      leaf.join = JoinKind::Cross;
      if ((leaf.sparkGenerator || leaf.snowflakeFlatten) && leaf.sourceLateralKeyword)
        r.explicitLateral = true;
      if (leaf.jsonTable) {
        r.lateral = r.implicitLateral = true;
        leaf.lateralLeft = left;
      }
    }
    left = relation(s, std::move(r));
  }
  s.from = left;
}
} // namespace navidog::sql::compiler
