#include "navidog/result_filter.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/sql.hpp"
#include "navidog/sql/optimizer/interpreter.hpp"
#include <QHash>
#include <QSet>
#include <algorithm>
#include <stdexcept>

namespace navidog {
namespace {
namespace Compiler = sql::compiler;
namespace Local = sql::optimizer;
constexpr auto localDialect = Compiler::Dialect::PostgreSQL;
constexpr auto relation = "NAVIDOG_RESULT_CACHE";
constexpr auto cacheDatabase = "cache";
constexpr auto cacheSchema = "result";

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

enum class CachedType { RowId, Number, Text, LobText, Boolean, Opaque };

CachedType oracleType(const QString& spelling) {
    const auto type = spelling.trimmed().toUpper();
    const auto base = type.section('(', 0, 0).trimmed();
    static const QSet<QString> numericTypes{"NUMBER", "NUMERIC", "DECIMAL", "DEC", "TINYINT",
        "SMALLINT", "INT", "INTEGER", "BIGINT", "REAL", "DOUBLE", "DOUBLE PRECISION", "FLOAT",
        "BINARY_FLOAT", "BINARY_DOUBLE"};
    if (numericTypes.contains(base))
        return CachedType::Number;
    if (type == "BOOLEAN" || type == "BIT") return CachedType::Boolean;
    if (type == "CLOB" || type == "NCLOB" || type == "TEXT") return CachedType::LobText;
    if (type == "BLOB" || type == "IMAGE" || base == "BINARY" || base == "VARBINARY" ||
        type.startsWith("RAW") || type == "LONG RAW" || type == "BFILE" ||
        type.startsWith("ORACLE TYPE") || type == "VECTOR" || type == "REF CURSOR")
        return CachedType::Opaque;
    return CachedType::Text;
}

class CachedCursor final : public Local::RelationCursor {
    const QueryResult& result_;
    const QVector<CachedType>& types_;
    const std::vector<std::size_t>& columns_;
    int row_ = 0;
public:
    CachedCursor(const QueryResult& result, const QVector<CachedType>& types, const std::vector<std::size_t>& columns)
        : result_(result), types_(types), columns_(columns) {}

    std::optional<Local::LocalRow> next() override {
        if (row_ == result_.rows.size()) return std::nullopt;
        const auto& cells = result_.rows.at(row_);
        Local::LocalRow row;
        row.reserve(columns_.size());
        for (const auto column : columns_) {
            const auto type = types_.at(int(column));
            if (type == CachedType::RowId) {
                row.emplace_back(std::int64_t(row_));
                continue;
            }
            const auto value = cells.value(int(column - 1));
            if (!value.isValid() || value.isNull()) {
                row.emplace_back(std::monostate{});
                continue;
            }
            if (type == CachedType::Opaque || value.userType() == QMetaType::QByteArray)
                throw Local::RelationScanError{Compiler::DiagnosticCode::UnsupportedSyntax, "该字段的二进制或专用值不能在缓存中比较"};
            const auto text = value.toString();
            if (type == CachedType::Number) {
                const auto number = Local::LocalNumeric::parse(text.toStdString());
                if (!number)
                    throw Local::RelationScanError{Compiler::DiagnosticCode::ResourceLimit, "数字超出本地精确比较范围，请在查询语句中使用 WHERE"};
                row.emplace_back(*number);
            } else if (type == CachedType::Boolean) {
                const auto normalized = text.toUpper();
                if (normalized != "TRUE" && normalized != "FALSE" && normalized != "1" && normalized != "0")
                    throw Local::RelationScanError{Compiler::DiagnosticCode::InvalidQueryShape, "缓存中出现未知的 BOOLEAN 表示"};
                row.emplace_back(normalized == "TRUE" || normalized == "1");
            } else if (type == CachedType::Text && text.isEmpty()) {
                // Oracle treats a zero-length character string as NULL.
                row.emplace_back(std::monostate{});
            } else {
                row.emplace_back(Local::LocalText(text.toStdString()));
            }
        }
        ++row_;
        return row;
    }
};

class CachedRelation final : public Local::RelationProvider {
    const QueryResult& result_;
    const QVector<CachedType>& types_;
public:
    CachedRelation(const QueryResult& result, const QVector<CachedType>& types) : result_(result), types_(types) {}

