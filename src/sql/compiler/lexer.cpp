#include "parser.hpp"
#include "firebird_numeric.hpp"
#include "mysql_variables.hpp"
#include "quesail/sql/compiler/dialect_features.hpp"
#include "quesail/sql/warehouse_quoted_token.hpp"
#include "sql_literal.hpp"
#include "spark_literals.hpp"
#include "sqlserver_local_scalar.hpp"
#include <array>
#include <algorithm>
#include <cctype>

namespace quesail::sql::compiler {
namespace {
bool alpha(unsigned char c) {
  return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || c == '_' ||
         c >= 128;
}
bool digit(unsigned char c) { return c >= '0' && c <= '9'; }

// IoTDB accepts bare ISO dates and timestamps in comparison and insert expressions.
std::size_t ioTDbDateTimeLength(std::string_view value) {
  const auto digits = [&](std::size_t offset, std::size_t length) {
    if (offset + length > value.size()) return false;
    for (const auto ch : value.substr(offset, length))
      if (!digit(ch)) return false;
    return true;
  };
  if (!digits(0, 4) || !digits(5, 2) || !digits(8, 2) || value[4] != '-' || value[7] != '-')
    return 0;
  std::size_t end = 10;
  if (value.size() > end && (value[end] == 'T' || value[end] == 't' || value[end] == ' ')) {
    const bool explicitSeparator = value[end] != ' ';
    auto time = end + 1;
    while (!explicitSeparator && time < value.size() && value[time] == ' ') ++time;
    if (digits(time, 2) && digits(time + 3, 2) && digits(time + 6, 2) &&
        value[time + 2] == ':' && value[time + 5] == ':') {
      end = time + 8;
      if (end + 1 < value.size() && value[end] == '.' && digit(value[end + 1])) {
        ++end;
        while (end < value.size() && digit(value[end])) ++end;
      }
      if (end < value.size() && (value[end] == 'Z' || value[end] == 'z')) ++end;
      else if (end < value.size() && (value[end] == '+' || value[end] == '-') &&
               digits(end + 1, 2) && digits(end + 4, 2) && value[end + 3] == ':')
        end += 6;
    } else if (explicitSeparator) return 0;
  }
  if (end < value.size() && (alpha(value[end]) || digit(value[end]))) return 0;
  return end;
}
bool word(unsigned char c) { return alpha(c) || digit(c) || c == '$'; }
bool cqlHex(char ch) {
  return digit(ch) || (ch >= 'a' && ch <= 'f') || (ch >= 'A' && ch <= 'F');
}
bool cqlUuid(std::string_view text) {
  if (text.size() < 36 || (text.size() > 36 && word(text[36]))) return false;
  for (std::size_t i = 0; i < 36; ++i) {
    if (i == 8 || i == 13 || i == 18 || i == 23) {
      if (text[i] != '-') return false;
    } else if (!cqlHex(text[i])) return false;
  }
  return true;
}
bool space(unsigned char c) {
  return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f';
}
std::size_t utf8CharacterBytes(std::string_view input, bool allowNul) {
  const auto first = static_cast<unsigned char>(input.front());
  if (first < 128) return first || allowNul ? 1 : 0;
  std::size_t count = 0;
  std::uint32_t codepoint = 0;
  if (first >= 0xc2 && first <= 0xdf) {
    count = 2;
    codepoint = first & 31;
  } else if (first >= 0xe0 && first <= 0xef) {
    count = 3;
    codepoint = first & 15;
  } else if (first >= 0xf0 && first <= 0xf4) {
    count = 4;
    codepoint = first & 7;
  }
  if (!count || input.size() < count) return 0;
  for (std::size_t i = 1; i < count; ++i) {
    const auto next = static_cast<unsigned char>(input[i]);
    if ((next & 0xc0) != 0x80) return 0;
    codepoint = (codepoint << 6) | (next & 63);
  }
  const auto minimum = count == 2 ? 0x80u : count == 3 ? 0x800u : 0x10000u;
  return codepoint >= minimum && codepoint <= 0x10ffff &&
         !(codepoint >= 0xd800 && codepoint <= 0xdfff) ? count : 0;
}
bool validUTF8(Compilation &c) {
  const std::string_view input = c.source.text();
  for (std::size_t i = 0; i < input.size();) {
    if ((i & 4095u) == 0) checkStop(c);
    const auto count = utf8CharacterBytes(input.substr(i), false);
    if (!count) {
      c.report(DiagnosticCode::InvalidEncoding, {i, i + 1}, "expected UTF-8 without NUL bytes");
      return false;
    }
    i += count;
  }
  return true;
}
class Lexer {
public:
  explicit Lexer(Compilation &c, bool opaqueComments, bool recoverSymbols)
      : c(c), s(c.source.text()),
        mysql(isMySqlDialect(c.dialect)),
        pg(c.dialect == Dialect::PostgreSQL),
        oracle(c.dialect == Dialect::Oracle),
        mssql(c.dialect == Dialect::SQLServer),
        sqlite(c.dialect == Dialect::SQLite), opaqueComments(opaqueComments),
        recoverSymbols(recoverSymbols) {}
  void run() {
    const bool google = c.dialect == Dialect::GoogleSql;
    const bool spark = c.dialect == Dialect::SparkSql;
    const bool flink = c.dialect == Dialect::Flink;
    const bool cql = c.dialect == Dialect::Cassandra;
    const bool monetDb = c.dialect == Dialect::MonetDb;
    const bool h2 = c.dialect == Dialect::H2;
    std::optional<bool> h2IndexedParameters;
    auto h2Mode = c.options.extension;
    std::size_t h2StatementStart = 0;
    const auto updateH2LexingMode = [&] {
      const auto start = h2StatementStart;
      h2StatementStart = c.tokens.size();
      std::array<const Token *, 4> words{};
      std::size_t count = 0;
      for (std::size_t index = start; index + 1 < c.tokens.size(); ++index) {
        const auto &token = c.tokens[index];
        if (token.kind == TokenKind::Comment) continue;
        if (count == words.size()) return;
        words[count++] = &token;
      }
      if (count < 3 || words[0]->kind != TokenKind::Word || words[1]->kind != TokenKind::Word ||
          asciiUpper(words[0]->value) != "SET" || asciiUpper(words[1]->value) != "MODE") return;
      if (count == 4 && !(words[2]->kind == TokenKind::Symbol && words[2]->value == "=") &&
          !(words[2]->kind == TokenKind::Word && asciiUpper(words[2]->value) == "TO")) return;
      const auto &mode = *words[count - 1];
      if (mode.kind == TokenKind::Word || mode.kind == TokenKind::Identifier)
        if (const auto next = h2ModeExtension(mode.value)) h2Mode = *next;
    };
    const bool ydb = c.dialect == Dialect::Ydb;
    const bool crate = c.options.extension == SqlExtension::CrateDb;
    const bool firebolt = isFireboltFamily(c.options.extension);
    const bool yellowbrick = c.options.extension == SqlExtension::Yellowbrick;
    const bool edb = c.options.extension == SqlExtension::EdbAdvancedServer;
    const bool drill = c.dialect == Dialect::Drill;
    auto drillQuoting = c.options.drillQuotingState;
    std::size_t drillStatementStart = 0;
    const bool pinot = c.dialect == Dialect::Pinot;
    const bool cubrid = c.dialect == Dialect::Cubrid;
    const bool sqlAnywhere = c.dialect == Dialect::SqlAnywhere;
    const bool sapIq = c.options.extension == SqlExtension::SapIq;
    const bool ksql = c.dialect == Dialect::KsqlDb;
    const bool netezza = c.dialect == Dialect::Netezza;
    const bool voltDb = c.dialect == Dialect::VoltDb;
    const bool couchbase = c.dialect == Dialect::CouchbaseSql;
    const bool db2z = c.options.extension == SqlExtension::Db2ForZos;
    const bool rangePunctuation = pg || oracle || c.options.extension == SqlExtension::MariaDbOracle;
    const bool db2NationalNames = isDb2ForI(c.options.extension) || db2z;
    const auto ksqlWord = [](char ch) {
      return (alpha(ch) && static_cast<unsigned char>(ch) < 128) || digit(ch) || ch == '@';
    };
    const bool snowflake = c.dialect == Dialect::Snowflake;
    const bool impala = c.dialect == Dialect::Impala;
    const bool databend = c.dialect == Dialect::Databend;
    while (i < s.size() && c.diagnostics.empty()) {
      checkStop(c);
      if (space(s[i]) || (pg && s[i] == '\v')) {
        ++i;
        continue;
      }
      if (c.tokens.size() >= c.options.limits.tokens) {
        c.report(DiagnosticCode::ResourceLimit, {i, i}, "token limit exceeded");
        break;
      }
      const auto start = i;
      if (couchbase && couchbaseToken(start)) continue;
      if (ydb && s.compare(i, 2, "@@") == 0) {
        i += 2;
        std::string value;
        while (i < s.size() && s.compare(i, 2, "@@") != 0) {
          if ((i & 4095u) == 0) checkStop(c);
          value += s[i++];
        }
        while (s.compare(i, 4, "@@@@") == 0) {
          value += "@@";
          i += 4;
          while (i < s.size() && s.compare(i, 2, "@@") != 0) {
            if ((i & 4095u) == 0) checkStop(c);
            value += s[i++];
          }
        }
        if (i == s.size()) error(start, "unterminated YDB multi-line string");
        else {
          i += 2;
          emit(TokenKind::String, start, std::move(value));
        }
        continue;
      }
      if (ydb && s[i] == '$') {
        ++i;
        if (i == s.size() || !alpha(s[i]) || static_cast<unsigned char>(s[i]) >= 128) {
          error(start, "expected the name of a YDB parameter");
          continue;
        }
        do {
          if ((i & 4095u) == 0) checkStop(c);
          ++i;
        } while (i < s.size() && (alpha(s[i]) || digit(s[i])) && static_cast<unsigned char>(s[i]) < 128);
        emit(TokenKind::Parameter, start);
        continue;
      }
      if (cql) {
        if (s.compare(i, 2, "$$") == 0) {
          const auto close = s.find("$$", i + 2);
          if (close == std::string::npos) {
            i = s.size();
            error(start, "unterminated CQL dollar string");
          } else {
            i = close + 2;
            emit(TokenKind::String, start, s.substr(start + 2, close - start - 2));
          }
          continue;
        }
        if (cqlHex(s[i]) && cqlUuid(std::string_view(s).substr(i))) {
          i += 36;
          emit(TokenKind::CqlUuid, start);
          continue;
        }
        if (s.compare(i, 2, "0x") == 0 || s.compare(i, 2, "0X") == 0) {
          i += 2;
          while (i < s.size() && cqlHex(s[i])) {
            if ((i & 4095u) == 0) checkStop(c);
            ++i;
          }
          const auto digits = i - start - 2;
          if (digits % 2 || (i < s.size() && word(s[i])))
            error(start, "invalid CQL hexadecimal blob literal");
          else emit(TokenKind::BinaryLiteral, start);
          continue;
        }
      }
      if (google || spark || impala) {
        if (const auto literal = ::quesail::sql::detail::warehouseQuotedToken(s, i, google, !impala)) {
          warehouseQuoted(start, *literal, google);
          continue;
        }
      }
      if ((s.compare(i, 2, "--") == 0 &&
           (!mysql || i + 2 == s.size() || space(s[i + 2]))) ||
          ((mysql || google || monetDb) && s[i] == '#') || ((drill || sqlAnywhere || h2) && s.compare(i, 2, "//") == 0)) {
        while (i < s.size() && s[i] != '\r' && s[i] != '\n')
          ++i;
        if (ydb && c.tokens.empty() && s.compare(start, i - start, "--!ansi_lexer") == 0)
          c.options.ydbAnsiLexer = true;
        emit(TokenKind::Comment, start);
        continue;
      }
      if (!opaqueComments && s.compare(i, 4, "/*T!") == 0 && mysql) {
        tidbFeatureComment();
        continue;
      }
      constexpr std::string_view tiDbHiddenIndex = "/*!80000 INVISIBLE */";
      if (!opaqueComments && c.dialect == Dialect::TiDB &&
          s.compare(i, tiDbHiddenIndex.size(), tiDbHiddenIndex) == 0) {
        i += tiDbHiddenIndex.size();
        emit(TokenKind::Word, start, "INVISIBLE");
        continue;
      }
      if (s.compare(i, 2, "/*") == 0) {
        if (!opaqueComments && !sqlAnywhere && i + 2 < s.size() &&
            (s[i + 2] == '!' || s[i + 2] == '+' ||
             (s[i + 2] == 'M' && i + 3 < s.size() && s[i + 3] == '!'))) {
          c.report(
              DiagnosticCode::UnsupportedSyntax, {i, i + 3},
              "executable comments and optimizer hints are not supported yet");
          break;
        }
        i += 2;
        std::size_t depth = 1;
        while (i < s.size() && depth) {
          if (s.compare(i, 2, "/*") == 0 && (pg || mssql || spark || sqlAnywhere || h2 || monetDb)) {
            ++depth;
            i += 2;
          } else if (s.compare(i, 2, "*/") == 0) {
            --depth;
            i += 2;
          } else
            ++i;
        }
        if (depth)
          error(start, "unterminated block comment");
        else
          emit(TokenKind::Comment, start);
        continue;
      }
      if (s[i] == '$' && (c.dialect == Dialect::InfluxDb3 || c.dialect == Dialect::QuestDb) &&
          i + 1 < s.size() && (digit(s[i + 1]) || (c.dialect == Dialect::InfluxDb3 && alpha(s[i + 1])))) {
        ++i;
        while (i < s.size() && (alpha(s[i]) || digit(s[i]))) ++i;
        emit(TokenKind::Parameter, start);
        continue;
      }
      if (h2 && s[i] == ';') h2IndexedParameters.reset();
      if (h2 && (s[i] == '?' || (s[i] == '$' && s.compare(i, 2, "$$") != 0))) {
        ++i;
        const auto begin = i;
        unsigned index = 0;
        while (i < s.size() && digit(s[i])) {
          if ((i & 4095u) == 0) checkStop(c);
          if (index <= 100000) index = index * 10 + unsigned(s[i] - '0');
          ++i;
        }
        const bool indexed = i != begin;
        if (indexed && (index == 0 || index > 100000))
          error(start, "H2 parameter index must be between 1 and 100000");
        else if (h2IndexedParameters && *h2IndexedParameters != indexed)
          error(start, "H2 cannot mix indexed and anonymous parameters in one statement");
        else {
          h2IndexedParameters = indexed;
          emit(TokenKind::Parameter, start);
        }
        continue;
      }
      if (s[i] == '$' && (pg || ((h2 || snowflake || databend) && s.compare(i, 2, "$$") == 0))) {
        if (i + 1 < s.size() && digit(s[i + 1])) {
          i += 2;
          while (i < s.size() && digit(s[i]))
            ++i;
          if (s[start + 1] == '0')
            error(start,
                  "parameter index must be positive without leading zeroes");
          else
            emit(TokenKind::Parameter, start);
          continue;
        }
        auto end = i + 1;
        if (end < s.size() && alpha(s[end]))
          while (end < s.size() && (alpha(s[end]) || digit(s[end])))
            ++end;
        if (end < s.size() && s[end] == '$') {
          const auto tag = s.substr(i, end - i + 1);
          auto close = s.find(tag, end + 1);
          if (close == std::string::npos) {
            i = s.size();
            error(start, "unterminated dollar string");
          } else {
            i = close + tag.size();
            emit(TokenKind::String, start, s.substr(end + 1, close - end - 1));
          }
          continue;
        }
      }
      if ((oracle || c.dialect == Dialect::Firebird) &&
          (s[i] == 'q' || s[i] == 'Q') && i + 2 < s.size() &&
          s[i + 1] == '\'') {
        char open = s[i + 2];
        const char close = oracleAlternativeQuoteCloser(open);
        if (space(open) || open == '\'') {
          i += 3;
          error(start, "invalid alternative quote delimiter");
          continue;
        }
        auto end = s.find(std::string(1, close) + "'", i + 3);
        if (end == std::string::npos) {
          i = s.size();
          error(start, "unterminated alternative string");
        } else {
          i = end + 2;
          emit(TokenKind::String, start, s.substr(start + 3, end - start - 3));
        }
        continue;
      }
      if ((h2 || monetDb) && unicodeQuoteAt(i)) {
        if (h2) h2UnicodeQuoted(start);
        else monetDbUnicodeQuoted(start);
        continue;
      }
      if (monetDb && i + 1 < s.size() && s[i + 1] == '\'') {
        const auto prefix = s[i];
        if (prefix == 'e' || prefix == 'E' || prefix == 'r' || prefix == 'R') {
          const bool escapes = prefix == 'e' || prefix == 'E';
          ++i;
          quoted(start, '\'', TokenKind::String, escapes);
          continue;
        }
        if (prefix == 'x' || prefix == 'X') {
          i += 2;
          std::string digits;
          while (i < s.size() && (cqlHex(s[i]) || space(s[i]))) {
            if ((i & 4095u) == 0) checkStop(c);
            if (cqlHex(s[i])) digits += s[i];
            ++i;
          }
          if (i == s.size() || s[i] != '\'' || digits.size() % 2)
            error(start, "invalid MonetDB hexadecimal blob");
          else {
            ++i;
            emit(TokenKind::BinaryLiteral, start, asciiUpper(digits));
          }
          continue;
        }
      }
      if ((pg && (s[i] == 'e' || s[i] == 'E')) ||
          ((mssql || sqlAnywhere || h2) && (s[i] == 'n' || s[i] == 'N'))) {
        if (i + 1 < s.size() && s[i + 1] == '\'') {
          const bool escapes = pg;
          ++i;
          quoted(start, '\'', TokenKind::String, escapes);
          continue;
        }
      }
      if (c.dialect == Dialect::Firebird && (s[i] == 'x' || s[i] == 'X') &&
          i + 1 < s.size() && s[i + 1] == '\'') {
        firebirdBinaryString(start);
        continue;
      }
      if (athenaLex == AthenaLex::Hive && (s[i] == '\'' || s[i] == '"')) {
        quoted(start, s[i], TokenKind::String, true);
        continue;
      }
      if (s[i] == '\'') {
        quoted(start, '\'', TokenKind::String,
               monetDb || (ydb && !c.options.ydbAnsiLexer) || snowflake || databend ||
               (cubrid && c.options.cubridBackslashEscapes) || (mysql && !c.options.mysqlNoBackslashEscapes));
        continue;
      }
      if ((databend || c.options.extension == SqlExtension::Athena) && s[i] == '`') {
        quoted(start, '`', TokenKind::Identifier, false);
        continue;
      }
      if (c.dialect == Dialect::Access && s[i] == '#') {
        quoted(start, '#', TokenKind::AccessDateTime, false);
        continue;
      }
      if (drill) {
        const auto mode = drillQuoting.effective(c.options.drillIdentifierQuote);
        if (s[i] == '"' || s[i] == '`') {
          const bool accepted = mode == DrillIdentifierQuote::Backtick ? s[i] == '`' :
              mode == DrillIdentifierQuote::DoubleQuote && s[i] == '"';
          if (accepted) quoted(start, s[i], TokenKind::Identifier, false);
          else {
            ++i;
            error(start, "identifier quote does not match the configured Apache Drill lexical mode");
          }
          continue;
        }
        if (s[i] == '[' && mode == DrillIdentifierQuote::Bracket) {
          quoted(start, ']', TokenKind::Identifier, false);
          continue;
        }
      }
      if (flink && s[i] == '"') {
        ++i;
        error(start, "Flink uses backticks for quoted identifiers and single quotes for strings");
        continue;
      }
      if (s[i] == '"') {
        const bool identifier = sqlAnywhere ? c.options.sqlAnywhereQuotedIdentifier :
            cubrid ? c.options.cubridAnsiQuotes :
            ydb ? c.options.ydbAnsiLexer : mssql ? c.options.tsqlQuotedIdentifier() :
            c.dialect != Dialect::Access && c.dialect != Dialect::IoTDbTree &&
                (!mysql || c.options.mysqlAnsiIdentifiers());
        quoted(start, '"',
               identifier ? TokenKind::Identifier : TokenKind::String,
               (ydb && !identifier) || (cubrid && !identifier && c.options.cubridBackslashEscapes) ||
               (mysql && !identifier && !c.options.mysqlNoBackslashEscapes));
        continue;
      }
      if (h2 && s[i] == '`') {
        const auto count = c.tokens.size();
        quoted(start, '`', TokenKind::Identifier, false);
        if (c.tokens.size() != count) c.tokens.back().value = asciiUpper(c.tokens.back().value);
        continue;
      }
      if (s[i] == '`' && (mysql || sqlite || flink || ydb || cubrid || (sqlAnywhere && !sapIq) || ksql || c.dialect == Dialect::IoTDbTree)) {
        quoted(start, '`', TokenKind::Identifier, ydb && !c.options.ydbAnsiLexer);
        continue;
      }
      if (s[i] == '[' && h2 && h2Mode == SqlExtension::H2MsSqlServer) {
        quoted(start, ']', TokenKind::Identifier, false, false);
        continue;
      }
      if (s[i] == '[' && (mssql || sqlite || cubrid || sqlAnywhere || c.dialect == Dialect::Access)) {
        quoted(start, ']', TokenKind::Identifier, false);
        continue;
      }
      if (mysql && s[i] == '@') {
        ++i;
        if (rolePrefix == RolePrefix::Accounts || rolePrefix == RolePrefix::Definer) {
          emit(TokenKind::Symbol, start);
          continue;
        }
        const bool system = i < s.size() && s[i] == '@';
        if (system)
          ++i;
        const auto nameStart = i;
        if (!system && i < s.size() && (s[i] == '`' || s[i] == '\'' || s[i] == '"')) {
          const auto delimiter = s[i];
          const bool string = delimiter == '\'' || (delimiter == '"' && !c.options.mysqlAnsiIdentifiers());
          quoted(start, delimiter, TokenKind::Variable, string && !c.options.mysqlNoBackslashEscapes);
          continue;
        }
        if (!system) {
          while (i < s.size() && mySqlVariableWordCharacter(s[i])) ++i;
          emit(i == nameStart ? TokenKind::Symbol : TokenKind::Variable, start);
          continue;
        }
        while (i < s.size() && word(s[i]))
          ++i;
        if (system && i < s.size() && s[i] == '.') {
          ++i;
          while (i < s.size() && word(s[i]))
            ++i;
        }
        if (i == nameStart || s[i - 1] == '.') {
          c.report(
              DiagnosticCode::UnsupportedSyntax, {start, i},
              "quoted or incomplete MySQL variable spelling is not supported");
        } else
          emit(TokenKind::Variable, start);
        continue;
      }
      if (mssql && s[i] == '@') {
        ++i;
        while (i < s.size() && (word(s[i]) || s[i] == '#' || s[i] == '@')) ++i;
        const auto name = std::string_view(s).substr(start, i - start);
        emit(sqlServerSystemRegister(name) ? TokenKind::Variable : TokenKind::Parameter, start);
        continue;
      }
      if (google && s[i] == '@') {
        ++i;
        if (i == s.size() || !alpha(s[i])) {
          error(start, "expected an unquoted GoogleSQL parameter name");
          continue;
        }
        do { ++i; } while (i < s.size() && word(s[i]) && s[i] != '$');
        emit(TokenKind::Parameter, start);
        continue;
      }
      if (c.options.extension == SqlExtension::Vitess && s[i] == ':' &&
          (i + 1 == s.size() || s[i + 1] != '=')) {
        ++i;
        if (i < s.size() && digit(s[i])) {
          while (i < s.size() && digit(s[i])) {
            if ((i & 4095u) == 0) checkStop(c);
            ++i;
          }
        } else {
          if (i < s.size() && s[i] == ':') ++i;
          const auto bindLetter = [](char ch) {
            return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || ch == '_' || ch == '$';
          };
          if (i == s.size() || !bindLetter(s[i])) {
            error(start, "expected a Vitess bind variable name");
            continue;
          }
          do {
            if ((i & 4095u) == 0) checkStop(c);
            ++i;
          } while (i < s.size() && (bindLetter(s[i]) || digit(s[i]) || s[i] == '.'));
        }
        emit(TokenKind::Parameter, start);
        continue;
      }
      if ((s[i] == ':' && (oracle || sqlite || sqlAnywhere || c.dialect == Dialect::Db2) && i + 1 < s.size() &&
           s[i + 1] != ':' && s[i + 1] != '=') ||
          (s[i] == '@' && sqlite) || (s[i] == '$' && sqlite)) {
        ++i;
        while (i < s.size() && word(s[i]))
          ++i;
        if (i == start + 1)
          error(start, "expected parameter name");
        else if (c.options.extension == SqlExtension::CloudflareD1)
          c.report(DiagnosticCode::UnsupportedSyntax, {start, i},
                   "Cloudflare D1 bindings require ? or ?NNN parameters");
        else
          emit(TokenKind::Parameter, start);
        continue;
      }
      if (ydb && s[i] == '?') {
        ++i;
        emit(TokenKind::Symbol, start);
        continue;
      }
      if (s[i] == '?' && (mysql || sqlite || c.dialect == Dialect::Firebird ||
                           c.dialect == Dialect::Trino || c.dialect == Dialect::Db2 ||
                           c.options.extension == SqlExtension::Dameng || google || snowflake || c.dialect == Dialect::Dremio ||
                           c.dialect == Dialect::Kylin || c.dialect == Dialect::SapHana || c.dialect == Dialect::Phoenix ||
                           c.dialect == Dialect::Informix || isMppSql(c.dialect) || c.dialect == Dialect::Tdengine ||
                           isIgniteSql(c.dialect) || isInterSystemsSql(c.dialect) || c.dialect == Dialect::Access ||
                           isEmbeddedJavaSql(c.dialect) || cql || monetDb || crate || drill || c.dialect == Dialect::Druid || pinot || cubrid ||
                           sqlAnywhere || voltDb || isTimesTenFamily(c.options.extension) ||
                           (spark && c.options.extension != SqlExtension::Hive))) {
        ++i;
        if (sqlite)
          while (i < s.size() && digit(s[i]))
            ++i;
        emit(TokenKind::Parameter, start);
        continue;
      }
      const auto mysqlBinaryName = [&](std::size_t at) {
        if (!mysql || at + 1 >= s.size() || s[at] != '0') return false;
        const auto next = s[at + 1];
        return next == 'x' || next == 'X' || next == 'b' || next == 'B';
      };
      // Preserve MySQL binary literal spelling as one token. Its grammar
      // position determines whether the bytes are a string or numeric value.
      if (mysql && i + 1 < s.size()) {
        const auto prefix = s[i];
        const auto next = s[i + 1];
        if (mysqlBinaryName(i)) {
          const bool qualified = !c.tokens.empty() && c.tokens.back().kind == TokenKind::Symbol &&
                                 c.tokens.back().value == ".";
          i += 2;
          while (i < s.size() && word(s[i])) ++i;
          const auto spelling = std::string_view(s).substr(start, i - start);
          const bool literal = !qualified && (c.dialect == Dialect::TiDB || mySqlBinaryLiteral(spelling));
          emit(literal ? TokenKind::BinaryLiteral : TokenKind::Word, start);
          continue;
        }
        if ((prefix == 'x' || prefix == 'X' || prefix == 'b' || prefix == 'B') &&
            next == '\'') {
          i = s.find('\'', i + 2);
          if (i == std::string::npos) {
            i = s.size();
            error(start, "unterminated MySQL binary literal");
          } else {
            ++i;
            emit(TokenKind::BinaryLiteral, start);
          }
          continue;
        }
      }
      if ((sqlite || h2 || c.dialect == Dialect::Trino) && (s[i] == 'x' || s[i] == 'X') && i + 1 < s.size() && s[i+1] == '\'') {
        const auto end = s.find('\'', i + 2);
        if (end == std::string::npos) {
          i = s.size();
          error(start, "unterminated hexadecimal binary literal");
        } else {
          i = end + 1;
          emit(TokenKind::BinaryLiteral, start);
        }
        continue;
      }
      if ((google || h2) && googleSqlHexIntegerPrefix(std::string_view(s).substr(i))) {
        i += 2;
        const auto firstDigit = i;
        while (i < s.size() && cqlHex(s[i])) {
          if ((i & 4095u) == 0) checkStop(c);
          ++i;
          if (h2 && i + 1 < s.size() && s[i] == '_' && cqlHex(s[i + 1])) ++i;
        }
        if ((!h2 && i == firstDigit) || (i < s.size() && word(s[i]))) {
          while (i < s.size() && word(s[i])) {
            if ((i & 4095u) == 0) checkStop(c);
            ++i;
          }
          error(start, "expected a hexadecimal integer followed by a token separator");
        } else if (h2) {
          auto value = s.substr(start, i - start);
          value.erase(std::remove(value.begin(), value.end(), '_'), value.end());
          emit(TokenKind::Number, start, std::move(value));
        } else {
          emit(TokenKind::Number, start);
        }
        continue;
      }
      if ((mssql || sqlAnywhere) && (s.compare(i, 2, "0x") == 0 || s.compare(i, 2, "0X") == 0)) {
        i += 2;
        while (i < s.size() && word(s[i])) ++i;
        emit(TokenKind::BinaryLiteral, start);
        continue;
      }
      if (c.dialect == Dialect::Firebird && (s.compare(i, 2, "0x") == 0 || s.compare(i, 2, "0X") == 0)) {
        i += 2;
        while (i < s.size() && word(s[i])) ++i;
        if (!firebirdHexInteger(s.substr(start, i - start))) {
          error(start, "Firebird hexadecimal integers require 1 to 32 hexadecimal digits");
          continue;
        }
        if (i - start > 18 && featureStatus(c.dialect, c.options, SqlFeature::FirebirdWideHexLiteral) != FeatureStatus::Available) {
          c.report(DiagnosticCode::UnsupportedVersion, {start, i}, "hexadecimal integers above 64 bits require Firebird 4.0.1 or later");
          continue;
        }
        emit(TokenKind::Number, start);
        continue;
      }
      if (c.dialect == Dialect::IoTDbTree && digit(s[i])) {
        if (const auto length = ioTDbDateTimeLength(std::string_view(s).substr(i))) {
          i += length;
          emit(TokenKind::IoTDbTreeDateTime, start);
          continue;
        }
      }
      if (ydb && s[i] == '0' && i + 1 < s.size() &&
          std::string_view("bBoOxX").find(s[i + 1]) != std::string_view::npos) {
        i += 2;
        while (i < s.size() && (alpha(s[i]) || digit(s[i]))) {
          if ((i & 4095u) == 0) checkStop(c);
          ++i;
        }
        emit(TokenKind::YdbNumber, start);
        continue;
      }
      const bool leadingFraction = !couchbase && s[i] == '.' && i + 1 < s.size() && digit(s[i + 1]);
      if (spark && (digit(s[i]) || (c.options.extension != SqlExtension::Hive && leadingFraction))) {
        sparkNumber();
        continue;
      }
      if (digit(s[i]) || (!spark && !ydb && leadingFraction && !mysqlBinaryName(i + 1))) {
        while (i < s.size() && digit(s[i]))
          ++i;
        if (ksql && i > start && i < s.size() && ksqlWord(s[i])) {
          const auto endDigits = i;
          auto identifierEnd = i;
          while (identifierEnd < s.size() && ksqlWord(s[identifierEnd])) {
            if ((identifierEnd & 4095u) == 0) checkStop(c);
            ++identifierEnd;
          }
          const bool exponent = s[i] == 'e' || s[i] == 'E';
          const bool signedExponent = identifierEnd == i + 1 && exponent &&
              identifierEnd + 1 < s.size() && (s[identifierEnd] == '+' || s[identifierEnd] == '-') &&
              digit(s[identifierEnd + 1]);
          const bool unsignedExponent = exponent && i + 1 < identifierEnd &&
              std::all_of(s.begin() + i + 1, s.begin() + identifierEnd, digit);
          if (!signedExponent && !unsignedExponent) {
            i = identifierEnd;
            emit(TokenKind::Word, start);
            continue;
          }
          i = endDigits;
        }
        // Oracle treats a storage suffix as a following word. In expression
        // context the same token can be an alias, while E+3 is an exponent.
        if (oracle && i > start && i < s.size() && std::string_view("kKmMgGtTpPeE").find(s[i]) != std::string_view::npos &&
            (i + 1 == s.size() || (!word(s[i + 1]) && ((s[i] != 'e' && s[i] != 'E') ||
                                                   (s[i + 1] != '+' && s[i + 1] != '-'))))) {
          emit(TokenKind::Number, start);
          continue;
        }
        if (i < s.size() && s[i] == '.' && (!rangePunctuation || s.compare(i, 2, "..") != 0)) {
          ++i;
          while (i < s.size() && digit(s[i]))
            ++i;
        }
        if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
          ++i;
          if (i < s.size() && (s[i] == '+' || s[i] == '-'))
            ++i;
          auto digits = i;
          while (i < s.size() && digit(s[i]))
            ++i;
          if (digits == i) {
            error(start, "expected exponent digits");
            continue;
          }
        }
        if (i < s.size() && alpha(s[i])) {
          if (c.options.extension == SqlExtension::MySqlNdb &&
              std::string_view("kKmMgG").find(s[i]) != std::string_view::npos &&
              (i + 1 == s.size() || !word(s[i + 1])) &&
              std::string_view(s).substr(start, i - start).find_first_not_of("0123456789") == std::string_view::npos) {
            const auto option = std::find_if(c.tokens.rbegin(), c.tokens.rend(), [](const Token &token) {
              return token.kind != TokenKind::Comment && !(token.kind == TokenKind::Symbol && token.value == "=");
            });
            if (option != c.tokens.rend() && option->kind == TokenKind::Word) {
              const auto name = asciiUpper(option->value);
              if (name == "INITIAL_SIZE" || name == "UNDO_BUFFER_SIZE" ||
                  name == "REDO_BUFFER_SIZE" || name == "EXTENT_SIZE") {
                emit(TokenKind::Number, start);
                continue;
              }
            }
          }
          if (db2z && (s[i] == 'G' || s[i] == 'g') &&
              (i + 1 == s.size() || (!word(s[i + 1]) && s[i + 1] != '@' && s[i + 1] != '#' && s[i + 1] != '$')) &&
              std::string_view(s).substr(start, i - start).find_first_not_of("0123456789") == std::string_view::npos) {
            const auto clause = std::find_if(c.tokens.rbegin(), c.tokens.rend(),
                                             [](const Token &token) { return token.kind != TokenKind::Comment; });
            if (clause != c.tokens.rend() && clause->kind == TokenKind::Word && asciiUpper(clause->value) == "DSSIZE") {
              ++i;
              emit(TokenKind::Db2zGigabytes, start);
              continue;
            }
          }
          if (ydb) {
            while (i < s.size() && (alpha(s[i]) || digit(s[i]))) {
              if ((i & 4095u) == 0) checkStop(c);
              ++i;
            }
            emit(TokenKind::YdbNumber, start);
            continue;
          }
          if ((c.dialect == Dialect::QuestDb || c.dialect == Dialect::Tdengine ||
               c.options.extension == SqlExtension::KwDb) && s.substr(start, i - start)
                                                  .find_first_not_of("0123456789") == std::string_view::npos) {
            while (i < s.size() && word(s[i])) ++i;
            emit(TokenKind::Duration, start);
            continue;
          }
          error(start, "unsupported numeric literal suffix");
          continue;
        }
        emit(TokenKind::Number, start);
        continue;
      }
      if (mssql && s[i]=='$') {
        ++i;
        while (i<s.size() && word(s[i])) ++i;
        emit(TokenKind::Symbol,start);
        continue;
      }
      if (mssql && s[i]=='#') {
        ++i;
        if (i<s.size() && s[i]=='#') ++i;
        const auto name=i;
        while (i<s.size() && word(s[i])) ++i;
        if (i==name) error(start,"expected temporary table name");
        else emit(TokenKind::Word,start);
        continue;
      }
      if ((ydb || crate || firebolt || ksql || yellowbrick) && static_cast<unsigned char>(s[i]) >= 128) {
        i += utf8CharacterBytes(std::string_view(s).substr(i), false);
        error(start, "names with non-ASCII characters must be quoted for this dialect");
        continue;
      }
      const auto nationalIdentifierCharacter = [](char ch) { return ch == '@' || ch == '#' || ch == '$'; };
      if (alpha(s[i]) || ((sqlAnywhere || db2NationalNames) && nationalIdentifierCharacter(s[i])) ||
          (isInterSystemsSql(c.dialect) && s[i] == '%' && i + 1 < s.size() && alpha(s[i + 1]))) {
        ++i;
        while (i < s.size() && (ksql ? ksqlWord(s[i]) :
               word(s[i]) || ((cubrid || edb) && s[i] == '#') ||
               ((sqlAnywhere || db2NationalNames) && nationalIdentifierCharacter(s[i]))) &&
               (!cubrid || s[i] != '$') && (!(ydb || crate || firebolt || yellowbrick) || static_cast<unsigned char>(s[i]) < 128) &&
               (!(ydb || firebolt) || s[i] != '$'))
          ++i;
        if (yellowbrick && std::string_view(s).substr(start, i - start).find('$') != std::string_view::npos) {
          error(start, "Yellowbrick unquoted identifiers cannot contain a dollar sign");
        } else if (netezza && s[start] == '_') {
          const auto name = asciiUpper(std::string_view(s).substr(start, i - start));
          if (name == "_SYS_START" || name == "_SYS_END") emit(TokenKind::Word, start);
          else error(start, "Netezza regular identifiers must start with a letter");
        } else emit(TokenKind::Word, start);
        continue;
      }
      if (pg && postgresOperator()) {
        emit(TokenKind::Symbol, start);
        continue;
      }
      if ((pg || oracle || ksql || snowflake || c.options.extension == SqlExtension::Spanner ||
           drill || (spark && c.options.extension != SqlExtension::Hive)) && s.compare(i, 2, "=>") == 0) {
        i += 2;
        emit(TokenKind::Symbol, start);
        continue;
      }
      bool combined = false;
      if (rangePunctuation && s.compare(i, 2, "..") == 0) {
        i += 2;
        emit(TokenKind::Symbol, start);
        continue;
      }
      if ((c.dialect == Dialect::MySQL || c.dialect == Dialect::TiDB || ksql) && s.compare(i, 2, "->") == 0) {
        i += !ksql && s.compare(i, 3, "->>") == 0 ? 3 : 2;
        emit(TokenKind::Symbol, start);
        continue;
      }
      if ((sqlite || couchbase) && s.compare(i, 2, "==") == 0) {
        i += 2;
        emit(TokenKind::Symbol, start);
        continue;
      }
      if (mssql && i + 1 < s.size() && s[i + 1] == '=' &&
          std::string_view("+-*/%&^|").find(s[i]) != std::string_view::npos) {
        i += 2;
        emit(TokenKind::Symbol, start);
        continue;
      }
      for (auto op : {"<=>", "::", "<=", ">=", "<>", "!=", "||", "&&", ":="}) {
        if (s.compare(i, std::char_traits<char>::length(op), op) == 0) {
          i += std::char_traits<char>::length(op);
          emit(TokenKind::Symbol, start);
          combined = true;
          break;
        }
      }
      if (combined)
        continue;
      if (((cql || couchbase) && std::string_view("{}[]").find(s[i]) != std::string_view::npos) ||
          ((cubrid || crate || drill) && (s[i] == '{' || s[i] == '}')) ||
          (couchbase && s[i] == '^') || ((oracle || c.dialect == Dialect::Informix) && s[i] == '@') || (c.dialect == Dialect::Access && s[i] == '&') ||
          (isInterSystemsSql(c.dialect) && s[i] == '[') || ((pg || google || spark || snowflake || isDataFusionSql(c.dialect) ||
          c.dialect == Dialect::H2 || c.dialect == Dialect::Trino || c.dialect == Dialect::Firebird ||
          c.dialect == Dialect::Ignite3 || drill || ksql) &&
          (s[i] == '[' || s[i] == ']')) ||
          std::string_view("+-*/%=<>!(),.;:").find(s[i]) !=
              std::string_view::npos) {
        ++i;
        emit(TokenKind::Symbol, start);
        if (h2 && s[start] == ';') updateH2LexingMode();
        if (drill && s[start] == ';') {
          if (const auto command = parseDrillQuotingChange(c, c.tokens, drillStatementStart, c.tokens.size() - 1)) {
            if (!command->error) drillQuoting.apply(command->command);
            else if (!opaqueComments && !recoverSymbols)
              c.report(command->error->code, command->error->range, command->error->message);
          }
          drillStatementStart = c.tokens.size();
        }
        continue;
      }
      ++i;
      if (recoverSymbols)
        emit(TokenKind::Symbol, start);
      else
        error(start, "unsupported character in this dialect");
    }
    c.tokens.push_back({TokenKind::End, {i, i}, ""});
  }

private:
  bool couchbaseToken(std::size_t start) {
    const auto asciiNameStart = [](unsigned char ch) { return ch < 128 && alpha(ch); };
    const auto asciiNamePart = [&](unsigned char ch) { return asciiNameStart(ch) || digit(ch); };
    const auto ch = s[i];
    if (ch == '"' || ch == '\'' || ch == '`') {
      couchbaseQuoted(start, ch);
      return true;
    }
    if (ch == '?' || ch == '$') {
      ++i;
      if (ch == '$') {
        if (i < s.size() && s[i] == '0') {
          ++i;
          error(start, "Couchbase SQL++ parameter positions start at one");
          return true;
        }
        const bool positional = i < s.size() && digit(s[i]);
        while (i < s.size() && (positional ? digit(s[i]) : asciiNamePart(s[i]))) {
          if ((i & 4095u) == 0) checkStop(c);
          ++i;
        }
        if (i == start + 1) {
          error(start, "expected Couchbase SQL++ parameter name or position");
          return true;
        }
      }
      emit(TokenKind::Parameter, start);
      return true;
    }
    if (asciiNameStart(ch)) {
      do {
        if ((i & 4095u) == 0) checkStop(c);
        ++i;
      } while (i < s.size() && asciiNamePart(s[i]));
      emit(TokenKind::Word, start);
      return true;
    }
    if (static_cast<unsigned char>(ch) >= 128) {
      i += utf8CharacterBytes(std::string_view(s).substr(i), false);
      error(start, "Couchbase SQL++ non-ASCII identifiers require backticks");
      return true;
    }
    if (!digit(ch)) return false;
    const auto digits = [&] {
      while (i < s.size() && digit(s[i])) {
        if ((i & 4095u) == 0) checkStop(c);
        ++i;
      }
    };
    if (ch == '0') {
      ++i;
      if (i < s.size() && digit(s[i])) {
        digits();
        error(start, "Couchbase SQL++ decimal numbers cannot start with a leading zero");
        return true;
      }
    } else {
      digits();
    }
    if (i + 1 < s.size() && s[i] == '.' && digit(s[i + 1])) {
      ++i;
      digits();
    }
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
      ++i;
      if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
      const auto exponent = i;
      digits();
      if (i == exponent) {
        error(start, "expected Couchbase SQL++ exponent digits");
        return true;
      }
    }
    if (i < s.size() && asciiNameStart(s[i])) {
      while (i < s.size() && asciiNamePart(s[i])) {
        if ((i & 4095u) == 0) checkStop(c);
        ++i;
      }
      error(start, "invalid Couchbase SQL++ number");
      return true;
    }
    emit(TokenKind::Number, start);
    return true;
  }

