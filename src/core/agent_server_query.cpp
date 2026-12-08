#include "agent_sample.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include "quesail/database_sql.hpp"
#include <QSet>
#include <algorithm>

namespace quesail {
namespace {
namespace ast = sql::compiler;

struct BaseTable {
    QString schema, name;
    int begin = 0, size = 0;
};

bool permittedExpression(const ast::Compilation &program, const ast::Expr &expr) {
    using Kind = ast::ExprKind;
    switch (expr.kind) {
    case Kind::Name: case Kind::Number: case Kind::String: case Kind::Null:
    case Kind::Boolean: case Kind::Star: case Kind::Unary: case Kind::Binary:
    case Kind::Between: case Kind::In: case Kind::IsNull: case Kind::Case:
    case Kind::Window: case Kind::AggregateFilter: case Kind::Interval:
    case Kind::Extract: case Kind::TruthTest: case Kind::LikeEscape:
        return !expr.query;
    case Kind::Call: {
        const auto makeName = [&program](ast::IdentifierId id) {
            return QString::fromStdString(program.ast.identifier(id)).toLower();
        };
        const auto nodeSize = expr.name.size();
        if (nodeSize == 0 || nodeSize > 2 || (nodeSize == 2 && (program.dialect != ast::Dialect::PostgreSQL ||
              makeName(expr.name.front().identifier) != "pg_catalog")) ||
            expr.name.back().quoted)
            return false;
        static const QSet<QString> functions{
            "count", "sum", "avg", "min", "max", "date", "date_trunc", "date_part", "current_date",
            "current_timestamp", "now", "abs", "lower", "upper", "length", "char_length", "coalesce",
            "concat", "round", "nullif", "greatest", "least", "substring", "left", "right",
            "row_number", "rank", "dense_rank", "lag", "lead", "trim", "day", "month", "year",
            "date_format", "date_add", "date_sub", "datediff", "stddev", "variance"};
        return functions.contains(makeName(expr.name.back().identifier));
    }
    case Kind::Cast:
    case Kind::TypedLiteral: {
        if (!expr.castType || expr.castType->name.empty() || expr.castType->name.size() > 2 ||
            expr.castType->arrayDimensions || expr.castType->structured)
            return false;
        const auto &type = expr.castType->name;
        if (type.size() == 2 && program.ast.identifier(type.front().identifier) != "pg_catalog")
            return false;
        const auto value = QString::fromStdString(program.ast.identifier(type.back().identifier)).toLower();
        static const QSet<QString> types{"date", "timestamp", "timestamptz", "time", "numeric", "decimal",
            "int", "integer", "smallint", "bigint", "float", "real", "double precision", "text", "varchar",
            "character varying", "char", "signed", "unsigned", "boolean", "bool", "interval"};
        return !type.back().quoted && types.contains(value);
    }
    default:
        return false;
    }
}

std::optional<QVector<BaseTable>> inspectSelect(const QByteArray &bytes, const ConnectionProfile &profile,
                                                const QString &scope) {
    const auto dialect = scriptDialect(profile.driver);
    if (bytes.isEmpty() || bytes.size() > 32 * 1024 || bytes.contains('\0') || bytes.contains('\\'))
        return {};
    std::string error;
    if (!sql::isSingleStatement(bytes.toStdString(), dialect, error))
        return {};
    const auto lexed = sql::lex(bytes.toStdString(), dialect);
    if (lexed.tokens.empty() || !lexed.diagnostics.empty())
        return {};
    static const QSet<QByteArray> forbidden{"INTO", "OUTFILE", "DUMPFILE", "OPERATOR", "LOCK", "FOR",
        "UNION", "EXCEPT", "INTERSECT", "WITH", "COLLATE", "PROCEDURE", "SQL_CALC_FOUND_ROWS"};
    int selectCount = 0;
    for (const auto &token : lexed.tokens) {
        const auto word = bytes.mid(token.begin, token.end - token.begin);
        if (token.kind == sql::TokenKind::Comment ||
            (token.kind == sql::TokenKind::Word && forbidden.contains(word.toUpper())) ||
            (token.kind == sql::TokenKind::Symbol && (word.contains('@') || (word.contains(':') && word != "::"))))
            return {};
        if (token.kind == sql::TokenKind::Word && word.toUpper() == "SELECT")
            ++selectCount;
    }
    if (selectCount != 1)
        return {};

    const auto sqlDialect = compilerDialectFor(profile.driver);
    if (!sqlDialect)
        return {};
    const auto program = ast::compile(*sqlDialect, bytes.toStdString());
    if (!program->syntaxValid || program->statements.size() != 1)
        return {};
    const auto &statement = program->statements.front();
    if (statement.kind != ast::StatementKind::Select || statement.tables.size() > 8 ||
        statement.setOperation || !statement.ctes.empty() || !statement.rowLocks.empty() ||
        statement.mysqlSelectInto || statement.mysqlFileOutput || program->ast.size() > 1200)
        return {};
    for (std::size_t id = 1; id <= program->ast.size(); ++id)
        if (!permittedExpression(*program, program->ast.expression(ast::ExprId(id))))
            return {};

    const bool postgres = agentUsesPostgresSql(profile.driver);
    const auto defaultSchema = postgres ? (scope.isEmpty() ? QString("public") : scope) : profile.database;
    QVector<BaseTable> tables;
    for (const auto &source : statement.tables) {
        if (source.name.empty() || source.name.size() > 2 || source.query || source.postgresTableFunction ||
            source.inheritance != ast::TableInheritance::Default || !source.indexHints.empty() || source.sampling)
            return {};
        const auto identifier = [&program, sqlDialect](const ast::NamePart &part) {
            return QString::fromStdString(ast::canonicalIdentifier(*sqlDialect, program->ast.identifier(part.identifier),
                                                                  part.quoted));
        };
        const auto schema = source.name.size() == 2 ? identifier(source.name.front()) : defaultSchema;
        const auto table = identifier(source.name.back());
        if (schema.isEmpty() || table.isEmpty() || (postgres && (!agentPostgresUserSchema(profile.driver, schema) ||
            (!scope.isEmpty() && schema != scope))) ||
            (!postgres && schema != profile.database))
            return {};
        const auto begin = source.name.front().range.begin;
        const auto end = source.name.back().range.end;
        if (begin >= end || end > std::size_t(bytes.size()))
            return {};
        tables.append({schema, table, int(begin), int(end - begin)});
    }
    return tables;
}
}

AgentToolResult queryAgentServer(Database &db, const ConnectionProfile &profile, const QString &scope,
                                 const QString &sql, int limit, const Cancellation &cancel, bool inSession) {
    auto bytes = sql.trimmed().toUtf8();
    if (bytes.endsWith(';'))
        bytes.chop(1);
    const auto verified = inspectSelect(bytes, profile, scope);
    const bool postgres = agentUsesPostgresSql(profile.driver);
    if (!verified) {
        auto message = QStringLiteral("Use one supported SELECT over authorized base tables with built-in functions, or use quesail_select.");
        if (postgres)
            message += QStringLiteral(" Use quesail_schemas for database context and exact schema names.");
        return {{}, "UNSAFE_SELECT", message};
    }
    if (!inSession) {
        const auto begin = db.execute(postgres ? "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY" :
            "START TRANSACTION READ ONLY", {}, cancel);
        if (begin.cancelled || !begin.error.isEmpty())
            return {{}, "READ_ONLY_REQUIRED", "The server did not open a read-only transaction."};
        const auto isolation = db.execute(postgres ? "SET LOCAL search_path = pg_catalog" :
            "SET SESSION sql_mode = 'NO_BACKSLASH_ESCAPES'", {}, cancel);
        if (isolation.cancelled || !isolation.error.isEmpty())
            return {{}, "READ_ONLY_REQUIRED", "The server did not enable restricted SELECT semantics."};
    } else if (!postgres) {
        const auto mode = db.execute("SET SESSION sql_mode = 'NO_BACKSLASH_ESCAPES'", {}, cancel);
        if (mode.cancelled || !mode.error.isEmpty())
            return {{}, "READ_ONLY_REQUIRED", "The server did not enable restricted SELECT semantics."};
    }
    auto tables = *verified;
    for (const auto &source : std::as_const(tables))
        if (cancel->load() || !verifyAgentBaseTable(db, profile, source.schema, source.name, cancel))
            return {{}, "TABLE_NOT_SAMPLEABLE", "A relation is outside the safe base-table scope or has unsupported columns."};
    std::sort(tables.begin(), tables.end(), [](const auto &left, const auto &right) { return left.begin > right.begin; });
    for (const auto &source : std::as_const(tables)) {
        const auto qualified = quoteAgentCatalogIdentifier(source.schema, profile.driver) + '.' +
            quoteAgentCatalogIdentifier(source.name, profile.driver);
        bytes.replace(source.begin, source.size, (postgres ? "ONLY " + qualified : qualified).toUtf8());
    }
    const auto bounded = QStringLiteral("SELECT * FROM (%1) AS quesail_agent_result LIMIT %2")
        .arg(QString::fromUtf8(bytes), QString::number(limit + 1));
    const auto result = db.execute(bounded, {limit, 128 * 1024, 4096}, cancel);
    if (result.cancelled || cancel->load())
        return {{}, "TIMEOUT", "The read-only query timed out."};
    if (!result.error.isEmpty())
        return {{}, "QUERY_FAILED", "The restricted SELECT could not run on the database."};
    auto output = agentResultData(result);
    output.insert("sql", QString::fromUtf8(bytes));
    return {output, {}, {}};
}
}
