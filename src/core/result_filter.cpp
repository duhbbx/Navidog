#include <QJsonDocument>
#include <QJsonObject>
#include <limits>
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

CachedType cachedType(const QString& spelling, bool mysql, bool sqlServer, bool postgres, bool cql) {
    const auto type = spelling.trimmed().toUpper();
    auto base = type.section('(', 0, 0).trimmed();
    if (mysql && base.endsWith(" UNSIGNED")) base.chop(9);
    static const QSet<QString> numericTypes{"NUMBER", "NUMERIC", "DECIMAL", "DEC", "TINYINT",
        "SMALLINT", "MEDIUMINT", "INT", "INTEGER", "BIGINT", "REAL", "DOUBLE", "DOUBLE PRECISION", "FLOAT",
        "BINARY_FLOAT", "BINARY_DOUBLE", "DECFLOAT"};
    if (numericTypes.contains(base) || (cql && (base=="COUNTER" || base=="VARINT")) || (mysql && base == "YEAR") ||
        (sqlServer && (base == "MONEY" || base == "SMALLMONEY")))
        return CachedType::Number;
    if (type == "BOOLEAN" || (!mysql && !postgres && base == "BIT")) return CachedType::Boolean;
    if (type == "CLOB" || type == "NCLOB" || type == "TEXT" || type == "DBCLOB") return CachedType::LobText;
    if (type == "BLOB" || type == "IMAGE" || base == "BINARY" || base == "VARBINARY" ||
        (cql && QStringList{"LIST","SET","MAP","TUPLE","UDT","CUSTOM","DURATION","VECTOR"}.contains(base.section('<',0,0))) ||
        type.startsWith("RAW") || type == "LONG RAW" || type == "BFILE" ||
        type.startsWith("ORACLE TYPE") || type == "VECTOR" || type == "REF CURSOR" ||
        (sqlServer && QSet<QString>{"GEOMETRY","GEOGRAPHY","HIERARCHYID","ROWVERSION","TIMESTAMP","SQL_VARIANT"}.contains(base)) ||
        (postgres && (type.endsWith("[]") || type.startsWith("OID ") ||
                      QStringList{"BYTEA","JSON","JSONB","XML","MONEY","INTERVAL"}.contains(base))) ||
        (mysql && (base == "BIT" || base.endsWith("BLOB") || base == "GEOMETRY" || base.startsWith("TYPE "))))
        return CachedType::Opaque;
    return CachedType::Text;
}

class CachedCursor final : public Local::RelationCursor {
    const QueryResult& result_;
    const QVector<CachedType>& types_;
    const std::vector<std::size_t>& columns_;
    bool emptyStringIsNull_;
    int row_ = 0;
public:
    CachedCursor(const QueryResult& result, const QVector<CachedType>& types,
                 const std::vector<std::size_t>& columns, bool emptyStringIsNull)
        : result_(result), types_(types), columns_(columns), emptyStringIsNull_(emptyStringIsNull) {}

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
                if (normalized != "TRUE" && normalized != "FALSE" && normalized != "1" && normalized != "0" &&
                    normalized != "T" && normalized != "F")
                    throw Local::RelationScanError{Compiler::DiagnosticCode::InvalidQueryShape, "缓存中出现未知的 BOOLEAN 表示"};
                row.emplace_back(normalized == "TRUE" || normalized == "1" || normalized == "T");
            } else if (type == CachedType::Text && emptyStringIsNull_ && text.isEmpty()) {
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
    bool emptyStringIsNull_;
public:
    CachedRelation(const QueryResult& result, const QVector<CachedType>& types, bool emptyStringIsNull)
        : result_(result), types_(types), emptyStringIsNull_(emptyStringIsNull) {}

    std::unique_ptr<Local::RelationCursor> open(const Local::RelationScanRequest& request) override {
        if (request.table.database != cacheDatabase || request.table.schema != cacheSchema || request.table.name != relation)
            return {};
        return std::make_unique<CachedCursor>(result_, types_, request.columns, emptyStringIsNull_);
    }
};

