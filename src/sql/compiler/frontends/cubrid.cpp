#include "frontends.hpp"
#include "navidog/sql/compiler/script_context.hpp"

#include <algorithm>
#include <array>
#include <iterator>

namespace navidog::sql::compiler {
namespace {

using Option = SequenceOptionKind;

struct SerialOption {
  std::string_view keyword;
  Option option, group;
  bool value = true;
};
constexpr SerialOption serialOptionSpecs[]{
    {"START", Option::Start, Option::Start},
    {"INCREMENT", Option::Increment, Option::Increment},
    {"MINVALUE", Option::Minimum, Option::Minimum},
    {"NOMINVALUE", Option::NoMinimum, Option::Minimum, false},
    {"MAXVALUE", Option::Maximum, Option::Maximum},
    {"NOMAXVALUE", Option::NoMaximum, Option::Maximum, false},
    {"CYCLE", Option::Cycle, Option::Cycle, false},
    {"NOCYCLE", Option::NoCycle, Option::Cycle, false},
    {"CACHE", Option::Cache, Option::Cache},
    {"NOCACHE", Option::NoCache, Option::Cache, false}};

struct DecimalInteger {
  std::string_view digits;
  bool negative = false;
};

DecimalInteger normalizedInteger(std::string_view digits, bool negative = false) {
  const auto first = digits.find_first_not_of('0');
  if (first == std::string_view::npos) return {"0", false};
  return {digits.substr(first), negative};
}

std::optional<DecimalInteger> valueOf(const ModelStatement &query, ExprId id) {
  if (!id) return {};
  const auto &expression = query.expressions.at(id);
  if (expression.kind == ExprKind::Number &&
      expression.value.find_first_not_of("0123456789") == std::string::npos)
    return normalizedInteger(expression.value);
  if (expression.kind == ExprKind::Unary && (expression.value == "+" || expression.value == "-") &&
      expression.operands.size() == 1) {
    const auto &operand = query.expressions.at(expression.operands.front());
    if (operand.kind == ExprKind::Number && operand.value.find_first_not_of("0123456789") == std::string::npos)
      return normalizedInteger(operand.value, expression.value == "-");
  }
  return {};
}

bool less(DecimalInteger a, DecimalInteger b) {
  if (a.negative != b.negative) return a.negative;
  if (a.negative) std::swap(a, b);
  return a.digits.size() == b.digits.size() ? a.digits < b.digits : a.digits.size() < b.digits.size();
}

void validateSerialDeclaration(Compilation &c, const ModelStatement &statement, const ScriptContext &catalog) {
  const auto &ddl = *statement.ddl;
  const auto known = catalog.cubridSerialPresence(statement.context, ddl.name);
  const auto report = [&](SourceRange origin, std::string message) {
    c.report(DiagnosticCode::InvalidQueryShape, origin, std::move(message));
  };
  if (statement.kind == StatementKind::Create && known == true)
    report(statement.origin, "CUBRID SERIAL already exists in this script");
  if (statement.kind != StatementKind::Create && !ddl.ifExists && known == false)
    report(statement.origin, "CUBRID SERIAL was dropped earlier in this script");
  std::array<ExprId, 5> values{};
  for (const auto &[option, expression] : ddl.sequenceOptions) {
    const auto index = static_cast<std::size_t>(option);
    if (index < values.size()) values[index] = expression;
  }
  constexpr DecimalInteger smallest{"1000000000000000000000000000000000000", true};
  constexpr DecimalInteger largest{"10000000000000000000000000000000000000", false};
  constexpr DecimalInteger cacheLimit{"2147483647", false};
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (!values[index]) continue;
    const auto value = valueOf(statement, values[index]);
    if (!value) continue;
    const auto option = static_cast<Option>(index);
    bool valid = false;
    if (option == Option::Increment) {
      valid = value->digits != "0" && less({value->digits, false}, largest);
    } else if (option == Option::Cache) {
      valid = !value->negative && !less(cacheLimit, *value);
    } else if (option == Option::Maximum) {
      valid = less(smallest, *value) && !less(largest, *value);
    } else {
      valid = !less(*value, smallest) && less(*value, largest);
    }
    if (!valid)
      report(statement.expressions.at(values[index]).origin, "CUBRID SERIAL option is outside its numeric range");
  }
  const auto start = valueOf(statement, values[static_cast<std::size_t>(Option::Start)]);
  const auto minimum = valueOf(statement, values[static_cast<std::size_t>(Option::Minimum)]);
  const auto maximum = valueOf(statement, values[static_cast<std::size_t>(Option::Maximum)]);
  if (minimum && maximum && !less(*minimum, *maximum))
    report(*ddl.cubridSerial, "CUBRID SERIAL MINVALUE must be smaller than MAXVALUE");
  if (start && ((minimum && less(*start, *minimum)) || (maximum && less(*maximum, *start))))
    report(statement.expressions.at(values[0]).origin, "CUBRID SERIAL initial value is outside its bounds");
}

bool rowCounter(const ModelExpression &node) {
  if (node.kind != ExprKind::Call || node.name.size() != 1) return false;
  const auto name = asciiUpper(node.name.front());
  return name == "ROWNUM" || name == "INST_NUM";
}

bool filterUsesRowCounter(Compilation &c, const ModelStatement &query) {
  std::vector<ExprId> pending{query.where};
  std::vector<bool> seen(query.expressions.size());
  while (!pending.empty()) {
    checkStop(c);
    const auto id = pending.back();
    pending.pop_back();
    if (!id || seen.at(id)) continue;
    seen[id] = true;
    const auto &expression = query.expressions.at(id);
    if (rowCounter(expression)) return true;
    pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
  }
  return false;
}
} // namespace

