#include "frontends.hpp"
#include "navidog/sql/compiler/dialect_features.hpp"
#include "../mysql_variables.hpp"
namespace navidog::sql::compiler {
namespace {
MySqlSetScope mySqlSetScope(std::string_view value) {
  const auto word = asciiUpper(std::string(value));
  if (word == "SESSION" || word == "LOCAL") return MySqlSetScope::Session;
  if (word == "GLOBAL") return MySqlSetScope::Global;
  if (word == "PERSIST") return MySqlSetScope::Persist;
  if (word == "PERSIST_ONLY") return MySqlSetScope::PersistOnly;
  return MySqlSetScope::Implicit;
}
}

bool Parser::mysqlSetVariablesAhead() const {
  if (!at("SET") || cursor_ + 1 >= tokens_.size()) return false;
  const auto &first = tokens_[cursor_ + 1];
  if (first.kind == TokenKind::Variable) return true;
  const auto assignmentAt = [&](std::size_t offset) { return at("=", offset) || at(":=", offset); };
  if (assignmentAt(2) || (at(".", 2) && assignmentAt(4))) return true;
  return first.kind == TokenKind::Word && mySqlSetScope(first.value) != MySqlSetScope::Implicit &&
      cursor_ + 2 < tokens_.size() &&
      (tokens_[cursor_ + 2].kind == TokenKind::Identifier || tokens_[cursor_ + 2].kind == TokenKind::Word ||
       tokens_[cursor_ + 2].kind == TokenKind::Variable);
}

Statement Parser::mysqlSetVariables() {
  Statement statement;
  statement.kind = StatementKind::MySqlSetVariables;
  auto targets = std::make_shared<std::vector<MySqlSetTarget>>();
  expect("SET");
  do {
    if (targets->size() >= context_.options.limits.columnsPerQuery)
      fail("variable assignment count exceeds budget", DiagnosticCode::ResourceLimit);
    MySqlSetTarget target;
    target.origin.begin = current().range.begin;
    if (current().kind == TokenKind::Word) target.scope = mySqlSetScope(current().value);
    if (target.scope != MySqlSetScope::Implicit) {
      if ((target.scope == MySqlSetScope::Persist || target.scope == MySqlSetScope::PersistOnly) &&
          (context_.dialect != Dialect::MySQL || !context_.options.mySqlAtLeast(8, 0, 11)))
        fail("PERSIST and PERSIST_ONLY require MySQL 8.0 or later", DiagnosticCode::UnsupportedVersion);
      take();
    }
    if (current().kind == TokenKind::Variable) {
      if (target.scope != MySqlSetScope::Implicit)
        fail("a scope prefix requires an unqualified system variable name");
      const auto token = take();
      if (isCanonicalMySqlUserVariable(token.value)) {
        target.kind = MySqlSetTargetKind::UserVariable;
        target.name.push_back(token.value);
      } else {
        target.kind = MySqlSetTargetKind::DoubleAtSystemVariable;
        auto spelling = std::string_view(token.value).substr(2);
        const auto delimiter = spelling.find('.');
        if (delimiter != std::string_view::npos) {
          const auto prefix = spelling.substr(0, delimiter);
          const auto scope = mySqlSetScope(prefix);
          if (scope == MySqlSetScope::Session || scope == MySqlSetScope::Global)
            target.scope = scope;
          else
            target.name.emplace_back(prefix);
          spelling.remove_prefix(delimiter + 1);
        }
        target.name.emplace_back(spelling);
      }
    } else {
      target.name.emplace_back(context_.ast.identifier(namePart().identifier));
      if (eat(".")) target.name.emplace_back(context_.ast.identifier(namePart().identifier));
    }
    target.origin.end = previous().range.end;
    if (!eat(":=")) expect("=");
    ExprId value = 0;
    const bool user = target.kind == MySqlSetTargetKind::UserVariable;
    if (eat("DEFAULT")) {
      if (user) fail("MySQL user variables require an expression instead of DEFAULT");
    } else {
      const bool valueEndsHere = cursor_ + 1 < tokens_.size() &&
          (tokens_[cursor_ + 1].kind == TokenKind::End || at(";", 1) || at(",", 1));
      if (!user && valueEndsHere && (at("ON") || at("OFF") || at("BINARY") || at("ALL"))) {
        const auto token = take();
        value = node({ExprKind::String, token.range, token.value, {}, {}});
      } else {
        value = expression();
        requireScalar(value);
      }
    }
    targets->push_back(std::move(target));
    statement.arguments.push_back(value);
  } while (eat(","));
  statement.mysqlSetTargets = std::move(targets);
  return statement;
}

std::string_view mySqlFullTextModeName(MySqlFullTextMode mode) {
  switch (mode) {
  case MySqlFullTextMode::Default: return {};
  case MySqlFullTextMode::NaturalLanguage: return "IN NATURAL LANGUAGE MODE";
  case MySqlFullTextMode::Boolean: return "IN BOOLEAN MODE";
  case MySqlFullTextMode::QueryExpansion: return "WITH QUERY EXPANSION";
  case MySqlFullTextMode::NaturalLanguageExpansion: return "IN NATURAL LANGUAGE MODE WITH QUERY EXPANSION";
  }
  return {};
}

ExprId Parser::mySqlFullTextSearch() {
  using Site = MySqlFullTextCompletion;
  const auto note = [&](Site site, std::initializer_list<const char *> keywords = {}) {
    if (!completionNameAhead()) return;
    nameCompletionProbe_->mySqlFullText = site;
    nameCompletionProbe_->keywords.assign(keywords.begin(), keywords.end());
  };
  const auto match = take();
  expect("(");
  std::vector<ExprId> operands;
  do {
    if (operands.size() >= context_.options.limits.columnsPerQuery)
      fail("MATCH column count exceeds budget", DiagnosticCode::ResourceLimit);
    note(Site::Column);
    if (!operands.empty() && completionNameAhead()) {
      for (const auto &part : context_.ast.expression(operands.front()).name)
        nameCompletionProbe_->mySqlFullTextFirstColumn.push_back(
            canonicalIdentifier(context_.dialect, context_.ast.identifier(part.identifier), part.quoted));
    }
    auto column = qualifiedName();
    if (column.size() > 3)
      fail("MATCH columns allow at most database and table qualifiers");
    const SourceRange range{column.front().range.begin, column.back().range.end};
    operands.push_back(node({ExprKind::Name, range, {}, std::move(column), {}}));
  } while (eat(","));
  expect(")");
  note(Site::Against, {"AGAINST"});
  expect("AGAINST");
  expect("(");
  note(Site::Term);
  // AGAINST takes a bit_expr. Predicates require their own parentheses,
  // and IN here belongs to the search modifier.
  const auto term = expression(precedence("IN") + 1);
  requireScalar(term);
  operands.push_back(term);
  auto mode = MySqlFullTextMode::Default;
  note(Site::Modifier, {"IN NATURAL LANGUAGE MODE", "IN BOOLEAN MODE", "WITH QUERY EXPANSION"});
  if (eat("IN")) {
    note(Site::Modifier, {"NATURAL LANGUAGE MODE", "BOOLEAN MODE"});
    if (eat("BOOLEAN")) {
      note(Site::Modifier, {"MODE"});
      expect("MODE");
      mode = MySqlFullTextMode::Boolean;
    } else {
      expect("NATURAL");
      note(Site::Modifier, {"LANGUAGE MODE"});
      expect("LANGUAGE");
      note(Site::Modifier, {"MODE"});
      expect("MODE");
      mode = MySqlFullTextMode::NaturalLanguage;
      note(Site::Modifier, {"WITH QUERY EXPANSION"});
    }
  }
  if (mode != MySqlFullTextMode::Boolean && eat("WITH")) {
    note(Site::Modifier, {"QUERY EXPANSION"});
    expect("QUERY");
    note(Site::Modifier, {"EXPANSION"});
    expect("EXPANSION");
    mode = mode == MySqlFullTextMode::NaturalLanguage ? MySqlFullTextMode::NaturalLanguageExpansion :
                                                       MySqlFullTextMode::QueryExpansion;
  }
  expect(")");
  Expr result{ExprKind::Call, {match.range.begin, previous().range.end}, {},
              {{context_.ast.intern("MATCH"), false, match.range}}, std::move(operands)};
  result.mySqlFullText = mode;
  return node(std::move(result));
}

ExprId Parser::mysqlGroupConcat(QualifiedName name, std::size_t begin) {
  auto syntax = std::make_shared<MySqlGroupConcat>();
  const bool distinct = eat("DISTINCT") || eat("DISTINCTROW");
  if (at("ALL")) {
    if (context_.dialect != Dialect::TiDB)
      fail("GROUP_CONCAT has no ALL quantifier production in this dialect");
    take();
  }
  const auto value = [&] {
    const auto id = expression();
    if (context_.ast.expression(id).kind == ExprKind::Star)
      fail("GROUP_CONCAT requires a value instead of a wildcard");
    requireScalar(id);
    return id;
  };
  std::vector<ExprId> operands;
  do {
    if (syntax->arguments >= context_.options.limits.columnsPerQuery)
      fail("GROUP_CONCAT argument count exceeds budget", DiagnosticCode::ResourceLimit);
    operands.push_back(value());
    ++syntax->arguments;
  } while (eat(","));
  if (eat("ORDER")) {
    expect("BY");
    do {
      if (syntax->ordering.size() >= context_.options.limits.columnsPerQuery)
        fail("GROUP_CONCAT ordering key count exceeds budget", DiagnosticCode::ResourceLimit);
      syntaxNode();
      const bool grouped = at("(");
      const auto order = value();
      operands.push_back(order);
      GroupConcatOrdering key;
      key.parenthesizedLiteral = context_.dialect == Dialect::TiDB && grouped &&
          context_.ast.expression(order).kind == ExprKind::Number;
      key.descending = eat("DESC");
      if (!key.descending) key.explicitAscending = eat("ASC");
      syntax->ordering.push_back(std::move(key));
    } while (eat(","));
  }
  if (eat("SEPARATOR")) {
    syntax->separatorKeyword = previous().range;
    if (current().kind == TokenKind::String) {
      syntax->separator = GroupConcatSeparator::Text;
      operands.push_back(primary());
    } else if ((context_.dialect == Dialect::MySQL || context_.dialect == Dialect::MariaDB) &&
               current().kind == TokenKind::BinaryLiteral) {
      syntax->separator = GroupConcatSeparator::Hexadecimal;
      const auto &raw = current().value;
      const bool prefixed = raw.front() == '0';
      const auto base = prefixed ? raw[1] : raw[0];
      const auto digits = std::string_view(raw).substr(2, raw.size() - (prefixed ? 2 : 3));
      if ((prefixed && digits.empty()) ||
          ((base == 'x' || base == 'X') && !prefixed && (digits.size() % 2)))
        fail("invalid binary GROUP_CONCAT separator");
      if (base == 'x' || base == 'X') {
        if (digits.find_first_not_of("0123456789abcdefABCDEF") != std::string_view::npos)
          fail("invalid hexadecimal GROUP_CONCAT separator");
        syntax->hexSeparator = (digits.size() % 2 ? "0" : "") + asciiUpper(std::string(digits));
      } else {
        if (digits.find_first_not_of("01") != std::string_view::npos)
          fail("invalid bit literal as a GROUP_CONCAT separator");
        const auto padded = (8 - digits.size() % 8) % 8;
        std::size_t bitCount = padded;
        unsigned nibble = 0;
        if (bitCount >= 4) {
          syntax->hexSeparator.push_back('0');
          bitCount -= 4;
        }
        for (std::size_t i = 0; i < digits.size(); ++i) {
          if ((i & 4095u) == 0) checkStop(context_);
          const auto digit = digits[i];
          nibble = (nibble << 1) | unsigned(digit - '0');
          if (++bitCount == 4) {
            syntax->hexSeparator.push_back("0123456789ABCDEF"[nibble]);
            bitCount = nibble = 0;
          }
        }
      }
      take();
    } else {
      fail("GROUP_CONCAT SEPARATOR requires a literal supported by this dialect");
    }
  }
  if (eat("LIMIT")) {
    if (context_.dialect != Dialect::MariaDB)
      fail("GROUP_CONCAT LIMIT is MariaDB-specific");
    syntax->limit = GroupConcatLimit::Count;
    operands.push_back(limitValue());
    if (eat("OFFSET")) {
      syntax->limit = GroupConcatLimit::CountOffset;
      operands.push_back(limitValue());
    } else if (eat(",")) {
      syntax->limit = GroupConcatLimit::OffsetCount;
      operands.push_back(limitValue());
    }
  }
  expect(")");
  Expr result{ExprKind::Call, {begin, previous().range.end}, {}, std::move(name), std::move(operands)};
  result.distinct = distinct;
  result.mysqlGroupConcat = std::move(syntax);
  return node(std::move(result));
}

Parser::DdlGrammar MySQLParser::ddlGrammar() const {
  DdlGrammar g;
  g.mysql = true;
  return g;
}
Parser::DmlGrammar MySQLParser::dmlGrammar() const {
  DmlGrammar g;
  g.mysql = true;
  g.defaultValues = false;
  g.qualifiedAssignment = true;
  return g;
}
void MySQLParser::pagination(SelectStatement &s) {
  limitOffset(s, true, false);
}
RowLockSyntax MySQLParser::rowLockPrefix(bool forShare, bool tableTargets) {
  syntaxNode();
  RowLockSyntax lock;
  lock.origin.begin = current().range.begin;
  if (eat("FOR")) {
    if (forShare && eat("SHARE")) lock.strength = RowLockStrength::Share;
    else expect("UPDATE");
    if (tableTargets && eat("OF")) {
      do {
        syntaxNode();
        auto target = qualifiedName(false, NameCompletionKind::LockRelation);
        if (target.size() > 2) fail("lock targets allow only a database qualifier");
        lock.targets.push_back(std::move(target));
      } while (eat(","));
    } else if (at("OF")) {
      fail("this dialect does not accept an OF list for locking reads");
    }
  } else {
    expect("LOCK");
    expect("IN");
    expect("SHARE");
    expect("MODE");
    lock.strength = RowLockStrength::Share;
    lock.legacyShare = true;
  }
  return lock;
}
void DoltParser::lockingRead(SelectStatement &select) {
  if (!at("FOR") && !at("LOCK")) return;
  auto clause = rowLockPrefix(false, false);
  if (!clause.legacyShare && eat("NOWAIT")) clause.wait = RowLockWait::NoWait;
  else if (!clause.legacyShare && eat("SKIP")) {
    expect("LOCKED");
    clause.wait = RowLockWait::SkipLocked;
  }
  clause.origin.end = previous().range.end;
  select.rowLocks.push_back(std::move(clause));
}

void DoltParser::tableRevision(TableSource &source, bool readable) {
  if (!at("AS") || !at("OF", 1)) return;
  if (!readable)
    fail("Dolt history is read-only", DiagnosticCode::InvalidQueryShape);
  const auto begin = take().range.begin;
  expect("OF");
  const auto revision = expression();
  requireScalar(revision);
  source.doltRevision = DoltTableRevision{revision, {begin, previous().range.end}};
}

void MySQLParser::lockingRead(SelectStatement &s) {
  using Wait = RowLockWaitGrammar;
  const auto grammar = rowLockGrammar(context_.dialect, context_.options);
  if (grammar.update == Wait::Unavailable || (!at("FOR") && !at("LOCK"))) return;
  const bool nativeMySql = context_.dialect == Dialect::MySQL;
  const bool oldMySql = nativeMySql && grammar.share == Wait::Unavailable;
  const auto requireEnhancedLock = [&] {
    fail("FOR SHARE, OF, NOWAIT and SKIP LOCKED require MySQL 8.0.1 or later",
         DiagnosticCode::UnsupportedVersion);
  };
  do {
    if (nativeMySql && s.setOperation)
      fail("MySQL requires parentheses around a SELECT with row locks in a set operation");
    if (oldMySql && at("FOR") && at("SHARE", 1)) requireEnhancedLock();
    if (oldMySql && at("FOR") && at("UPDATE", 1) && at("OF", 2)) requireEnhancedLock();
    auto lock = rowLockPrefix(grammar.share != Wait::Unavailable,
                              grammar.targets == RowLockTargets::Relations);
    const auto wait = lock.legacyShare ? grammar.legacyShare :
                      lock.strength == RowLockStrength::Share ? grammar.share : grammar.update;
    if (oldMySql && !lock.legacyShare && (at("NOWAIT") || at("SKIP"))) requireEnhancedLock();
    if (wait >= Wait::Immediate) {
      if (eat("NOWAIT") || (grammar.noWaitAlias && eat("NO_WAIT"))) {
        lock.wait = RowLockWait::NoWait;
      } else if (eat("SKIP")) {
        expect("LOCKED");
        lock.wait = RowLockWait::SkipLocked;
      } else if (wait >= Wait::Integer && eat("WAIT")) {
        if (wait == Wait::Integer) {
          lock.waitSeconds = std::to_string(ddlUnsignedInteger());
        } else {
          if (wait == Wait::NumericWithPlus) eat("+");
          if (current().kind != TokenKind::Number)
            fail("WAIT requires an unsigned numeric literal");
          lock.waitSeconds = take().value;
        }
      }
    }
    if ((!grammar.multiple && (at("FOR") || at("LOCK"))) ||
        at("WAIT") || at("NOWAIT") || at("SKIP") || (grammar.noWaitAlias && at("NO_WAIT")))
      fail("unsupported wait option or additional locking clause");
    lock.origin.end = previous().range.end;
    if (!s.rowLocks.empty() && (lock.targets.empty() || s.rowLocks.front().targets.empty()))
      fail("a MySQL lock without OF cannot be combined with another locking clause");
    s.rowLocks.push_back(std::move(lock));
  } while (at("FOR") || at("LOCK"));
}
TriggerSyntax Parser::mySqlTriggerHeader(bool drop) {
  TriggerSyntax trigger;
  trigger.drop = drop;
  expect("TRIGGER");
  if (!drop && (context_.dialect == Dialect::MariaDB ||
                (context_.dialect == Dialect::MySQL && context_.options.mySqlAtLeast(8, 0, 29))) &&
      completionNameAhead())
    nameCompletionProbe_->keywords.emplace_back("IF NOT EXISTS");
  if (eat("IF")) {
    const auto guard = previous().range;
    if (!drop) {
      if (context_.dialect == Dialect::MySQL && !context_.options.mySqlAtLeast(8, 0, 29)) {
        context_.report(DiagnosticCode::UnsupportedVersion, guard, "CREATE TRIGGER IF NOT EXISTS requires MySQL 8.0.29");
        throw ParseFailure{};
      }
      expect("NOT");
    }
    expect("EXISTS");
    trigger.ifGuard = true;
  }
  trigger.name = qualifiedName();
  if (trigger.name.size() > 2) fail("MySQL trigger names allow only a database qualifier");
  if (drop) return trigger;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"BEFORE", "AFTER"};
  if (eat("BEFORE")) {
    trigger.timing = TriggerTiming::Before;
  } else {
    expect("AFTER");
    trigger.timing = TriggerTiming::After;
  }
  const auto event = [&] {
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"INSERT", "UPDATE", "DELETE"};
    if (eat("INSERT")) return TriggerEvent::Insert;
    if (eat("UPDATE")) return TriggerEvent::Update;
    expect("DELETE");
    return TriggerEvent::Delete;
  };
  trigger.event = event();
  const bool maria = context_.dialect == Dialect::MariaDB;
  const bool multiple = featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbTriggerEvents) ==
      FeatureStatus::Available;
  const bool updateColumns = featureStatus(context_.dialect, context_.options, SqlFeature::MariaDbTriggerUpdateColumns) ==
      FeatureStatus::Available;
  while (maria && at("OR")) {
    if (!multiple) fail("multiple trigger events require MariaDB 12.0", DiagnosticCode::UnsupportedVersion);
    if (trigger.additionalEvents.size() >= context_.options.limits.columnsPerQuery)
      fail("trigger event count exceeds budget", DiagnosticCode::ResourceLimit);
    take();
    trigger.additionalEvents.push_back(event());
  }
  const bool updates = trigger.eventMask() & triggerEventBit(TriggerEvent::Update);
  if (completionNameAhead()) {
    nameCompletionProbe_->keywords = {"ON"};
    if (multiple) nameCompletionProbe_->keywords.emplace_back("OR");
    if (updates && updateColumns) nameCompletionProbe_->keywords.emplace_back("OF");
  }
  if (maria && updates && at("OF")) {
    if (!updateColumns) fail("trigger update columns require MariaDB 11.8", DiagnosticCode::UnsupportedVersion);
    take();
    do {
      if (trigger.updateColumns.size() >= context_.options.limits.columnsPerQuery)
        fail("trigger update column count exceeds budget", DiagnosticCode::ResourceLimit);
      if (completionNameAhead()) nameCompletionProbe_->mariaDbTriggerUpdateColumn = true;
      trigger.updateColumns.push_back(namePart());
    } while (eat(","));
    if (completionNameAhead()) nameCompletionProbe_->keywords = {"ON"};
  }
  expect("ON");
  trigger.target = referencedName(NameCompletionKind::Table);
  if (trigger.target.size() > 2) fail("MySQL trigger targets allow only a database qualifier");
  trigger.targetOrigin = {trigger.target.front().range.begin, trigger.target.back().range.end};
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"FOR EACH ROW"};
  expect("FOR");
  expect("EACH");
  expect("ROW");
  trigger.explicitRow = true;
  if (completionNameAhead()) nameCompletionProbe_->keywords = {"FOLLOWS", "PRECEDES", "BEGIN"};
  if (eat("FOLLOWS")) trigger.order = TriggerOrder::Follows;
  else if (eat("PRECEDES")) trigger.order = TriggerOrder::Precedes;
  if (trigger.order != TriggerOrder::None) trigger.relativeTrigger = namePart();
  return trigger;
}
Statement MySQLParser::triggerStatement() {
  Statement result;
  result.kind=StatementKind::Trigger;
  const bool drop = eat("DROP");
  std::optional<TriggerDefiner> definer;
  if (!drop) {
    expect("CREATE");
    if (eat("DEFINER")) definer = storedObjectDefiner();
  }
  auto trigger = std::make_shared<TriggerSyntax>(mySqlTriggerHeader(drop));
  trigger->definer = std::move(definer);
  if (!trigger->additionalEvents.empty() || !trigger->updateColumns.empty())
    fail("MariaDB event lists and update column filters require procedural compilation", DiagnosticCode::UnsupportedSyntax);
  if (!drop) {
    trigger->compound=eat("BEGIN");
    do {
      if(trigger->body.size()>=context_.options.limits.statements)
        fail("MySQL trigger step limit exceeded",DiagnosticCode::ResourceLimit);
      Statement step;
      const auto begin=current().range.begin;
      if(eat("SET")) {
        step.kind=StatementKind::TriggerSet;
        do {
          syntaxNode();
          const auto target=primary();
          const auto &name=context_.ast.expression(target);
          const bool row=name.kind==ExprKind::Name && name.name.size()==2 &&
              asciiUpper(context_.ast.identifier(name.name.front().identifier))=="NEW";
          const bool session=name.kind==ExprKind::Variable && name.value.size()>1 &&
                             name.value[0]=='@' && name.value[1]!='@';
          if(!row && !session)
            fail("trigger SET requires NEW.column or a user session variable",DiagnosticCode::UnsupportedSyntax);
          expect("=");
          const auto value=expression();
          requireScalar(value);
          step.assignments.push_back({{target},value});
        } while(eat(","));
        step.range={begin,previous().range.end};
      } else if(at("INSERT") || at("UPDATE") || at("DELETE") ||
                (at("DO") && hasFeatureGrammar({context_.dialect, context_.options.extension}, SqlFeature::MySqlDo))) {
        step=statement();
      } else fail("unsupported statement in a MySQL trigger body",
                  DiagnosticCode::UnsupportedSyntax);
      if(trigger->compound)expect(";");
      trigger->body.push_back(context_.ast.addQuery(std::move(step)));
    } while(trigger->compound && !eat("END"));
  }
  result.trigger=std::move(trigger);
  return result;
}
std::pair<std::string, int> MySQLParser::binaryOperator() const {
  if (at("REGEXP") || at("RLIKE"))
    return {"REGEXP",precedence("LIKE")};
  if (at("XOR"))
    return {"XOR",15};
  if (at("&&"))
    return {"AND", 20};
  if (at("||"))
    return context_.options.mysqlPipesAsConcat
               ? std::make_pair(std::string("CONCAT"), 100)
               : std::make_pair(std::string("OR"), 10);
  if (at("<=>"))
    return {"NULL_SAFE_EQUAL", 50};
  if (at("%") || at("MOD"))
    return {"%", 90};
  if (at("DIV"))
    return {"DIV", 90};
  return Parser::binaryOperator();
}
int MySQLParser::precedence(std::string_view op) const {
  // Comparisons consume predicates on their right; predicates in turn consume
  // bit_expr/simple_expr. These production boundaries outrank the Bison token
  // precedence table (e.g. a=b IN(c) means a=(b IN(c))).
  if (op == "IS") return 50;
  if (op == "BETWEEN") return 57;
  if (op == "IN" || op == "LIKE") return 60;
  return Parser::precedence(op);
}
} // namespace navidog::sql::compiler
