#include "frontends.hpp"
#include "../db2_registers.hpp"
#include "../conversion_internal.hpp"
#include <algorithm>
#include <charconv>

namespace quesail::sql::compiler {

std::string_view db2IsolationName(Db2Isolation isolation) {
  switch (isolation) {
  case Db2Isolation::UncommittedRead: return "UR";
  case Db2Isolation::CursorStability: return "CS";
  case Db2Isolation::ReadStability: return "RS";
  case Db2Isolation::RepeatableRead: return "RR";
  }
  return {};
}

std::string_view db2KeepLocksName(Db2KeepLocks locks) {
  switch (locks) {
  case Db2KeepLocks::Share: return "SHARE";
  case Db2KeepLocks::Update: return "UPDATE";
  case Db2KeepLocks::Exclusive: return "EXCLUSIVE";
  }
  return {};
}

std::optional<ExprId> Parser::readDb2Register() {
  if (current().kind != TokenKind::Word || at(".", 1)) return {};
  const auto start = current().range.begin;
  const Db2Register *reg = nullptr;
  if (eat("CURRENT")) {
    if (completionNameAhead()) {
      auto &choices = nameCompletionProbe_->keywords;
      choices.clear();
      for (const auto &entry : db2Registers)
        if (entry.name.substr(0, 8) == "CURRENT ") choices.emplace_back(entry.name.substr(8));
      choices.insert(choices.end(), {"SQLID", "FUNCTION PATH"});
    }
    if (eat("FUNCTION")) {
      expect("PATH");
      reg = db2SpecialRegister("CURRENT PATH");
    } else if (eat("PACKAGE")) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"PATH"};
      expect("PATH");
      reg = db2SpecialRegister("CURRENT PACKAGE PATH");
    } else if (eat("LOCK")) {
      if (completionNameAhead()) nameCompletionProbe_->keywords = {"TIMEOUT"};
      expect("TIMEOUT");
      reg = db2SpecialRegister("CURRENT LOCK TIMEOUT");
    } else {
      if (current().kind == TokenKind::Word)
        reg = db2SpecialRegister("CURRENT " + asciiUpper(current().value));
      if (!reg) fail("unknown Db2 CURRENT special register", DiagnosticCode::UnsupportedSyntax);
      take();
    }
  } else {
    reg = db2SpecialRegister(asciiUpper(current().value));
    if (!reg) return {};
    take();
  }
  std::vector<ExprId> operands;
  if (at("(")) {
    if (reg->type != TypeFamily::Timestamp)
      fail("this Db2 special register does not take an argument");
    take();
    const auto &token = current();
    int precision = -1;
    const auto end = token.value.data() + token.value.size();
    const auto parsed = std::from_chars(token.value.data(), end, precision);
    if (token.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end ||
        precision < 0 || precision > 12)
      fail("Db2 CURRENT TIMESTAMP precision must be an integer from 0 to 12", DiagnosticCode::InvalidQueryShape);
    const auto number = take();
    operands.push_back(node({ExprKind::Number, number.range, std::to_string(precision), {}, {}}));
    expect(")");
  }
  return node({ExprKind::Db2SpecialRegister, {start, previous().range.end}, std::string(reg->name), {}, std::move(operands)});
}

Parser::DmlGrammar Db2Parser::dmlGrammar() const {
  DmlGrammar grammar;
  grammar.defaultValues = false;
  grammar.leadingWith = false;
  grammar.naturalUsing = false;
  return grammar;
}

bool Db2Parser::nameToken() const {
  return !(at("OPTIMIZE") && at("FOR", 1)) && Parser::nameToken();
}

std::optional<Db2BusinessPortion> Parser::db2WritePortion() {
  if (context_.dialect != Dialect::Db2 || context_.options.extension != SqlExtension::None) return {};
  const auto offer = [&](std::string_view keyword) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.emplace_back(keyword);
  };
  if (!at("FOR")) {
    offer("FOR PORTION OF BUSINESS_TIME");
    return {};
  }
  Db2BusinessPortion portion;
  portion.origin.begin = take().range.begin;
  offer("PORTION OF BUSINESS_TIME");
  expect("PORTION");
  offer("OF BUSINESS_TIME");
  expect("OF");
  offer("BUSINESS_TIME");
  expect("BUSINESS_TIME");
  offer("FROM");
  expect("FROM");
  portion.from = expression();
  requireScalar(portion.from);
  offer("TO");
  expect("TO");
  portion.to = expression();
  requireScalar(portion.to);
  portion.origin.end = previous().range.end;
  return portion;
}

