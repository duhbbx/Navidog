#include "parser.hpp"
#include "db2_merge.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <array>
#include <set>
namespace quesail::sql::compiler {
bool Parser::h2MergeUsingAhead() const {
  if (!at("INTO", 1)) return false;
  std::size_t afterTable = 3;
  while (afterTable <= 9 && at(".", afterTable)) afterTable += 2;
  return at("USING", afterTable) ||
         (!at("KEY", afterTable) && !queryAhead(afterTable) && !at("(", afterTable) &&
          at("USING", afterTable + (at("AS", afterTable) ? 2 : 1)));
}

Statement Parser::h2MergeInto(bool replace) {
  expect(replace ? "REPLACE" : "MERGE");
  const auto verb = previous().range;
  if (nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset) {
    nameCompletionProbe_->keywords.emplace_back("INTO");
    nameCompletionProbe_->keywordPunctuation = true;
  }
  expect("INTO");
  Statement statement;
  statement.kind = StatementKind::Merge;
  if (replace) statement.h2Replace = verb;
  auto &keys = statement.h2MergeKeys.emplace();
  auto &target = statement.target.emplace();
  target.range.begin = current().range.begin;
  target.name = referencedName(NameCompletionKind::Table);
  if (target.name.size() > 2) fail("H2 MERGE requires a table with at most one schema qualifier");
  target.range.end = previous().range.end;
  const auto columnList = [&](std::vector<NamePart> &columns) {
    expect("(");
    do {
      syntaxNode();
      if (columns.size() >= context_.options.limits.columnsPerQuery)
        fail("MERGE column limit exceeded", DiagnosticCode::ResourceLimit);
      noteTableColumn(target.name);
      columns.push_back(namePart());
    } while (eat(","));
    expect(")");
  };
  if (at("(") && !queryAhead(1)) columnList(statement.columns);
  const auto offer = [&](std::initializer_list<const char *> options) {
    if (!nameCompletionProbe_ || current().range.begin != nameCompletionProbe_->offset) return;
    auto &site = *nameCompletionProbe_;
    site.keywords.insert(site.keywords.end(), options.begin(), options.end());
    site.keywordPunctuation = true;
  };
  if (!replace) {
    offer({"KEY"});
    if (statement.columns.empty()) offer({"USING"});
    if (eat("KEY")) columnList(keys);
  }
  offer({"VALUES", "SELECT", "WITH", "TABLE"});
  if (eat("VALUES")) {
    writeValues(statement, false, true);
  } else if (queryAhead()) {
    statement.insertSource = InsertSource::Query;
    const auto parenthesized = eat("(");
    statement.source = storeQuery(select(parenthesized, true));
    if (parenthesized) expect(")");
  } else {
    fail(replace ? "expected H2 REPLACE VALUES, SELECT, WITH or TABLE"
                 : "expected H2 MERGE VALUES, SELECT, WITH or TABLE");
  }
  return statement;
}

Statement Parser::merge() {
  const auto grammar = ddlGrammar();
  const bool db2 = context_.dialect == Dialect::Db2;
  const bool derby = context_.dialect == Dialect::Derby;
  const bool postgresModern = grammar.postgres && usesCoreSqlGrammar(context_.options.extension);
  const bool h2MergeWhere = grammar.h2 && supportsH2ModeFeature(context_.options.extension, H2ModeFeature::MergeWhere);
  if (!grammar.postgres && !grammar.oracle && !grammar.sqlserver && !grammar.h2 && !db2 && !derby)
    fail("MERGE is unavailable in this dialect baseline");
  Statement s;
  s.kind = StatementKind::Merge;
  if (postgresModern && !context_.options.postgresAtLeast(15))
    fail("MERGE requires PostgreSQL 15 or later", DiagnosticCode::UnsupportedVersion);
  const auto &version = context_.options.nativeProductVersion;
  if (derby && version && !version->couldMeet(10, 11))
    fail("Derby MERGE requires 10.11 or later", DiagnosticCode::UnsupportedVersion);
  const auto offer = [&](std::initializer_list<const char *> options) {
    if ((!grammar.h2 && !db2 && !derby) || !nameCompletionProbe_ ||
        current().range.begin != nameCompletionProbe_->offset) return;
    auto &site = *nameCompletionProbe_;
    site.keywords.insert(site.keywords.end(), options.begin(), options.end());
    site.keywordPunctuation = true;
  };
  expect("MERGE");
  offer({"INTO"});
  if (grammar.sqlserver) {
    dmlTop(s);
    eat("INTO");
  } else
    expect("INTO");
  s.target = table(JoinKind::First, false, false, SqlServerHintSite::Merge);
  if (s.target->query)
    fail("MERGE target must be a named relation");
  if (grammar.h2 && s.target->name.size() > 2)
    fail("H2 MERGE requires a table with at most one schema qualifier");
  if (derby && !s.target->columnAliases.empty())
    fail("Derby MERGE does not allow derived column names on its target");
  offer({"USING"});
  expect("USING");
  if (derby && completionNameAhead())
    nameCompletionProbe_->expressionKeywords = {"TABLE"};
  s.from = db2 ? joinedTable(s) : tableFactor(s);
  if (!db2 && s.relations.at(s.from - 1).left)
    fail("MERGE joined sources require an explicit source subquery",
         DiagnosticCode::UnsupportedSyntax);
  if (derby) {
    const auto &source = s.tables.at(s.relations.at(s.from - 1).table);
    if (source.query)
      fail("Derby MERGE requires a base table or a TABLE(function) source", DiagnosticCode::UnsupportedSyntax);
    if (!source.columnAliases.empty())
      fail("Derby MERGE does not allow derived column names on its source");
  }
  offer({"ON"});
  expect("ON");
  if (grammar.oracle) {
    expect("(");
    s.mergeOn = expression();
    expect(")");
  } else
    s.mergeOn = expression();
  requireScalar(s.mergeOn);
  std::array<bool, 3> exhausted{};
  std::array<std::size_t, 3> counts{};
  std::array<MergeAction, 3> firstAction{};
  std::array<bool, 3> firstConditional{};
  offer({"WHEN MATCHED", "WHEN NOT MATCHED"});
  while (eat("WHEN")) {
    if (s.mergeClauses.size() >= 256)
      fail("MERGE clause count exceeds budget", DiagnosticCode::ResourceLimit);
    MergeClause clause;
    clause.origin.begin = previous().range.begin;
    offer({"MATCHED", "NOT MATCHED"});
    if (eat("NOT")) {
      offer({"MATCHED"});
      expect("MATCHED");
      clause.match = MergeMatch::NotMatchedTarget;
      if (at("BY")) {
        if (grammar.h2) fail("H2 MERGE uses WHEN NOT MATCHED without BY SOURCE or BY TARGET");
        if (db2) fail("Db2 LUW MERGE uses WHEN NOT MATCHED without BY SOURCE or BY TARGET");
        if (derby) fail("Derby MERGE uses WHEN NOT MATCHED without BY SOURCE or BY TARGET");
        if (postgresModern && !context_.options.postgresAtLeast(17))
          fail("MERGE BY SOURCE / BY TARGET requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
        take();
        if (!grammar.sqlserver && !postgresModern)
          fail("BY SOURCE/TARGET requires PostgreSQL 17 or SQL Server syntax",
               DiagnosticCode::UnsupportedSyntax);
        if (eat("SOURCE"))
          clause.match = MergeMatch::NotMatchedSource;
        else
          expect("TARGET");
      }
    } else
      expect("MATCHED");
    const auto category = std::size_t(clause.match);
    offer({"AND", "THEN"});
    if (eat("AND")) {
      if (grammar.oracle)
        fail(
            "Oracle MERGE puts branch predicates after UPDATE/INSERT as WHERE");
      clause.condition = expression();
      requireScalar(clause.condition);
    }
    offer({"THEN"});
    expect("THEN");
    if (clause.match == MergeMatch::NotMatchedTarget)
      offer({"INSERT"});
    else
      offer({"UPDATE SET", "DELETE"});
    if (db2) offer({"SIGNAL SQLSTATE"});
    if (eat("UPDATE")) {
      if (clause.match == MergeMatch::NotMatchedTarget)
        fail("unmatched target branch cannot UPDATE");
      clause.action = MergeAction::Update;
      offer({"SET"});
      expect("SET");
      assignments(clause.assignments, !grammar.postgres && !db2, &*s.target);
      if (derby && std::any_of(clause.assignments.begin(), clause.assignments.end(),
                              [](const auto &a) { return a.targets.size() != 1; }))
        fail("Derby MERGE UPDATE requires one target column per SET assignment");
      if (grammar.oracle) {
        for (const auto &a : clause.assignments)
          if (a.targets.size() != 1)
            fail("Oracle MERGE tuple assignments are not covered",
                 DiagnosticCode::UnsupportedSyntax);
        if (eat("WHERE")) {
          clause.condition = expression();
          requireScalar(clause.condition);
        }
        if (eat("DELETE")) {
          expect("WHERE");
          clause.deleteWhere = expression();
          requireScalar(clause.deleteWhere);
        }
      }
    } else if (eat("DELETE")) {
      if (grammar.oracle || clause.match == MergeMatch::NotMatchedTarget)
        fail("DELETE is invalid for this MERGE branch/dialect");
      clause.action = MergeAction::Delete;
    } else if (eat("INSERT")) {
      if (clause.match != MergeMatch::NotMatchedTarget)
        fail("INSERT requires WHEN NOT MATCHED [BY TARGET]");
      clause.action = MergeAction::Insert;
      if (eat("(")) {
        std::set<std::string> seen;
        do {
          noteTableColumn(s.target->name, s.target->alias);
          auto name = qualifiedName();
          if (name.size() > 1) {
            if (!grammar.oracle || name.size() != 2)
              fail("MERGE INSERT columns must be unqualified");
            const auto &target = *s.target;
            const auto prefix = canonicalIdentifier(
                context_.dialect, context_.ast.identifier(name[0].identifier),
                name[0].quoted);
            const auto &symbol =
                target.alias ? *target.alias : target.name.back();
            if (prefix !=
                canonicalIdentifier(context_.dialect,
                                    context_.ast.identifier(symbol.identifier),
                                    symbol.quoted))
              fail("MERGE INSERT column qualifier must name its target");
          }
          auto col = name.back();
          auto key = canonicalIdentifier(
              context_.dialect, context_.ast.identifier(col.identifier),
              col.quoted);
          if (!seen.insert(key).second)
            fail("duplicate MERGE INSERT column");
          clause.columns.push_back(col);
        } while (eat(","));
        expect(")");
      }
      clause.identityOverride = identityOverrideClause();
      if (eat("DEFAULT")) {
        if (grammar.oracle || grammar.h2 || db2 || derby)
          fail("MERGE requires an explicit VALUES list in this dialect");
        expect("VALUES");
        clause.defaultValues = true;
      } else {
        offer({"VALUES"});
        expect("VALUES");
        expect("(");
        do {
          clause.values.push_back(assignmentValue());
        } while (eat(","));
        expect(")");
        if (derby && at(",")) fail("Derby MERGE INSERT accepts one VALUES tuple");
        if (!clause.columns.empty() &&
            clause.columns.size() != clause.values.size())
          fail("MERGE INSERT column/value counts differ");
      }
      if (grammar.oracle && eat("WHERE")) {
        clause.condition = expression();
        requireScalar(clause.condition);
      }
    } else if (db2 && eat("SIGNAL")) {
      clause.action = MergeAction::Signal;
      offer({"SQLSTATE"});
      expect("SQLSTATE");
      offer({"VALUE"});
      eat("VALUE");
      if (current().kind != TokenKind::String)
        fail("Db2 MERGE SIGNAL requires a five-character SQLSTATE literal");
      const auto state = take();
      if (!validDb2MergeSqlState(state.value)) {
        context_.report(DiagnosticCode::InvalidQueryShape, state.range, "invalid SQLSTATE for Db2 MERGE SIGNAL");
        throw ParseFailure{};
      }
      auto &signal = clause.db2Signal.emplace(Db2MergeSignal{state.value, state.range, 0});
      offer({"SET MESSAGE_TEXT"});
      if (eat("SET")) {
        offer({"MESSAGE_TEXT"});
        expect("MESSAGE_TEXT");
        expect("=");
        signal.message = expression();
        requireScalar(signal.message);
      }
    } else if (eat("DO")) {
      if (!grammar.postgres)
        fail("MERGE DO NOTHING is only enabled for PostgreSQL");
      expect("NOTHING");
      clause.action = MergeAction::Nothing;
    } else if (db2)
      fail("expected Db2 MERGE UPDATE, DELETE, INSERT or SIGNAL");
    else
      fail("expected MERGE UPDATE, DELETE, INSERT or DO NOTHING");
    if (db2 && context_.options.extension == SqlExtension::None) {
      if (clause.action == MergeAction::Update || clause.action == MergeAction::Delete)
        clause.db2BusinessPortion = db2WritePortion();
      else if (at("FOR") && at("PORTION", 1))
        fail("Db2 MERGE period clauses apply to UPDATE and DELETE actions");
    }
    if (grammar.h2) {
      const bool matchedWrite = clause.match == MergeMatch::Matched &&
          (clause.action == MergeAction::Update || clause.action == MergeAction::Delete);
      if (h2MergeWhere && matchedWrite && !clause.condition) offer({"WHERE"});
      if (at("WHERE")) {
        if (!h2MergeWhere || !matchedWrite)
          fail("H2 MERGE permits an action WHERE only for matched UPDATE or DELETE in Oracle mode",
               DiagnosticCode::UnsupportedSyntax);
        if (clause.condition) fail("use either WHEN MATCHED AND or an action WHERE in H2 Oracle mode");
        take();
        clause.condition = expression();
        requireScalar(clause.condition);
      }
    }
    if (grammar.postgres && exhausted[category])
      fail("unreachable MERGE branch follows an unconditional branch",
           DiagnosticCode::InvalidQueryShape);
    if (!clause.condition)
      exhausted[category] = true;
    if (!counts[category]) {
      firstAction[category] = clause.action;
      firstConditional[category] = clause.condition != 0;
    }
    ++counts[category];
    if (grammar.oracle && counts[category] > 1)
      fail("Oracle MERGE accepts one branch of each kind");
    if (grammar.sqlserver) {
      if (counts[category] >
          (clause.match == MergeMatch::NotMatchedTarget ? 1u : 2u))
        fail("too many SQL Server MERGE branches");
      if (counts[category] == 2 && (!firstConditional[category] ||
                                    firstAction[category] == clause.action))
        fail("two SQL Server MERGE branches need an initial predicate and "
             "different UPDATE/DELETE actions");
    }
    if (derby) {
      auto roots = clause.values;
      if (clause.condition) roots.push_back(clause.condition);
      for (const auto &assignment : clause.assignments) roots.push_back(assignment.value);
      while (!roots.empty()) {
        checkStop(context_);
        const auto &value = context_.ast.expression(roots.back());
        roots.pop_back();
        if (value.query) {
          context_.report(DiagnosticCode::InvalidQueryShape, value.range,
                          "Derby MERGE WHEN branches do not support subqueries");
          throw ParseFailure{};
        }
        roots.insert(roots.end(), value.operands.begin(), value.operands.end());
      }
    }
    clause.origin.end = previous().range.end;
    s.mergeClauses.push_back(std::move(clause));
    offer({"WHEN MATCHED", "WHEN NOT MATCHED"});
  }
  if (s.mergeClauses.empty())
    fail("MERGE requires at least one WHEN branch");
  if (db2) {
    offer({"ELSE IGNORE"});
    if (eat("ELSE")) {
      const auto begin = previous().range.begin;
      offer({"IGNORE"});
      expect("IGNORE");
      s.db2MergeElseIgnore = SourceRange{begin, previous().range.end};
    }
    writeStatementTail(s);
  }
  if (postgresModern && !context_.options.postgresAtLeast(17) && at("RETURNING"))
    fail("MERGE RETURNING requires PostgreSQL 17 or later", DiagnosticCode::UnsupportedVersion);
  const auto oracleReturning = featureStatus(context_.dialect, context_.options, SqlFeature::OracleMergeReturning);
  if (oracleReturning != FeatureStatus::Unavailable && (at("RETURNING") || at("RETURN"))) {
    if (oracleReturning == FeatureStatus::RequiresNewerVersion)
      fail("MERGE RETURNING requires Oracle 23ai or later", DiagnosticCode::UnsupportedVersion);
    if (std::any_of(s.mergeClauses.begin(), s.mergeClauses.end(), [](const auto &branch) { return branch.deleteWhere != 0; }))
      fail("Oracle MERGE RETURNING is unavailable with a DELETE WHERE branch", DiagnosticCode::UnsupportedSyntax);
  }
  if (grammar.sqlserver || postgresModern || oracleReturning == FeatureStatus::Available) returning(s);
  if (at("OUTPUT") || at("RETURNING"))
    fail("MERGE output clauses require additional pseudo-column/version rules",
         DiagnosticCode::UnsupportedSyntax);
  if (grammar.sqlserver && !at(";"))
    fail("SQL Server MERGE requires a terminating semicolon");
  return s;
}
} // namespace quesail::sql::compiler