QString localPredicate(const QString& expression, const QHash<QString,QString>& names,
                       bool mysql, bool sqlServer, bool spark, bool emptyStringIsNull) {
    static const QSet<QString> operators{"AND", "OR", "NOT", "IS", "NULL", "IN", "BETWEEN", "LIKE", "ESCAPE", "TRUE", "FALSE",
        "CASE", "WHEN", "THEN", "ELSE", "END", "CAST", "AS", "DISTINCT", "FROM"};
    auto bytes = expression.toUtf8();
    const auto lexed = sql::lex(bytes.toStdString(), mysql ? sql::Dialect::MySQL : sqlServer ? sql::Dialect::SQLServer :
        spark ? sql::Dialect::SparkSql : sql::Dialect::Oracle);
    const auto original = bytes;
    for (auto token = lexed.tokens.crbegin(); token != lexed.tokens.crend(); ++token) {
        const auto part = original.mid(token->begin, token->end - token->begin);
        if (mysql && token->kind == sql::TokenKind::Symbol &&
            (part == "||" || part == "&&" || part == "|"))
            fail("离线 WHERE 请使用 AND 或 OR");
        if (spark && token->kind==sql::TokenKind::String) {
            if (part.startsWith("$$") || part.contains(char(92)))
                fail("缓存 WHERE 支持普通字符串。请在查询中使用带转义或美元引号的字符串。");
            if (part.startsWith(char(34))) {
                auto text=part.mid(1,part.size()-2);
                text.replace(QByteArray(2,char(34)),QByteArray(1,char(34)));
                text.replace("'","''");
                bytes.replace(token->begin,token->end-token->begin,"'"+text+"'");
            }
        } else if (emptyStringIsNull && token->kind == sql::TokenKind::String && part == "''") {
            bytes.replace(token->begin, token->end - token->begin, "NULL");
        } else if (mysql && part.startsWith('"')) {
            fail("离线 WHERE 中请用反引号引用列名，用单引号引用字符串");
        } else if (token->kind == sql::TokenKind::Identifier &&
                   (((mysql || spark) && part.startsWith('`')) || (sqlServer && (part.startsWith('[') || part.startsWith('"'))))) {
            auto name = QString::fromUtf8(part.mid(1, part.size() - 2));
            if (part.startsWith('`')) name.replace("``", "`");
            else if (part.startsWith('[')) name.replace("]]", "]");
            else name.replace("\"\"", "\"");
            const auto spelling = names.constFind(name.toUpper());
            if (spelling != names.cend() && !spelling->isEmpty()) name = *spelling;
            bytes.replace(token->begin, token->end - token->begin, quoteIdentifier(name, DatabaseKind::PostgreSQL).toUtf8());
        } else if (token->kind == sql::TokenKind::Word) {
            const auto word = QString::fromUtf8(part).toUpper();
            if (sqlServer && word == "N" && original.mid(token->end, 1) == "'") {
                bytes.remove(token->begin, token->end - token->begin);
                continue;
            }
            const auto spelling = names.constFind(word);
            if (spelling != names.cend() && !operators.contains(word)) {
                if (spelling->isEmpty()) fail("列名有歧义，请使用结果中的完整列名");
                bytes.replace(token->begin, token->end - token->begin, quoteIdentifier(*spelling, DatabaseKind::PostgreSQL).toUtf8());
            }
        }
    }
    return QString::fromUtf8(bytes);
}
}

QVector<int> filterCachedDocuments(const QueryResult& result, const QString& filter,
                                  const Cancellation& cancel) {
    if (result.columns.size()!=1 || result.cellTruncated || result.rows.size()>50000)
        fail("请读取完整的 MongoDB 文档结果后筛选。");
    if (filter.toUtf8().size()>8192) fail("文档筛选条件超过 8 KiB。");
    QJsonParseError error;
    const auto query=QJsonDocument::fromJson(filter.toUtf8(),&error);
    if (error.error!=QJsonParseError::NoError || !query.isObject())
        fail("请输入 JSON 对象作为文档筛选条件。");
    const auto criteria=query.object();
    if (criteria.size()>24) fail("文档筛选最多支持 24 个路径。");
    struct Condition {
        QStringList path;
        QString operation;
        QJsonValue value;
    };
    QVector<Condition> conditions;
    static const QStringList operators{"$eq","$ne","$exists","$gt","$gte","$lt","$lte"};
    for (auto it=criteria.begin();it!=criteria.end();++it) {
        const auto path=it.key().split('.');
        if (path.size()>20 || std::any_of(path.cbegin(),path.cend(),[](const QString& field) {
                return field.isEmpty() || field.startsWith('$') || field.contains(QChar::Null);
            })) fail("请输入点分隔的文档字段路径。");
        const auto ops=it.value().toObject();
        const auto keys=ops.keys();
        const bool usesOperator=std::any_of(keys.cbegin(),keys.cend(),[&](const QString& key) {
            return operators.contains(key);
        });
        if (!usesOperator) {
            static const QStringList extendedJson{"$oid","$date","$numberInt","$numberLong","$numberDouble",
                "$numberDecimal","$binary","$timestamp","$regularExpression","$minKey","$maxKey"};
            if (std::any_of(keys.cbegin(),keys.cend(),[&](const QString& key) {
                    return key.startsWith('$') && !extendedJson.contains(key);
                })) fail("文档筛选支持 eq、ne、exists 和数值或文本比较。");
            conditions<<Condition{path,"$eq",it.value()};
            continue;
        }
        for (auto entry=ops.begin();entry!=ops.end();++entry) {
            if (!operators.contains(entry.key()) || (entry.key()=="$exists" && !entry.value().isBool()))
                fail("文档筛选支持 eq、ne、exists 和数值或文本比较。");
            conditions<<Condition{path,entry.key(),entry.value()};
        }
    }
    const auto matches=[](const Condition& condition,const QJsonObject& document) {
        QJsonValue value(document);
        for (const auto& field:condition.path) value=value.toObject().value(field);
        const auto& expected=condition.value;
        const auto& operation=condition.operation;
        if (operation=="$exists") return (!value.isUndefined())==expected.toBool();
        const bool equal=value==expected || (value.isUndefined() && expected.isNull());
        if (operation=="$eq") return equal;
        if (operation=="$ne") return !equal;
        int comparison=0;
        if (value.isString() && expected.isString())
            comparison=value.toString().compare(expected.toString());
        else if (value.isDouble() && expected.isDouble()) {
            const auto fallback=std::numeric_limits<qint64>::min();
            const auto actualInteger=value.toInteger(fallback), expectedInteger=expected.toInteger(fallback);
            if (actualInteger!=fallback && expectedInteger!=fallback)
                comparison=int(actualInteger>expectedInteger)-int(actualInteger<expectedInteger);
            else comparison=int(value.toDouble()>expected.toDouble())-int(value.toDouble()<expected.toDouble());
        } else return false;
        if (operation=="$gt") return comparison>0;
        if (operation=="$gte") return comparison>=0;
        if (operation=="$lt") return comparison<0;
        return comparison<=0;
    };
    QVector<int> rows;
    for (int i=0;i<result.rows.size() && !cancel->load();++i) {
        const auto document=QJsonDocument::fromJson(result.rows[i].value(0).toString().toUtf8(),&error);
        if (error.error!=QJsonParseError::NoError || !document.isObject())
            fail("缓存结果含不完整的 Extended JSON 文档。");
        const auto object=document.object();
        if (std::all_of(conditions.cbegin(),conditions.cend(),[&](const auto& condition) {
                return matches(condition,object);
            })) rows<<i;
    }
    return rows;
}