bool Db2Parser::customTableElement(DdlSyntax &ddl) {
  if (context_.options.extension != SqlExtension::None) return false;
  if (completionNameAhead() && !ddl.db2BusinessPeriod)
    nameCompletionProbe_->keywords.emplace_back("PERIOD BUSINESS_TIME");
  if (!at("PERIOD") || (!at("BUSINESS_TIME", 1) && !at("SYSTEM_TIME", 1))) return false;
  const auto begin = take().range.begin;
  if (!eat("BUSINESS_TIME"))
    fail("Db2 system-period table definitions are unavailable in this parser profile", DiagnosticCode::UnsupportedSyntax);
  if (ddl.db2BusinessPeriod) fail("a Db2 table can only declare one BUSINESS_TIME period");
  expect("(");
  auto start = namePart();
  expect(",");
  auto end = namePart();
  expect(")");
  ddl.db2BusinessPeriod = BasicDb2BusinessPeriod<NamePart>{start, end, {begin, previous().range.end}};
  return true;
}

void validateDb2BusinessPeriod(Compilation &c, const DdlSyntax &syntax, const ModelDdl &ddl) {
  const auto &period = *ddl.db2BusinessPeriod;
  const auto &source = *syntax.db2BusinessPeriod;
  if (period.start == period.end)
    c.report(DiagnosticCode::DuplicateAlias, source.end.range, "Db2 BUSINESS_TIME requires two distinct columns");
  const auto check = [&](const std::string &name, SourceRange origin) {
    const auto position = std::find_if(ddl.definitions.begin(), ddl.definitions.end(), [&](const auto &column) {
      return column.name == name;
    });
    if (position == ddl.definitions.end()) {
      c.report(DiagnosticCode::UnknownColumn, origin, "Db2 BUSINESS_TIME column was not declared: " + name);
      return SqlType{};
    }
    const auto type = resolveDeclaredType(position->type, c.dialect, TypeUse::Declaration).type;
    if ((type.family != TypeFamily::Date && type.family != TypeFamily::Timestamp) ||
        (type.family == TypeFamily::Timestamp && type.precision && *type.precision > 12) ||
        position->type.arrayDimensions || position->nullable != false || position->generated ||
        position->identity != IdentityKind::None)
      c.report(DiagnosticCode::InvalidQueryShape, origin, "Db2 BUSINESS_TIME needs a non-generated DATE or TIMESTAMP(0–12) NOT NULL column");
    return type;
  };
  const auto start = check(period.start, source.start.range);
  const auto end = check(period.end, source.end.range);
  if (start.family != TypeFamily::Unknown && end.family != TypeFamily::Unknown &&
      (start.family != end.family ||
       (start.family == TypeFamily::Timestamp && start.precision.value_or(6) != end.precision.value_or(6))))
    c.report(DiagnosticCode::InvalidQueryShape, source.end.range, "Db2 BUSINESS_TIME columns must have matching datetime types");
  for (const auto &column : ddl.definitions)
    if (column.name == "BUSINESS_TIME")
      c.report(DiagnosticCode::DuplicateAlias, column.origin, "Db2 table column conflicts with its BUSINESS_TIME period");
  for (const auto &constraint : ddl.constraints)
    if (constraint.name == "DB2_GENERATED_CHECK_CONSTRAINT_FOR_BUSINESS_TIME")
      c.report(DiagnosticCode::DuplicateAlias, constraint.origin, "Db2 BUSINESS_TIME implicit check constraint name is reserved");
}

void validateDb2BusinessPortion(Compilation &c, const ModelStatement &query,
                              const Db2BusinessPortion &portion, const std::vector<Assignment> &assignments) {
  if (query.target && query.target->definition && query.target->definition->db2BusinessPeriodKnown) {
    const auto &period = query.target->definition->db2BusinessPeriod;
    if (!period)
      c.report(DiagnosticCode::InvalidQueryShape, portion.origin, "Db2 period write requires the target to have BUSINESS_TIME");
    else
      for (const auto &assignment : assignments)
        for (const auto id : assignment.targets) {
          const auto &target = query.expressions.at(id);
          if (!target.name.empty() && (target.name.back() == period->start || target.name.back() == period->end))
            c.report(DiagnosticCode::InvalidQueryShape, target.origin, "Db2 period writes cannot assign BUSINESS_TIME boundary columns");
        }
  }
  for (const auto bound : {portion.from, portion.to}) {
    std::vector<ExprId> pending{bound};
    while (!pending.empty()) {
      checkStop(c);
      const auto &value = query.expressions.at(pending.back());
      pending.pop_back();
      if (value.binding || value.rowBinding || value.query || value.kind == ExprKind::Star ||
          value.kind == ExprKind::Window || value.routineKind == RoutineKind::Aggregate ||
          value.routineKind == RoutineKind::Window || value.routineVolatility == FunctionVolatility::Volatile) {
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Db2 BUSINESS_TIME bounds require row-independent datetime expressions");
        break;
      }
      pending.insert(pending.end(), value.operands.begin(), value.operands.end());
    }
  }
}