  void couchbaseQuoted(std::size_t start, char delimiter) {
    const bool identifier = delimiter == '`';
    ++i;
    std::string value;
    std::size_t nextCancellationCheck = i;
    while (i < s.size()) {
      if (i >= nextCancellationCheck) {
        checkStop(c);
        nextCancellationCheck = i + 4096;
      }
      const auto ch = s[i++];
      if (ch == delimiter) {
        if (delimiter != '"' && i < s.size() && s[i] == delimiter) {
          value += delimiter;
          ++i;
          continue;
        }
        emit(identifier ? TokenKind::Identifier : TokenKind::String, start, std::move(value));
        return;
      }
      if (ch == '\\' && !identifier) {
        const auto escape = i - 1;
        const auto decoded = decodeCouchbaseSqlEscape(std::string_view(s).substr(escape));
        if (!decoded) {
          c.report(DiagnosticCode::LexicalError, {escape, std::min(escape + 2, s.size())},
                   "invalid Couchbase SQL++ escape sequence");
          return;
        }
        value.append(decoded->bytes.data(), decoded->decodedWidth);
        i = escape + decoded->encodedWidth;
      } else if (static_cast<unsigned char>(ch) < 0x20 && !identifier) {
        error(start, "Couchbase SQL++ string control characters must be escaped");
        return;
      } else {
        value += ch;
      }
    }
    error(start, "unterminated Couchbase SQL++ quoted token");
  }

