#include "parser.hpp"
#include <charconv>

namespace quesail::sql::compiler {
const char *pgCursorDirectionName(PgCursorDirection direction) {
  using Direction = PgCursorDirection;
  switch (direction) {
  case Direction::Next: return "NEXT";
  case Direction::Prior: return "PRIOR";
  case Direction::First: return "FIRST";
  case Direction::Last: return "LAST";
  case Direction::Absolute: return "ABSOLUTE";
  case Direction::Relative: return "RELATIVE";
  case Direction::Forward: return "FORWARD";
  case Direction::Backward: return "BACKWARD";
  }
  return nullptr;
}

Statement Parser::postgresCursor() {
  Statement result;
  result.kind = StatementKind::Cursor;
  PgCursorSyntax cursor;
  using Operation = PgCursorAction;
  using Direction = PgCursorDirection;
  const auto completion = [&] {
    return nameCompletionProbe_ && current().range.begin == nameCompletionProbe_->offset;
  };
  const auto words = [&](std::initializer_list<const char *> options) {
    if (completion()) nameCompletionProbe_->keywords.assign(options.begin(), options.end());
  };
  const auto cursorName = [&] {
    if (completion()) nameCompletionProbe_->cursorName = true;
    cursor.name = namePart();
  };
  if (eat("DECLARE")) {
    cursor.action = Operation::Declare;
    cursor.name = namePart();
    while (!at("CURSOR")) {
      checkStop(context_);
      words({"BINARY", "ASENSITIVE", "INSENSITIVE", "NO SCROLL", "SCROLL", "CURSOR"});
      if (eat("BINARY")) {
        cursor.binary = true;
      } else if (at("ASENSITIVE") || at("INSENSITIVE")) {
        const bool insensitive = eat("INSENSITIVE");
        if (!insensitive) expect("ASENSITIVE");
        const auto sensitivity = insensitive ? PgCursorSensitivity::Insensitive : PgCursorSensitivity::Asensitive;
        if (cursor.sensitivity != PgCursorSensitivity::Default && cursor.sensitivity != sensitivity)
          fail("cannot combine ASENSITIVE and INSENSITIVE", DiagnosticCode::InvalidQueryShape);
        cursor.sensitivity = sensitivity;
      } else if (eat("SCROLL")) {
        if (cursor.scroll == PgCursorScroll::No)
          fail("cannot combine SCROLL and NO SCROLL", DiagnosticCode::InvalidQueryShape);
        cursor.scroll = PgCursorScroll::Yes;
      } else if (eat("NO")) {
        expect("SCROLL");
        if (cursor.scroll == PgCursorScroll::Yes)
          fail("cannot combine SCROLL and NO SCROLL", DiagnosticCode::InvalidQueryShape);
        cursor.scroll = PgCursorScroll::No;
      } else {
        fail("expected cursor options or CURSOR");
      }
    }
    expect("CURSOR");
    words({"WITH HOLD", "WITHOUT HOLD", "FOR"});
    if (at("WITH") || at("WITHOUT")) {
      const bool held = eat("WITH");
      if (!held) expect("WITHOUT");
      expect("HOLD");
      cursor.hold = held;
    }
    expect("FOR");
    words({"SELECT", "WITH", "VALUES", "TABLE"});
    if (!queryAhead() && !at("WITH"))
      fail("DECLARE CURSOR requires a SELECT or VALUES query");
    auto query = statement();
    if (query.kind != StatementKind::Select || query.target)
      fail("DECLARE CURSOR requires a SELECT without INTO", DiagnosticCode::InvalidQueryShape);
    for (const auto &cte : query.ctes)
      if (context_.ast.query(cte.query).kind != StatementKind::Select)
        fail("DECLARE CURSOR cannot contain a data-changing CTE", DiagnosticCode::InvalidQueryShape);
    if (!query.rowLocks.empty() && (cursor.hold == true || cursor.scroll == PgCursorScroll::Yes))
      fail("row locking is incompatible with a held or scrollable cursor", DiagnosticCode::InvalidQueryShape);
    result.source = context_.ast.addQuery(std::move(query));
  } else if (eat("CLOSE")) {
    cursor.action = Operation::Close;
    words({"ALL"});
    cursor.all = eat("ALL");
    if (!cursor.all) cursorName();
  } else {
    cursor.action = eat("MOVE") ? Operation::Move : Operation::Fetch;
    if (cursor.action == Operation::Fetch) expect("FETCH");
    if (completion()) {
      nameCompletionProbe_->cursorName = true;
      nameCompletionProbe_->keywords = {"NEXT", "PRIOR", "FIRST", "LAST", "ABSOLUTE", "RELATIVE",
                                       "FORWARD", "BACKWARD", "ALL", "FROM", "IN"};
    }
    const auto countAhead = [&] {
      return current().kind == TokenKind::Number || at("+") || at("-");
    };
    const auto count = [&]() {
      const bool negative = eat("-");
      if (!negative) eat("+");
      const auto token = current();
      if (token.kind != TokenKind::Number) fail("FETCH requires a signed integer count");
      std::string digits;
      for (const auto ch : token.value)
        if (ch != '_') digits += ch;
      const auto end = digits.data() + digits.size();
      std::int32_t number = 0;
      const auto parsed = std::from_chars(digits.data(), end, number);
      if (parsed.ec != std::errc{} || parsed.ptr != end)
        fail("FETCH count requires a PostgreSQL integer constant");
      take();
      return negative ? -std::int64_t(number) : std::int64_t(number);
    };
    if (eat("NEXT")) cursor.direction = Direction::Next;
    else if (eat("PRIOR")) cursor.direction = Direction::Prior;
    else if (eat("FIRST")) cursor.direction = Direction::First;
    else if (eat("LAST")) cursor.direction = Direction::Last;
    else if (at("ABSOLUTE") || at("RELATIVE")) {
      cursor.direction = eat("ABSOLUTE") ? Direction::Absolute : Direction::Relative;
      if (cursor.direction == Direction::Relative) expect("RELATIVE");
      cursor.count = count();
    } else if (at("FORWARD") || at("BACKWARD")) {
      cursor.direction = eat("FORWARD") ? Direction::Forward : Direction::Backward;
      if (cursor.direction == Direction::Backward) expect("BACKWARD");
      words({"ALL", "FROM", "IN"});
      if (eat("ALL")) cursor.all = true;
      else if (countAhead()) cursor.count = count();
    } else if (eat("ALL")) {
      cursor.direction = Direction::Forward;
      cursor.all = true;
    } else if (countAhead()) {
      cursor.direction = Direction::Forward;
      cursor.count = count();
    }
    if (!eat("FROM")) eat("IN");
    cursorName();
  }
  result.postgresCursor = std::make_shared<const PgCursorSyntax>(std::move(cursor));
  return result;
}
}
