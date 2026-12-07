#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <array>

namespace quesail::sql::compiler {

bool validFirebirdCharsetName(std::string_view name);
std::optional<std::string> decodeHexOctets(std::string_view digits);
std::string encodeHexOctets(std::string_view bytes);
std::optional<std::size_t> utf8LiteralCharacters(std::string_view bytes);

// PostgreSQL continues an ordinary or escape string at a plain opening quote
// after whitespace containing a newline. The source may include line comments.
std::optional<std::size_t> postgresStringContinuation(std::string_view source,
                                                      std::size_t afterClosingQuote);
std::optional<std::size_t> firebirdStringContinuation(std::string_view source, std::size_t afterClosingQuote);
struct DecodedStringEscape {
  std::size_t encodedWidth = 0, decodedWidth = 0;
  std::array<char, 4> bytes{};
};
std::optional<DecodedStringEscape> decodePostgresStringEscape(std::string_view, bool allowZero = false);
std::optional<DecodedStringEscape> decodeGoogleSqlEscape(std::string_view, bool bytes);
std::optional<DecodedStringEscape> decodeCouchbaseSqlEscape(std::string_view);
std::optional<std::string> decodeSqlUnicodeQuote(std::string_view, std::string_view escape, Compilation &);
bool googleSqlHexIntegerPrefix(std::string_view);
bool googleSqlIntegerToken(std::string_view);
std::optional<std::int64_t> googleSqlInteger(std::string_view, bool leadingMinus = false);

class SqlLiteralMap {
public:
  static std::optional<SqlLiteralMap> create(
      Dialect, const LanguageOptions &, std::string_view source, SourceRange literal,
      std::size_t decodedSize, const std::function<void()> &checkStop = {});

  SourceRange contents() const { return payload; }
  std::string_view closingDelimiter() const { return delimiter; }
  std::optional<std::size_t> decodedOffset(std::size_t sourceOffset) const;
  std::optional<SourceRange> sourceRange(SourceRange decoded) const;
  void appendEncoded(std::string &output, std::string_view text) const;

private:
  struct Escape {
    std::size_t source, decoded, encodedWidth, decodedWidth;
  };
  SourceRange payload;
  std::string_view delimiter;
  std::vector<Escape> escapes;
  std::size_t size = 0;
  char quote = 0;
  bool backslash = false;

  std::optional<std::size_t> sourceOffset(std::size_t decodedOffset, bool afterGap) const;
};

void checkSqlLiteral(Dialect, const LanguageOptions &, std::string_view source,
                     const ModelExpression &, std::vector<Diagnostic> &,
                     bool requiresSingleStatement = false);
bool isCheckedSqlLiteralHead(const Token &);
void checkStatementSqlLiterals(const Compilation &, std::vector<Diagnostic> &,
                               const CatalogSnapshot *catalog = nullptr);

} // namespace quesail::sql::compiler