bool supportsCachedSqlWhere(DatabaseKind driver) {
    return driver==DatabaseKind::Kylin || driver==DatabaseKind::Db2 || isCqlFamily(driver) || isMySqlFamily(driver) || usesPostgresResultValues(driver) || driver == DatabaseKind::SQLServer || (driver==DatabaseKind::DatabricksSql || driver==DatabaseKind::Hive || usesTranswarpWarehouse(driver) || usesSparkObjectDialect(driver) || driver==DatabaseKind::Impala) || usesOracleSql(driver) || usesSchemaOnlyJdbc(driver);
}

QVector<int> filterCachedResult(const QueryResult& result, DatabaseKind driver, const QString& where,
                               const Cancellation& cancel) {
    if (!supportsCachedSqlWhere(driver) || result.columns.isEmpty()) fail("此结果无法使用离线 WHERE 筛选");
    if (result.cellTruncated) fail("结果中有截断的单元格，请重新读取完整字段后筛选");
    if (result.rows.size() > 50000) fail("离线 WHERE 最多筛选 50,000 个缓存行");
    const bool mysql = isMySqlFamily(driver);
    const bool sqlServer = driver == DatabaseKind::SQLServer;
    const bool spark=driver==DatabaseKind::DatabricksSql || driver==DatabaseKind::Hive || usesTranswarpWarehouse(driver) || usesSparkObjectDialect(driver) || driver==DatabaseKind::Impala;
    const bool postgres = usesPostgresResultValues(driver);
    const bool cql = isCqlFamily(driver);
    const bool emptyStringIsNull = !mysql && !sqlServer && !postgres && !cql;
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
        const auto type = cachedType(result.columnTypes.value(i), mysql, sqlServer, postgres, cql);
        auto name = result.columns.at(i);
        if (aliases.contains(name) || name.isEmpty()) {
            name = "COLUMN_" + QString::number(i + 1);
            while (aliases.contains(name) || result.columns.contains(name)) name += '_';
        }
        aliases.insert(name);
        const auto folded = name.toUpper();
        if ((mysql || sqlServer || spark) && identifiers.contains(folded)) identifiers[folded].clear();
        else if (mysql || sqlServer || spark || (cql ? name == name.toLower() : name == folded)) identifiers.insert(folded, name);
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
        (postgres ? expression : localPredicate(expression, identifiers, mysql, sqlServer, spark,emptyStringIsNull)) + ')';
    const auto query = Compiler::compile(localDialect, statement.toStdString(), {}, &catalog,
        {cacheDatabase, cacheSchema, localDialect});
    if (!query->ok())
        fail(query->diagnostics.empty() ? QString("无法解析 WHERE 条件") : QString::fromStdString(query->diagnostics.front().message));
    Local::InterpreterLimits limits;
    limits.maxRows = std::max<std::size_t>(1, std::size_t(result.rows.size()));
    limits.maxTimeMs = 1500;
    limits.shouldStop = [&] { return cancel->load(); };
    limits.binaryTextComparison = true;
    CachedRelation provider(result, types, emptyStringIsNull);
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
