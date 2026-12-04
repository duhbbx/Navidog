#include "frontends.hpp"
#include "../firebird_context.hpp"
#include "../firebird_session.hpp"
#include "../firebird_temporal.hpp"
#include "../sql_literal.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
#include <algorithm>
#include <charconv>

namespace navidog::sql::compiler {

std::shared_ptr<const FirebirdLiteralCharset> FirebirdParser::literalCharset() {
  if (current().kind != TokenKind::Word || current().value.empty() || current().value.front() != '_' ||
      !validFirebirdCharsetName(std::string_view(current().value).substr(1)) || cursor_ + 1 >= tokens_.size())
    return {};
  const auto next = tokens_[cursor_ + 1].kind;
  if (next != TokenKind::String && next != TokenKind::BinaryLiteral) return {};
  auto token = take();
  return std::make_shared<const FirebirdLiteralCharset>(
      FirebirdLiteralCharset{asciiUpper(std::string_view(token.value).substr(1)), token.range});
}

bool FirebirdParser::sessionStatementAhead() const {
  return (at("SET") && (at("DECFLOAT", 1) || at("TIME", 1))) ||
         (at("ALTER") && at("SESSION", 1));
}

Statement FirebirdParser::sessionStatement() {
  if (featureStatus(context_.dialect, context_.options, SqlFeature::FirebirdSessionManagement) != FeatureStatus::Available)
    fail("Firebird session management requires Firebird 4 or later", DiagnosticCode::UnsupportedVersion);
  Statement statement;
  statement.kind = StatementKind::FirebirdSession;
  auto &setting = statement.firebirdSession.emplace();
  setting.origin.begin = current().range.begin;
  if (eat("ALTER")) {
    expect("SESSION");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"RESET"};
    expect("RESET");
  } else if (at("TIME", 1)) {
    expect("SET");
    expect("TIME");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"ZONE"};
    expect("ZONE");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"LOCAL", "'UTC'"};
    auto &zone = setting.action.emplace<FirebirdTimeZoneSetting>();
    zone.origin = current().range;
    if (!eat("LOCAL")) {
      zone.charset = literalCharset();
      if (current().kind != TokenKind::String && current().kind != TokenKind::BinaryLiteral)
        fail("Firebird SET TIME ZONE expects LOCAL or a zone string");
      auto literal = take();
      zone.origin.end = literal.range.end;
      zone.binary = literal.kind == TokenKind::BinaryLiteral;
      zone.zone = zone.binary ? decodeHexOctets(literal.value) : std::optional{std::move(literal.value)};
      if (!zone.zone) fail("invalid hexadecimal Firebird time zone");
      if (const auto error = firebirdTimeZoneError(*zone.zone); !error.empty()) {
        context_.report(DiagnosticCode::InvalidQueryShape, zone.origin, std::string(error));
        throw ParseFailure{};
      }
    }
  } else {
    expect("SET");
    expect("DECFLOAT");
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"ROUND", "TRAPS TO"};
    if (eat("ROUND")) {
      if (completionNameAhead())
        nameCompletionProbe_->keywords.assign(firebirdDecFloatRoundingNames.begin(), firebirdDecFloatRoundingNames.end());
      const auto word = asciiUpper(current().value);
      const auto next = std::find(firebirdDecFloatRoundingNames.begin(), firebirdDecFloatRoundingNames.end(), word);
      if (current().kind != TokenKind::Word || next == firebirdDecFloatRoundingNames.end())
        fail("expected a Firebird DECFLOAT rounding mode");
      setting.action = static_cast<FirebirdDecFloatRounding>(next - firebirdDecFloatRoundingNames.begin());
      take();
    } else {
      expect("TRAPS");
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"TO"};
      expect("TO");
      auto &traps = setting.action.emplace<FirebirdDecFloatTraps>();
      if (completionNameAhead())
        nameCompletionProbe_->keywords.assign(firebirdDecFloatTrapNames.begin(), firebirdDecFloatTrapNames.end());
      if (current().kind != TokenKind::End && !at(";")) {
        do {
          if (completionNameAhead()) {
            nameCompletionProbe_->keywords.clear();
            for (std::size_t i = 0; i < firebirdDecFloatTrapNames.size(); ++i)
              if (!(traps.mask & firebirdDecFloatTrapBit(i)))
                nameCompletionProbe_->keywords.emplace_back(firebirdDecFloatTrapNames[i]);
          }
          const auto word = asciiUpper(current().value);
          const auto next = std::find(firebirdDecFloatTrapNames.begin(), firebirdDecFloatTrapNames.end(), word);
          if (current().kind != TokenKind::Word || next == firebirdDecFloatTrapNames.end())
            fail("expected a Firebird DECFLOAT trap name");
          traps.mask |= firebirdDecFloatTrapBit(static_cast<std::size_t>(next - firebirdDecFloatTrapNames.begin()));
          take();
        } while (eat(","));
      }
    }
  }
  setting.origin.end = previous().range.end;
  return statement;
}