  void warehouseQuoted(std::size_t start, const ::quesail::sql::detail::WarehouseQuotedToken &literal,
                       bool google) {
    i = literal.end;
    if (!literal.closed) {
      error(start, "unterminated quoted SQL token");
      return;
    }
    const auto body = std::string_view(s).substr(literal.payloadBegin, literal.payloadEnd - literal.payloadBegin);
    std::string value;
    if (google) {
      std::size_t nextCancellationCheck = 0;
      for (std::size_t pos = 0; pos < body.size();) {
        if (pos >= nextCancellationCheck) {
          checkStop(c);
          nextCancellationCheck = pos + 4096;
        }
        const auto ch = body[pos];
        if (ch == '\\' && !literal.raw) {
          const auto decoded = decodeGoogleSqlEscape(body.substr(pos), literal.bytes);
          if (!decoded) {
            const auto offset = literal.payloadBegin + pos;
            c.report(DiagnosticCode::LexicalError, {offset, std::min(offset + 2, literal.payloadEnd)},
                     "invalid GoogleSQL escape sequence");
            return;
          }
          value.append(decoded->bytes.data(), decoded->decodedWidth);
          pos += decoded->encodedWidth;
        } else {
          value += ch;
          ++pos;
        }
      }
      if (literal.identifier && value.empty()) error(start, "empty quoted identifier");
      else if (literal.bytes) emit(TokenKind::BinaryLiteral, start, encodeHexOctets(value));
      else emit(literal.identifier ? TokenKind::Identifier : TokenKind::String, start, std::move(value));
      return;
    }
    for (std::size_t pos = 0; pos < body.size();) {
      const auto ch = body[pos++];
      if (literal.identifier && ch == '`') {
        value += ch;
        ++pos;
      } else if (ch == '\\' && !literal.raw && !literal.identifier) {
        const auto escape = body[pos++];
        switch (escape) {
        case 'b': value += '\b'; break;
        case 'f': value += '\f'; break;
        case 'n': value += '\n'; break;
        case 'r': value += '\r'; break;
        case 't': value += '\t'; break;
        case 'a': value += 'a'; break;
        case 'v': value += 'v'; break;
        case '\\': case '\'': case '"': case '`': case '?': value += escape; break;
        default:
          if (escape == 'u' || escape == 'U' || digit(escape)) {
            c.report(DiagnosticCode::UnsupportedSyntax, {literal.payloadBegin + pos - 2, literal.payloadBegin + pos},
                     "this SQL escape is not modeled by the local lexer");
            return;
          }
          if (escape == '%' || escape == '_') value += '\\';
          value += escape;
          break;
        }
      } else {
        value += ch;
      }
    }
    if (literal.identifier && value.empty()) error(start, "empty quoted identifier");
    else emit(literal.identifier ? TokenKind::Identifier : TokenKind::String, start, std::move(value));
  }
  Compilation &c;
  const std::string &s;
  bool mysql, pg, oracle, mssql, sqlite, opaqueComments, recoverSymbols;
  enum class RolePrefix {
    Start, Set, SetDefault, Accounts, AccountAction, Create, CreateOr, Definition, DefinitionAlgorithm,
    DefinitionAlgorithmValue, Definer, Other
  };
  RolePrefix rolePrefix = RolePrefix::Start;
  enum class AthenaLex { Start, Create, External, Table, Alter, AlterTable, PartitionAction, Hive, Query };
  AthenaLex athenaLex = AthenaLex::Start;
  std::size_t i = 0, trailingSignsEnd = 0;
  void tidbFeatureComment() {
    const auto begin = i;
    const auto end = s.find("*/", i + 4);
    if (end == std::string::npos) {
      i = s.size();
      error(begin, "unterminated TiDB feature comment");
      return;
    }
    auto body = i + 4;
    i = end + 2;
    const auto unsupported = [&] {
      c.report(DiagnosticCode::UnsupportedSyntax, {begin, i},
               "TiDB feature comment needs a supported TiDB DDL option");
    };
    if (c.dialect != Dialect::TiDB) {
      // Other MySQL-compatible servers treat TiDB feature comments as inert.
      emit(TokenKind::Comment, begin);
      return;
    }
    std::string_view tag;
    if (body < end && s[body] == '[') {
      const auto close = s.find(']', body + 1);
      if (close == std::string::npos || close >= end) {
        unsupported();
        return;
      }
      tag = std::string_view(s).substr(body + 1, close - body - 1);
      body = close + 1;
    }
    const auto payload = std::string_view(s).substr(body, end - body);
    const auto first = payload.find_first_not_of(" \t\r\n");
    if (first == std::string_view::npos) {
      unsupported();
      return;
    }
    const auto wordEnd = payload.find_first_of(" \t\r\n(=", first);
    const auto word = asciiUpper(std::string(payload.substr(first, wordEnd - first)));
    const bool clustering = word == "CLUSTERED" || word == "NONCLUSTERED";
    const bool supported =
        (tag == "auto_rand" && word == "AUTO_RANDOM") ||
        (tag == "clustered_index" && clustering) ||
        (tag == "placement" && word == "PLACEMENT") ||
        (tag == "ttl" && (word == "TTL" || word == "TTL_ENABLE" || word == "TTL_JOB_INTERVAL")) ||
        (tag.empty() && (word == "SHARD_ROW_ID_BITS" || word == "PRE_SPLIT_REGIONS" ||
                         word == "AUTO_RANDOM_BASE" || word == "PLACEMENT" ||
                         word == "AUTO_RANDOM" || clustering));
    if (!supported || payload.find("/*") != std::string_view::npos) {
      unsupported();
      return;
    }
    auto options = c.options;
    options.limits.tokens -= c.tokens.size();
    Compilation fragment(c.dialect, std::string(payload), std::move(options), c.source.name());
    lex(fragment, false, recoverSymbols);
    for (const auto &diagnostic : fragment.diagnostics)
      c.report(diagnostic.code, {body + diagnostic.range.begin, body + diagnostic.range.end},
               diagnostic.message);
    if (!c.diagnostics.empty()) return;
    for (auto &token : fragment.tokens) {
      if (token.kind == TokenKind::End) break;
      if (token.kind == TokenKind::Comment || token.value == ";") {
        unsupported();
        return;
      }
      token.range.begin += body;
      token.range.end += body;
      c.tokens.push_back(std::move(token));
    }
  }
  bool postgresOperator() {
    const bool crate = c.options.extension == SqlExtension::CrateDb;
    if (i < trailingSignsEnd) {
      ++i;
      return true;
    }
    constexpr std::string_view custom = "~!@#%^&|`?";
    constexpr std::string_view ordinary = "+-*/<=>";
    auto end = i;
    auto lastNonSign = i;
    bool keepsTrailingSigns = false;
    while (end < s.size()) {
      const auto ch = s[end];
      const bool customCharacter = custom.find(ch) != std::string_view::npos;
      if ((crate && ch == '?') || (!customCharacter && ordinary.find(ch) == std::string_view::npos) ||
          s.compare(end, 2, "--") == 0 || s.compare(end, 2, "/*") == 0)
        break;
      if ((end & 4095u) == 0) checkStop(c);
      ++end;
      if (ch != '+' && ch != '-') lastNonSign = end;
      keepsTrailingSigns |= customCharacter;
    }
    if (end == i) return false;
    trailingSignsEnd = end;
    i = keepsTrailingSigns ? end : std::max(i + 1, lastNonSign);
    return true;
  }
  void sparkNumber() {
    const auto start = i;
    const bool hive = c.options.extension == SqlExtension::Hive;
    const auto takeDigits = [&] {
      while (i < s.size() && digit(s[i])) {
        if ((i & 4095u) == 0) checkStop(c);
        ++i;
      }
    };
    takeDigits();
    const auto integerEnd = i;
    const bool dot = i < s.size() && s[i] == '.';
    if (dot) {
      ++i;
      takeDigits();
    }
    const auto exponentStart = i;
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
      ++i;
      if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
      const auto firstDigit = i;
      takeDigits();
      if (i == firstDigit) i = exponentStart;
    }
    const auto suffix = sparkNumericSuffix(std::string_view(s).substr(i), !dot && i == exponentStart, hive);
    const auto end = i + suffix;
    if (dot && !hive && end < s.size() && word(s[end])) {
      // Spark requires a boundary after a decimal. Leave the dot for field access.
      i = integerEnd;
      if (i == start) {
        ++i;
        emit(TokenKind::Symbol, start);
      } else {
        emit(TokenKind::Number, start);
      }
      return;
    }
    i = end;
    if (!dot && i < s.size() && word(s[i]) &&
        std::string_view(s).substr(start, i - start).find_first_of("+-") == std::string_view::npos) {
      while (i < s.size() && word(s[i])) {
        if ((i & 4095u) == 0) checkStop(c);
        ++i;
      }
      emit(TokenKind::Word, start);
      return;
    }
    emit(TokenKind::Number, start);
  }
  void emit(TokenKind kind, std::size_t start) {
    emit(kind, start, s.substr(start, i - start));
  }
  void emit(TokenKind kind, std::size_t start, std::string value) {
    if (isFireboltFamily(c.options.extension) && (kind == TokenKind::Word || kind == TokenKind::Identifier) &&
        value.size() > 255 && std::count_if(value.begin(), value.end(), [](unsigned char ch) { return (ch & 0xc0) != 0x80; }) > 255) {
      error(start, "Firebolt identifiers are limited to 255 characters");
      return;
    }
    if (mysql && kind != TokenKind::Comment) {
      if (kind == TokenKind::Symbol && value == ";") {
        rolePrefix = RolePrefix::Start;
      } else if (rolePrefix != RolePrefix::Accounts) {
        const auto keyword = kind == TokenKind::Word ? asciiUpper(value) : std::string{};
        if (rolePrefix == RolePrefix::Definer) {
          if(keyword=="TRIGGER" || keyword=="PROCEDURE" || keyword=="FUNCTION" ||
             keyword=="EVENT" || keyword=="VIEW")rolePrefix=RolePrefix::Other;
        } else if(keyword=="CREATE")
          rolePrefix=RolePrefix::Create;
        else if (rolePrefix == RolePrefix::Create && keyword == "OR")
          rolePrefix = RolePrefix::CreateOr;
        else if (rolePrefix == RolePrefix::CreateOr && keyword == "REPLACE")
          rolePrefix = RolePrefix::Create;
        else if (rolePrefix == RolePrefix::Start && keyword == "ALTER")
          rolePrefix = RolePrefix::Definition;
        else if (c.dialect == Dialect::MySQL && rolePrefix == RolePrefix::Start && (keyword == "DROP" || keyword == "RENAME"))
          rolePrefix = RolePrefix::AccountAction;
        else if (c.dialect == Dialect::MySQL && rolePrefix == RolePrefix::Start && keyword == "CHANGE")
          rolePrefix = RolePrefix::Accounts;
        else if (c.dialect == Dialect::MySQL &&
                 (rolePrefix == RolePrefix::Create || rolePrefix == RolePrefix::Definition || rolePrefix == RolePrefix::AccountAction) &&
                 (keyword == "USER" || keyword == "ROLE"))
          rolePrefix = RolePrefix::Accounts;
        else if ((rolePrefix == RolePrefix::Create || rolePrefix == RolePrefix::Definition) &&
                 keyword == "ALGORITHM")
          rolePrefix = RolePrefix::DefinitionAlgorithm;
        else if (rolePrefix == RolePrefix::DefinitionAlgorithm && kind == TokenKind::Symbol && value == "=")
          rolePrefix = RolePrefix::DefinitionAlgorithmValue;
        else if (rolePrefix == RolePrefix::DefinitionAlgorithmValue &&
                 (keyword == "MERGE" || keyword == "UNDEFINED" || keyword == "TEMPTABLE"))
          rolePrefix = RolePrefix::Definition;
        else if ((rolePrefix == RolePrefix::Create || rolePrefix == RolePrefix::Definition) &&
                 keyword == "DEFINER")
          rolePrefix=RolePrefix::Definer;
        else if (rolePrefix == RolePrefix::Start && keyword == "SET")
          rolePrefix = RolePrefix::Set;
        else if (rolePrefix == RolePrefix::Set && keyword == "DEFAULT")
          rolePrefix = RolePrefix::SetDefault;
        else if ((rolePrefix == RolePrefix::Set || rolePrefix == RolePrefix::SetDefault) && keyword == "ROLE")
          rolePrefix = RolePrefix::Accounts;
        else if (c.dialect == Dialect::MySQL && rolePrefix == RolePrefix::Set && keyword == "PASSWORD")
          rolePrefix = RolePrefix::Accounts;
        else if (c.dialect == Dialect::MySQL && rolePrefix == RolePrefix::Start && (keyword == "GRANT" || keyword == "REVOKE"))
          rolePrefix = RolePrefix::Accounts;
        else
          rolePrefix = RolePrefix::Other;
      }
    }
    if (c.options.extension == SqlExtension::Athena) updateAthenaLex(kind, value);
    c.tokens.push_back({kind, {start, i}, std::move(value)});
  }
  void updateAthenaLex(TokenKind kind, std::string_view value) {
    if (kind == TokenKind::Comment) return;
    if (kind == TokenKind::Symbol && value == ";") {
      athenaLex = AthenaLex::Start;
      return;
    }
    if (athenaLex == AthenaLex::Query || athenaLex == AthenaLex::Hive) return;
    const auto key = kind == TokenKind::Word ? asciiUpper(value) : std::string{};
    switch (athenaLex) {
    case AthenaLex::Start:
      athenaLex = key == "CREATE" ? AthenaLex::Create :
          key == "ALTER" ? AthenaLex::Alter : AthenaLex::Query;
      break;
    case AthenaLex::Create:
      athenaLex = key == "EXTERNAL" ? AthenaLex::External :
          key == "TABLE" ? AthenaLex::Table : AthenaLex::Query;
      break;
    case AthenaLex::External:
      athenaLex = key == "TABLE" ? AthenaLex::Hive : AthenaLex::Query;
      break;
    case AthenaLex::Table:
      if (kind == TokenKind::Symbol && value == "(") athenaLex = AthenaLex::Hive;
      else if (key == "AS" || key == "WITH") athenaLex = AthenaLex::Query;
      break;
    case AthenaLex::Alter:
      athenaLex = key == "TABLE" ? AthenaLex::AlterTable : AthenaLex::Query;
      break;
    case AthenaLex::AlterTable:
      if (key == "ADD" || key == "DROP") athenaLex = AthenaLex::PartitionAction;
      break;
    case AthenaLex::PartitionAction:
      if (key == "PARTITION") athenaLex = AthenaLex::Hive;
      else if (key != "IF" && key != "NOT" && key != "EXISTS") athenaLex = AthenaLex::Query;
      break;
    case AthenaLex::Query: case AthenaLex::Hive:
      break;
    }
  }
  void error(std::size_t start, const char *message) {
    c.report(DiagnosticCode::LexicalError, {start, i}, message);
  }
  void firebirdBinaryString(std::size_t start) {
    const bool segmented = featureStatus(c.dialect, c.options, SqlFeature::FirebirdSegmentedStrings) ==
        FeatureStatus::Available;
    ++i; // X prefix
    std::string digits;
    for (;;) {
      const auto quote = i++;
      const auto previousSize = digits.size();
      while (i < s.size() && s[i] != '\'') {
        if ((i & 4095u) == 0) checkStop(c);
        const auto ch = s[i++];
        if (ch == ' ') {
          if (segmented) continue;
          c.report(DiagnosticCode::UnsupportedVersion, {i - 1, i},
                   "spaces in Firebird binary literals require Firebird 5 or later");
          return;
        }
        if (std::string_view("0123456789ABCDEFabcdef").find(ch) == std::string_view::npos) {
          error(i - 1, "expected a hexadecimal digit in the Firebird binary literal");
          return;
        }
        digits += ch;
      }
      if (i == s.size()) {
        error(quote, "unterminated Firebird binary literal");
        return;
      }
      ++i;
      if ((digits.size() - previousSize) % 2) {
        error(quote, "each Firebird binary string segment requires an even number of hexadecimal digits");
        return;
      }
      if (digits.size() / 2 > 32765) {
        c.report(DiagnosticCode::ResourceLimit, {start, i}, "Firebird binary literal exceeds 32765 bytes");
        return;
      }
      const auto next = firebirdStringContinuation(s, i);
      if (!next) break;
      if (!segmented) {
        c.report(DiagnosticCode::UnsupportedVersion, {*next, *next + 1},
                 "Firebird binary string continuations require Firebird 5 or later");
        return;
      }
      i = *next;
    }
    emit(TokenKind::BinaryLiteral, start, asciiUpper(digits));
  }
  bool unicodeQuoteAt(std::size_t position) const {
    return position + 2 < s.size() && (s[position] == 'u' || s[position] == 'U') &&
        s[position + 1] == '&' && (s[position + 2] == '\'' || s[position + 2] == '"');
  }

  std::size_t unicodeTriviaEnd(std::size_t position, bool continuingH2Text = false) {
    const bool monetDb = c.dialect == Dialect::MonetDb;
    while (position < s.size()) {
      if ((position & 4095u) == 0) checkStop(c);
      if (space(s[position])) {
        ++position;
      } else if ((!continuingH2Text && s.compare(position, 2, "--") == 0) ||
                 (monetDb ? s[position] == '#' : s.compare(position, 2, "//") == 0)) {
        position = s.find_first_of("\r\n", position + 1);
        if (position == std::string::npos) return s.size();
      } else if (s.compare(position, 2, "/*") == 0) {
        position += 2;
        std::size_t depth = 1;
        while (position < s.size() && depth) {
          if ((position & 4095u) == 0) checkStop(c);
          if (s.compare(position, 2, "/*") == 0) {
            ++depth;
            position += 2;
          } else if (s.compare(position, 2, "*/") == 0) {
            --depth;
            position += 2;
          } else ++position;
        }
      } else break;
    }
    return position;
  }

  void h2UnicodeQuoted(std::size_t start) {
    i += 2;
    const auto delimiter = s[i];
    const auto previousCount = c.tokens.size();
    quoted(start, delimiter, delimiter == '\'' ? TokenKind::String : TokenKind::Identifier, false);
    if (c.tokens.size() == previousCount) return;
    auto token = std::move(c.tokens.back());
    c.tokens.pop_back();
    std::string escape = "\\";
    const auto tail = unicodeTriviaEnd(i);
    if (tail + 7 <= s.size() && asciiUpper(s.substr(tail, 7)) == "UESCAPE" &&
        (tail + 7 == s.size() || !word(s[tail + 7]))) {
      i = unicodeTriviaEnd(tail + 7);
      if (i == s.size() || s[i] != '\'') {
        error(start, "H2 UESCAPE requires a character literal");
        return;
      }
      quoted(i, '\'', TokenKind::String, false);
      if (c.tokens.size() == previousCount) return;
      escape = std::move(c.tokens.back().value);
      c.tokens.pop_back();
      if (escape.empty() || utf8CharacterBytes(escape, false) != escape.size() || space(escape.front()) ||
          std::string_view(R"(0123456789abcdefABCDEF+'")").find(escape) != std::string_view::npos) {
        error(start, "invalid H2 Unicode escape character");
        return;
      }
    }
    auto text = decodeSqlUnicodeQuote(token.value, escape, c);
    if (!text) error(start, "invalid H2 Unicode quoted literal");
    else emit(token.kind, start, std::move(*text));
  }

  void monetDbUnicodeQuoted(std::size_t start) {
    if (featureStatus(c.dialect, c.options, SqlFeature::MonetDbUnicodeQuoted) != FeatureStatus::Available) {
      i += 2;
      c.report(DiagnosticCode::UnsupportedVersion, {start, i},
               "Unicode quoted tokens require MonetDB 11.33 or later");
      return;
    }
    i += 2;
    const auto delimiter = s[i];
    const auto kind = delimiter == '\'' ? TokenKind::String : TokenKind::Identifier;
    // MonetDB retains doubled double quotes in U& identifiers before Unicode decoding.
    auto value = takeMonetDbQuote(start, delimiter, kind, false, kind == TokenKind::Identifier);
    if (!value) return;
    auto tail = unicodeTriviaEnd(i);
    if (kind == TokenKind::String) {
      for (; tail < s.size(); tail = unicodeTriviaEnd(i)) {
        std::size_t opening = tail;
        if (tail + 1 < s.size() && s[tail + 1] == '\'' &&
            std::string_view("eErR").find(s[tail]) != std::string_view::npos)
          ++opening;
        if (s[opening] != '\'') break;
        i = opening;
        auto part = takeMonetDbQuote(tail, '\'', TokenKind::String, false);
        if (!part) return;
        value->append(*part);
      }
    }
    std::string escape = "\\";
    if (tail + 7 <= s.size() && asciiUpper(s.substr(tail, 7)) == "UESCAPE" &&
        (tail + 7 == s.size() || !word(s[tail + 7]))) {
      i = unicodeTriviaEnd(tail + 7);
      const auto escapeStart = i;
      bool backslashEscapes = true;
      if (i + 1 < s.size() && s[i + 1] == '\'' && std::string_view("eErR").find(s[i]) != std::string_view::npos) {
        backslashEscapes = s[i] == 'e' || s[i] == 'E';
        ++i;
      }
      if (i == s.size() || s[i] != '\'') {
        error(tail, "MonetDB UESCAPE requires a character literal");
        return;
      }
      auto character = takeMonetDbQuote(escapeStart, '\'', TokenKind::String, backslashEscapes);
      if (!character) return;
      if (character->size() != 1 || static_cast<unsigned char>(character->front()) >= 128 ||
          space(character->front()) || character->front() == '\v' ||
          std::string_view(R"(0123456789abcdefABCDEF+'")").find(*character) != std::string_view::npos) {
        error(escapeStart, "invalid MonetDB Unicode escape character");
        return;
      }
      escape = std::move(*character);
    }
    auto decoded = decodeSqlUnicodeQuote(*value, escape, c);
    if (!decoded) error(start, "invalid MonetDB Unicode quoted literal");
    else emit(kind, start, std::move(*decoded));
  }

  std::optional<std::string> takeMonetDbQuote(std::size_t start, char delimiter, TokenKind kind, bool escapes,
                                             bool keepDoubledQuote = false) {
    const auto previousCount = c.tokens.size();
    quoted(start, delimiter, kind, escapes, true, keepDoubledQuote);
    if (c.tokens.size() == previousCount) return {};
    auto value = std::move(c.tokens.back().value);
    c.tokens.pop_back();
    return value;
  }

  void quoted(std::size_t start, char close, TokenKind kind, bool escapes, bool doubleClose = true,
              bool keepDoubledQuote = false) {
    const auto opening = i++;
    const bool databendString = c.dialect == Dialect::Databend && kind == TokenKind::String;
    const bool postgresString = pg && (usesCoreSqlGrammar(c.options.extension) || isFireboltFamily(c.options.extension) ||
        c.options.extension == SqlExtension::Yellowbrick) && close == '\'' &&
        kind == TokenKind::String;
    const bool h2String = c.dialect == Dialect::H2 && close == '\'' && kind == TokenKind::String;
    const bool firebirdString = c.dialect == Dialect::Firebird && close == '\'' && kind == TokenKind::String;
    const bool monetDbString = c.dialect == Dialect::MonetDb && close == '\'' && kind == TokenKind::String;
    const bool ydb = c.dialect == Dialect::Ydb;
    std::string value;
    while (i < s.size()) {
      char ch = s[i++];
      if (kind == TokenKind::Identifier && c.options.extension == SqlExtension::SapIq &&
          ch == '\'' && i < s.size() && s[i] == '\'') {
        value += ch;
        ++i;
        continue;
      }
      if (ch == close) {
        if (i < s.size() && s[i] == close && doubleClose && !(sqlite && close == ']')) {
          if (ydb && !c.options.ydbAnsiLexer) {
            ++i;
            error(start, "YDB C++ strings and identifiers use backslash to escape a quote");
            return;
          }
          if (kind == TokenKind::Identifier && c.options.extension == SqlExtension::Yellowbrick) {
            ++i;
            error(start, "Yellowbrick identifiers cannot contain a double quote");
            return;
          }
          value += close;
          if (keepDoubledQuote) value += close;
          ++i;
          continue;
        }
        if (postgresString) {
          if (const auto next = postgresStringContinuation(s, i)) {
            i = *next + 1;
            continue;
          }
          if (escapes) {
            for (std::string_view decoded = value; !decoded.empty();) {
              const auto bytes = utf8CharacterBytes(decoded, false);
              if (!bytes) {
                error(start, "PostgreSQL string escapes produce invalid UTF-8");
                return;
              }
              decoded.remove_prefix(bytes);
            }
          }
        }
        if (h2String) {
          const auto next = unicodeTriviaEnd(i, true);
          if (next < s.size() && s[next] == '\'') {
            i = next + 1;
            continue;
          }
        }
        if (firebirdString) {
          if (const auto next = firebirdStringContinuation(s, i)) {
            if (featureStatus(c.dialect, c.options, SqlFeature::FirebirdSegmentedStrings) != FeatureStatus::Available) {
              c.report(DiagnosticCode::UnsupportedVersion, {*next, *next + 1},
                       "Firebird string continuations require Firebird 5 or later");
              return;
            }
            i = *next + 1;
            continue;
          }
        }
        if (kind == TokenKind::Variable) {
          std::string canonical = "@`";
          for (const char nameCharacter : value) {
            if (nameCharacter == '`') canonical += '`';
            canonical += nameCharacter;
          }
          canonical += '`';
          if (!isCanonicalMySqlUserVariable(canonical)) error(start, "invalid quoted MySQL user variable name");
          else emit(kind, start, std::move(canonical));
        } else if (kind == TokenKind::Identifier && value.empty() &&
                   !((mssql || (c.dialect == Dialect::SqlAnywhere && c.options.extension != SqlExtension::SapIq)) && close == '"'))
          error(start, "empty quoted identifier");
        else if (kind == TokenKind::String && c.dialect == Dialect::SqlAnywhere)
          emit(kind, start, decodeSqlAnywhereQuoted(std::string_view(s).substr(opening, i - opening), false));
        else
          emit(kind, start, std::move(value));
        return;
      }
      if (ch == '\\' && escapes) {
        if (i == s.size())
          break;
        if (athenaLex == AthenaLex::Hive &&
            (s[i] == 'u' || (s[i] >= '0' && s[i] <= '3' && i + 2 < s.size() &&
                             s[i + 1] >= '0' && s[i + 1] <= '7' && s[i + 2] >= '0' && s[i + 2] <= '7'))) {
          const auto escape = decodeGoogleSqlEscape(std::string_view(s).substr(i - 1), false);
          if (!escape) {
            error(start, "invalid Unicode or octal escape in Athena Hive string");
            return;
          }
          value.append(escape->bytes.data(), escape->decodedWidth);
          i += escape->encodedWidth - 1;
          continue;
        }
        if (postgresString || monetDbString || ydb) {
          const auto escape = decodePostgresStringEscape(std::string_view(s).substr(i - 1),
                                                         ydb && kind == TokenKind::String);
          if (!escape) {
            error(start, ydb ? "invalid Unicode or zero-byte escape in YDB token"
                             : monetDbString ? "invalid Unicode or zero-byte escape in MonetDB string"
                                             : "invalid Unicode or zero-byte escape in PostgreSQL string");
            return;
          }
          value.append(escape->bytes.data(), escape->decodedWidth);
          i += escape->encodedWidth - 1;
          continue;
        }
        ch = s[i++];
        switch (ch) {
        case 'n':
          value += '\n';
          break;
        case 'r':
          value += '\r';
          break;
        case 't':
          value += '\t';
          break;
        case 'b':
          value += '\b';
          break;
        case 'f':
          if (pg || c.dialect == Dialect::Snowflake || databendString)
            value += '\f';
          else
            value += ch;
          break;
        case '0':
          if (mysql || databendString)
            value += '\0';
          else {
            error(start, "octal escapes are not supported yet");
            return;
          }
          break;
        case 'Z':
          if (mysql)
            value += char(26);
          else {
            if (databendString) value += '\\';
            value += ch;
          }
          break;
        case '%':
        case '_':
          if (mysql || databendString)
            value += '\\';
          value += ch;
          break;
        default:
          if ((pg || c.dialect == Dialect::Snowflake || databendString) &&
              (digit(ch) || ch == 'x' || ch == 'u' || ch == 'U')) {
            error(start,
                  "numeric and Unicode escape strings are not supported yet");
            return;
          }
          if (databendString && ch != '\\' && ch != '\'' && ch != '"') value += '\\';
          value += ch;
        }
      } else
        value += ch;
    }
    error(start, "unterminated quoted token");
  }
};
} // namespace
std::optional<std::size_t> utf8LiteralCharacters(std::string_view bytes) {
  std::size_t characters = 0;
  while (!bytes.empty()) {
    const auto count = utf8CharacterBytes(bytes, true);
    if (!count) return {};
    bytes.remove_prefix(count);
    ++characters;
  }
  return characters;
}

