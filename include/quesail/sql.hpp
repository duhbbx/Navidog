#pragma once
#include <string>
#include <cstddef>
#include <string_view>
#include <vector>

namespace quesail::sql {
enum class Dialect { SQLite, MySQL, PostgreSQL, Oracle, SQLServer, Firebird, Trino, SparkSql, GoogleSql, Databend, Snowflake, Impala, Dremio, Kylin, SapHana, Phoenix, Informix, Vertica, Teradata, Exasol, QuestDb, InfluxDb3, CnosDb, Tdengine, IoTDbTable, Access, InterSystems, IoTDbTree, H2, H2MsSqlServer, HsqlDb };
constexpr bool isH2LexicalDialect(Dialect dialect) {
    return dialect == Dialect::H2 || dialect == Dialect::H2MsSqlServer;
}
enum class TokenKind { Word, Number, String, Identifier, Comment, Symbol };
struct Token { TokenKind kind; std::size_t begin, end; bool h2BracketIdentifiers = false; };
struct Diagnostic { std::size_t offset; std::string message; };
struct LexResult { std::vector<Token> tokens; std::vector<Diagnostic> diagnostics; };
LexResult lex(std::string_view, Dialect);
// Lexical statement guard, not a syntax validator. Database engine validates syntax.
bool isCreateTrigger(std::string_view,Dialect);
bool isPackageDefinition(std::string_view,Dialect);
bool isPackageSpecification(std::string_view,Dialect);
bool isCompoundDefinition(std::string_view,Dialect);
struct StatementSpan { std::size_t begin,end; bool compound; bool h2BracketIdentifiers = false; };
constexpr Dialect statementLexicalDialect(Dialect dialect, StatementSpan statement) {
    if (!isH2LexicalDialect(dialect)) return dialect;
    return statement.h2BracketIdentifiers ? Dialect::H2MsSqlServer : Dialect::H2;
}
// Retrieves a split statement, retaining an original SQL Server semicolon
// (required by MERGE). Never invents a missing terminator or rewrites SQL.
std::string_view statementSource(std::string_view,StatementSpan,Dialect);
// Splits client scripts, preserving quoted bodies; the server validates syntax.
inline constexpr int defaultQueryStatements = 200;
inline constexpr int maxQueryStatements = 256;
struct ScriptLimits { std::size_t bytes = 4 * 1024 * 1024, statements = defaultQueryStatements; };
std::vector<StatementSpan> splitStatements(std::string_view,Dialect,ScriptLimits = {});
bool isSingleStatement(std::string_view, Dialect, std::string& error);
// Whitespace-only lexical formatter; token spelling and comments are preserved.
std::string format(std::string_view, Dialect);
}
