#include "sql_literal.hpp"
#include "parser.hpp"
#include <algorithm>

namespace navidog::sql::compiler {

std::optional<SqlLiteralMap> SqlLiteralMap::create(
    Dialect dialect, const LanguageOptions &options, std::string_view source,
    SourceRange literal, std::size_t decodedSize,
    const std::function<void()> &stop) {
  if (literal.begin >= literal.end || literal.end > source.size()) return {};
  const auto text = source.substr(literal.begin, literal.end - literal.begin);
  const bool mysql = isMySqlDialect(dialect);
  SqlLiteralMap map;
  map.size = decodedSize;
  std::size_t opening = 1, closing = 1;
  const auto initial = text.front();
  if (initial == '\'' || (initial == '"' && mysql && !options.mysqlAnsiQuotes)) {
    map.quote = initial;
    map.backslash = mysql && !options.mysqlNoBackslashEscapes;
  } else if (dialect == Dialect::PostgreSQL && initial == '$') {
    auto tagEnd = text.find('$', 1);
    if (tagEnd == std::string_view::npos) return {};
    opening = closing = tagEnd + 1;
    map.delimiter = text.substr(0, opening);
    if (text.size() < opening + closing || text.substr(text.size() - closing) != map.delimiter)
      return {};
  } else if (dialect == Dialect::Oracle && (initial == 'q' || initial == 'Q')) {
    opening = 3;
    closing = 2;
    if (text.size() < opening + closing || text[1] != '\'' || text.back() != '\'' ||
        text[text.size() - 2] != oracleAlternativeQuoteCloser(text[2])) return {};
    map.delimiter = text.substr(text.size() - closing);
  } else if ((dialect == Dialect::PostgreSQL && (initial == 'E' || initial == 'e')) ||
             (dialect == Dialect::SQLServer && (initial == 'N' || initial == 'n'))) {
    opening = 2;
    if (text.size() < opening + closing || text[1] != '\'') return {};
    map.quote = '\'';
    map.backslash = dialect == Dialect::PostgreSQL;
  } else {
    return {};
  }
  if (text.size() < opening + closing || (map.quote && text.back() != map.quote))
    return {};
  map.payload = {literal.begin + opening, literal.end - closing};
  if (!map.quote)
    return map.payload.end - map.payload.begin == decodedSize ? std::optional{std::move(map)}
                                                              : std::nullopt;
  std::size_t decoded = 0, checkAt = map.payload.begin;
  for (auto pos = map.payload.begin; pos < map.payload.end;) {
    if (stop && pos >= checkAt) {
      stop();
      checkAt = pos + 1024;
    }
    const auto ch = source[pos];
    if ((map.backslash && ch == '\\') || ch == map.quote) {
      if (pos + 1 >= map.payload.end) return {};
      const auto escaped = source[pos + 1];
      if (ch == map.quote && escaped != ch) return {};
      // MySQL preserves the backslash for escaped LIKE wildcards.
      const std::size_t width = mysql && ch == '\\' &&
          (escaped == '%' || escaped == '_') ? 2 : 1;
      map.escapes.push_back({pos, decoded, width});
      pos += 2;
      decoded += width;
    } else {
      ++pos;
      ++decoded;
    }
  }
  if (decoded != decodedSize) return {};
  return map;
}

std::optional<std::size_t> SqlLiteralMap::decodedOffset(std::size_t offset) const {
  if (offset < payload.begin || offset > payload.end) return {};
  auto entry = std::upper_bound(escapes.begin(), escapes.end(), offset,
      [](std::size_t position, const Escape &escape) { return position < escape.source; });
  if (entry == escapes.begin()) return offset - payload.begin;
  --entry;
  const auto delta = offset - entry->source;
  if (!delta) return entry->decoded;
  if (delta < 2) return {};
  return entry->decoded + entry->decodedWidth + delta - 2;
}

std::optional<std::size_t> SqlLiteralMap::sourceOffset(std::size_t offset) const {
  if (offset > size) return {};
  auto entry = std::upper_bound(escapes.begin(), escapes.end(), offset,
      [](std::size_t position, const Escape &escape) { return position < escape.decoded; });
  if (entry == escapes.begin()) return payload.begin + offset;
  --entry;
  const auto delta = offset - entry->decoded;
  if (!delta) return entry->source;
  if (delta < entry->decodedWidth) return {};
  return entry->source + 2 + delta - entry->decodedWidth;
}

std::optional<SourceRange> SqlLiteralMap::sourceRange(SourceRange range) const {
  if (range.begin > range.end) return {};
  const auto begin = sourceOffset(range.begin), end = sourceOffset(range.end);
  if (!begin || !end) return {};
  return SourceRange{*begin, *end};
}

void SqlLiteralMap::appendEncoded(std::string &out, std::string_view text) const {
  if (!quote) {
    out += text;
    return;
  }
  for (const auto ch : text) {
    if (ch == quote || (backslash && ch == '\\')) out += ch;
    out += ch;
  }
}

namespace {
bool isCheckedCommand(const Token &token) {
  if (token.kind != TokenKind::Word) return false;
  const auto word = asciiUpper(token.value);
  return word == "SELECT" || word == "TABLE" || word == "VALUES" || word == "WITH" ||
         word == "INSERT" || word == "UPDATE" || word == "DELETE" || word == "MERGE" ||
         word == "REPLACE";
}
}

void checkSqlLiteral(Dialect dialect, const LanguageOptions &options, std::string_view source,
                     const ModelExpression &expression, std::vector<Diagnostic> &warnings,
                     bool singleStatement) {
  if (!options.checkEmbeddedSql || expression.kind != ExprKind::String ||
      warnings.size() >= options.limits.diagnostics || expression.value.empty())
    return;
  auto language = options;
  language.checkEmbeddedSql = false;
  language.limits.diagnostics = std::min<std::size_t>(language.limits.diagnostics, 8);
  auto parsed = compile(dialect, expression.value, language);
  const auto first = std::find_if(parsed->tokens.begin(), parsed->tokens.end(),
                                 [](const auto &token) { return token.kind != TokenKind::Comment; });
  if (first == parsed->tokens.end() || !isCheckedCommand(*first)) return;
  const auto map = SqlLiteralMap::create(dialect, options, source, expression.origin,
                                        expression.value.size());
  if (!map) return;
  const auto add = [&](SourceRange decoded, std::string message) {
    if (warnings.size() >= options.limits.diagnostics) return;
    if (const auto range = map->sourceRange(decoded))
      warnings.push_back({DiagnosticCode::DynamicSqlRuntime, *range, std::move(message)});
  };
  for (const auto &diagnostic : parsed->diagnostics) {
    if (diagnostic.code == DiagnosticCode::ExpectedToken ||
        diagnostic.code == DiagnosticCode::LexicalError ||
        diagnostic.code == DiagnosticCode::InvalidEncoding)
      add(diagnostic.range, diagnostic.message);
  }
  if (singleStatement && parsed->ok() && parsed->statements.size() > 1)
    add(parsed->statements[1].range, "PREPARE accepts one SQL statement");
}

void checkStatementSqlLiterals(const Compilation &outer, std::vector<Diagnostic> &warnings) {
  if (!outer.options.checkEmbeddedSql) return;
  const auto check = [&](const ModelStatement &statement, ExprId id, bool single) {
    if (id)
      checkSqlLiteral(outer.dialect, outer.options, outer.source.text(),
                      statement.expressions.at(id), warnings, single);
  };
  for (const auto id : outer.model.roots) {
    const auto &root = outer.model.at(id - 1);
    if (root.prepared && root.prepared->action == PreparedAction::Prepare)
      check(root, root.prepared->source, true);
    if (root.tiDbIndexAdvisor)
      check(root, root.tiDbIndexAdvisor->queryText, false);
    if (const auto &execute = root.sqlServerExecute) {
      if (execute->spExecuteSql)
        check(root, execute->spExecuteSql->statement, false);
      if (const auto &command = execute->dynamic)
        if (!command->linkedServer && command->principalKind == SqlServerExecutionPrincipal::None &&
            command->command.size() == 1 && root.arguments.empty())
          check(root, command->command.front(), false);
    }
  }
}

} // namespace navidog::sql::compiler