void validateDb2BusinessPortionTypes(Compilation &c) {
  const auto validate = [&](const ModelStatement &query, const std::optional<Db2BusinessPortion> &portion) {
    if (!portion) return;
    for (const auto id : {portion->from, portion->to}) {
      const auto &value = query.expressions.at(id);
      const auto &type = c.model.types.get(value.sqlType);
      if (type.arrayDimensions || type.structured ||
          (type.family != TypeFamily::Unknown && type.family != TypeFamily::Null &&
           type.family != TypeFamily::Date && type.family != TypeFamily::Timestamp &&
           type.family != TypeFamily::String && type.family != TypeFamily::Character &&
           type.family != TypeFamily::VarCharacter))
        c.report(DiagnosticCode::InvalidQueryShape, value.origin, "Db2 BUSINESS_TIME bound must be a date, timestamp or datetime string");
    }
  };
  for (const auto &query : c.model.queries) {
    checkStop(c);
    validate(query, query.db2BusinessPortion);
    for (const auto &branch : query.mergeClauses) validate(query, branch.db2BusinessPortion);
  }
}

bool Db2Parser::sessionStatementAhead() const {
  if (!at("SET")) return false;
  const auto keyword = at("CURRENT", 1) ? 2u : 1u;
  return at("SCHEMA", keyword) || at("ISOLATION", keyword) || at("PATH", keyword) ||
      (at("LOCK", keyword) && (at("TIMEOUT", keyword + 1) || at("MODE", keyword + 1))) ||
      (keyword == 1 && at("CURRENT_PATH", keyword)) || (keyword == 2 && at("SQLID", keyword));
}

Statement Db2Parser::sessionStatement() {
  expect("SET");
  if (eat("CURRENT_PATH")) return setPath();
  eat("CURRENT");
  if (eat("PATH")) return setPath();
  if (eat("ISOLATION")) return setIsolation();
  if (eat("LOCK")) return setLockTimeout();
  if (!eat("SCHEMA")) expect("SQLID");
  eat("=");
  if (completionNameAhead()) nameCompletionProbe_->db2SchemaValue = true;
  auto target = std::make_shared<Db2SchemaSetting>();
  target->origin = current().range;
  const auto word = asciiUpper(current().value);
  const bool ibmi = isDb2ForI(context_.options.extension);
  if (ibmi && eat("DEFAULT")) {
    target->kind = Db2SchemaValueKind::Default;
    target->value = context_.options.extension == SqlExtension::Db2ForISystem ? "*LIBL" : "USER";
  } else if (ibmi && at("CURRENT") && at("USER", 1)) {
    take();
    target->origin.end = take().range.end;
    target->kind = Db2SchemaValueKind::Authorization;
    target->value = "CURRENT_USER";
  } else if (current().kind == TokenKind::Word && db2SchemaAuthorization(word)) {
    target->kind = Db2SchemaValueKind::Authorization;
    target->value = word;
    take();
  } else if (current().kind == TokenKind::String || current().kind == TokenKind::Parameter) {
    const auto token = take();
    target->kind = token.kind == TokenKind::String ? Db2SchemaValueKind::String : Db2SchemaValueKind::HostVariable;
    target->value = token.value;
  } else {
    const auto name = namePart();
    target->value = canonicalIdentifier(context_.dialect, context_.ast.identifier(name.identifier), name.quoted);
  }
  if (target->kind != Db2SchemaValueKind::HostVariable && !db2SchemaValueFits(target->value))
    context_.report(DiagnosticCode::InvalidQueryShape, target->origin, "Db2 schema names must occupy 1 to 128 bytes");
  Statement statement;
  statement.kind = StatementKind::Db2SetSchema;
  statement.db2Schema = std::move(target);
  return statement;
}