void FirebirdParser::applyDialectTypeRules(BasicTypeSpec<QualifiedName> &type) {
  if (type.name.size() != 1 || type.name.front().quoted ||
      featureStatus(context_.dialect, context_.options, SqlFeature::FirebirdExtendedTypes) == FeatureStatus::Available)
    return;
  const auto name = asciiUpper(context_.ast.identifier(type.name.front().identifier));
  const auto unavailable = [&](std::string message) {
    context_.report(DiagnosticCode::UnsupportedVersion, type.origin, std::move(message));
    throw ParseFailure{};
  };
  if (name == "FLOAT" && !type.arguments.empty()) {
    type.firebirdLegacyFloatPrecision = true;
    return;
  }
  if (name == "INT128" || name == "DECFLOAT") {
    unavailable(name + " requires Firebird 4 or later");
    return;
  }
  if (name == "TIME" || name == "TIMESTAMP") {
    if (!type.modifiers.empty()) unavailable("explicit time zone type modifiers require Firebird 4 or later");
    return;
  }
  if ((name == "DECIMAL" || name == "NUMERIC" || name == "DEC") && !type.arguments.empty()) {
    auto value = std::string_view(type.arguments.front().value);
    if (!value.empty() && value.front() == '+') value.remove_prefix(1);
    int precision = 0;
    const auto *end = value.data() + value.size();
    const auto parsed = std::from_chars(value.data(), end, precision);
    if (type.arguments.front().kind == TokenKind::Number && parsed.ec == std::errc{} && parsed.ptr == end &&
        precision > 18 && precision <= 38)
      unavailable("precision above 18 requires Firebird 4 or later");
  }
}

bool FirebirdParser::dialectRowSourceAhead() const {
  if (!nameToken()) return false;
  std::size_t end = 1;
  while (at(".", end) && cursor_ + end + 1 < tokens_.size()) {
    const auto &part = tokens_[cursor_ + end + 1];
    if (part.kind != TokenKind::Word && part.kind != TokenKind::Identifier) break;
    end += 2;
  }
  return at("(", end);
}

TableSource FirebirdParser::dialectRowSource() {
  TableSource source;
  auto &procedure = source.firebirdProcedure.emplace();
  procedure.origin.begin = current().range.begin;
  source.name = referencedName(NameCompletionKind::RowFunction);
  if (source.name.size() > 2) fail("Firebird FROM procedure uses procedure or package.procedure");
  expect("(");
  do {
    if (procedure.arguments.size() >= context_.options.limits.columnsPerQuery)
      fail("Firebird procedure argument count exceeds the list limit", DiagnosticCode::ResourceLimit);
    const auto argument = expression();
    requireScalar(argument);
    procedure.arguments.push_back(argument);
  } while (eat(","));
  expect(")");
  procedure.origin.end = previous().range.end;
  source.alias = alias(true);
  source.range = {procedure.origin.begin, previous().range.end};
  return source;
}

