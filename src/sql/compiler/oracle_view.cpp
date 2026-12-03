#include "oracle_view.hpp"
#include "parser.hpp"

#include <set>

namespace navidog::sql::compiler {

std::string_view oracleViewActionName(OracleViewAction action) {
  switch (action) {
  case OracleViewAction::Definition: return "CREATE";
  case OracleViewAction::Compile: return "COMPILE";
  case OracleViewAction::ReadOnly: return "READ ONLY";
  case OracleViewAction::ReadWrite: return "READ WRITE";
  case OracleViewAction::ModifyMaterialized: return "ALTER";
  case OracleViewAction::ConsiderFresh: return "CONSIDER FRESH";
  case OracleViewAction::PreserveTable: return "PRESERVE TABLE";
  }
  return {};
}

std::string_view oracleMaterializedBuildName(OracleMaterializedBuild build) {
  switch (build) {
  case OracleMaterializedBuild::Immediate: return "IMMEDIATE";
  case OracleMaterializedBuild::Deferred: return "DEFERRED";
  case OracleMaterializedBuild::Prebuilt: return "PREBUILT";
  }
  return {};
}

std::string_view oracleMaterializedRefreshName(OracleMaterializedRefresh refresh) {
  switch (refresh) {
  case OracleMaterializedRefresh::Fast: return "FAST";
  case OracleMaterializedRefresh::Complete: return "COMPLETE";
  case OracleMaterializedRefresh::Force: return "FORCE";
  case OracleMaterializedRefresh::Never: return "NEVER";
  }
  return {};
}

std::string_view oracleRefreshTimingName(OracleRefreshTiming timing) {
  switch (timing) {
  case OracleRefreshTiming::Commit: return "COMMIT";
  case OracleRefreshTiming::Demand: return "DEMAND";
  case OracleRefreshTiming::Statement: return "STATEMENT";
  }
  return {};
}

void Parser::offerOracleViewKeywords(std::initializer_list<std::string_view> choices) {
  if (!completionNameAhead()) return;
  for (const auto choice : choices) nameCompletionProbe_->keywords.emplace_back(choice);
  nameCompletionProbe_->keywordPunctuation = true;
}

void Parser::oracleViewHeader(DdlSyntax &ddl) {
  offerOracleViewKeywords({"FORCE VIEW", "NOFORCE VIEW"});
  if (context_.options.oracleAtLeast(11)) offerOracleViewKeywords({"EDITIONING VIEW"});
  if (context_.options.oracleAtLeast(12)) offerOracleViewKeywords({"EDITIONABLE VIEW", "NONEDITIONABLE VIEW"});
  if (!at("FORCE") && !at("NOFORCE") && !at("EDITIONING") &&
      !at("EDITIONABLE") && !at("NONEDITIONABLE")) return;
  auto view = std::make_shared<OracleViewSyntax>();
  view->origin.begin = current().range.begin;
  if (eat("FORCE")) view->force = true;
  else if (eat("NOFORCE")) view->force = false;
  if (view->force) {
    offerOracleViewKeywords({"VIEW"});
    if (context_.options.oracleAtLeast(11)) offerOracleViewKeywords({"EDITIONING VIEW"});
    if (context_.options.oracleAtLeast(12)) offerOracleViewKeywords({"EDITIONABLE VIEW", "NONEDITIONABLE VIEW"});
  }
  if (at("EDITIONABLE") || at("NONEDITIONABLE")) {
    if (!context_.options.oracleAtLeast(12))
      fail("the explicit Oracle view editionability property requires Oracle 12c or later", DiagnosticCode::UnsupportedVersion);
    view->editionable = eat("EDITIONABLE");
    if (!*view->editionable) expect("NONEDITIONABLE");
  }
  offerOracleViewKeywords({"VIEW"});
  if (view->editionable.value_or(true) && context_.options.oracleAtLeast(11))
    offerOracleViewKeywords({"EDITIONING VIEW"});
  if (eat("EDITIONING")) {
    if (!context_.options.oracleAtLeast(11))
      fail("editioning views require Oracle 11g or later", DiagnosticCode::UnsupportedVersion);
    if (view->editionable == false) fail("NONEDITIONABLE cannot modify an editioning view");
    view->editioning = true;
    offerOracleViewKeywords({"VIEW"});
  }
  if (!at("VIEW")) fail("expected VIEW after Oracle view modifiers");
  view->origin.end = previous().range.end;
  ddl.oracleView = std::move(view);
}

void Parser::oracleMaterializedOptions(OracleViewSyntax &view, bool altering) {
  using Build = OracleMaterializedBuild;
  using Refresh = OracleMaterializedRefresh;
  using Timing = OracleRefreshTiming;
  const bool statementRefresh = !altering && context_.options.oracleAtLeast(12) &&
      !(context_.options.oracleMajor == 12 && context_.options.oracleReleaseUpdate == 1);
  if (!altering) {
    offerOracleViewKeywords({"ON PREBUILT TABLE", "TABLESPACE", "BUILD IMMEDIATE", "BUILD DEFERRED", "AS"});
    if (eat("ON")) {
      offerOracleViewKeywords({"PREBUILT TABLE"});
      expect("PREBUILT");
      expect("TABLE");
      view.build = Build::Prebuilt;
      offerOracleViewKeywords({"WITH REDUCED PRECISION", "WITHOUT REDUCED PRECISION"});
      if (at("WITH") || at("WITHOUT")) {
        view.reducedPrecision = eat("WITH");
        if (!*view.reducedPrecision) expect("WITHOUT");
        expect("REDUCED");
        expect("PRECISION");
      }
    } else {
      if (eat("TABLESPACE")) view.tablespace = namePart();
      offerOracleViewKeywords({"BUILD IMMEDIATE", "BUILD DEFERRED"});
      if (eat("BUILD")) {
        offerOracleViewKeywords({"IMMEDIATE", "DEFERRED"});
        if (eat("IMMEDIATE")) view.build = Build::Immediate;
        else {
          expect("DEFERRED");
          view.build = Build::Deferred;
        }
      }
    }
    offerOracleViewKeywords({"USING INDEX", "USING NO INDEX"});
    if (eat("USING")) {
      offerOracleViewKeywords({"INDEX", "NO INDEX"});
      view.usingIndex = !eat("NO");
      expect("INDEX");
    }
  }
  offerOracleViewKeywords({"REFRESH", "NEVER REFRESH"});
  if (eat("NEVER")) {
    expect("REFRESH");
    view.refresh = Refresh::Never;
    view.refreshClause = true;
  } else if (eat("REFRESH")) {
    const auto begin = current().range.begin;
    view.refreshClause = true;
    offerOracleViewKeywords({"FAST", "COMPLETE", "FORCE", "ON COMMIT", "ON DEMAND"});
    if (statementRefresh) offerOracleViewKeywords({"ON STATEMENT"});
    if (eat("FAST")) view.refresh = Refresh::Fast;
    else if (eat("COMPLETE")) view.refresh = Refresh::Complete;
    else if (eat("FORCE")) view.refresh = Refresh::Force;
    if (eat("ON")) {
      offerOracleViewKeywords({"COMMIT", "DEMAND"});
      if (statementRefresh) offerOracleViewKeywords({"STATEMENT"});
      if (eat("COMMIT")) view.timing = Timing::Commit;
      else if (eat("DEMAND")) view.timing = Timing::Demand;
      else if (!altering && eat("STATEMENT")) {
        if (!statementRefresh)
          fail("ON STATEMENT requires Oracle 12.2 or later", DiagnosticCode::UnsupportedVersion);
        if (view.refresh != Refresh::Fast)
          fail("Oracle refresh ON STATEMENT requires the FAST method", DiagnosticCode::InvalidQueryShape);
        view.timing = Timing::Statement;
      } else fail(altering ? "expected COMMIT or DEMAND" : "expected COMMIT, DEMAND or STATEMENT");
    }
    if (!altering) {
      offerOracleViewKeywords({"WITH PRIMARY KEY", "WITH ROWID"});
      if (eat("WITH")) {
        offerOracleViewKeywords({"PRIMARY KEY", "ROWID"});
        if (eat("PRIMARY")) {
          expect("KEY");
          view.refreshIdentity = OracleMaterializedIdentity::PrimaryKey;
        } else {
          expect("ROWID");
          view.refreshIdentity = OracleMaterializedIdentity::RowId;
        }
      }
    }
    if (begin == current().range.begin)
      fail("REFRESH requires a method, timing or refresh identity");
  }
  offerOracleViewKeywords({"ENABLE QUERY REWRITE", "DISABLE QUERY REWRITE"});
  if (at("ENABLE") || at("DISABLE")) {
    view.queryRewrite = eat("ENABLE");
    if (!*view.queryRewrite) expect("DISABLE");
    offerOracleViewKeywords({"QUERY REWRITE"});
    expect("QUERY");
    expect("REWRITE");
  }
}

void Parser::oracleViewDefinition(Statement &statement, DdlSyntax &ddl) {
  if (ddl.name.size() > 2) fail("Oracle view names permit at most a schema qualifier");
  auto view = ddl.oracleView ? std::make_shared<OracleViewSyntax>(*ddl.oracleView)
                             : std::make_shared<OracleViewSyntax>();
  if (!ddl.oracleView) view->origin.begin = current().range.begin;
  const bool materialized = ddl.object == ObjectKind::MaterializedView;
  if (materialized) {
    oracleMaterializedOptions(*view, false);
  } else if (!view->editioning) {
    if (context_.options.oracleAtLeast(12)) offerOracleViewKeywords({"BEQUEATH"});
    if (eat("BEQUEATH")) {
      if (!context_.options.oracleAtLeast(12))
        fail("BEQUEATH requires Oracle 12c or later", DiagnosticCode::UnsupportedVersion);
      offerOracleViewKeywords({"CURRENT_USER", "DEFINER"});
      view->bequeathCurrentUser = eat("CURRENT_USER");
      if (!*view->bequeathCurrentUser) expect("DEFINER");
    }
  }
  offerOracleViewKeywords({"AS"});
  expect("AS");
  offerOracleViewKeywords({"SELECT", "WITH"});
  auto query = select(false, true);
  if (view->editioning) {
    if (query.tables.size() != 1 || !query.ctes.empty() || query.distinct || query.setOperation ||
        query.where || query.having || query.hierarchy || !query.groupBy.empty() || !query.groupingSets.empty() ||
        !query.orderBy.empty() || query.limit.syntax != LimitSyntax::None || !query.rowLocks.empty())
      fail("an Oracle editioning view must select directly from one table without filtering or grouping",
           DiagnosticCode::InvalidQueryShape);
    const auto &table = query.tables.front();
    if (table.name.empty() || table.query || table.sampling || table.oracleFlashback ||
        !table.partitionSelection.empty() || table.pivot || table.unpivot || table.rowMatch)
      fail("an Oracle editioning view requires one unmodified base table", DiagnosticCode::InvalidQueryShape);
    std::set<std::string> columns;
    for (const auto &item : query.projections) {
      checkStop(context_);
      const auto &expr = context_.ast.expression(item.expression);
      if (expr.kind == ExprKind::Star && query.projections.size() == 1) continue;
      if (expr.kind != ExprKind::Name || expr.name.empty()) {
        context_.report(DiagnosticCode::InvalidQueryShape, expr.range, "editioning view columns must directly reference base columns");
        throw ParseFailure{};
      }
      const auto &column = expr.name.back();
      if (!columns.insert(canonicalIdentifier(context_.dialect, context_.ast.identifier(column.identifier),
                                              column.quoted)).second) {
        context_.report(DiagnosticCode::InvalidQueryShape, column.range, "duplicate base column in an editioning view");
        throw ParseFailure{};
      }
    }
  }
  statement.source = storeQuery(std::move(query));
  if (!materialized) {
    offerOracleViewKeywords({"WITH READ ONLY"});
    if (!view->editioning) offerOracleViewKeywords({"WITH CHECK OPTION"});
    if (eat("WITH")) {
      offerOracleViewKeywords({"READ ONLY"});
      if (!view->editioning) offerOracleViewKeywords({"CHECK OPTION"});
      if (eat("READ")) {
        expect("ONLY");
        view->restriction = OracleViewRestriction::ReadOnly;
      } else if (!view->editioning) {
        expect("CHECK");
        expect("OPTION");
        view->restriction = OracleViewRestriction::CheckOption;
        ddl.viewCheck = "DEFAULT";
      } else fail("editioning views only accept WITH READ ONLY");
      offerOracleViewKeywords({"CONSTRAINT"});
      if (eat("CONSTRAINT")) view->constraint = namePart();
    }
  }
  view->origin.end = previous().range.end;
  if (ddl.oracleView || view->bequeathCurrentUser || view->constraint ||
      view->restriction == OracleViewRestriction::ReadOnly ||
      view->build || view->tablespace || view->usingIndex || view->refreshClause || view->queryRewrite)
    ddl.oracleView = std::move(view);
}

void Parser::oracleAlterView(DdlSyntax &ddl) {
  if (ddl.name.size() > 2) fail("Oracle view names permit at most a schema qualifier");
  auto view = std::make_shared<OracleViewSyntax>();
  view->origin.begin = current().range.begin;
  offerOracleViewKeywords({"COMPILE"});
  const bool materialized = ddl.object == ObjectKind::MaterializedView;
  if (materialized) {
    if (ddl.ifExists && context_.options.oracleMajor == 23 && context_.options.oracleReleaseUpdate == 26)
      fail("Oracle 23.26 rejects IF EXISTS on ALTER MATERIALIZED VIEW", DiagnosticCode::UnsupportedVersion);
    offerOracleViewKeywords({"CONSIDER FRESH"});
  } else offerOracleViewKeywords({"RECOMPILE", "READ ONLY", "READ WRITE"});
  if (eat("COMPILE") || (!materialized && eat("RECOMPILE"))) {
    view->action = OracleViewAction::Compile;
  } else if (!materialized && eat("READ")) {
    offerOracleViewKeywords({"ONLY", "WRITE"});
    if (eat("ONLY")) view->action = OracleViewAction::ReadOnly;
    else {
      expect("WRITE");
      view->action = OracleViewAction::ReadWrite;
    }
  } else if (materialized) {
    if (eat("CONSIDER")) {
      expect("FRESH");
      view->action = OracleViewAction::ConsiderFresh;
    } else {
      view->action = OracleViewAction::ModifyMaterialized;
      oracleMaterializedOptions(*view, true);
      if (!view->refreshClause && !view->queryRewrite)
        fail("expected Oracle materialized view maintenance options", DiagnosticCode::UnsupportedSyntax);
    }
  } else fail("expected an Oracle view maintenance operation", DiagnosticCode::UnsupportedSyntax);
  view->origin.end = previous().range.end;
  ddl.oracleView = std::move(view);
}

void retainOracleViewBindingDiagnostics(Compilation &c, ModelDdl &ddl, std::size_t first) {
  if (!ddl.oracleView || ddl.oracleView->force != true || first == c.diagnostics.size()) return;
  const auto runtimeFailure = [](DiagnosticCode code) {
    switch (code) {
    case DiagnosticCode::UnknownTable:
    case DiagnosticCode::UnknownColumn:
    case DiagnosticCode::AmbiguousColumn:
    case DiagnosticCode::UnknownRoutine:
    case DiagnosticCode::RoutineArgumentCount:
    case DiagnosticCode::RoutineArgumentName: return true;
    default: return false;
    }
  };
  auto view = std::make_shared<ModelOracleView>(*ddl.oracleView);
  auto output = c.diagnostics.begin() + first;
  for (auto input = output; input != c.diagnostics.end(); ++input) {
    if (runtimeFailure(input->code)) view->deferredDiagnostics.push_back(std::move(*input));
    else {
      if (input != output) *output = std::move(*input);
      ++output;
    }
  }
  c.diagnostics.erase(output, c.diagnostics.end());
  ddl.oracleView = std::move(view);
}

void validateOracleViewSource(Compilation &c, const ModelDdl &ddl, const ModelStatement &source) {
  if (!ddl.oracleView || !ddl.oracleView->editioning || source.tables.empty()) return;
  const auto &base = source.tables.front();
  if (base.oracleSynonym != OracleSynonymResolution::None ||
      (base.definition && base.definition->kind != ObjectKind::Table))
    c.report(DiagnosticCode::InvalidQueryShape, base.sourceNameOrigin,
             "an Oracle editioning view requires a base table");
  if (ddl.name.size() == 2 && base.name.size() == 2 && ddl.name.front() != base.name.front())
    c.report(DiagnosticCode::InvalidQueryShape, base.sourceNameOrigin,
             "an Oracle editioning view and its base table must have the same owner");
  else if (ddl.name.size() == 1 && base.name.size() == 2 && !source.context.schema.empty() &&
           source.context.schema != base.name.front())
    c.report(DiagnosticCode::InvalidQueryShape, base.sourceNameOrigin,
             "an Oracle editioning view and its base table must have the same owner");
}

void validateOracleViewWrite(Compilation &c, const ModelStatement &statement) {
  if (!statement.target || !statement.target->definition) return;
  const auto kind = statement.kind;
  if (kind != StatementKind::Insert && kind != StatementKind::Update &&
      kind != StatementKind::Delete && kind != StatementKind::Merge) return;
  if (statement.target->definition->oracleViewReadOnly == true)
    c.report(DiagnosticCode::InvalidQueryShape, statement.target->sourceNameOrigin,
             "an Oracle read-only view cannot be changed with DML");
}

} // namespace navidog::sql::compiler