Statement Db2Parser::setPath() {
  eat("=");
  auto setting = std::make_shared<Db2PathSetting>();
  setting->origin.begin = current().range.begin;
  const auto offer = [&](std::initializer_list<const char *> words, bool schema = false) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->keywords.assign(words.begin(), words.end());
    nameCompletionProbe_->keywordPunctuation = true;
    nameCompletionProbe_->db2PathValue = schema;
  };
  do {
    syntaxNode();
    offer({"SYSTEM PATH", "CURRENT PATH", "CURRENT PACKAGE PATH", "USER"}, true);
    Db2PathTerm term;
    term.origin.begin = current().range.begin;
    if (eat("SYSTEM")) {
      offer({"PATH"});
      expect("PATH");
      term.kind = Db2PathTermKind::SystemPath;
    } else if (eat("CURRENT_PATH")) {
      term.kind = Db2PathTermKind::CurrentPath;
    } else if (eat("CURRENT")) {
      offer({"PATH", "PACKAGE PATH"});
      const bool package = eat("PACKAGE");
      if (package) offer({"PATH"});
      expect("PATH");
      term.kind = package ? Db2PathTermKind::PackagePath : Db2PathTermKind::CurrentPath;
    } else if (eat("USER")) {
      term.kind = Db2PathTermKind::User;
    } else if (current().kind == TokenKind::Parameter || current().kind == TokenKind::String) {
      auto token = take();
      term.kind = token.kind == TokenKind::Parameter ? Db2PathTermKind::HostVariable : Db2PathTermKind::String;
      term.value = std::move(token.value);
      if (term.kind == Db2PathTermKind::HostVariable && !db2SchemaHostVariable(term.value))
        fail("expected a Db2 path host variable");
    } else {
      const auto part = namePart();
      term.value = canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted);
    }
    term.origin.end = previous().range.end;
    setting->terms.push_back(std::move(term));
  } while (eat(","));
  setting->origin.end = previous().range.end;
  Statement result;
  result.kind = StatementKind::Db2SetPath;
  result.db2SetPath = std::move(setting);
  return result;
}

std::optional<Db2Isolation> Db2Parser::isolationLevel() {
  constexpr Db2Isolation levels[] = {Db2Isolation::UncommittedRead, Db2Isolation::CursorStability,
                                    Db2Isolation::ReadStability, Db2Isolation::RepeatableRead};
  for (const auto level : levels)
    if (eat(db2IsolationName(level))) return level;
  return {};
}

Statement Db2Parser::setIsolation() {
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead())
      nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  if (!eat("=")) eat("TO");
  const auto begin = current().range.begin;
  offer({"UR", "CS", "RS", "RR", "RESET", "DIRTY READ", "READ UNCOMMITTED",
         "READ COMMITTED", "CURSOR STABILITY", "REPEATABLE READ", "SERIALIZABLE"});
  auto level = isolationLevel();
  if (!level && !eat("RESET")) {
    if (eat("DIRTY")) {
      offer({"READ"});
      expect("READ");
      level = Db2Isolation::UncommittedRead;
    } else if (eat("READ")) {
      offer({"COMMITTED", "UNCOMMITTED"});
      if (eat("COMMITTED")) level = Db2Isolation::CursorStability;
      else {
        expect("UNCOMMITTED");
        level = Db2Isolation::UncommittedRead;
      }
    } else if (eat("CURSOR")) {
      offer({"STABILITY"});
      expect("STABILITY");
      level = Db2Isolation::CursorStability;
    } else if (eat("REPEATABLE")) {
      offer({"READ"});
      expect("READ");
      level = Db2Isolation::RepeatableRead;
    } else if (eat("SERIALIZABLE")) {
      level = Db2Isolation::RepeatableRead;
    } else {
      fail("expected a Db2 isolation level or RESET");
    }
  }
  Statement result;
  result.kind = StatementKind::Db2SetIsolation;
  result.db2SetIsolation = Db2IsolationSetting{level, {begin, previous().range.end}};
  return result;
}

