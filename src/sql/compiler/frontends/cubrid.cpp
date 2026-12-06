#include "frontends.hpp"
#include "navidog/sql/compiler/script_context.hpp"

#include <algorithm>
#include <array>
#include <charconv>
#include <iterator>

namespace navidog::sql::compiler {
namespace {

std::optional<StructuredTypeKind> collectionKind(std::string_view keyword) {
  if (keyword == "SET" || keyword == "SET_OF") return StructuredTypeKind::CubridSet;
  if (keyword == "MULTISET" || keyword == "MULTISET_OF") return StructuredTypeKind::CubridMultiset;
  if (keyword == "LIST" || keyword == "SEQUENCE" || keyword == "SEQUENCE_OF") return StructuredTypeKind::CubridSequence;
  return {};
}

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

std::string boundDifference(DecimalInteger minimum, DecimalInteger maximum) {
  const auto width = std::max(minimum.digits.size(), maximum.digits.size());
  const auto digit = [](DecimalInteger n, std::size_t position) {
    if (position >= n.digits.size()) return 0;
    const auto d = n.digits[n.digits.size() - position - 1] - '0';
    return n.negative ? -d : d;
  };
  std::string digits(width + 1, '0');
  int carry = 0;
  for (std::size_t i = 0; i < digits.size(); ++i) {
    auto value = digit(maximum, i) - digit(minimum, i) + carry;
    carry = value < 0 ? -1 : value / 10;
    if (value < 0) value += 10;
    digits[width - i] = static_cast<char>('0' + value % 10);
  }
  return digits;
}

std::string cachedRange(DecimalInteger count, DecimalInteger increment) {
  std::uint64_t factor = 0;
  std::from_chars(count.digits.data(), count.digits.data() + count.digits.size(), factor);
  std::string digits;
  digits.reserve(increment.digits.size() + count.digits.size());
  std::uint64_t carry = 0;
  for (auto it = increment.digits.rbegin(); it != increment.digits.rend(); ++it) {
    const auto value = (*it - '0') * factor + carry;
    digits.push_back(static_cast<char>('0' + value % 10));
    carry = value / 10;
  }
  while (carry) {
    digits.push_back(static_cast<char>('0' + carry % 10));
    carry /= 10;
  }
  std::reverse(digits.begin(), digits.end());
  return digits;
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
  constexpr DecimalInteger cacheLimit{"2147483647", false};
  bool invalidLiteral = false;
  for (std::size_t index = 0; index < values.size(); ++index) {
    if (!values[index]) continue;
    const auto value = valueOf(statement, values[index]);
    if (!value) continue;
    const auto option = static_cast<Option>(index);
    const bool valid = option == Option::Cache ? !less(cacheLimit, *value) :
        value->digits.size() <= 38 && (option != Option::Increment || value->digits != "0");
    if (!valid) {
      report(statement.expressions.at(values[index]).origin, "CUBRID SERIAL option is outside its numeric range");
      invalidLiteral = true;
    }
  }
  if (invalidLiteral) return;
  auto start = valueOf(statement, values[static_cast<std::size_t>(Option::Start)]);
  auto increment = valueOf(statement, values[static_cast<std::size_t>(Option::Increment)]);
  auto minimum = valueOf(statement, values[static_cast<std::size_t>(Option::Minimum)]);
  auto maximum = valueOf(statement, values[static_cast<std::size_t>(Option::Maximum)]);
  const auto cache = valueOf(statement, values[static_cast<std::size_t>(Option::Cache)]);
  constexpr std::string_view extreme = "99999999999999999999999999999999999999";
  if (statement.kind == StatementKind::Create) {
    if (!increment) increment = DecimalInteger{"1"};
    if (!minimum)
      minimum = increment->negative ? DecimalInteger{extreme, true} : start.value_or(DecimalInteger{"1"});
    if (!maximum)
      maximum = increment->negative ? start.value_or(DecimalInteger{"1", true}) : DecimalInteger{extreme};
  }
  if (minimum && maximum) {
    if (!less(*minimum, *maximum)) {
      report(*ddl.cubridSerial, "CUBRID SERIAL MINVALUE must be smaller than MAXVALUE");
    } else if (increment) {
      const auto width = boundDifference(*minimum, *maximum);
      if (less(normalizedInteger(width), {increment->digits, false}))
        report(*ddl.cubridSerial,
               "CUBRID SERIAL increment exceeds the distance between its bounds");
      if (cache) {
        const auto cached = cachedRange(*cache, *increment);
        if (normalizedInteger(cached).digits.size() > 38 || less(normalizedInteger(width), normalizedInteger(cached)))
          report(statement.expressions.at(values[static_cast<std::size_t>(Option::Cache)]).origin,
                 "CUBRID SERIAL cache spans more than the serial bounds permit");
      }
    }
  }
  if (start && ((minimum && less(*start, *minimum)) || (maximum && less(*maximum, *start))))
    report(statement.expressions.at(values[0]).origin, "CUBRID SERIAL initial value is outside its bounds");
}

template<class Predicate>
bool containsExpression(Compilation &c, const ModelStatement &query, std::vector<ExprId> pending, Predicate predicate) {
  std::vector<bool> seen(query.expressions.size());
  while (!pending.empty()) {
    checkStop(c);
    const auto id = pending.back();
    pending.pop_back();
    if (!id || seen.at(id)) continue;
    seen[id] = true;
    const auto &expression = query.expressions.at(id);
    if (predicate(expression)) return true;
    pending.insert(pending.end(), expression.operands.begin(), expression.operands.end());
  }
  return false;
}

bool usesRowCounter(Compilation &c, const ModelStatement &query, ExprId root,
                    std::string_view name, std::string_view alternative = {}) {
  return root && containsExpression(c, query, {root}, [&](const ModelExpression &expression) {
    if (expression.kind != ExprKind::Call || expression.name.size() != 1) return false;
    const auto function = asciiUpper(expression.name.front());
    return function == name || function == alternative;
  });
}
} // namespace

void CubridParser::validateDialectStatement(const Statement &statement) {
  if (!statement.ddl) return;
  const auto &ddl = *statement.ddl;
  if (ddl.object == ObjectKind::Sequence && !ddl.cubridSerial)
    fail("CUBRID uses SERIAL for sequence objects", DiagnosticCode::UnsupportedSyntax);
  if (statement.kind != StatementKind::Create) return;
  const auto validate = [&](const NamePart &part, std::string_view disallowed) {
    if (context_.ast.identifier(part.identifier).find_first_of(disallowed) == std::string_view::npos) return;
    context_.report(DiagnosticCode::InvalidQueryShape, part.range,
                    "CUBRID identifier contains punctuation unavailable in this declaration");
    throw ParseFailure{};
  };
  for (const auto &part : ddl.name) validate(part, ".[]");
  for (const auto &column : ddl.definitions) validate(column.name, "[]");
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
  if (result.kind != StatementKind::Drop) serialOptions(ddl, result.kind == StatementKind::Alter);
  ddl.cubridSerial = SourceRange{start, previous().range.end};
  return result;
}

void CubridParser::serialOptions(DdlSyntax &ddl, bool alter) {
  if (alter && eat("OWNER")) {
    expect("TO");
    ddl.cubridSerialOwner = namePart();
  }
  std::array<bool, 6> seen{};
  while (!ddl.cubridSerialOwner) {
    if (completionNameAhead()) {
      auto &choices = nameCompletionProbe_->keywords;
      for (const auto &option : serialOptionSpecs)
        if (!seen[static_cast<std::size_t>(option.group)])
          choices.emplace_back(option.option == Option::Start ? "START WITH" :
              option.option == Option::Increment ? "INCREMENT BY" : std::string(option.keyword));
      choices.emplace_back("COMMENT");
      if (alter && ddl.sequenceOptions.empty()) choices.emplace_back("OWNER TO");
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
    ddl.sequenceOptions.push_back({option->option,
        option->value ? sequenceIntegerLiteral(option->option != Option::Cache) : 0});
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

void CubridParser::selectAfterBody(SelectStatement &query) { indexHints(query); }

void CubridParser::indexHints(Statement &query) {
  if (!eat("USING")) return;
  auto &hints = query.cubridIndexHints.emplace();
  hints.origin.begin = previous().range.begin;
  expect("INDEX");
  if (eat("NONE")) {
    hints.mode = CubridIndexMode::None;
    hints.origin.end = previous().range.end;
    return;
  }
  if (eat("ALL")) {
    expect("EXCEPT");
    hints.mode = CubridIndexMode::AllExcept;
  }
  do {
    if (hints.indexes.size() >= context_.options.limits.columnsPerQuery)
      fail("CUBRID index hint count exceeds the analysis limit", DiagnosticCode::ResourceLimit);
    BasicCubridIndexHint<QualifiedName> hint;
    hint.origin.begin = current().range.begin;
    if (at(".", 1) && at("NONE", 2)) {
      hint.name.push_back(namePart());
      expect(".");
      expect("NONE");
      hint.disposition = CubridIndexDisposition::NoTableIndex;
    } else {
      hint.name = qualifiedName();
      if (hint.name.size() > 2) fail("CUBRID index hint accepts at most one table qualifier");
      if (eat("(")) {
        if (eat("+")) hint.disposition = CubridIndexDisposition::Force;
        else {
          expect("-");
          hint.disposition = CubridIndexDisposition::Ignore;
        }
        expect(")");
      }
    }
    if (eat("KEYLIMIT")) {
      if (hints.mode == CubridIndexMode::AllExcept) fail("CUBRID ALL EXCEPT does not accept KEYLIMIT");
      hint.keyLimit.count = limitExpression();
      hint.keyLimit.syntax = LimitSyntax::LimitOffset;
      // The comma can also start the next index hint.
      if (at(",") && (tokens_[cursor_ + 1].kind == TokenKind::Number ||
                      tokens_[cursor_ + 1].kind == TokenKind::Parameter || at("(", 1))) {
        take();
        hint.keyLimit.offset = hint.keyLimit.count;
        hint.keyLimit.count = limitExpression();
        hint.keyLimit.syntax = LimitSyntax::CommaLimit;
      }
    }
    hint.origin.end = previous().range.end;
    hints.indexes.push_back(std::move(hint));
  } while (eat(","));
  hints.origin.end = previous().range.end;
}

ExprId CubridParser::limitExpression(int precedence, std::size_t nesting) {
  if (depth_ + nesting >= context_.options.limits.nesting)
    fail("CUBRID limit expression nesting exceeds the analysis limit", DiagnosticCode::ResourceLimit);
  const auto begin = current().range.begin;
  ExprId left;
  if (eat("(")) {
    left = limitExpression(0, nesting + 1);
    expect(")");
  } else {
    if (nameToken()) fail("CUBRID SQL limits cannot reference column names", DiagnosticCode::InvalidQueryShape);
    left = limitValue();
  }
  while (true) {
    const auto next = at("+") || at("-") ? 1 : at("*") || at("/") ? 2 : 0;
    if (!next || next < precedence) break;
    const auto operation = take();
    const auto right = limitExpression(next + 1, nesting + 1);
    left = node({ExprKind::Binary, {begin, previous().range.end}, operation.value, {}, {left, right}});
  }
  return left;
}

void CubridParser::limitClause(RowLimit &limit, bool allowOffset) {
  if (!eat("LIMIT")) return;
  limit.count = limitExpression();
  limit.syntax = LimitSyntax::LimitOffset;
  if (!allowOffset) return;
  if (eat(",")) {
    limit.offset = limit.count;
    limit.count = limitExpression();
    limit.syntax = LimitSyntax::CommaLimit;
  } else if (eat("OFFSET")) {
    limit.offset = limitExpression();
  }
}

void CubridParser::orderFilter(Statement &statement) {
  if (statement.orderBy.empty() || !at("FOR") || at("UPDATE", 1)) return;
  expect("FOR");
  statement.cubridOrderFilter = expression();
  requireScalar(statement.cubridOrderFilter);
}

void CubridParser::queryTail(SelectStatement &query) {
  orderFilter(query);
  limitClause(query.limit, true);
  lockingRead(query);
}

void CubridParser::writeStatementTail(Statement &statement) {
  if (statement.kind != StatementKind::Update && statement.kind != StatementKind::Delete) return;
  indexHints(statement);
  if (statement.kind == StatementKind::Update) {
    orderBy(statement);
    orderFilter(statement);
  }
  limitClause(statement.limit, false);
}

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

bool CubridParser::specializedTypeArguments(BasicTypeSpec<QualifiedName> &type) {
  if (!at("(") || type.name.size() != 1 || type.name.front().quoted) return false;
  const auto kind = collectionKind(asciiUpper(context_.ast.identifier(type.name.front().identifier)));
  if (!kind) return false;
  collectionType(type, *kind);
  return true;
}

void CubridParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || type.name.front().quoted || type.structured) return;
  const auto kind = collectionKind(asciiUpper(context_.ast.identifier(type.name.front().identifier)));
  if (!kind) return;
  collectionType(type, *kind);
  type.origin.end = previous().range.end;
}

void CubridParser::collectionType(BasicTypeSpec<QualifiedName> &type, StructuredTypeKind kind) {
  if (depth_ >= std::min<std::size_t>(32, context_.options.limits.nesting))
    fail("CUBRID collection nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Nesting { std::size_t &depth; ~Nesting() { --depth; } } nesting{depth_};
  ++depth_;

  using Type = BasicTypeSpec<QualifiedName>;
  auto domains = std::make_shared<Type::Structured>();
  domains->kind = kind;
  eat("OF");
  // When an element domain follows a chain of prefixes, CUBRID uses the
  // outer collection and the written domain. A final bare collection is itself a domain.
  std::optional<Type> finalCollection;
  while (current().kind == TokenKind::Word) {
    const auto nextKind = collectionKind(asciiUpper(current().value));
    if (!nextKind) break;
    const auto prefix = take();
    eat("OF");
    auto next = std::make_shared<Type::Structured>();
    next->kind = *nextKind;
    finalCollection.emplace();
    finalCollection->name = {{context_.ast.intern(prefix.value), false, prefix.range}};
    finalCollection->structured = std::move(next);
    finalCollection->origin = {prefix.range.begin, previous().range.end};
  }
  const bool parenthesized = eat("(");
  const bool unparenthesizedDomain = nameToken() && !at("DEFAULT") && !at("COMMENT") && !at("CONSTRAINT") &&
      !at("UNIQUE") && !at("CHECK") && !at("PRIMARY") && !at("REFERENCES") && !at("AUTO_INCREMENT") &&
      !at("GENERATED") && !at("AFTER") && !at("FIRST");
  if ((parenthesized && !at(")")) || (!parenthesized && unparenthesizedDomain)) {
    do {
      if (domains->fields.size() >= context_.options.limits.columnsPerQuery)
        fail("CUBRID collection domain count exceeds the column limit", DiagnosticCode::ResourceLimit);
      auto field = typeSpec();
      if (field.structured && isCubridCollection(field.structured->kind) && !field.structured->fields.empty()) {
        context_.report(DiagnosticCode::InvalidQueryShape, field.origin,
                        "a CUBRID collection element domain cannot declare nested element domains");
        throw ParseFailure{};
      }
      domains->fields.push_back(std::move(field));
    } while (parenthesized && eat(","));
  } else if (!parenthesized && finalCollection) {
    domains->fields.push_back(std::move(*finalCollection));
  }
  if (parenthesized) expect(")");
  type.structured = std::move(domains);
}

ExprId CubridParser::dialectPredicate(ExprId left, int minimum) {
  const bool negated = at("NOT") && at("IN", 1);
  const bool membership = (at("IN") && !at("(", 1)) || (negated && !at("(", 2));
  const auto power = precedence(membership ? "IN" : "=");
  if (minimum > power) return 0;
  std::string keyword;
  if (membership) {
    if (negated) take();
    expect("IN");
    keyword = negated ? "NOT IN" : "IN";
  } else {
    for (const auto *op : {"SETEQ", "SETNEQ", "SUBSET", "SUBSETEQ", "SUPERSET", "SUPERSETEQ"})
      if (eat(op)) {
        keyword = op;
        break;
      }
    if (keyword.empty()) return 0;
  }
  const auto begin = context_.ast.expression(left).range.begin;
  const auto right = expression(power + 1);
  requireScalar(right);
  return node({ExprKind::CubridCollectionPredicate, {begin, previous().range.end},
               std::move(keyword), {}, {left, right}});
}

ExprId CubridParser::specializedValue() {
  const auto begin = current().range.begin;
  const auto keyword = current().kind == TokenKind::Word ? asciiUpper(current().value) : std::string{};
  const bool named = keyword == "SET" || keyword == "MULTISET" || keyword == "LIST" || keyword == "SEQUENCE";
  if (named && at("OF", 1)) {
    take();
    fail("CUBRID collection constructors use brace literals or parenthesized queries");
  }
  if (at("{") || (named && (at("{", 1) || at("(", 1)))) {
    if (named) take();
    Expr result{ExprKind::CubridCollection, {begin, begin}, named ? keyword : std::string{}, {}, {}};
    if (eat("(")) {
      if (!queryAhead()) fail("CUBRID collection query constructors require SELECT or VALUES");
      result.query = nestedQuery();
      expect(")");
    } else {
      expect("{");
      if (!at("}"))
        do {
          if (at("}")) fail("expected a collection element after ','");
          const auto element = expression();
          requireScalar(element);
          result.operands.push_back(element);
        } while (eat(","));
      expect("}");
    }
    result.range.end = previous().range.end;
    return node(std::move(result));
  }
  if (at("ROWNUM") && !at("(", 1) && !at(".", 1)) {
    const auto token = take();
    return node({ExprKind::Call, token.range, "KEYWORD", {{context_.ast.intern("ROWNUM"), false, token.range}}, {}});
  }
  const auto member = [&](std::size_t position) -> std::string_view {
    if (cursor_ + position >= tokens_.size()) return {};
    const auto &token = tokens_[cursor_ + position];
    if (token.kind != TokenKind::Word && token.kind != TokenKind::Identifier) return {};
    const auto keyword = asciiUpper(token.value);
    if (keyword == "NEXT_VALUE" || keyword == "NEXTVAL") return "NEXT";
    if (keyword == "CURRENT_VALUE" || keyword == "CURRVAL") return "CURRENT";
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
    if (operation == "NEXT" && eat(",")) {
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
    std::vector<ExprId> limitExpressions;
    if (query.limit) limitExpressions.push_back(query.limit);
    if (query.offset) limitExpressions.push_back(query.offset);
    if (query.cubridIndexHints) {
      const auto &hints = *query.cubridIndexHints;
      for (const auto &hint : hints.indexes) {
        checkStop(c);
        if (hints.mode == CubridIndexMode::AllExcept &&
            (hint.disposition == CubridIndexDisposition::Force || hint.disposition == CubridIndexDisposition::Ignore))
          c.report(DiagnosticCode::InvalidQueryShape, hint.origin,
                   "CUBRID ALL EXCEPT cannot force or ignore an individual index");
        if (hint.keyLimit.count && (hint.disposition == CubridIndexDisposition::NoTableIndex ||
            (hint.disposition == CubridIndexDisposition::Ignore && !hint.keyLimit.offset)))
          c.report(DiagnosticCode::InvalidQueryShape, hint.origin, "CUBRID KEYLIMIT is unavailable for this index hint");
        if (hint.keyLimit.count) limitExpressions.push_back(hint.keyLimit.count);
        if (hint.keyLimit.offset) limitExpressions.push_back(hint.keyLimit.offset);
      }
    }
    if (!limitExpressions.empty())
      containsExpression(c, query, std::move(limitExpressions), [&](const ModelExpression &expression) {
        if (expression.kind == ExprKind::Binary && expression.value == "/" &&
            expression.operands.size() == 2) {
          const auto divisor = expression.operands[1];
          if (const auto number = valueOf(query, divisor); number && number->digits == "0")
            c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(divisor).origin,
                     "CUBRID LIMIT or KEYLIMIT divides by zero");
        }
        return false;
      });
    if (query.limit && query.kind == StatementKind::Select && !query.setOperation && query.tables.empty())
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(query.limit).origin,
               "CUBRID LIMIT requires a table source");
    if (query.limit && usesRowCounter(c, query, query.where, "ROWNUM", "INST_NUM"))
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(query.where).origin,
               "CUBRID LIMIT conflicts with ROWNUM or INST_NUM in WHERE");
    if (query.limit && usesRowCounter(c, query, query.having, "GROUPBY_NUM"))
      c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(query.having).origin,
               "CUBRID LIMIT conflicts with GROUPBY_NUM in HAVING");
    if (query.cubridOrderFilter) {
      const auto &filter = query.expressions.at(query.cubridOrderFilter);
      if (containsExpression(c, query, {query.cubridOrderFilter}, [](const auto &node) { return node.query != 0; }))
        c.report(DiagnosticCode::InvalidQueryShape, filter.origin,
                 "CUBRID ORDER BY FOR cannot contain a subquery");
      if (query.limit && (query.kind != StatementKind::Update || !query.where) &&
          usesRowCounter(c, query, query.cubridOrderFilter, "ORDERBY_NUM"))
        c.report(DiagnosticCode::InvalidQueryShape, filter.origin,
                 "CUBRID LIMIT conflicts with ORDERBY_NUM in ORDER BY FOR");
    }
    if (!query.rowLocks.empty()) {
      const auto features = inspectQueryFeatures(query, c.dialect, c.options.limits.nodes, c.options.shouldStop);
      if (i != root - 1 || query.distinct || !query.groupBy.empty() || !query.groupingSets.empty() ||
          (features && features->aggregate))
        c.report(DiagnosticCode::InvalidQueryShape, query.rowLocks.front().origin,
                 "CUBRID FOR UPDATE requires an outer query without DISTINCT, grouping or aggregates");
    }
    for (const auto &expression : query.expressions) {
      if (expression.kind != ExprKind::SequenceValue) continue;
      if (!expression.operands.empty()) {
        const auto count = expression.operands.front();
        if (const auto number = valueOf(query, count); number && (number->negative || number->digits == "0"))
          c.report(DiagnosticCode::InvalidQueryShape, query.expressions.at(count).origin,
                   "CUBRID SERIAL_NEXT_VALUE requires a positive count");
      }
      if (catalog.cubridSerialPresence(query.context, expression.name) == false)
        c.report(DiagnosticCode::InvalidQueryShape, expression.origin, "CUBRID SERIAL was dropped earlier in this script");
    }
  }
}

} // namespace navidog::sql::compiler
