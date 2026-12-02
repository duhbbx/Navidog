#include "parser.hpp"
#include <algorithm>
#include <limits>

namespace navidog::sql::compiler {
namespace {
class JsonLiteralSyntax {
  std::string_view text;
  std::size_t cursor = 0;
  bool bounded = true;

  bool consume(char ch) {
    if (cursor == text.size() || text[cursor] != ch) return false;
    ++cursor;
    return true;
  }
  void whitespace() {
    while (cursor < text.size() && std::string_view(" \t\r\n").find(text[cursor]) != std::string_view::npos)
      ++cursor;
  }
  bool digits() {
    const auto begin = cursor;
    while (cursor < text.size() && text[cursor] >= '0' && text[cursor] <= '9') ++cursor;
    return cursor != begin;
  }
  bool number() {
    consume('-');
    if (!consume('0') && !digits()) return false;
    if (consume('.') && !digits()) return false;
    if (consume('E') || consume('e')) {
      if (!consume('+')) consume('-');
      return digits();
    }
    return true;
  }
  bool string() {
    if (!consume('"')) return false;
    while (cursor < text.size()) {
      const auto ch = static_cast<unsigned char>(text[cursor++]);
      if (ch == '"') return true;
      if (ch < 0x20) return false;
      if (ch != '\\') continue;
      if (cursor == text.size()) return false;
      const auto escape = text[cursor++];
      if (escape == 'u') {
        if (cursor + 4 > text.size() ||
            text.substr(cursor, 4).find_first_not_of("0123456789abcdefABCDEF") != std::string_view::npos)
          return false;
        cursor += 4;
      } else if (std::string_view("\"\\/bfnrt").find(escape) == std::string_view::npos) {
        return false;
      }
    }
    return false;
  }
  bool keyword(std::string_view word) {
    if (text.substr(cursor, word.size()) != word) return false;
    cursor += word.size();
    return true;
  }
  bool sequence(char closing, std::size_t depth) {
    whitespace();
    if (consume(closing)) return true;
    do {
      whitespace();
      if (closing == '}') {
        if (!string()) return false;
        whitespace();
        if (!consume(':')) return false;
      }
      if (!value(depth + 1)) return false;
      whitespace();
    } while (consume(','));
    return consume(closing);
  }
  bool value(std::size_t depth) {
    if (depth >= 96) {
      bounded = false;
      return false;
    }
    whitespace();
    if (cursor == text.size()) return false;
    switch (text[cursor]) {
    case '"': return string();
    case '[': ++cursor; return sequence(']', depth);
    case '{': ++cursor; return sequence('}', depth);
    case 't': return keyword("true");
    case 'f': return keyword("false");
    case 'n': return keyword("null");
    default: return number();
    }
  }
public:
  explicit JsonLiteralSyntax(std::string_view source) : text(source) {}
  bool possiblyValid() {
    const auto valid = value(0);
    whitespace();
    return !bounded || (valid && cursor == text.size());
  }
};
class JsonPathSyntax {
  std::string_view text;
  std::size_t cursor = 0;

