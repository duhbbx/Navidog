#include "parser.hpp"
#include "local_scope.hpp"
#include "oracle_collection.hpp"
#include "oracle_qualified_iterator.hpp"
#include "sql_literal.hpp"

#include <algorithm>
#include <charconv>

namespace quesail::sql::compiler {
std::shared_ptr<const TableDefinition> oracleIteratorDeclaredRecord(const NameResolutionContext &names,
    const BasicTypeSpec<std::vector<std::string>> &type) {
  if (type.name.empty() || type.name.size() > 2 ||
      type.arrayDimensions || !type.arguments.empty() || !type.modifiers.empty()) return {};
  if (type.anchor == TypeAnchor::RowType && names.oracleIteratorCursors) {
    for (const auto &cursor : *names.oracleIteratorCursors)
      if (!cursor.weak && cursor.name == type.name) return cursor.row;
  }
  if (type.anchor != TypeAnchor::None) return {};
  for (const auto &routine : names.routines)
    if (oracleLocalRoutineMatches(routine, type.name)) return routine.oracleResultRecord;
  return {};
}

void Parser::noteOracleIteratorLocals() {
  if (!completionNameAhead()) return;
  auto &locals = nameCompletionProbe_->oracleIteratorLocals;
  for (auto scope = oracleIteratorScopes_.rbegin(); scope != oracleIteratorScopes_.rend(); ++scope)
    if (std::find(locals.begin(), locals.end(), scope->binding->name) == locals.end())
      locals.push_back(scope->binding->name);
  if (!at(".", 1)) return;
  const auto receiver = canonicalIdentifier(Dialect::Oracle, current().value, current().kind == TokenKind::Identifier);
  const auto scope = std::find_if(oracleIteratorScopes_.rbegin(), oracleIteratorScopes_.rend(),
      [&](const auto &local) { return local.binding->name == receiver; });
  if (scope == oracleIteratorScopes_.rend()) return;
  std::vector<std::string> path;
  for (auto i = cursor_ + 2; i < tokens_.size() && tokens_[i].range.begin < nameCompletionProbe_->offset; i += 2)
    path.push_back(canonicalIdentifier(Dialect::Oracle, tokens_[i].value, tokens_[i].kind == TokenKind::Identifier));
  if (scope->record)
    nameCompletionProbe_->oracleIteratorRecord = path.empty() ? scope->record :
        findProceduralRecordField(scope->record, path.begin(), path.end()).nested;
  else if (scope->query.end > scope->query.begin) {
    nameCompletionProbe_->oracleIteratorQuerySource = scope->query;
    nameCompletionProbe_->oracleIteratorRecordPath = std::move(path);
  }
}

std::uint32_t Parser::oracleIteratorReference(const QualifiedName &name) const {
  if (name.empty()) return 0;
  const auto canonical = canonicalIdentifier(Dialect::Oracle,
      context_.ast.identifier(name.front().identifier), name.front().quoted);
  for (auto binding = oracleIteratorScopes_.rbegin(); binding != oracleIteratorScopes_.rend(); ++binding)
    if (binding->binding->name == canonical) return binding->binding->symbol;
  return 0;
}

ExprId Parser::oracleAssociativeIterator(const RoutineDefinition &definition, bool indexedChoices) {
  const auto start = current().range.begin;
  if (!context_.options.oracleAtLeast(21))
    fail("associative-array iterator choices require Oracle 21c or later", DiagnosticCode::UnsupportedVersion);
  expect("FOR");
  auto iteration = std::make_shared<OracleAssociativeIteration>();
  const auto offer = [&](std::initializer_list<const char *> choices) {
    if (completionNameAhead()) {
      nameCompletionProbe_->keywords.insert(nameCompletionProbe_->keywords.end(), choices.begin(), choices.end());
      nameCompletionProbe_->keywordPunctuation = true;
    }
  };
  const auto iterand = [&] {
    OracleAssociativeIteration::Iterand result;
    const auto binding = namePart();
    result.name = canonicalIdentifier(Dialect::Oracle,
        context_.ast.identifier(binding.identifier), binding.quoted);
    result.origin = binding.range;
    result.symbol = ++nextOracleIteratorSymbol_;
    offer({"MUTABLE", "IMMUTABLE", "IN"});
    if (eat("MUTABLE")) result.writable = true;
    else if (eat("IMMUTABLE")) result.writable = false;
    offer({"IN"});
    if (!at("IN") && !at(",")) {
      auto syntax = lowerTypeSpec(context_, typeSpec());
      if (eat("%")) {
        if (syntax.name.size() > 2 || !syntax.arguments.empty() || !syntax.modifiers.empty() ||
            syntax.arrayDimensions || syntax.intervalType || syntax.lengthSemantics)
          fail("an Oracle %ROWTYPE iterand requires a plain table or cursor name");
        offer({"ROWTYPE"});
        expect("ROWTYPE");
        syntax.anchor = TypeAnchor::RowType;
        syntax.origin.end = previous().range.end;
        if (context_.names.oracleIteratorCursors)
          for (const auto &cursor : *context_.names.oracleIteratorCursors)
            if (cursor.name == syntax.name && cursor.weak) {
              context_.report(DiagnosticCode::InvalidQueryShape, syntax.origin,
                              "a weak Oracle REF CURSOR does not have a %ROWTYPE");
              throw ParseFailure{};
            }
      }
      const auto resolved = resolveDeclaredType(syntax, context_.model.sourceProfile(), TypeUse::Declaration);
      if (!resolved.error.empty()) {
        context_.report(DiagnosticCode::InvalidQueryShape, syntax.origin, resolved.error);
        throw ParseFailure{};
      }
      result.declaredType = std::make_shared<const BasicTypeSpec<std::vector<std::string>>>(std::move(syntax));
    }
    return result;
  };
  iteration->iterand = iterand();
  if (eat(",")) {
    iteration->valueIterand = iterand();
    if (iteration->valueIterand->name == iteration->iterand.name) {
      context_.report(DiagnosticCode::InvalidQueryShape, iteration->valueIterand->origin,
                      "an Oracle iterator cannot declare the same variable twice");
      throw ParseFailure{};
    }
  }
  expect("IN");

  struct RestoreIterandScope {
    decltype(oracleIteratorScopes_) &scopes;
    std::size_t size;
    ~RestoreIterandScope() { scopes.resize(size); }
  } restore{oracleIteratorScopes_, oracleIteratorScopes_.size()};
  const auto enter = [&](const auto &binding) {
    auto record = nameCompletionProbe_ && binding.declaredType ?
        oracleIteratorDeclaredRecord(context_.names, *binding.declaredType) : nullptr;
    oracleIteratorScopes_.push_back({&binding, std::move(record), {}});
  };
  enter(iteration->iterand);
  if (iteration->valueIterand) enter(*iteration->valueIterand);
  std::vector<ExprId> operands;
  const auto append = [&] {
    const auto value = expression();
    requireScalar(value);
    const auto position = operands.size();
    operands.push_back(value);
    return position;
  };
  const auto completionCollection = [&](ExprId expressionId) -> std::shared_ptr<const OracleCollectionBinding> {
    const auto &value = context_.ast.expression(expressionId);
    if (value.name.empty() || (value.kind != ExprKind::Name && value.kind != ExprKind::Call)) return {};
    std::vector<std::string> name;
    for (const auto &part : value.name)
      name.push_back(canonicalIdentifier(Dialect::Oracle, context_.ast.identifier(part.identifier), part.quoted));
    const auto &names = context_.names;
    if (value.kind == ExprKind::Call) {
      const auto routine = std::find_if(names.routines.begin(), names.routines.end(),
          [&](const auto &candidate) { return oracleLocalRoutineMatches(candidate, name); });
      return routine != names.routines.end() ? routine->oracleResultCollection : oracleSystemCollection(name);
    }
    const auto local = [&](const std::vector<std::string> &spelling, bool record) -> const ExternalSymbol * {
      if (names.localScope) return names.localScope->find(spelling, record);
      const auto found = std::find_if(names.locals.begin(), names.locals.end(), [&](const auto &entry) {
        return entry.name == spelling && (!record || entry.record);
      });
      return found != names.locals.end() ? &*found : nullptr;
    };
    if (const auto *value = local(name, false)) return value->oracleCollection;
    for (auto size = std::min<std::size_t>(2, name.size() - 1); size > 0; --size) {
      const auto first = name.begin() + size;
      if (const auto *source = local(std::vector<std::string>(name.begin(), first), true)) {
        const auto field = findProceduralRecordField(source->recordDefinition, first, name.end());
        return field.column ? field.column->oracleCollection : nullptr;
      }
    }
    return {};
  };
  const auto collect = [&](OracleAssociativeIteration::Control &control) {
    if (at("OF", 1)) {
      if (eat("VALUES")) control.source = OracleIteratorSource::Values;
      else if (eat("INDICES")) control.source = OracleIteratorSource::Indices;
      else if (eat("PAIRS")) control.source = OracleIteratorSource::Pairs;
    }
    const bool pairs = control.source == OracleIteratorSource::Pairs;
    if (pairs != bool(iteration->valueIterand))
      fail(pairs ? "PAIRS OF requires an index and a value iterand" :
                   "two iterands require PAIRS OF for each iteration control", DiagnosticCode::InvalidQueryShape);
    if (control.source == OracleIteratorSource::Scalar) return;
    expect("OF");
    if (control.repeat) fail("REPEAT requires a single iteration expression");
    if (control.source != OracleIteratorSource::Values && iteration->iterand.writable.value_or(false)) {
      context_.report(DiagnosticCode::InvalidQueryShape, iteration->iterand.origin,
                      "an Oracle collection index iterand cannot be MUTABLE");
      throw ParseFailure{};
    }
  };
  const auto &cursorContext = context_.names.oracleIteratorCursors;
  const auto cursorAhead = [&]() -> std::shared_ptr<const OracleIteratorCursorBinding> {
    if (!cursorContext) return {};
    const auto identifier = [&](std::size_t offset) {
      if (offset >= tokens_.size()) return std::string{};
      const auto &token = tokens_.at(offset);
      return token.kind == TokenKind::Word || token.kind == TokenKind::Identifier ?
          canonicalIdentifier(Dialect::Oracle, token.value, token.kind == TokenKind::Identifier) : std::string{};
    };
    const auto first = cursor_ + (at("(") ? 1 : 0);
    std::vector<std::string> name{identifier(first)};
    if (name.front().empty()) return {};
    if (at(".", first + 1 - cursor_)) {
      name.push_back(identifier(first + 2));
      if (name.back().empty()) return {};
    } else if (std::any_of(oracleIteratorScopes_.rbegin(), oracleIteratorScopes_.rend(),
                          [&](const auto &scope) { return scope.binding->name == name.front(); })) {
      return {};
    }
    for (const auto &cursor : *cursorContext) {
      checkStop(context_);
      if (cursor.name == name) return {cursorContext, &cursor};
    }
    return {};
  };
  const auto cursorInput = [&](std::shared_ptr<const OracleIteratorCursorBinding> cursor) {
    Expr input;
    input.kind = ExprKind::OracleIteratorCursor;
    input.range.begin = current().range.begin;
    const bool parenthesized = eat("(");
    input.name = qualifiedName();
    if (cursor->variable) {
      input.operands.push_back(node({ExprKind::Name, {input.name.front().range.begin, input.name.back().range.end},
                                     {}, input.name, {}}));
    } else {
      if (parenthesized) fail("an explicit Oracle cursor must be named directly in this iterator", DiagnosticCode::InvalidQueryShape);
      static const std::vector<RoutineFormalParameter> noParameters;
      const auto &formals = cursor->parameters ? *cursor->parameters : noParameters;
      std::vector<bool> assigned(formals.size());
      std::unordered_set<std::string> usedNames;
      if (eat("(") && !eat(")")) {
        do {
          if (completionNameAhead()) {
            auto &site = *nameCompletionProbe_;
            site.oracleIteratorCursorAssociationPresent = at("=>", 1);
            for (std::size_t i = 0; i < formals.size(); ++i)
              if (!assigned[i]) site.oracleIteratorCursorParameters.push_back(formals[i].name);
          }
          const auto position = input.operands.size();
          const auto argument = callArgument(input.name, position, usedNames, false);
          const auto &value = context_.ast.expression(argument);
          auto index = position;
          if (value.kind == ExprKind::NamedArgument) {
            const auto &part = value.name.front();
            const auto name = canonicalIdentifier(Dialect::Oracle, context_.ast.identifier(part.identifier), part.quoted);
            const auto formal = std::find_if(formals.begin(), formals.end(),
                [&](const auto &candidate) { return candidate.name == name; });
            if (formal == formals.end()) {
              context_.report(DiagnosticCode::RoutineArgumentName, part.range, "unknown Oracle cursor parameter: " + name);
              throw ParseFailure{};
            }
            index = static_cast<std::size_t>(formal - formals.begin());
          }
          if (index >= assigned.size() || assigned[index]) {
            context_.report(index >= assigned.size() ? DiagnosticCode::RoutineArgumentCount : DiagnosticCode::RoutineArgumentName,
                            value.range, index >= assigned.size() ? "too many Oracle cursor arguments" :
                                "Oracle cursor parameter is supplied more than once");
            throw ParseFailure{};
          }
          assigned[index] = true;
          input.operands.push_back(argument);
        } while (eat(","));
        expect(")");
      }
      for (std::size_t i = 0; i < formals.size(); ++i)
        if (!assigned[i] && !formals[i].hasDefault) {
          context_.report(DiagnosticCode::RoutineArgumentCount, input.name.back().range,
                          "missing Oracle cursor parameter: " + formals[i].name);
          throw ParseFailure{};
        }
    }
    if (parenthesized) expect(")");
    input.range.end = previous().range.end;
    input.oracleIteratorCursor = std::move(cursor);
    return node(std::move(input));
  };
  do {
    if (iteration->controls.size() >= context_.options.limits.nesting)
      fail("associative array iteration control limit exceeded", DiagnosticCode::ResourceLimit);
    auto &control = iteration->controls.emplace_back();
    if (iteration->valueIterand) offer({"PAIRS OF", "REVERSE"});
    else offer({"REPEAT", "REVERSE", "VALUES OF", "INDICES OF"});
    control.reverse = eat("REVERSE");
    if (control.reverse) {
      if (iteration->valueIterand) offer({"PAIRS OF"});
      else offer({"VALUES OF", "INDICES OF"});
    }
    control.repeat = !at("..", 1) && eat("REPEAT");
    collect(control);
    const bool knownIterandType = iteration->controls.size() > 1 || oracleIteratorScopes_.back().binding->declaredType;
    if (cursorContext && !control.reverse && !control.repeat &&
        (completionNameAhead() || (at("(") && nameCompletionProbe_ &&
         nameCompletionProbe_->offset == tokens_.at(cursor_ + 1).range.begin))) {
      nameCompletionProbe_->oracleIteratorCursors = cursorContext;
      nameCompletionProbe_->oracleIteratorAllowsWeakCursor = knownIterandType && control.source != OracleIteratorSource::Indices;
      nameCompletionProbe_->oracleIteratorAllowsNamedCursor = !at("(");
    }
    if (at("(") && nameCompletionProbe_ && nameCompletionProbe_->offset == tokens_.at(cursor_ + 1).range.begin &&
        control.source != OracleIteratorSource::Indices &&
        (iteration->controls.size() > 1 || oracleIteratorScopes_.back().binding->declaredType)) {
      auto &keywords = nameCompletionProbe_->keywords;
      keywords.push_back("EXECUTE IMMEDIATE");
      nameCompletionProbe_->keywordPunctuation = true;
    }
    const bool dynamicQuery = at("(") && at("EXECUTE", 1);
    const bool inlineQuery = at("(") && (at("SELECT", 1) || at("WITH", 1) || dynamicQuery);
    auto cursor = inlineQuery ? nullptr : cursorAhead();
    if (cursor) {
      if (control.reverse || control.repeat)
        fail("Oracle cursor iteration cannot use REVERSE or REPEAT", DiagnosticCode::InvalidQueryShape);
      if (cursor->weak && control.source == OracleIteratorSource::Indices)
        fail("INDICES OF requires a static row shape for this Oracle cursor source", DiagnosticCode::UnsupportedSyntax);
      if (cursor->weak && !knownIterandType)
        fail("the first weak Oracle REF CURSOR control requires an explicit row or scalar type", DiagnosticCode::InvalidQueryShape);
      if (iteration->controls.size() == 1 && control.source != OracleIteratorSource::Indices &&
          !oracleIteratorScopes_.back().record)
        oracleIteratorScopes_.back().record = cursor->row;
      control.first = operands.size();
      operands.push_back(cursorInput(cursor));
    } else if (inlineQuery) {
      if (control.reverse || control.repeat)
        fail("Oracle cursor iteration cannot use REVERSE or REPEAT", DiagnosticCode::InvalidQueryShape);
      const auto open = take();
      const auto first = current().range.begin;
      Expr input;
      if (dynamicQuery) {
        if (control.source == OracleIteratorSource::Indices)
          fail("INDICES OF requires a static row shape for this Oracle cursor source", DiagnosticCode::UnsupportedSyntax);
        if (iteration->controls.size() == 1 && !oracleIteratorScopes_.back().binding->declaredType)
          fail("the first dynamic Oracle iterator control requires an explicit row or scalar type",
               DiagnosticCode::InvalidQueryShape);
        expect("EXECUTE");
        offer({"IMMEDIATE"});
        expect("IMMEDIATE");
        input.kind = ExprKind::OracleIteratorDynamicQuery;
        input.operands.push_back(expression());
        offer({"USING"});
        if (eat("USING")) do {
          if (input.operands.size() >= context_.options.limits.columnsPerQuery)
            fail("Oracle associative iterator USING limit exceeded", DiagnosticCode::ResourceLimit);
          offer({"IN"});
          eat("IN");
          if (at("OUT")) fail("an Oracle dynamic iterator requires input-only bind arguments", DiagnosticCode::InvalidQueryShape);
          const auto bind = expression();
          if (context_.ast.expression(bind).kind == ExprKind::Null) {
            context_.report(DiagnosticCode::InvalidQueryShape, context_.ast.expression(bind).range,
                            "Oracle USING requires a typed NULL expression or variable");
            throw ParseFailure{};
          }
          input.operands.push_back(bind);
        } while (eat(","));
      } else {
        input.kind = ExprKind::OracleIteratorQuery;
        input.query = nestedQuery();
      }
      const auto last = previous().range.end;
      expect(")");
      input.range = {open.range.begin, previous().range.end};
      control.first = operands.size();
      operands.push_back(node(std::move(input)));
      if (!dynamicQuery && iteration->controls.size() == 1 && control.source != OracleIteratorSource::Indices)
        oracleIteratorScopes_.back().query = {first, last};
    } else {
      control.first = append();
    }
    if (inlineQuery || cursor) {
      if (at("..") || at("BY")) fail("a query iterator source does not have a numeric range");
    } else if (control.source != OracleIteratorSource::Scalar) {
      if (nameCompletionProbe_ && iteration->controls.size() == 1 && control.source != OracleIteratorSource::Indices)
        if (auto &scope = oracleIteratorScopes_.back(); !scope.record)
          if (const auto binding = completionCollection(operands.at(control.first)))
            scope.record = binding->elementRecord;
    } else if (eat("..")) {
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
  } else if (iteration->valueIterand && !completionNameAhead()) {
    fail("PAIRS OF requires INDEX or SEQUENCE when building an associative array", DiagnosticCode::InvalidQueryShape);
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
  const auto isIndex = [](OracleIteratorSource source) {
    return source == OracleIteratorSource::Indices || source == OracleIteratorSource::Pairs;
  };
  const auto iterandType = [&](const auto &binding, bool value) -> SqlType {
    if (binding.declaredType) return resolveDeclaredType(*binding.declaredType, Dialect::Oracle).type;
    const auto &first = iteration.controls.front();
    const auto &input = operand(first.first);
    if (isOracleIteratorQuerySource(input))
      return !value && isIndex(first.source) ? oracleCollectionIntegerIndex() : SqlType{};
    if (first.source == OracleIteratorSource::Scalar) return oracleCollectionIntegerIndex();
    const auto &collection = input.oracleCollectionValue;
    if (!collection) return {};
    return !value && isIndex(first.source) ? collection->index : collection->element;
  };
  const auto primaryType = iterandType(iteration.iterand, false);
  const auto secondaryType = iteration.valueIterand ? iterandType(*iteration.valueIterand, true) : SqlType{};
  const auto &firstControl = iteration.controls.front();
  const auto rowBinding = iteration.valueIterand ? &*iteration.valueIterand : &iteration.iterand;
  const auto declaredRecord = rowBinding->declaredType ?
      oracleIteratorDeclaredRecord(query.context, *rowBinding->declaredType) : nullptr;
  const auto inferredRecord = firstControl.source == OracleIteratorSource::Indices ? nullptr :
      operand(firstControl.first).oracleIteratorRow;
  const auto checkAssignment = [&](const SqlType &target, const SqlType &source, SourceRange origin) {
    const auto temporal = [](TypeFamily family) {
      return family == TypeFamily::Date || family == TypeFamily::Time || family == TypeFamily::Timestamp ||
             family == TypeFamily::Interval;
    };
    if ((numeric(target) && temporal(source.family)) || (temporal(target.family) && numeric(source)))
      compiled.report(DiagnosticCode::InvalidQueryShape, origin,
                      "the Oracle iterand type is incompatible with this iteration control");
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
    const auto &source = operand(control.first);
    if (source.kind == ExprKind::OracleIteratorDynamicQuery || (source.oracleIteratorCursor && source.oracleIteratorCursor->weak)) {
      if (!source.oracleIteratorCursor) {
        const auto &text = query.expressions.at(source.operands.front());
        const auto &type = compiled.model.types.get(text.sqlType);
        if (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null && valueCategory(type) != ValueType::String)
          compiled.report(DiagnosticCode::InvalidQueryShape, text.origin, "dynamic Oracle iterator requires a character SQL value");
      }
      if (isIndex(control.source)) checkAssignment(primaryType, oracleCollectionIntegerIndex(), source.origin);
      if (iteration.association == OracleIteratorAssociation::IterandIndex && (declaredRecord || inferredRecord))
        compiled.report(DiagnosticCode::InvalidQueryShape, rowBinding->origin,
                        "an Oracle record cannot be an associative array index; use INDEX or SEQUENCE");
    } else if (isOracleIteratorQuerySource(source)) {
      if (isIndex(control.source)) checkAssignment(primaryType, oracleCollectionIntegerIndex(), source.origin);
      if (control.source == OracleIteratorSource::Indices) continue;
      const auto &type = iteration.valueIterand ? secondaryType : primaryType;
      if (type.family != TypeFamily::Unknown || type.arrayDimensions)
        compiled.report(DiagnosticCode::InvalidQueryShape, rowBinding->origin,
                        "an Oracle static query iterator requires a record iterand");
      if (iteration.association == OracleIteratorAssociation::IterandIndex)
        compiled.report(DiagnosticCode::InvalidQueryShape, rowBinding->origin,
                        "an Oracle record cannot be an associative array index; use INDEX or SEQUENCE");
      const auto &expected = declaredRecord ? declaredRecord : inferredRecord;
      const auto &actual = source.oracleIteratorRow;
      if (!expected || !actual || expected == actual) continue;
      if (source.oracleIteratorCursor && source.oracleIteratorCursor->recordType && declaredRecord &&
          rowBinding->declaredType->anchor == TypeAnchor::None) {
        compiled.report(DiagnosticCode::InvalidQueryShape, rowBinding->origin,
                        "a strong REF CURSOR iterand must use the cursor's declared record type");
        continue;
      }
      if (expected->arityKnown && actual->arityKnown && expected->columns.size() != actual->columns.size()) {
        compiled.report(DiagnosticCode::InvalidQueryShape, source.origin,
                        "cursor row width does not match the Oracle iterand record");
        continue;
      }
      for (std::size_t i = 0; i < std::min(expected->columns.size(), actual->columns.size()); ++i) {
        checkStop(compiled);
        const auto &target = expected->columns[i];
        const auto &value = actual->columns[i];
        if (!rowBinding->declaredType && !target.name.empty() && !value.name.empty() && target.name != value.name) {
          compiled.report(DiagnosticCode::InvalidQueryShape, source.origin,
                          "implicit Oracle iterand field names must match across query sources");
          break;
        }
        if (target.sqlType && value.sqlType) {
          const auto expectedType = valueCategory(*target.sqlType);
          const auto actualType = valueCategory(*value.sqlType);
          if (expectedType != ValueType::Unknown && actualType != ValueType::Unknown && actualType != ValueType::Null &&
              expectedType != actualType && !(numeric(*target.sqlType) && numeric(*value.sqlType))) {
            compiled.report(DiagnosticCode::InvalidQueryShape, source.origin,
                            "cursor column type is incompatible with the Oracle iterand record: " + target.name);
            break;
          }
          checkAssignment(*target.sqlType, *value.sqlType, source.origin);
        }
      }
    } else if (control.upper) {
      if (primaryType.family != TypeFamily::Unknown && !numeric(primaryType))
        compiled.report(DiagnosticCode::InvalidQueryShape,
                        iteration.iterand.declaredType ? iteration.iterand.declaredType->origin : source.origin,
                        "an Oracle range iterand must have a numeric type");
      if (control.step && oracleIterationStepIsNonPositive(query, choice.operands.at(*control.step), &primaryType))
        compiled.report(DiagnosticCode::InvalidQueryShape, operand(*control.step).origin,
                        "the Oracle iterator step must be positive after conversion to the iterand type");
    } else if (control.source == OracleIteratorSource::Scalar) {
      checkAssignment(primaryType, typeOf(control.first), source.origin);
    } else if (const auto &collection = source.oracleCollectionValue) {
      const auto range = source.origin;
      checkAssignment(primaryType, isIndex(control.source) ? collection->index : collection->element, range);
      if (iteration.valueIterand) checkAssignment(secondaryType, collection->element, range);
      if (control.source == OracleIteratorSource::Values &&
          iteration.association == OracleIteratorAssociation::IterandIndex &&
          (collection->elementRecord || collection->elementCollection))
        compiled.report(DiagnosticCode::InvalidQueryShape, range,
                        "an Oracle record or collection cannot be an associative array index");
    } else if (typeOf(control.first).family != TypeFamily::Unknown) {
      compiled.report(DiagnosticCode::InvalidQueryShape, source.origin,
                      "this Oracle iteration control requires a collection value");
    }
  }
  if (iteration.association == OracleIteratorAssociation::IterandIndex)
    checkIndex(primaryType, iteration.iterand.origin);
  if (iteration.index) checkIndex(typeOf(*iteration.index), operand(*iteration.index).origin);
}

std::vector<Diagnostic> oracleIteratorLiteralDiagnostics(const ModelExpression &text, std::size_t binds,
    std::optional<std::size_t> expectedWidth, const LanguageOptions &options, const CatalogSnapshot *catalog,
    NameResolutionContext names) {
  std::vector<Diagnostic> diagnostics;
  if (text.kind != ExprKind::String) return diagnostics;
  names.clearLocalSymbols();
  names.routines.erase(std::remove_if(names.routines.begin(), names.routines.end(),
      [](const auto &routine) { return routine.proceduralScope != 0; }), names.routines.end());
  names.environment = SemanticEnvironment::Sql;
  auto payloadOptions = options;
  payloadOptions.describeQueryOutput = true;
  payloadOptions.checkEmbeddedSql = false;
  const auto payload = compile(Dialect::Oracle, text.value, payloadOptions, catalog, std::move(names));
  if (!payload->syntaxValid || payload->model.roots.empty()) return diagnostics;
  if (payload->model.roots.size() != 1 || payload->model.front().kind != StatementKind::Select) {
    diagnostics.push_back({DiagnosticCode::InvalidQueryShape, text.origin, "dynamic iterator SQL must return a single row set"});
    return diagnostics;
  }
  const auto placeholders = static_cast<std::size_t>(std::count_if(payload->tokens.begin(), payload->tokens.end(),
      [](const auto &token) { return token.kind == TokenKind::Parameter; }));
  if (placeholders != binds)
    diagnostics.push_back({DiagnosticCode::RoutineArgumentCount, text.origin,
                           "dynamic iterator USING count differs from positional SQL placeholders"});
  if (expectedWidth && payload->queryOutput && payload->queryOutput->arityKnown &&
      payload->queryOutput->columns.size() != *expectedWidth)
    diagnostics.push_back({DiagnosticCode::InvalidQueryShape, text.origin,
                           "dynamic query output width differs from the iterator target width"});
  return diagnostics;
}

std::vector<Diagnostic> oracleAssociativeIteratorLiteralDiagnostics(const Compilation &compiled, const CatalogSnapshot *catalog) {
  std::vector<Diagnostic> diagnostics;
  const auto width = [](const std::shared_ptr<const TableDefinition> &shape) -> std::optional<std::size_t> {
    return shape && shape->arityKnown ? std::optional<std::size_t>(shape->columns.size()) : std::nullopt;
  };
  for (const auto &query : compiled.model.queries) {
    for (const auto &choice : query.expressions) {
      if (compiled.options.shouldStop && compiled.options.shouldStop()) throw CompilationAborted{};
      if (diagnostics.size() >= compiled.options.limits.diagnostics) return diagnostics;
      if (!choice.oracleAssociativeIteration) continue;
      const auto &iterator = *choice.oracleAssociativeIteration;
      const auto input = [&](const auto &control) -> const ModelExpression & {
        return query.expressions.at(choice.operands.at(control.first));
      };
      const auto &binding = iterator.valueIterand ? *iterator.valueIterand : iterator.iterand;
      const auto targetWidth = [&]() -> std::optional<std::size_t> {
        if (binding.declaredType) {
          if (const auto record = oracleIteratorDeclaredRecord(query.context, *binding.declaredType)) return width(record);
          const auto declared = resolveDeclaredType(*binding.declaredType, Dialect::Oracle).type;
          return declared.family != TypeFamily::Unknown && !declared.arrayDimensions ?
              std::optional<std::size_t>(1) : std::nullopt;
        }
        const auto &first = iterator.controls.front();
        const auto &source = input(first);
        if (first.source == OracleIteratorSource::Indices) return 1;
        if (source.oracleIteratorRow) return width(source.oracleIteratorRow);
        if (const auto &collection = source.oracleCollectionValue) {
          if (collection->elementRecord) return width(collection->elementRecord);
          if (!collection->elementCollection && collection->element.family != TypeFamily::Unknown) return 1;
          return {};
        }
        return first.source == OracleIteratorSource::Scalar && !isOracleIteratorQuerySource(source) ?
            std::optional<std::size_t>(1) : std::nullopt;
      };
      for (const auto &control : iterator.controls) {
        const auto &source = input(control);
        if (source.kind != ExprKind::OracleIteratorDynamicQuery) continue;
        const auto &text = query.expressions.at(source.operands.front());
        auto local = oracleIteratorLiteralDiagnostics(text, source.operands.size() - 1, targetWidth(),
                                                      compiled.options, catalog, query.context);
        if (compiled.options.checkEmbeddedSql && local.empty())
          checkSqlLiteral(Dialect::Oracle, compiled.options, compiled.source.text(), text, local, true);
        for (auto &diagnostic : local) {
          if (diagnostics.size() >= compiled.options.limits.diagnostics) return diagnostics;
          diagnostics.push_back(std::move(diagnostic));
        }
      }
    }
  }
  return diagnostics;
}
}
