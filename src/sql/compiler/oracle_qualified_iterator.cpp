#include "parser.hpp"
#include "oracle_collection.hpp"
#include "oracle_qualified_iterator.hpp"

#include <algorithm>
#include <charconv>

namespace navidog::sql::compiler {
void Parser::noteOracleIteratorLocals() {
  if (!completionNameAhead()) return;
  auto &locals = nameCompletionProbe_->oracleIteratorLocals;
  for (auto binding = oracleIteratorScopes_.rbegin(); binding != oracleIteratorScopes_.rend(); ++binding)
    if (std::find(locals.begin(), locals.end(), binding->first) == locals.end())
      locals.push_back(binding->first);
}

std::uint32_t Parser::oracleIteratorReference(const QualifiedName &name) const {
  if (name.size() != 1) return 0;
  const auto canonical = canonicalIdentifier(Dialect::Oracle,
      context_.ast.identifier(name.front().identifier), name.front().quoted);
  for (auto binding = oracleIteratorScopes_.rbegin(); binding != oracleIteratorScopes_.rend(); ++binding)
    if (binding->first == canonical) return binding->second;
  return 0;
}

ExprId Parser::oracleAssociativeIterator(const RoutineDefinition &definition, bool indexedChoices) {
  const auto start = current().range.begin;
  if (!context_.options.oracleAtLeast(21))
    fail("associative-array iterator choices require Oracle 21c or later", DiagnosticCode::UnsupportedVersion);
  expect("FOR");
  auto iteration = std::make_shared<OracleAssociativeIteration>();
  const auto binding = namePart();
  iteration->name = canonicalIdentifier(Dialect::Oracle,
      context_.ast.identifier(binding.identifier), binding.quoted);
  iteration->nameOrigin = binding.range;
  iteration->symbol = ++nextOracleIteratorSymbol_;
  if (eat("MUTABLE")) iteration->mutableIterand = true;
  else if (eat("IMMUTABLE")) iteration->mutableIterand = false;

  const auto offer = [&](std::initializer_list<const char *> choices) {
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), choices.begin(), choices.end());
      nameCompletionProbe_->keywordPunctuation = true;
    }
  };
  offer({"IN"});
  if (!at("IN")) {
    auto syntax = lowerTypeSpec(context_, typeSpec());
    const auto resolved = resolveDeclaredType(syntax, context_.model.sourceProfile(), TypeUse::Declaration);
    if (!resolved.error.empty()) {
      context_.report(DiagnosticCode::InvalidQueryShape, syntax.origin, resolved.error);
      throw ParseFailure{};
    }
    iteration->declaredType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(syntax));
  }
  expect("IN");

  struct RestoreIterandScope {
    decltype(oracleIteratorScopes_) &scopes;
    std::size_t size;
    ~RestoreIterandScope() { scopes.resize(size); }
  } restore{oracleIteratorScopes_, oracleIteratorScopes_.size()};
  oracleIteratorScopes_.emplace_back(iteration->name, iteration->symbol);
  std::vector<ExprId> operands;
  const auto append = [&] {
    const auto value = expression();
    requireScalar(value);
    const auto position = operands.size();
    operands.push_back(value);
    return position;
  };
  do {
    if (iteration->controls.size() >= context_.options.limits.nesting)
      fail("associative array iteration control limit exceeded", DiagnosticCode::ResourceLimit);
    auto &control = iteration->controls.emplace_back();
    control.reverse = eat("REVERSE");
    control.repeat = !at("..", 1) && eat("REPEAT");
    if (((at("VALUES") || at("INDICES") || at("PAIRS")) && at("OF", 1)) ||
        (at("(") && (at("SELECT", 1) || at("WITH", 1) || at("EXECUTE", 1))))
      fail("collection and cursor iterator sources require collection-aware qualified expressions",
           DiagnosticCode::UnsupportedSyntax);
    control.first = append();
    if (eat("..")) {
      if (control.repeat) fail("REPEAT requires a single iteration expression");
      control.upper = append();
      offer({"BY"});
      if (eat("BY")) control.step = append();
    } else if (control.reverse) {
      fail("REVERSE requires a range or a reversible collection", DiagnosticCode::InvalidQueryShape);
    }
    offer({"WHILE", "WHEN", "INDEX", "SEQUENCE", "=>"});
    if (eat("WHILE")) control.stoppingPredicate = append();
    offer({"WHEN", "INDEX", "SEQUENCE", "=>"});
    if (eat("WHEN")) control.filter = append();
    offer({"INDEX", "SEQUENCE", "=>"});
  } while (eat(","));

  if (eat("INDEX")) {
    iteration->association = OracleIteratorAssociation::ExplicitIndex;
    iteration->index = append();
  } else if (eat("SEQUENCE")) {
    iteration->association = OracleIteratorAssociation::Sequence;
    if (indexedChoices)
      fail("sequence choices cannot follow indexed choices", DiagnosticCode::InvalidQueryShape);
    if (definition.oracleAssociativeIndex && valueCategory(*definition.oracleAssociativeIndex) == ValueType::String)
      fail("SEQUENCE requires an integer-indexed associative array", DiagnosticCode::InvalidQueryShape);
  }
  offer({"=>"});
  expect("=>");
  append();
  Expr result{ExprKind::OracleAssociativeIterator, {start, previous().range.end}, {}, {}, std::move(operands)};
  result.oracleAssociativeIteration = std::move(iteration);
  return node(std::move(result));
}

