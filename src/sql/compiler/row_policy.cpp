#include "parser.hpp"
#include <algorithm>

namespace quesail::sql::compiler {
std::string_view rowPolicyCommandName(RowPolicyCommand command) {
  switch (command) {
  case RowPolicyCommand::All: return "ALL";
  case RowPolicyCommand::Select: return "SELECT";
  case RowPolicyCommand::Insert: return "INSERT";
  case RowPolicyCommand::Update: return "UPDATE";
  case RowPolicyCommand::Delete: return "DELETE";
  }
  return {};
}
std::string_view rowPolicyRoleName(RowPolicyRoleKind role) {
  switch (role) {
  case RowPolicyRoleKind::Named: return {};
  case RowPolicyRoleKind::Public: return "PUBLIC";
  case RowPolicyRoleKind::CurrentRole: return "CURRENT_ROLE";
  case RowPolicyRoleKind::CurrentUser: return "CURRENT_USER";
  case RowPolicyRoleKind::SessionUser: return "SESSION_USER";
  }
  return {};
}

Statement Parser::rowPolicyStatement() {
  Statement statement;
  statement.kind = StatementKind::RowPolicy;
  auto policy = std::make_shared<RowPolicySyntax>();
  const bool create = eat("CREATE");
  const bool alter = !create && eat("ALTER");
  if (!create && !alter) expect("DROP");
  policy->action = create ? RowPolicyAction::Create : alter ? RowPolicyAction::Alter : RowPolicyAction::Drop;
  const auto offer = [&](std::initializer_list<const char *> choices) {
    if (nameCompletionProbe_ && nameCompletionProbe_->offset == current().range.begin)
      nameCompletionProbe_->keywords.assign(choices.begin(), choices.end());
  };

  expect("POLICY");
  if (policy->action == RowPolicyAction::Drop && eat("IF")) {
    offer({"EXISTS"});
    expect("EXISTS");
    policy->ifExists = true;
  }
  policy->name = namePart();
  offer({"ON"});
  expect("ON");
  TableSource target;
  target.range.begin = current().range.begin;
  target.name = referencedName(NameCompletionKind::Table);
  if (target.name.size() > 3) fail("row policy target has too many qualifiers");
  target.range.end = previous().range.end;
  statement.target = std::move(target);

  if (policy->action == RowPolicyAction::Drop) {
    offer({"CASCADE", "RESTRICT"});
    if (eat("CASCADE")) policy->dropBehavior = DropBehavior::Cascade;
    else if (eat("RESTRICT")) policy->dropBehavior = DropBehavior::Restrict;
  } else if (alter && eat("RENAME")) {
    offer({"TO"});
    expect("TO");
    policy->action = RowPolicyAction::Rename;
    policy->newName = namePart();
  } else {
    if (create) {
      if (context_.options.postgresAtLeast(10))
        offer({"AS PERMISSIVE", "AS RESTRICTIVE", "FOR", "TO", "USING", "WITH CHECK"});
      else
        offer({"FOR", "TO", "USING", "WITH CHECK"});
      if (eat("AS")) {
        if (!context_.options.postgresAtLeast(10))
          fail("PostgreSQL policy behavior requires PostgreSQL 10 or later",
               DiagnosticCode::UnsupportedVersion);
        offer({"PERMISSIVE", "RESTRICTIVE"});
        if (eat("RESTRICTIVE")) policy->behavior = RowPolicyBehavior::Restrictive;
        else {
          expect("PERMISSIVE");
          policy->behavior = RowPolicyBehavior::Permissive;
        }
        offer({"FOR", "TO", "USING", "WITH CHECK"});
      }
      if (eat("FOR")) {
        offer({"ALL", "SELECT", "INSERT", "UPDATE", "DELETE"});
        using Command = RowPolicyCommand;
        if (eat("ALL")) policy->command = Command::All;
        else if (eat("SELECT")) policy->command = Command::Select;
        else if (eat("INSERT")) policy->command = Command::Insert;
        else if (eat("UPDATE")) policy->command = Command::Update;
        else {
          expect("DELETE");
          policy->command = Command::Delete;
        }
      }
    }

    const auto command = policy->command.value_or(RowPolicyCommand::All);
    const bool canUsing = command != RowPolicyCommand::Insert;
    const bool canCheck = command != RowPolicyCommand::Select && command != RowPolicyCommand::Delete;
    if (nameCompletionProbe_ && nameCompletionProbe_->offset == current().range.begin) {
      auto &choices = nameCompletionProbe_->keywords;
      const auto include = [&](const char *text) {
        if (std::find(choices.begin(), choices.end(), text) == choices.end())
          choices.emplace_back(text);
      };
      if (!create) include("RENAME TO");
      include("TO");
      if (canUsing) include("USING");
      if (canCheck) include("WITH CHECK");
    }
    if (eat("TO")) {
      do {
        syntaxNode();
        offer({"PUBLIC", "CURRENT_ROLE", "CURRENT_USER", "SESSION_USER"});
        BasicRowPolicyRole<NamePart> role;
        if (eat("PUBLIC")) role.kind = RowPolicyRoleKind::Public;
        else if (eat("CURRENT_ROLE")) role.kind = RowPolicyRoleKind::CurrentRole;
        else if (eat("CURRENT_USER")) role.kind = RowPolicyRoleKind::CurrentUser;
        else if (eat("SESSION_USER")) role.kind = RowPolicyRoleKind::SessionUser;
        else role.name = namePart();
        policy->roles.push_back(std::move(role));
      } while (eat(","));
      if (canUsing && canCheck) offer({"USING", "WITH CHECK"});
      else if (canUsing) offer({"USING"});
      else if (canCheck) offer({"WITH CHECK"});
    }

    const auto predicate = [&] {
      expect("(");
      const auto result = expression();
      requireScalar(result);
      expect(")");
      return result;
    };
    if (eat("USING")) {
      if (!canUsing)
        fail("INSERT policies use WITH CHECK", DiagnosticCode::InvalidQueryShape);
      statement.where = predicate();
      if (canCheck) offer({"WITH CHECK"});
    }
    if (eat("WITH")) {
      if (!canCheck)
        fail("SELECT and DELETE policies cannot use WITH CHECK", DiagnosticCode::InvalidQueryShape);
      offer({"CHECK"});
      expect("CHECK");
      policy->check = predicate();
    }
  }
  statement.rowPolicy = std::move(policy);
  return statement;
}
} // namespace quesail::sql::compiler
