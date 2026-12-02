#include "parser.hpp"
#include <algorithm>
#include <charconv>

namespace navidog::sql::compiler {
bool Parser::sqlServerCursorAhead() const {
  if (context_.dialect != Dialect::SQLServer) return false;
  if (at("OPEN") || at("FETCH") || at("CLOSE") || at("DEALLOCATE")) return true;
  if (at("SET"))
    return cursor_ + 3 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::Parameter &&
           at("=", 2) && at("CURSOR", 3);
  if (!at("DECLARE")) return false;
  if (at("CURSOR", 2)) return true;
  if (cursor_ + 3 < tokens_.size() && tokens_[cursor_ + 1].kind == TokenKind::Parameter &&
      at("AS", 2) && at("CURSOR", 3)) return true;
  if (at("INSENSITIVE", 2))
    return at("CURSOR", 3) || (at("SCROLL", 3) && at("CURSOR", 4));
  return at("SCROLL", 2) && at("CURSOR", 3);
}

Statement Parser::sqlServerCursor() {
  using Action = SqlServerCursorAction;
  using Scroll = SqlServerCursorScroll;
  using Kind = SqlServerCursorStorage;
  using Access = SqlServerCursorAccess;
  using Scope = SqlServerCursorScope;
  Statement result;
  result.kind = StatementKind::Cursor;
  SqlServerCursorSyntax cursor;
  const auto completion = [&] {
    return nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset;
  };
  const auto words = [&](std::initializer_list<const char *> options) {
    if (completion()) nameCompletionProbe_->keywords.assign(options.begin(), options.end());
  };
  const auto variable = [&] {
    if (current().kind != TokenKind::Parameter || current().value.size() < 2 ||
        current().value.front() != '@' || current().value[1] == '@')
      fail("expected a local Transact-SQL variable");
    const auto token = take();
    return NamePart{context_.ast.intern(token.value), false, token.range};
  };
  const auto reference = [&] {
    const bool global = eat("GLOBAL");
    if (completion()) {
      nameCompletionProbe_->cursorName = true;
      if (global) nameCompletionProbe_->sqlServerGlobalCursor = true;
    }
    if (!global && current().kind == TokenKind::Parameter) {
      cursor.reference = CursorReferenceKind::Variable;
      cursor.name = variable();
    } else {
      cursor.reference = global ? CursorReferenceKind::Global : CursorReferenceKind::Named;
      cursor.name = namePart();
    }
  };
  const bool declare = eat("DECLARE");
  if (declare || eat("SET")) {
    if (current().kind == TokenKind::Parameter) {
      cursor.reference = CursorReferenceKind::Variable;
      cursor.name = variable();
      if (declare) {
        eat("AS");
        expect("CURSOR");
        cursor.action = Action::DeclareVariable;
        result.sqlServerCursor = std::make_shared<const SqlServerCursorSyntax>(std::move(cursor));
        return result;
      }
      cursor.action = Action::Assign;
      expect("=");
    } else {
      cursor.name = namePart();
      cursor.action = Action::Declare;
      cursor.insensitive = eat("INSENSITIVE");
      cursor.isoScroll = eat("SCROLL");
    }
    expect("CURSOR");
    if (!cursor.insensitive && !cursor.isoScroll) {
      words({"LOCAL", "GLOBAL", "FORWARD_ONLY", "SCROLL", "STATIC", "KEYSET", "DYNAMIC",
             "FAST_FORWARD", "READ_ONLY", "SCROLL_LOCKS", "OPTIMISTIC", "TYPE_WARNING", "FOR"});
      if (eat("LOCAL")) cursor.scope = Scope::Local;
      else if (eat("GLOBAL")) cursor.scope = Scope::Global;
      if (eat("FORWARD_ONLY")) cursor.scroll = Scroll::ForwardOnly;
      else if (eat("SCROLL")) cursor.scroll = Scroll::Scroll;
      if (eat("STATIC")) cursor.storage = Kind::Static;
      else if (eat("KEYSET")) cursor.storage = Kind::Keyset;
      else if (eat("DYNAMIC")) cursor.storage = Kind::Dynamic;
      else if (eat("FAST_FORWARD")) cursor.storage = Kind::FastForward;
      if (eat("READ_ONLY")) cursor.access = Access::ReadOnly;
      else if (eat("SCROLL_LOCKS")) cursor.access = Access::ScrollLocks;
      else if (eat("OPTIMISTIC")) cursor.access = Access::Optimistic;
      cursor.typeWarning = eat("TYPE_WARNING");
    }
    expect("FOR");
    words({"SELECT", "WITH"});
    if (!queryAhead() && !at("WITH")) fail("a cursor declaration requires SELECT or WITH");
    auto source = select(false, true);
    if (source.kind != StatementKind::Select || source.target)
      fail("a cursor definition cannot use SELECT INTO", DiagnosticCode::InvalidQueryShape);
    result.source = storeQuery(std::move(source));
    if (eat("FOR")) {
      words({"READ ONLY", "UPDATE"});
      if (eat("READ")) {
        expect("ONLY");
        cursor.tail = SqlServerCursorTail::ReadOnly;
      } else {
        expect("UPDATE");
        cursor.tail = SqlServerCursorTail::Update;
        if (eat("OF")) {
          do {
            if (cursor.updateColumns.size() >= context_.options.limits.columnsPerQuery)
              fail("cursor update column budget exceeded", DiagnosticCode::ResourceLimit);
            auto column = qualifiedName();
            if (nameCompletionProbe_ && std::any_of(column.begin(), column.end(), [&](const auto &part) {
                  return part.range.begin == nameCompletionProbe_->offset;
                }))
              nameCompletionProbe_->sqlServerCursorUpdateColumns = true;
            cursor.updateColumns.push_back(std::move(column));
          } while (eat(","));
        }
      }
    }
    const bool forward = cursor.storage == Kind::FastForward;
    if ((forward && cursor.scroll == Scroll::Scroll) ||
        (forward && (cursor.access == Access::ScrollLocks || cursor.access == Access::Optimistic)) ||
        (cursor.tail == SqlServerCursorTail::Update &&
         (forward || cursor.insensitive || cursor.access == Access::ReadOnly)))
      fail("conflicting cursor scrolling or update options", DiagnosticCode::InvalidQueryShape);
  } else if (eat("OPEN")) {
    cursor.action = Action::Open;
    words({"GLOBAL"});
    reference();
  } else if (eat("CLOSE")) {
    cursor.action = Action::Close;
    words({"GLOBAL"});
    reference();
  } else if (eat("DEALLOCATE")) {
    cursor.action = Action::Deallocate;
    words({"GLOBAL"});
    reference();
  } else {
    expect("FETCH");
    cursor.action = Action::Fetch;
    words({"NEXT", "PRIOR", "FIRST", "LAST", "ABSOLUTE", "RELATIVE", "FROM", "GLOBAL"});
    for (const auto direction : {PgCursorDirection::Next, PgCursorDirection::Prior,
         PgCursorDirection::First, PgCursorDirection::Last,
         PgCursorDirection::Absolute, PgCursorDirection::Relative}) {
      if (!eat(pgCursorDirectionName(direction))) continue;
      cursor.fetch = direction;
      break;
    }
    if (cursor.fetch == PgCursorDirection::Absolute || cursor.fetch == PgCursorDirection::Relative) {
      if (current().kind == TokenKind::Parameter) {
        cursor.offsetVariable = variable();
      } else {
        const bool negative = eat("-");
        if (current().kind != TokenKind::Number) fail("cursor offset requires an integer or local variable");
        const auto token = take();
        const auto *end = token.value.data() + token.value.size();
        std::int64_t value = 0;
        const auto parsed = std::from_chars(token.value.data(), end, value);
        if (parsed.ec != std::errc{} || parsed.ptr != end || value > (negative ? 2147483648LL : 2147483647LL))
          fail("cursor offset must be a signed 32-bit integer", DiagnosticCode::InvalidQueryShape);
        cursor.offset = negative ? -value : value;
      }
    }
    if (cursor.fetch) expect("FROM");
    else eat("FROM");
    reference();
    if (eat("INTO")) {
      do {
        if (cursor.destinations.size() >= context_.options.limits.columnsPerQuery)
          fail("cursor destination budget exceeded", DiagnosticCode::ResourceLimit);
        if (completion()) nameCompletionProbe_->sqlServerCursorDestination = true;
        cursor.destinations.push_back(variable());
      } while (eat(","));
    }
  }
  result.sqlServerCursor = std::make_shared<const SqlServerCursorSyntax>(std::move(cursor));
  return result;
}
} // namespace navidog::sql::compiler