bool oracleIterationStepIsNonPositive(const ModelStatement &query, ExprId id, const SqlType *type) {
  bool negative = false;
  while (id) {
    const auto &expression = query.expressions.at(id);
    if (expression.kind != ExprKind::Unary || expression.operands.size() != 1 ||
        (expression.value != "+" && expression.value != "-"))
      break;
    negative ^= expression.value == "-";
    id = expression.operands.front();
  }
  const auto &literal = query.expressions.at(id);
  if (literal.kind == ExprKind::Null) return true;
  if (literal.kind != ExprKind::Number) return false;
  std::string_view spelling = literal.value;
  const auto exponentAt = spelling.find_first_of("eE");
  const auto mantissa = spelling.substr(0, exponentAt);
  const auto decimalAt = mantissa.find('.');
  const auto digitsBefore = decimalAt == std::string_view::npos ? mantissa.size() : decimalAt;
  std::size_t leadingZeros = 0;
  char firstDigit = 0;
  for (const char ch : mantissa) {
    if (ch == '.') continue;
    if (ch < '0' || ch > '9') return false;
    if (ch != '0') {
      firstDigit = ch;
      break;
    }
    ++leadingZeros;
  }
  if (negative || !firstDigit) return true;
  if (!type) return false;
  int scale;
  if (type->family == TypeFamily::Integer) scale = 0;
  else if (type->family == TypeFamily::Decimal && type->precision && type->scale) scale = *type->scale;
  else return false;
  int exponent = 0;
  if (exponentAt != std::string_view::npos) {
    spelling.remove_prefix(exponentAt + 1);
    if (!spelling.empty() && spelling.front() == '+') spelling.remove_prefix(1);
    const auto last = spelling.data() + spelling.size();
    const auto parsed = std::from_chars(spelling.data(), last, exponent);
    if (parsed.ec != std::errc{} || parsed.ptr != last) return false;
  }
  const auto firstPower = static_cast<std::int64_t>(digitsBefore) - static_cast<std::int64_t>(leadingZeros) - 1 + exponent;
  const auto halfUnitPower = -static_cast<std::int64_t>(scale) - 1;
  return firstPower < halfUnitPower || (firstPower == halfUnitPower && firstDigit < '5');
}

void validateOracleAssociativeIteration(Compilation &compiled, const ModelStatement &query,
                                        const ModelExpression &choice, const SqlType *indexType) {
  const auto &iteration = *choice.oracleAssociativeIteration;
  SqlType numericIterand;
  numericIterand.family = TypeFamily::Integer;
  numericIterand.bits = 32;
  const auto declared = iteration.declaredType ?
      resolveDeclaredType(*iteration.declaredType, Dialect::Oracle).type : numericIterand;
  const auto operand = [&](std::size_t offset) -> const ModelExpression & {
    return query.expressions.at(choice.operands.at(offset));
  };
  const auto typeOf = [&](std::size_t offset) -> const SqlType & {
    return compiled.model.types.get(operand(offset).sqlType);
  };
  const auto numeric = [](const SqlType &type) {
    const auto category = valueCategory(type);
    return category == ValueType::Integer || category == ValueType::Decimal;
  };
  const auto checkPredicate = [&](std::optional<std::size_t> offset) {
    if (!offset) return;
    const auto &type = typeOf(*offset);
    if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null && type.family != TypeFamily::Boolean)
      compiled.report(DiagnosticCode::InvalidQueryShape, operand(*offset).origin,
                      "an Oracle iterator predicate must have Boolean type");
  };
  const auto checkIndex = [&](const SqlType &type, SourceRange origin) {
    if (indexType && incompatibleOracleCollectionKey(*indexType, type))
      compiled.report(DiagnosticCode::InvalidQueryShape, origin,
                      "iterator index is incompatible with the Oracle collection index type");
  };
  for (const auto &control : iteration.controls) {
    checkStop(compiled);
    checkPredicate(control.stoppingPredicate);
    checkPredicate(control.filter);
    if (control.upper) {
      if (iteration.declaredType && declared.family != TypeFamily::Unknown && !numeric(declared))
        compiled.report(DiagnosticCode::InvalidQueryShape, iteration.declaredType->origin,
                        "an Oracle range iterand must have a numeric type");
      if (control.step && oracleIterationStepIsNonPositive(query, choice.operands.at(*control.step), &declared))
        compiled.report(DiagnosticCode::InvalidQueryShape, operand(*control.step).origin,
                        "the Oracle iterator step must be positive after conversion to the iterand type");
    }
    if (iteration.association == OracleIteratorAssociation::IterandIndex) {
      const auto &type = iteration.declaredType || control.upper ? declared : typeOf(control.first);
      checkIndex(type, iteration.nameOrigin);
    }
  }
  if (iteration.index) checkIndex(typeOf(*iteration.index), operand(*iteration.index).origin);
}
}