void CubridParser::validateDialectStatement(const Statement &statement) {
  if (statement.ddl && statement.ddl->object == ObjectKind::Sequence && !statement.ddl->cubridSerial)
    fail("CUBRID uses SERIAL for sequence objects", DiagnosticCode::UnsupportedSyntax);
}

std::optional<Statement> CubridParser::dialectStatement() {
  if (!(at("CREATE") || at("ALTER") || at("DROP")) || !at("SERIAL", 1)) return {};
  Statement result;
  const auto start = current().range.begin;
  result.kind = eat("CREATE") ? StatementKind::Create : eat("ALTER") ? StatementKind::Alter : StatementKind::Drop;
  if (result.kind == StatementKind::Drop) expect("DROP");
  expect("SERIAL");
  auto &ddl = result.ddl.emplace();
  ddl.object = ObjectKind::Sequence;
  if (result.kind == StatementKind::Drop && eat("IF")) {
    expect("EXISTS");
    ddl.ifExists = true;
  }
  ddl.name = referencedName(NameCompletionKind::Sequence);
  if (ddl.name.size() > 2) fail("CUBRID SERIAL accepts at most one schema qualifier");
  if (result.kind != StatementKind::Drop) serialOptions(ddl);
  ddl.cubridSerial = SourceRange{start, previous().range.end};
  return result;
}

void CubridParser::serialOptions(DdlSyntax &ddl) {
  std::array<bool, 6> seen{};
  while (true) {
    if (completionNameAhead()) {
      auto &choices = nameCompletionProbe_->keywords;
      for (const auto &option : serialOptionSpecs)
        if (!seen[static_cast<std::size_t>(option.group)])
          choices.emplace_back(option.option == Option::Start ? "START WITH" :
              option.option == Option::Increment ? "INCREMENT BY" : std::string(option.keyword));
      choices.emplace_back("COMMENT");
    }
    const auto option = std::find_if(std::begin(serialOptionSpecs),
        std::end(serialOptionSpecs), [&](const auto &entry) { return at(entry.keyword); });
    if (option == std::end(serialOptionSpecs)) break;
    take();
    auto &used = seen[static_cast<std::size_t>(option->group)];
    if (used) fail("duplicate CUBRID SERIAL option");
    used = true;
    if (option->option == Option::Start) expect("WITH");
    if (option->option == Option::Increment) expect("BY");
    ddl.sequenceOptions.push_back({option->option, option->value ? sequenceIntegerLiteral(true) : 0});
  }
  if (eat("COMMENT")) {
    if (current().kind != TokenKind::String) fail("CUBRID SERIAL COMMENT requires a string");
    ddl.commentValue = primary();
  }
}

void CubridParser::selectBeforeQuantifier(SelectStatement &query) {
  query.distinct = eat("DISTINCTROW") || eat("UNIQUE");
}

bool CubridParser::customAliasBoundary() const { return at("USING") && at("INDEX", 1); }