  char current() const { return cursor == text.size() ? '\0' : text[cursor]; }
  bool consume(char ch) {
    if (cursor == text.size() || current() != ch) return false;
    ++cursor;
    return true;
  }
  bool consume(std::string_view word) {
    if (text.substr(cursor, word.size()) != word) return false;
    cursor += word.size();
    return true;
  }
  bool whitespace() {
    const auto start = cursor;
    while (cursor < text.size() && std::string_view(" \t\r\n\f\v").find(current()) != std::string_view::npos)
      ++cursor;
    return cursor != start;
  }
  bool member() {
    whitespace();
    if (consume('*')) return true;
    if (current() == '"') {
      const auto start = cursor++;
      while (cursor < text.size()) {
        if (consume('\\')) {
          if (cursor == text.size()) return false;
          ++cursor;
        } else if (consume('"')) {
          return JsonLiteralSyntax(text.substr(start, cursor - start)).possiblyValid();
        } else {
          ++cursor;
        }
      }
      return false;
    }
    const auto start = cursor;
    const auto letter = [](unsigned char ch) {
      return ch >= 128 || ch == '_' || ch == '$' ||
             (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z');
    };
    while (letter(static_cast<unsigned char>(current())) ||
           (cursor > start && current() >= '0' && current() <= '9'))
      ++cursor;
    return cursor != start;
  }
  struct Index { bool fromEnd; std::uint32_t offset; };
  std::optional<Index> index() {
    Index result{consume("last"), 0};
    if (result.fromEnd) {
      whitespace();
      if (!consume('-')) return result;
      whitespace();
    }
    const auto begin = cursor;
    while (current() >= '0' && current() <= '9') {
      const auto digit = static_cast<unsigned>(current() - '0');
      if (result.offset > (std::numeric_limits<std::uint32_t>::max() - digit) / 10)
        return {};
      result.offset = result.offset * 10 + digit;
      ++cursor;
    }
    if (begin == cursor) return {};
    return result;
  }
  bool array() {
    whitespace();
    if (consume('*')) {
      whitespace();
      return consume(']');
    }
    const auto first = index();
    if (!first) return false;
    const bool hadSpace = whitespace();
    // A bare "last" may already have consumed the whitespace before "to".
    const bool gap = hadSpace || (cursor && std::string_view(" \t\r\n\f\v").find(text[cursor - 1]) != std::string_view::npos);
    if (gap && consume("to")) {
      if (!whitespace()) return false;
      const auto second = index();
      if (!second) return false;
      if (first->fromEnd == second->fromEnd &&
          (first->fromEnd ? first->offset < second->offset : first->offset > second->offset))
        return false;
      whitespace();
    }
    return consume(']');
  }
public:
  explicit JsonPathSyntax(std::string_view source) : text(source) {}
  bool valid() {
    whitespace();
    if (!consume('$')) return false;
    while (true) {
      whitespace();
      if (cursor == text.size()) return true;
      if (consume('.')) {
        if (!member()) return false;
      } else if (consume('[')) {
        if (!array()) return false;
      } else if (consume("**")) {
        whitespace();
        if (current() != '.' && current() != '[') return false;
      } else {
        return false;
      }
    }
  }
};
} // namespace

bool possibleJsonLiteral(std::string_view text, bool allowBom) {
  // Large and deeply nested literal payloads are handled by the server.
  if (text.size() > 64 * 1024) return true;
  if (allowBom && text.substr(0, 3) == "\xef\xbb\xbf") text.remove_prefix(3);
  return JsonLiteralSyntax(text).possiblyValid();
}

bool possibleMySqlJsonPath(std::string_view text) {
  if (text.size() > 16 * 1024) return true;
  // Unquoted ECMAScript member escapes require full Unicode classification.
  if (text.find("\\u") != std::string_view::npos) return true;
  return JsonPathSyntax(text).valid();
}

bool mySqlBinaryLiteral(std::string_view literal) {
  if (literal.size() < 2) return false;
  const auto prefix = asciiUpper(literal.substr(0, 2));
  const bool quoted = prefix == "X'" || prefix == "B'";
  const bool bits = prefix == "0B" || prefix == "B'";
  if (!quoted && literal.substr(0, 2) != "0x" && literal.substr(0, 2) != "0b") return false;
  if (quoted && (literal.size() < 3 || literal.back() != '\'')) return false;
  auto digits = literal.substr(2, literal.size() - 2 - std::size_t(quoted));
  if (!quoted && digits.empty()) return false;
  if (!bits && quoted && digits.size() % 2) return false;
  return digits.find_first_not_of(bits ? "01" : "0123456789abcdefABCDEF") == std::string_view::npos;
}

std::string mySqlLiteralCharacterSet(std::string_view introducer) {
  if (introducer == "N") return "utf8mb3";
  if (introducer.size() < 2 || introducer.front() != '_') return {};
  std::string name(introducer.substr(1));
  for (auto &ch : name)
    if (ch >= 'A' && ch <= 'Z') ch = char(ch + ('a' - 'A'));
  if (std::find(std::begin(mySqlLiteralCharsets), std::end(mySqlLiteralCharsets), name) ==
      std::end(mySqlLiteralCharsets)) return {};
  return name == "utf8" ? "utf8mb3" : name;
}

ExprId Parser::mySqlJsonValue(QualifiedName name, std::size_t begin) {
  using Site = MySqlJsonValueCompletion;
  using Response = JsonValueResponse;
  if (!context_.options.mySqlAtLeast(8, 0, 21))
    fail("JSON_VALUE requires MySQL 8.0.21 or later", DiagnosticCode::UnsupportedVersion);
  MySqlJsonValueSpec syntax;
  std::shared_ptr<const BasicTypeSpec<QualifiedName>> returnType;
  const auto complete = [&](Site site) {
    if (!completionNameAhead()) return;
    auto &probe = *nameCompletionProbe_;
    probe.mySqlJsonValue = site;
    probe.jsonValueMayReturn = !returnType && syntax.onEmpty == Response::Unspecified &&
        syntax.onError == Response::Unspecified;
    probe.jsonValueMayEmpty = syntax.onEmpty == Response::Unspecified && syntax.onError == Response::Unspecified;
    probe.jsonValueMayError = syntax.onError == Response::Unspecified;
  };
  const auto document = expression();
  requireScalar(document);
  const auto readString = [&] {
    if (current().kind != TokenKind::String) fail("expected a MySQL JSON_VALUE string literal");
    auto literal = take();
    while (current().kind == TokenKind::String) {
      auto next = take();
      literal.value += next.value;
      literal.range.end = next.range.end;
    }
    return literal;
  };
  expect(",");
  complete(Site::Path);
  auto pathStart = current().range.begin;
  if (current().kind == TokenKind::Word && cursor_ + 1 < tokens_.size() &&
      tokens_[cursor_ + 1].kind == TokenKind::String &&
      (at("N") || (!current().value.empty() && current().value.front() == '_'))) {
    const auto introducer = take();
    if (asciiUpper(introducer.value) == "N" && introducer.range.end != current().range.begin)
      fail("MySQL national string introducer N must touch the quote");
    syntax.pathIntroducer = introducer.value;
  }
  auto path = readString();
  std::vector<ExprId> operands{document, node({ExprKind::String, {pathStart, path.range.end},
                                             std::move(path.value), {}, {}})};
  complete(Site::Clauses);
  if (eat("RETURNING")) {
    complete(Site::Type);
    const auto typeName = asciiUpper(current().value);
    if (current().kind != TokenKind::Word ||
        std::find(std::begin(mySqlJsonValueTypes), std::end(mySqlJsonValueTypes), typeName) == std::end(mySqlJsonValueTypes))
      fail("invalid MySQL JSON_VALUE return type");
    if (typeName == "YEAR" && !context_.options.mySqlAtLeast(8, 0, 22))
      fail("JSON_VALUE RETURNING YEAR requires MySQL 8.0.22 or later", DiagnosticCode::UnsupportedVersion);
    BasicTypeSpec<QualifiedName> type;
    if (at("SIGNED") || at("UNSIGNED")) {
      auto sign = take();
      type.origin = sign.range;
      type.name.push_back({context_.ast.intern(typeName), false, sign.range});
      if (eat("INTEGER")) type.origin.end = previous().range.end;
    } else {
      type = typeSpec();
    }
    if (at("CHARACTER") || at("CHARSET")) {
      if (typeName != "CHAR") fail("only JSON_VALUE RETURNING CHAR accepts a character set");
      if (eat("CHARACTER")) expect("SET");
      else expect("CHARSET");
      complete(Site::Charset);
      const auto charset = namePart();
      syntax.characterSet = context_.ast.identifier(charset.identifier);
    }
    returnType = std::make_shared<const BasicTypeSpec<QualifiedName>>(std::move(type));
    complete(Site::Clauses);
  }
  const auto defaultValue = [&] {
    const auto token = current();
    if (token.kind == TokenKind::String) {
      auto string = readString();
      return node({ExprKind::String, string.range, std::move(string.value), {}, {}});
    }
    if (token.kind == TokenKind::BinaryLiteral) {
      if (!mySqlBinaryLiteral(token.value)) fail("invalid MySQL JSON_VALUE binary default");
      take();
      return node({ExprKind::BinaryLiteral, token.range, token.value, {}, {}});
    }
    if (at("+") || at("-")) {
      const auto sign = take();
      if (current().kind != TokenKind::Number) fail("a signed JSON_VALUE default must be a number");
      const auto number = primary();
      return node({ExprKind::Unary, {sign.range.begin, previous().range.end}, sign.value, {}, {number}});
    }
    if (token.kind == TokenKind::Number || at("TRUE") || at("FALSE") || typedLiteralAhead())
      return primary();
    fail("JSON_VALUE DEFAULT requires a scalar literal");
  };
  while (at("NULL") || at("ERROR") || at("DEFAULT")) {
    const auto policy = take();
    const auto word = asciiUpper(policy.value);
    auto mode = word == "NULL" ? Response::Null : word == "ERROR" ? Response::Error : Response::Default;
    ExprId value = 0;
    if (mode == Response::Default) {
      complete(Site::DefaultValue);
      value = defaultValue();
    }
    expect("ON");
    complete(Site::Events);
    if (eat("EMPTY")) {
      if (syntax.onEmpty != Response::Unspecified || syntax.onError != Response::Unspecified)
        fail("JSON_VALUE ON EMPTY may appear once before ON ERROR");
      syntax.onEmpty = mode;
    } else {
      expect("ERROR");
      if (syntax.onError != Response::Unspecified) fail("JSON_VALUE ON ERROR may appear only once");
      syntax.onError = mode;
    }
    if (value) operands.push_back(value);
    complete(Site::Clauses);
  }
  expect(")");
  Expr result{ExprKind::Call, {begin, previous().range.end}, "", std::move(name), std::move(operands)};
  result.castType = std::move(returnType);
  result.mySqlJsonValue = std::make_shared<const MySqlJsonValueSpec>(std::move(syntax));
  return node(std::move(result));
}



std::vector<BasicJsonTableColumn<NamePart, QualifiedName>>
Parser::jsonTableColumns(std::size_t &count) {
  if (depth_ >= context_.options.limits.nesting)
    fail("JSON_TABLE column nesting limit exceeded", DiagnosticCode::ResourceLimit);
  struct Depth {
    std::size_t &value;
    explicit Depth(std::size_t &depth) : value(depth) { ++value; }
    ~Depth() { --value; }
  } depth(depth_);
  expect("COLUMNS");
  expect("(");
  std::vector<BasicJsonTableColumn<NamePart, QualifiedName>> columns;
  do {
    if (++count > context_.options.limits.columnsPerQuery)
      fail("JSON_TABLE column limit exceeded", DiagnosticCode::ResourceLimit);
    syntaxNode();
    BasicJsonTableColumn<NamePart, QualifiedName> column;
    column.origin.begin = current().range.begin;
    if (eat("NESTED")) {
      column.kind = JsonTableColumnKind::Nested;
      eat("PATH");
      if (current().kind != TokenKind::String)
        fail("JSON_TABLE NESTED PATH requires a string literal");
      column.path = take().value;
      column.children = jsonTableColumns(count);
    } else {
      column.name = namePart();
      if (eat("FOR")) {
        expect("ORDINALITY");
        column.kind = JsonTableColumnKind::Ordinality;
      } else {
        column.type = typeSpec();
        if (eat("EXISTS")) column.kind = JsonTableColumnKind::Exists;
        expect("PATH");
        if (current().kind != TokenKind::String)
          fail("JSON_TABLE PATH requires a string literal");
        column.path = take().value;
        while (column.kind == JsonTableColumnKind::Path &&
               (at("NULL") || at("ERROR") || at("DEFAULT"))) {
          JsonTableResponse response;
          if (eat("NULL")) response.kind = JsonTableResponseKind::Null;
          else if (eat("ERROR")) response.kind = JsonTableResponseKind::Error;
          else {
            expect("DEFAULT");
            response.kind = JsonTableResponseKind::Default;
            if (current().kind != TokenKind::String)
              fail("JSON_TABLE DEFAULT requires a JSON string literal");
            response.json = take().value;
          }
          expect("ON");
          const bool empty = eat("EMPTY");
          if (!empty) expect("ERROR");
          auto &slot = empty ? column.onEmpty : column.onError;
          if (slot.kind != JsonTableResponseKind::Unspecified)
            fail("JSON_TABLE response specified more than once for the same event");
          slot = std::move(response);
        }
      }
    }
    column.origin.end = previous().range.end;
    columns.push_back(std::move(column));
  } while (eat(","));
  expect(")");
  return columns;
}
TableSource Parser::jsonTableSource() {
  TableSource source;
  source.range.begin = current().range.begin;
  expect("JSON_TABLE");
  expect("(");
  auto json = std::make_shared<JsonTableSyntax>();
  json->document = expression();
  requireScalar(json->document);
  expect(",");
  if (current().kind != TokenKind::String)
    fail("JSON_TABLE row path requires a string literal");
  json->path = take().value;
  std::size_t count = 0;
  json->columns = jsonTableColumns(count);
  expect(")");
  source.alias = alias(true);
  if (!source.alias) fail("JSON_TABLE requires a table alias");
  source.jsonTable = std::move(json);
  source.range.end = previous().range.end;
  return source;
}
} // namespace navidog::sql::compiler