    std::unique_ptr<Local::RelationCursor> open(const Local::RelationScanRequest& request) override {
        if (request.table.database != cacheDatabase || request.table.schema != cacheSchema || request.table.name != relation)
            return {};
        return std::make_unique<CachedCursor>(result_, types_, request.columns);
    }
};

QString localOraclePredicate(const QString& expression, const QHash<QString,QString>& names) {
    static const QSet<QString> operators{"AND", "OR", "NOT", "IS", "NULL", "IN", "BETWEEN", "LIKE", "ESCAPE", "TRUE", "FALSE",
        "CASE", "WHEN", "THEN", "ELSE", "END", "CAST", "AS", "DISTINCT", "FROM"};
    auto bytes = expression.toUtf8();
    const auto lexed = sql::lex(bytes.toStdString(), sql::Dialect::Oracle);
    for (auto token = lexed.tokens.crbegin(); token != lexed.tokens.crend(); ++token) {
        const auto part = bytes.mid(token->begin, token->end - token->begin);
        if (token->kind == sql::TokenKind::String && part == "''") {
            bytes.replace(token->begin, token->end - token->begin, "NULL");
        } else if (token->kind == sql::TokenKind::Word) {
            const auto word = QString::fromUtf8(part).toUpper();
            const auto spelling = names.constFind(word);
            if (spelling != names.cend() && !operators.contains(word))
                bytes.replace(token->begin, token->end - token->begin, quoteIdentifier(*spelling, DatabaseKind::PostgreSQL).toUtf8());
        }
    }
    return QString::fromUtf8(bytes);
}
}

bool supportsCachedSqlWhere(DatabaseKind driver) { return usesOracleSql(driver) || driver == DatabaseKind::Dameng; }

QVector<int> filterCachedResult(const QueryResult& result, DatabaseKind driver, const QString& where,
                               const Cancellation& cancel) {
    if (!supportsCachedSqlWhere(driver) || result.columns.isEmpty()) fail("此结果无法使用离线 WHERE 筛选");
    if (result.cellTruncated) fail("结果中有截断的单元格，请重新读取完整字段后筛选");
    if (result.rows.size() > 50000) fail("离线 WHERE 最多筛选 50,000 个缓存行");
    const auto expression = dataWhereExpression(driver, where);
    const auto dialectType = [](Compiler::Dialect dialect, const char* type) {
        const auto parsed = Compiler::catalogTypeFromText(dialect, type);
        if (!parsed) fail("无法初始化离线筛选字段类型");
        return std::make_shared<const Compiler::SqlType>(*parsed);
    };
    const auto number = dialectType(localDialect, "NUMERIC");
    const auto text = dialectType(localDialect, "TEXT");
    const auto integer = dialectType(localDialect, "BIGINT");
    const auto boolean = dialectType(localDialect, "BOOLEAN");
    QString rowId = "NAVIDOG_FILTER_ROW_ID";
    while (result.columns.contains(rowId, Qt::CaseInsensitive)) rowId += '_';
    Compiler::TableDefinition table;
    table.database = cacheDatabase;
    table.schema = cacheSchema;
    table.name = relation;
    table.columns.push_back({rowId.toStdString(), Compiler::ValueType::Integer, integer});
    QVector<CachedType> types{CachedType::RowId};
    QSet<QString> aliases;
    QHash<QString,QString> identifiers;
    for (int i = 0; i < result.columns.size(); ++i) {
        const auto type = oracleType(result.columnTypes.value(i));
        auto name = result.columns.at(i);
        if (aliases.contains(name) || name.isEmpty()) {
            name = "COLUMN_" + QString::number(i + 1);
            while (aliases.contains(name) || result.columns.contains(name)) name += '_';
        }
        aliases.insert(name);
        if (name == name.toUpper()) identifiers.insert(name, name);
        types << type;
        const auto valueType = type == CachedType::Number ? Compiler::ValueType::Decimal :
            type == CachedType::Boolean ? Compiler::ValueType::Boolean : Compiler::ValueType::String;
        table.columns.push_back({name.toStdString(), valueType,
            type == CachedType::Number ? number : type == CachedType::Boolean ? boolean : text});
    }
    Compiler::MemoryCatalog catalog;
    catalog.tables.push_back(std::move(table));
    const auto quote = [](const QString& name) { return quoteIdentifier(name, DatabaseKind::PostgreSQL); };
    const auto statement = "SELECT " + quote(rowId) + " FROM " + quote(relation) + " WHERE (" +
        localOraclePredicate(expression, identifiers) + ')';
    const auto query = Compiler::compile(localDialect, statement.toStdString(), {}, &catalog,
        {cacheDatabase, cacheSchema, localDialect});
    if (!query->ok())
        fail(query->diagnostics.empty() ? QString("无法解析 WHERE 条件") : QString::fromStdString(query->diagnostics.front().message));
    Local::InterpreterLimits limits;
    limits.maxRows = std::max<std::size_t>(1, std::size_t(result.rows.size()));
    limits.maxTimeMs = 1500;
    limits.shouldStop = [&] { return cancel->load(); };
    limits.binaryTextComparison = true;
    CachedRelation provider(result, types);
    const auto filtered = Local::interpretWithRelations(query->model, provider, limits);
    if (!filtered.ok()) fail(QString::fromStdString(filtered.diagnostics.front().message));
    QVector<int> rows;
    rows.reserve(filtered.rows.size());
    for (const auto& row : filtered.rows) {
        const auto index = row.size() == 1 ? std::get_if<std::int64_t>(&row.front()) : nullptr;
        if (!index || *index < 0 || *index >= result.rows.size()) fail("离线筛选返回了无效的行号");
        rows << int(*index);
    }
    std::sort(rows.begin(), rows.end());
    return rows;
}
}
