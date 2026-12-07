#include "parser.hpp"

namespace quesail::sql::compiler {
Statement Parser::oracleMultiInsert() {
  Statement result;
  result.kind = StatementKind::MultiInsert;
  auto insert = std::make_shared<OracleMultiInsert>();
  insert->first = eat("FIRST");
  const bool all = !insert->first && eat("ALL");
  std::size_t targets = 0;
  const auto completion = [&] {
    return nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset;
  };
  const auto destinations = [&](auto &branch) {
    do {
      checkStop(context_);
      if (++targets > context_.options.limits.columnsPerQuery)
        fail("multi-table INSERT target count exceeds the table limit", DiagnosticCode::ResourceLimit);
      auto &target = branch.targets.emplace_back();
      target.origin.begin = current().range.begin;
      expect("INTO");
      target.table = referencedName(NameCompletionKind::Relation);
      target.tableOrigin = {target.table.front().range.begin, target.table.back().range.end};
      if (target.table.size() > 2)
        fail("Oracle multi-table INSERT targets accept one schema qualifier");
      if (eat("(")) {
        do {
          if (target.columns.size() >= context_.options.limits.columnsPerQuery)
            fail("multi-table INSERT column count exceeds the column limit", DiagnosticCode::ResourceLimit);
          if (completion()) {
            nameCompletionProbe_->kind = NameCompletionKind::TableColumn;
            for (const auto &part : target.table)
              nameCompletionProbe_->columnTable.push_back(canonicalIdentifier(context_.dialect,
                  context_.ast.identifier(part.identifier), part.quoted));
          }
          target.columns.push_back(namePart());
        } while (eat(","));
        expect(")");
      }
      if (eat("VALUES")) {
        expect("(");
        do {
          if (target.values.size() >= context_.options.limits.columnsPerQuery)
            fail("multi-table INSERT value count exceeds the column limit", DiagnosticCode::ResourceLimit);
          const auto value = expression();
          requireScalar(value);
          if (context_.ast.expression(value).kind == ExprKind::Default)
            fail("multi-table INSERT VALUES cannot contain DEFAULT");
          target.values.push_back(value);
        } while (eat(","));
        expect(")");
        if (!target.columns.empty() && target.columns.size() != target.values.size())
          fail("multi-table INSERT column count must match its VALUES list",
               DiagnosticCode::InvalidQueryShape);
      }
      if (at("LOG"))
        fail("Oracle INSERT error logging needs a dedicated destination model",
             DiagnosticCode::UnsupportedSyntax);
      target.origin.end = previous().range.end;
    } while (at("INTO"));
  };
  if (at("WHEN")) {
    do {
      if (insert->branches.size() >= 127)
        fail("Oracle multi-table INSERT accepts at most 127 WHEN clauses", DiagnosticCode::InvalidQueryShape);
      auto &branch = insert->branches.emplace_back();
      branch.origin.begin = take().range.begin;
      branch.condition = expression();
      requireScalar(branch.condition);
      expect("THEN");
      destinations(branch);
      branch.origin.end = previous().range.end;
    } while (at("WHEN"));
    if (eat("ELSE")) {
      auto &branch = insert->branches.emplace_back();
      branch.origin.begin = previous().range.begin;
      branch.fallback = true;
      destinations(branch);
      branch.origin.end = previous().range.end;
    }
  } else {
    if (!all) fail("INSERT FIRST requires a WHEN branch");
    auto &branch = insert->branches.emplace_back();
    branch.origin.begin = current().range.begin;
    destinations(branch);
    branch.origin.end = previous().range.end;
  }
  if (completion()) {
    nameCompletionProbe_->keywords = {"SELECT", "WITH", "INTO"};
    if (insert->branches.front().condition && !insert->branches.back().fallback)
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), {"WHEN", "ELSE"});
  }
  if (!queryAhead() && !at("WITH"))
    fail("multi-table INSERT requires a source SELECT");
  auto query = statement();
  if (query.kind != StatementKind::Select || query.target)
    fail("multi-table INSERT requires a row-producing SELECT", DiagnosticCode::InvalidQueryShape);
  result.source = context_.ast.addQuery(std::move(query));
  result.oracleMultiInsert = std::move(insert);
  return result;
}
}
