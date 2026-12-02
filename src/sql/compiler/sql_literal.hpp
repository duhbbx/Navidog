#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {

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
    std::size_t source, decoded, decodedWidth;
  };
  SourceRange payload;
  std::string_view delimiter;
  std::vector<Escape> escapes;
  std::size_t size = 0;
  char quote = 0;
  bool backslash = false;

  std::optional<std::size_t> sourceOffset(std::size_t decodedOffset) const;
};

void checkSqlLiteral(Dialect, const LanguageOptions &, std::string_view source,
                     const ModelExpression &, std::vector<Diagnostic> &,
                     bool requiresSingleStatement = false);
void checkStatementSqlLiterals(const Compilation &, std::vector<Diagnostic> &);

} // namespace navidog::sql::compiler