void CubridParser::beforeSelectOrder(SelectStatement &query) {
  if (!eat("USING")) return;
  auto &hints = query.cubridIndexHints.emplace();
  hints.origin.begin = previous().range.begin;
  expect("INDEX");
  if (eat("NONE")) {
    hints.mode = BasicCubridIndexHints<QualifiedName>::Mode::None;
  } else {
    do {
      if (hints.indexes.size() >= context_.options.limits.columnsPerQuery)
        fail("CUBRID index hint count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
      hints.indexes.push_back(qualifiedName());
    } while (eat(","));
  }
  hints.origin.end = previous().range.end;
}

void CubridParser::pagination(SelectStatement &query) { limitOffset(query, true, false); }

void CubridParser::lockingRead(SelectStatement &query) {
  if (!eat("FOR")) return;
  RowLockSyntax lock;
  lock.origin.begin = previous().range.begin;
  expect("UPDATE");
  if (eat("OF")) {
    do {
      if (lock.targets.size() >= context_.options.limits.columnsPerQuery)
        fail("CUBRID lock target count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
      lock.targets.push_back(referencedName(NameCompletionKind::Relation));
    } while (eat(","));
  }
  lock.origin.end = previous().range.end;
  query.rowLocks.push_back(std::move(lock));
}

ExprId CubridParser::specializedValue() {
  const auto begin = current().range.begin;
  if (at("ROWNUM") && !at("(", 1) && !at(".", 1)) {
    const auto token = take();
    return node({ExprKind::Call, token.range, "KEYWORD", {{context_.ast.intern("ROWNUM"), false, token.range}}, {}});
  }
  const auto member = [&](std::size_t position) -> std::string_view {
    if (at("NEXT_VALUE", position) || at("NEXTVAL", position)) return "NEXT";
    if (at("CURRENT_VALUE", position) || at("CURRVAL", position)) return "CURRENT";
    return {};
  };
  const auto function = at("(", 1) && (at("SERIAL_NEXT_VALUE") || at("SERIAL_CURRENT_VALUE"));
  QualifiedName name;
  std::vector<ExprId> args;
  std::string_view operation;
  if (function) {
    operation = at("SERIAL_NEXT_VALUE") ? "NEXT" : "CURRENT";
    take();
    expect("(");
    name = referencedName(NameCompletionKind::Sequence);
    if (operation == "NEXT") {
      expect(",");
      args.push_back(expression());
      requireScalar(args.back());
    }
    expect(")");
  } else if (nameToken() && at(".", 1)) {
    const auto qualified = at(".", 3);
    const std::size_t suffix = qualified ? 4 : 2;
    operation = member(suffix);
    if (operation.empty()) return 0;
    name.push_back(namePart());
    expect(".");
    if (qualified) {
      name.push_back(namePart(true));
      expect(".");
    }
    take(); // The lookahead identified the native member.
  } else {
    return 0;
  }
  if (name.size() > 2) fail("CUBRID SERIAL accepts at most one schema qualifier");
  return node({ExprKind::SequenceValue, {begin, previous().range.end}, std::string(operation),
               std::move(name), std::move(args)});
}

void validateCubrid(Compilation &c, QueryId root, const ScriptContext &catalog) {
  const auto &statement = c.model.at(root - 1);
  if (statement.ddl && statement.ddl->cubridSerial) validateSerialDeclaration(c, statement, catalog);
  for (std::size_t i = root - 1; i < c.model.queries.size(); ++i) {
    checkStop(c);
    const auto &query = c.model.at(i);
    if (query.limit && query.kind == StatementKind::Select && !query.setOperation && query.tables.empty())
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(query.limit).origin,
               "CUBRID LIMIT requires a table source");
    if (query.limit && query.where && filterUsesRowCounter(c, query))
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(query.where).origin,
               "CUBRID LIMIT conflicts with ROWNUM or INST_NUM in WHERE");
    if (!query.rowLocks.empty()) {
      const auto features = inspectQueryFeatures(query, c.dialect, c.options.limits.nodes, c.options.shouldStop);
      if (i != root - 1 || query.distinct || !query.groupBy.empty() || !query.groupingSets.empty() ||
          (features && features->aggregate))
        c.report(DiagnosticCode::InvalidQueryShape, query.rowLocks.front().origin,
                 "CUBRID FOR UPDATE requires an outer query without DISTINCT, grouping or aggregates");
    }
    for (const auto &expression : query.expressions) {
      if (expression.kind != ExprKind::SequenceValue) continue;
      if (catalog.cubridSerialPresence(query.context, expression.name) == false)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "CUBRID SERIAL was dropped earlier in this script");
    }
  }
}

} // namespace navidog::sql::compiler
