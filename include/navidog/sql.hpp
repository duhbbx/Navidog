#pragma once
#include <string>
#include <cstddef>
#include <string_view>
#include <vector>

namespace navidog::sql {
enum class Dialect { SQLite, MySQL, PostgreSQL, Oracle, SQLServer, Firebird, Trino, SparkSql, GoogleSql, Databend, Snowflake, Impala, Dremio, Kylin, SapHana, Phoenix, Informix, Vertica, Teradata, Exasol, QuestDb, InfluxDb3, CnosDb, Tdengine, IoTDbTable, Access, InterSystems, IoTDbTree, H2 };
enum class TokenKind { Word, Number, String, Identifier, Comment, Symbol };
struct Token { TokenKind kind; std::size_t begin, end; };
struct Diagnostic { std::size_t offset; std::string message; };
struct LexResult { std::vector<Token> tokens; std::vector<Diagnostic> diagnostics; };
LexResult lex(std::string_view, Dialect);
// Lexical statement guard, not a syntax validator. Database engine validates syntax.
bool isCreateTrigger(std::string_view,Dialect);
bool isPackageDefinition(std::string_view,Dialect);
bool isPackageSpecification(std::string_view,Dialect);
bool isCompoundDefinition(std::string_view,Dialect);
struct StatementSpan { std::size_t begin,end; bool compound; };
// Retrieves a split statement, retaining an original SQL Server semicolon
// (required by MERGE). Never invents a missing terminator or rewrites SQL.
std::string_view statementSource(std::string_view,StatementSpan,Dialect);
// Splits client scripts, preserving quoted bodies; the server validates syntax.
struct ScriptLimits { std::size_t bytes = 4 * 1024 * 1024, statements = 200; };
std::vector<StatementSpan> splitStatements(std::string_view,Dialect,ScriptLimits = {});
bool isSingleStatement(std::string_view, Dialect, std::string& error);
// Whitespace-only lexical formatter; token spelling and comments are preserved.
std::string format(std::string_view, Dialect);
}