ExprId FirebirdParser::specializedValue() {
  if (auto charset = literalCharset()) {
    auto token = take();
    const auto kind = token.kind == TokenKind::BinaryLiteral ? ExprKind::BinaryLiteral : ExprKind::String;
    Expr literal{kind, {charset->origin.begin, token.range.end}, std::move(token.value), {}, {}};
    literal.firebirdLiteralCharset = std::move(charset);
    return node(std::move(literal));
  }
  if (current().kind != TokenKind::Word || at(".", 1)) return 0;
  const auto spelling = asciiUpper(current().value);
  if (spelling == "RDB$ERROR" && at("(", 1)) {
    if (!context_.names.firebirdPsql)
      fail("RDB$ERROR is only available in Firebird PSQL", DiagnosticCode::UnsupportedSyntax);
    const auto function = take();
    expect("(");
    if (completionNameAhead())
      nameCompletionProbe_->keywords = {"GDSCODE", "SQLCODE", "SQLSTATE", "EXCEPTION", "MESSAGE"};
    const auto field = firebirdErrorField(asciiUpper(current().value));
    if (!field || current().kind != TokenKind::Word)
      fail("expected a Firebird RDB$ERROR context field");
    const auto fieldToken = take();
    expect(")");
    return node({ExprKind::Call, {function.range.begin, previous().range.end}, "KEYWORD",
                 {{context_.ast.intern(spelling), false, function.range},
                  {context_.ast.intern(std::string(field->name)), false, fieldToken.range}}, {}});
  }
  if (at("(", 1)) return 0;
  const auto *value = firebirdContextVariable(spelling);
  if (!value || (value->psqlOnly && !context_.names.firebirdPsql) ||
      (value->relationTriggerOnly && !context_.names.firebirdDmlTrigger)) return 0;
  const auto token = take();
  return node({ExprKind::Call, token.range, "KEYWORD",
               {{context_.ast.intern(spelling), false, token.range}}, {}});
}

ExprId FirebirdParser::postfix(ExprId base) {
  if (!at("[")) return base;
  const auto &source = context_.ast.expression(base);
  if (source.kind != ExprKind::Name || previous().value == ")")
    fail("Firebird subscripting requires an array column or variable", DiagnosticCode::InvalidQueryShape);
  take();
  const auto begin = source.range.begin;
  std::vector<ExprId> operands{base};
  do {
    if (operands.size() == 17)
      fail("Firebird arrays support at most 16 subscripts", DiagnosticCode::InvalidQueryShape);
    const auto index = expression();
    requireScalar(index);
    operands.push_back(index);
  } while (eat(","));
  expect("]");
  auto axes = std::string(operands.size() - 1, static_cast<char>(SubscriptKind::Index));
  return node({ExprKind::Subscript, {begin, previous().range.end}, std::move(axes), {}, std::move(operands)});
}

Statement FirebirdParser::callStatement() {
  if (at("CALL")) fail("Firebird uses EXECUTE PROCEDURE", DiagnosticCode::UnsupportedSyntax);
  Statement invocation;
  invocation.kind = StatementKind::Call;
  expect("EXECUTE");
  expect("PROCEDURE");
  invocation.routine = referencedName(NameCompletionKind::Procedure);
  if (invocation.routine.size() > 2)
    fail("Firebird procedure references use procedure or package.procedure", DiagnosticCode::InvalidQueryShape);
  const bool grouped = eat("(");
  if (grouped || (current().kind != TokenKind::End && !at(";"))) {
    std::unordered_set<std::string> named;
    do {
      const auto value = callArgument(invocation.routine, invocation.arguments.size(), named, true);
      requireScalar(value);
      invocation.arguments.push_back(value);
    } while (eat(","));
  }
  if (grouped) expect(")");
  return invocation;
}

Parser::DmlGrammar FirebirdParser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.returning = true;
  grammar.multiValues = false;
  grammar.leadingWith = false;
  grammar.qualifiedAssignment = true;
  return grammar;
}

bool FirebirdParser::nameToken() const {
  return at("FIRST") || at("SKIP") || Parser::nameToken();
}

ExprId FirebirdParser::firstSkipValue() {
  if (!eat("(")) return limitValue();
  const auto value = expression();
  requireScalar(value);
  expect(")");
  return value;
}

bool FirebirdParser::firstSkipBoundAhead() const {
  const auto kind = tokens_.at(cursor_ + 1).kind;
  return at("(", 1) || kind == TokenKind::Number || kind == TokenKind::Parameter;
}