Statement Db2Parser::setLockTimeout() {
  if (!eat("TIMEOUT")) expect("MODE");
  if (!eat("=")) eat("TO");
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead()) nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  offer({"WAIT", "NOT WAIT", "NULL"});
  Db2LockTimeoutSetting setting;
  setting.origin.begin = current().range.begin;
  if (eat("NOT")) {
    offer({"WAIT"});
    expect("WAIT");
    setting.seconds = 0;
  } else if (!eat("NULL")) {
    const bool wait = eat("WAIT");
    if (current().kind == TokenKind::Number || at("+") || at("-")) {
      const bool negative = eat("-");
      if (!negative) eat("+");
      const auto &token = current();
      int seconds = 0;
      const auto last = token.value.data() + token.value.size();
      const auto number = std::from_chars(token.value.data(), last, seconds);
      if (token.kind != TokenKind::Number || number.ec != std::errc{} || number.ptr != last ||
          seconds > (negative ? 1 : 32767))
        fail("Db2 lock timeout must be an integer from -1 through 32767", DiagnosticCode::InvalidQueryShape);
      take();
      setting.seconds = negative ? -seconds : seconds;
    } else if (wait) {
      setting.seconds = -1;
    } else if (current().kind == TokenKind::Parameter && db2SchemaHostVariable(current().value)) {
      setting.hostVariable = take().value;
    } else {
      fail("expected WAIT, NOT WAIT, NULL, a timeout in seconds, or a Db2 host variable");
    }
  }
  setting.origin.end = previous().range.end;
  Statement result;
  result.kind = StatementKind::Db2SetLockTimeout;
  result.db2SetLockTimeout = std::move(setting);
  return result;
}

Statement Db2Parser::dialectExplain() {
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead())
      for (const auto *word : words) nameCompletionProbe_->keywords.emplace_back(word);
  };
  Db2Explain explain;
  explain.origin.begin = current().range.begin;
  expect("EXPLAIN");
  offer({"ALL", "PLAN", "PLAN SELECTION"});
  if (eat("ALL")) explain.plan = Db2ExplainPlan::All;
  else {
    expect("PLAN");
    offer({"SELECTION"});
    explain.plan = eat("SELECTION") ? Db2ExplainPlan::Selection : Db2ExplainPlan::Plan;
  }
  offer({"FOR", "FOR SNAPSHOT", "WITH SNAPSHOT", "WITH REOPT ONCE", "SET QUERYNO", "SET QUERYTAG"});
  if (at("FOR") && at("SNAPSHOT", 1)) {
    take();
    take();
    explain.snapshot = Db2ExplainSnapshot::Only;
  } else if (at("WITH") && at("SNAPSHOT", 1)) {
    take();
    take();
    explain.snapshot = Db2ExplainSnapshot::Include;
  }
  if (eat("WITH")) {
    if (explain.snapshot == Db2ExplainSnapshot::None) offer({"SNAPSHOT"});
    offer({"REOPT ONCE"});
    expect("REOPT");
    offer({"ONCE"});
    expect("ONCE");
    explain.reoptOnce = true;
  }
  offer({"SET QUERYNO", "SET QUERYTAG", "FOR"});
  if (at("SET") && at("QUERYNO", 1)) {
    take();
    take();
    expect("=");
    eat("+");
    const auto &token = current();
    std::int32_t number = 0;
    const auto last = token.value.data() + token.value.size();
    const auto parsed = std::from_chars(token.value.data(), last, number);
    if (token.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != last || number <= 0)
      fail("Db2 EXPLAIN QUERYNO requires a positive 32-bit integer", DiagnosticCode::InvalidQueryShape);
    take();
    explain.queryNumber = static_cast<std::uint32_t>(number);
  }
  offer({"SET QUERYTAG", "FOR"});
  if (eat("SET")) {
    if (!explain.queryNumber) offer({"QUERYNO"});
    offer({"QUERYTAG"});
    expect("QUERYTAG");
    expect("=");
    if (current().kind != TokenKind::String) fail("Db2 EXPLAIN QUERYTAG requires a character string");
    if (current().value.size() > 20 || current().value.find('\0') != std::string::npos)
      fail("Db2 EXPLAIN QUERYTAG accepts at most 20 bytes", DiagnosticCode::InvalidQueryShape);
    explain.queryTag = take().value;
    offer({"FOR"});
  }
  expect("FOR");
  explain.origin.end = previous().range.end;
  if (explain.snapshot == Db2ExplainSnapshot::None && !explain.reoptOnce &&
      !explain.queryNumber && !explain.queryTag)
    offer({"SNAPSHOT"});
  offer({"SELECT", "WITH", "VALUES", "INSERT", "UPDATE", "DELETE", "MERGE INTO", "CALL"});
  if (at("XQUERY") || at("REFRESH") || at("BEGIN") || at("SET"))
    fail("Db2 EXPLAIN currently requires a supported SQL query, DML statement or CALL",
         DiagnosticCode::UnsupportedSyntax);
  if (!queryAhead() && !at("INSERT") && !at("UPDATE") && !at("DELETE") && !at("MERGE") && !at("CALL"))
    fail("expected a Db2 SQL statement after EXPLAIN FOR");
  auto child = statement();
  if (!db2ExplainStatementKind(child.kind)) fail("invalid Db2 EXPLAIN statement");
  Statement result;
  result.kind = StatementKind::Explain;
  result.db2Explain = std::move(explain);
  result.source = storeQuery(std::move(child));
  return result;
}