void lex(Compilation &c, bool opaqueComments, bool recoverSymbols) {
  if (validUTF8(c))
    Lexer(c, opaqueComments, recoverSymbols).run();
}
bool mySqlBinaryLiteralHasValidUtf8(std::string_view literal, bool allowFourBytes) {
  if (literal.size() > 16 * 1024 || !mySqlBinaryLiteral(literal)) return true;
  const bool quoted = literal[1] == '\'';
  const bool bits = literal[0] == 'b' || literal[0] == 'B' || literal[1] == 'b';
  auto digits = literal.substr(2, literal.size() - 2 - std::size_t(quoted));
  const std::size_t unit = bits ? 8 : 2;
  const unsigned radix = bits ? 2 : 16;
  std::string bytes;
  bytes.reserve((digits.size() + unit - 1) / unit);
  auto count = digits.size() % unit;
  if (!count) count = unit;
  while (!digits.empty()) {
    unsigned value = 0;
    for (const unsigned char ch : digits.substr(0, count)) {
      const auto nibble = ch <= '9' ? ch - '0' : (ch | 32) - 'a' + 10;
      value = value * radix + unsigned(nibble);
    }
    bytes.push_back(static_cast<char>(value));
    digits.remove_prefix(count);
    count = unit;
  }
  for (std::string_view data = bytes; !data.empty();) {
    const auto width = utf8CharacterBytes(data, true);
    if (!width || (!allowFourBytes && width == 4)) return false;
    data.remove_prefix(width);
  }
  return true;
}
} // namespace quesail::sql::compiler