void FirebirdParser::selectBeforeQuantifier(SelectStatement &query) {
  if (completionNameAhead()) nameCompletionProbe_->expressionKeywords = {"FIRST", "SKIP", "DISTINCT"};
  if (at("FIRST") && firstSkipBoundAhead()) {
    take();
    query.limit.count = firstSkipValue();
  }
  if (completionNameAhead() && query.limit.count) nameCompletionProbe_->expressionKeywords = {"SKIP", "DISTINCT"};
  if (at("SKIP") && firstSkipBoundAhead()) {
    take();
    query.limit.offset = firstSkipValue();
  }
  if (query.limit.count || query.limit.offset) query.limit.syntax = LimitSyntax::FirebirdFirstSkip;
}

void FirebirdParser::selectPrefix(SelectStatement &query) {
  // FIRST and SKIP can also be ordinary column names. Parentheses may
  // introduce a call when the row-limit position has already passed.
  if ((at("FIRST") || at("SKIP")) && !at("(", 1) && firstSkipBoundAhead() &&
      (query.distinct || query.limit.syntax == LimitSyntax::FirebirdFirstSkip))
    fail("FIRST and SKIP must precede the Firebird SELECT quantifier");
}

void FirebirdParser::rowsClause(Statement &statement) {
  if (!eat("ROWS")) return;
  const auto begin = previous().range.begin;
  const auto first = expression();
  requireScalar(first);
  statement.limit.syntax = LimitSyntax::FirebirdRows;
  if (!eat("TO")) {
    statement.limit.count = first;
    return;
  }
  const auto last = expression();
  requireScalar(last);
  statement.limit.rowNumberRange = RowNumberRange{first, last, {begin, previous().range.end}};
}

void FirebirdParser::pagination(SelectStatement &query) {
  if (at("LIMIT")) fail("Firebird pagination uses FIRST/SKIP, ROWS or OFFSET/FETCH");
  if (query.limit.syntax != LimitSyntax::None && (at("ROWS") || at("OFFSET") || at("FETCH")))
    fail("FIRST/SKIP cannot be combined with ROWS or OFFSET/FETCH");
  rowsClause(query);
  if (query.limit.syntax == LimitSyntax::FirebirdRows) {
    if (at("OFFSET") || at("FETCH")) fail("ROWS cannot be combined with OFFSET/FETCH");
    return;
  }
  offsetFetch(query, false);
  if (query.limit.withTies) fail("Firebird FETCH only supports ROWS ONLY");
}

void FirebirdParser::beforeWriteReturning(Statement &statement) {
  orderBy(statement);
  rowsClause(statement);
}

Statement FirebirdParser::update() {
  if (!at("OR", 1)) return Parser::update();
  Statement statement;
  statement.kind = StatementKind::Insert;
  auto &upsert = statement.firebirdUpsert.emplace();
  upsert.origin.begin = current().range.begin;
  expect("UPDATE");
  expect("OR");
  expect("INSERT");
  expect("INTO");
  auto &target = statement.target.emplace();
  target.range.begin = current().range.begin;
  target.name = referencedName(NameCompletionKind::Relation);
  if (target.name.size() != 1) fail("Firebird UPDATE OR INSERT expects a local table or view");
  target.range.end = previous().range.end;
  if (at("(")) columnList(statement.columns);
  statement.identityOverride = identityOverrideClause();
  expect("VALUES");
  writeValues(statement, false, false);
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"MATCHING", "ORDER BY", "ROWS", "RETURNING"};
  if (eat("MATCHING")) {
    upsert.matchingOrigin.begin = previous().range.begin;
    expect("(");
    do {
      if (upsert.matching.size() >= context_.options.limits.columnsPerQuery)
        fail("Firebird MATCHING column limit exceeded", DiagnosticCode::ResourceLimit);
      noteTableColumn(target.name);
      upsert.matching.push_back(namePart());
    } while (eat(","));
    expect(")");
    upsert.matchingOrigin.end = previous().range.end;
  }
  beforeWriteReturning(statement);
  returning(statement);
  upsert.origin.end = previous().range.end;
  return statement;
}

std::pair<std::string, int> FirebirdParser::binaryOperator() const {
  if (at("||")) return {"CONCAT", 100};
  return Parser::binaryOperator();
}

} // namespace navidog::sql::compiler