void Db2Parser::writeStatementTail(Statement &statement) {
  if (completionNameAhead()) {
    if (statement.kind == StatementKind::Merge)
      nameCompletionProbe_->keywords.emplace_back("WITH");
    else
      nameCompletionProbe_->keywords = {"WITH"};
  }
  if (!eat("WITH")) return;
  const auto begin = previous().range.begin;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"UR", "CS", "RS", "RR"};
  const auto level = isolationLevel();
  if (!level) fail("Db2 WITH isolation requires UR, CS, RS or RR");
  statement.db2WriteIsolation = Db2IsolationSetting{level, {begin, previous().range.end}};
}

std::string_view Db2Parser::requiredFromMessage() const {
  return "Db2 SELECT requires FROM in the local LUW baseline; use VALUES for standalone expressions";
}

std::pair<std::string, int> Db2Parser::binaryOperator() const {
  if (at("||") || at("CONCAT")) return {"CONCAT", 90};
  return Parser::binaryOperator();
}

void Db2Parser::pagination(SelectStatement &query) {
  if (at("LIMIT")) limitOffset(query, true, false);
  else offsetFetch(query, false);
  if (query.limit.withTies)
    fail("Db2 FETCH uses ONLY; WITH TIES is unavailable in the local LUW grammar");
}

void Db2Parser::queryTail(SelectStatement &query) {
  pagination(query);
  const auto offer = [&](std::initializer_list<const char *> words) {
    if (completionNameAhead())
      nameCompletionProbe_->keywords.assign(words.begin(), words.end());
  };
  const auto begin = current().range.begin;
  Db2ReadOptions options;
  if (eat("FOR")) {
    offer({"READ ONLY", "FETCH ONLY"});
    if (!eat("READ")) expect("FETCH");
    offer({"ONLY"});
    expect("ONLY");
    options.readOnly = true;
    offer({"OPTIMIZE FOR", "WITH"});
  }
  if (eat("OPTIMIZE")) {
    offer({"FOR"});
    expect("FOR");
    const auto count = current();
    std::uint32_t rows = 0;
    const auto end = count.value.data() + count.value.size();
    const auto parsed = std::from_chars(count.value.data(), end, rows);
    if (count.kind != TokenKind::Number || parsed.ec != std::errc{} || parsed.ptr != end ||
        rows == 0 || rows > 2147483647u)
      fail("OPTIMIZE FOR requires a positive integer row count within the INTEGER range");
    take();
    offer({"ROW", "ROWS"});
    if (!eat("ROW")) expect("ROWS");
    options.optimizeForRows = rows;
    offer({"WITH"});
  }
  if (eat("WITH")) {
    offer({"UR", "CS", "RS", "RR"});
    options.isolation = isolationLevel();
    if (!options.isolation) fail("Db2 WITH isolation requires UR, CS, RS or RR");
    const bool retainedLocks = *options.isolation == Db2Isolation::ReadStability ||
                               *options.isolation == Db2Isolation::RepeatableRead;
    if (retainedLocks) offer({"USE AND KEEP"});
    if (eat("USE")) {
      if (!retainedLocks) fail("Db2 USE AND KEEP LOCKS requires RS or RR isolation");
      offer({"AND KEEP"});
      expect("AND");
      offer({"KEEP"});
      expect("KEEP");
      offer({"SHARE LOCKS", "UPDATE LOCKS", "EXCLUSIVE LOCKS"});
      constexpr Db2KeepLocks strengths[] = {Db2KeepLocks::Share, Db2KeepLocks::Update,
                                          Db2KeepLocks::Exclusive};
      for (const auto strength : strengths) {
        if (!eat(db2KeepLocksName(strength))) continue;
        options.keepLocks = strength;
        break;
      }
      if (!options.keepLocks) fail("expected SHARE, UPDATE or EXCLUSIVE before LOCKS");
      offer({"LOCKS"});
      expect("LOCKS");
    }
  }
  if (options.readOnly || options.optimizeForRows || options.isolation) {
    options.origin = {begin, previous().range.end};
    query.db2Read = options;
  }
}

} // namespace quesail::sql::compiler
