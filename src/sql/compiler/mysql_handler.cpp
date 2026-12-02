#include "parser.hpp"
#include <initializer_list>

namespace navidog::sql::compiler {
namespace {
using Access = MySqlHandlerAccess;
constexpr std::pair<Access, const char *> directions[] = {
    {Access::First, "FIRST"}, {Access::Next, "NEXT"}, {Access::Prev, "PREV"}, {Access::Last, "LAST"}};
constexpr std::pair<Access, const char *> comparisons[] = {
    {Access::Equal, "="}, {Access::GreaterEqual, ">="}, {Access::LessEqual, "<="},
    {Access::Greater, ">"}, {Access::Less, "<"}};
}
const char *mysqlHandlerAccess(MySqlHandlerAccess access) {
  for (const auto &[kind, sql] : directions) if (access == kind) return sql;
  for (const auto &[kind, sql] : comparisons) if (access == kind) return sql;
  return "";
}

Statement Parser::mysqlHandler() {
  Statement statement;
  statement.kind = StatementKind::MySqlHandler;
  auto command = std::make_shared<MySqlHandlerSyntax>();
  expect("HANDLER");
  command->name = referencedName(NameCompletionKind::MySqlHandlerName);
  command->nameOrigin = {command->name.front().range.begin, command->name.back().range.end};
  const auto atCompletion = [&] {
    return nameCompletionProbe_ && nameCompletionProbe_->offset == current().range.begin;
  };
  const auto words = [&](std::initializer_list<const char *> choices) {
    if (atCompletion()) nameCompletionProbe_->keywords.assign(choices.begin(), choices.end());
  };
  if (command->name.size() > 2)
    fail("HANDLER OPEN accepts a database and table name");
  if (nameCompletionProbe_ && nameCompletionProbe_->kind == NameCompletionKind::MySqlHandlerName)
    nameCompletionProbe_->mysqlHandlerAliasOnly = at("READ") || at("CLOSE");
  if (command->name.size() == 2) words({"OPEN"});
  else words({"OPEN", "READ", "CLOSE"});
  if (eat("OPEN")) {
    command->action = MySqlHandlerAction::Open;
    words({"AS"});
    if (eat("AS") || (nameToken() && !at(";"))) command->alias = namePart();
  } else {
    if (command->name.size() != 1)
      fail("HANDLER READ or CLOSE requires an unqualified open table or alias");
    if (eat("CLOSE")) {
      command->action = MySqlHandlerAction::Close;
    } else {
      expect("READ");
      command->action = MySqlHandlerAction::Read;
      if (atCompletion()) {
        nameCompletionProbe_->kind = NameCompletionKind::MySqlHandlerIndex;
        const auto &name = command->name.front();
        nameCompletionProbe_->mysqlHandlerAlias =
            canonicalIdentifier(context_.dialect, context_.ast.identifier(name.identifier), name.quoted);
        nameCompletionProbe_->keywords = {"FIRST", "NEXT"};
      }
      const auto readExpression = [&] {
        if (atCompletion()) nameCompletionProbe_->mysqlHandlerExpression = true;
        const auto root = expression();
        requireScalar(root);
        std::vector<ExprId> work{root};
        while (!work.empty()) {
          checkStop(context_);
          const auto id = work.back();
          work.pop_back();
          const auto &node = context_.ast.expression(id);
          if (node.query) {
            context_.report(DiagnosticCode::ExpectedToken, node.range, "HANDLER READ does not allow subqueries");
            throw ParseFailure{};
          }
          work.insert(work.end(), node.operands.begin(), node.operands.end());
        }
        return root;
      };
      if (eat("FIRST")) command->access = Access::First;
      else if (eat("NEXT")) command->access = Access::Next;
      else {
        if (at("PRIMARY")) fail("quote the PRIMARY index name in HANDLER READ");
        command->index = namePart();
        command->indexOrigin = command->index->range;
        words({"FIRST", "NEXT", "PREV", "LAST", "=", ">=", "<=", ">", "<"});
        if (atCompletion()) nameCompletionProbe_->keywordPunctuation = true;
        bool found = false;
        for (const auto &[mode, sql] : directions) {
          if (!eat(sql)) continue;
          command->access = mode;
          found = true;
          break;
        }
        if (!found) {
          for (const auto &[mode, sql] : comparisons) {
            if (!eat(sql)) continue;
            command->access = mode;
            found = true;
            break;
          }
          if (!found) fail("HANDLER READ requires an index direction or key comparison");
          expect("(");
          do {
            if (statement.arguments.size() >= context_.options.limits.columnsPerQuery)
              fail("HANDLER key value count exceeds the column budget", DiagnosticCode::ResourceLimit);
            statement.arguments.push_back(readExpression());
          } while (eat(","));
          expect(")");
        }
      }
      words({"WHERE", "LIMIT"});
      if (eat("WHERE")) statement.where = readExpression();
      limitOffset(statement, true, false);
    }
  }
  statement.mysqlHandler = std::move(command);
  return statement;
}
} // namespace navidog::sql::compiler
