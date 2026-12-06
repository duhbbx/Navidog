#include "timeseries_http.hpp"
#include "collector.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QUrl>
#include <cmath>
#include <string_view>

namespace navidog::native {
namespace {
struct CsvField {
    QByteArray value;
    bool quoted = false;
};
using CsvRow = QVector<CsvField>;

class CsvReader {
    const QByteArray& input_;
    qsizetype position_;
public:
    explicit CsvReader(const QByteArray& input)
        : input_(input), position_(input.startsWith("\xef\xbb\xbf") ? 3 : 0) {}

    bool next(CsvRow& row, const Cancellation& cancel) {
        row.clear();
        if (position_ == input_.size() || cancel->load()) return false;
        for (;;) {
            if (row.size() >= 4097) fail("Flux CSV 返回过多字段");
            CsvField field;
            if (position_ < input_.size() && input_.at(position_) == '"') {
                field.quoted = true;
                ++position_;
                for (;;) {
                    const auto closing = input_.indexOf('"', position_);
                    if (closing < 0) fail("Flux CSV 字符串的引号未闭合");
                    field.value.append(input_.constData() + position_, closing - position_);
                    position_ = closing + 1;
                    if (position_ == input_.size() || input_.at(position_) != '"') break;
                    field.value += '"';
                    ++position_;
                }
            } else {
                const auto start = position_;
                while (position_ < input_.size() && input_.at(position_) != ',' &&
                       input_.at(position_) != '\r' && input_.at(position_) != '\n') {
                    if (input_.at(position_) == '"') fail("Flux CSV 的引号位置无效");
                    ++position_;
                }
                field.value = input_.mid(start, position_ - start);
            }
            row.append(std::move(field));
            if (position_ == input_.size()) return true;
            const auto separator = input_.at(position_++);
            if (separator == ',') continue;
            if (separator == '\r' && position_ < input_.size() && input_.at(position_) == '\n') ++position_;
            else if (separator != '\r' && separator != '\n') fail("Flux CSV 字段后的分隔符无效");
            return true;
        }
    }
};

QString fluxColumnType(const QByteArray& type) {
    if (type == "long") return "BIGINT";
    if (type == "unsignedLong" || type == "duration") return "NUMERIC";
    if (type == "double") return "DOUBLE";
    if (type == "boolean") return "BOOLEAN";
    if (type == "base64Binary") return "BLOB";
    return "TEXT";
}

QVariant fluxValue(const CsvField& field, const QByteArray& type, const QueryLimits& limits,
                   bool& cellTruncated) {
    if (field.value.isEmpty() && !field.quoted) return {};
    const auto& bytes = field.value;
    bool ok = false;
    if (type == "long" || type == "duration" || type == "unsignedLong" || type == "double") {
        if (type == "unsignedLong" || type == "duration") {
            const auto value = bytes.toULongLong(&ok);
            if (ok && !bytes.startsWith('-')) return QVariant::fromValue(value);
        } else if (type == "double") {
            if (bytes == "NaN" || bytes == "+Inf" || bytes == "-Inf" || bytes == "Inf")
                return QString::fromLatin1(bytes);
            const auto value = bytes.toDouble(&ok);
            // Keep the server's decimal lexeme for full precision in the local WHERE interpreter.
            if (ok && std::isfinite(value)) return QString::fromLatin1(bytes);
        } else {
            const auto value = bytes.toLongLong(&ok);
            if (ok) return QVariant::fromValue(value);
        }
        fail("Flux CSV 包含无效的数字");
    }
    if (type == "boolean") {
        if (bytes == "true") return true;
        if (bytes == "false") return false;
        fail("Flux CSV 包含无效的布尔值");
    }
    if (type == "base64Binary") {
        auto value = QByteArray::fromBase64Encoding(bytes, QByteArray::AbortOnBase64DecodingErrors);
        if (!value) fail("Flux CSV 包含无效的 Base64 数据");
        if (value.decoded.size() > limits.maxCellBytes) {
            value.decoded.truncate(limits.maxCellBytes);
            cellTruncated = true;
        }
        return value.decoded;
    }
    auto size = bytes.size();
    if (size > limits.maxCellBytes) {
        size = limits.maxCellBytes;
        while (size > 0 && (static_cast<unsigned char>(bytes.at(size)) & 0xc0) == 0x80) --size;
        cellTruncated = true;
    }
    auto value = QString::fromUtf8(bytes.constData(), size);
    if (limits.rejectInvalidTextEncoding && size == bytes.size() && value.toUtf8() != bytes)
        fail("时序查询结果包含无效的 UTF-8 文本");
    if (value.isNull()) value = QStringLiteral("");
    return value;
}

QString stringOption(const QJsonObject& command, const char* key) {
    if (!command.contains(key)) return {};
    if (!command.value(key).isString()) fail(QString("查询参数 %1 需要文本值").arg(key));
    return command.value(key).toString();
}

// Qt exposes large unsigned numbers as doubles. Parse alongside an isomorphic JSON
// document containing number lexemes, while retaining the original value types.
QJsonDocument jsonNumberLexemes(const QByteArray& json, QStringList* fieldOrder = nullptr) {
    QByteArray preserved;
    preserved.reserve(json.size());
    bool quoted = false;
    qsizetype stringStart = 0;
    int depth = 0;
    for (qsizetype i = 0; i < json.size(); ++i) {
        const auto ch = json.at(i);
        if (quoted && ch == '\\' && i + 1 < json.size()) {
            preserved += ch;
            preserved += json.at(++i);
            continue;
        }
        if (ch == '"') {
            if (!quoted) stringStart = i;
            else if (fieldOrder && depth == 1) {
                auto after = i + 1;
                while (after < json.size() && std::string_view(" \t\r\n").find(json.at(after)) != std::string_view::npos)
                    ++after;
                if (after < json.size() && json.at(after) == ':') {
                    const auto name = QJsonDocument::fromJson('[' + json.mid(stringStart, i - stringStart + 1) + ']').array();
                    if (name.size() != 1 || !name.first().isString()) fail("查询结果包含无效的 JSON 字段名");
                    *fieldOrder << name.first().toString();
                }
            }
            quoted = !quoted;
        }
        if (!quoted) {
            if (ch == '{' || ch == '[') ++depth;
            else if (ch == '}' || ch == ']') --depth;
        }
        if (!quoted && (ch == '-' || (ch >= '0' && ch <= '9'))) {
            const auto start = i;
            while (i + 1 < json.size() && std::string_view("0123456789+-.eE").find(json.at(i + 1)) != std::string_view::npos) ++i;
            preserved += '"';
            preserved.append(json.constData() + start, i - start + 1);
            preserved += '"';
        } else preserved += ch;
    }
    return QJsonDocument::fromJson(preserved);
}

QVariant jsonSeriesCell(const QJsonValue& value, const QJsonValue& lexeme, const QueryLimits& limits,
                        QString& type, bool& cellTruncated) {
    if (value.isNull() || value.isUndefined()) return {};
    const QString declared = value.isBool() ? "BOOLEAN" : value.isDouble() ? "NUMERIC" : "TEXT";
    if (type.isEmpty()) type = declared;
    else if (type != declared) type = "TEXT";
    if (value.isBool()) return value.toBool();
    if (value.isDouble() && !lexeme.isString()) fail("时序查询返回的数字格式无效");
    const auto text = value.isDouble() ? lexeme.toString() : value.isString() ? value.toString() :
        QString::fromUtf8((value.isArray() ? QJsonDocument(value.toArray()) : QJsonDocument(value.toObject()))
            .toJson(QJsonDocument::Compact));
    return fluxValue({text.toUtf8(),true}, {}, limits, cellTruncated);
}

}

TimeSeriesHttpQuery influxFluxQuery(const QString& script, const QString& organization) {
    QString query = script;
    QString org = organization.trimmed(), orgID;
    if (script.trimmed().startsWith('{')) {
        const auto document = QJsonDocument::fromJson(script.toUtf8());
        if (!document.isObject()) fail("Flux 查询命令需要有效的 JSON 对象");
        const auto command = document.object();
        const QSet<QString> keys{"operation", "query", "org", "orgID"};
        for (const auto& key : command.keys())
            if (!keys.contains(key)) fail("未知的 Flux 查询参数：" + key);
        if (stringOption(command, "operation") != "query") fail("Flux JSON 命令的 operation 应为 query");
        query = stringOption(command, "query");
        const auto explicitOrg = stringOption(command, "org").trimmed();
        orgID = stringOption(command, "orgID").trimmed();
        if (!explicitOrg.isEmpty() && !orgID.isEmpty()) fail("请选择组织名称或组织 ID");
        if (!explicitOrg.isEmpty()) org = explicitOrg;
    }
    if (query.trimmed().isEmpty() || query.contains(QChar(0))) fail("请输入有效的 Flux 查询");
    const auto scope = orgID.isEmpty() ? org : orgID;
    if (scope.isEmpty() || scope.toUtf8().size() > 1024 || scope.contains(QChar(0)))
        fail("请在连接设置填写 InfluxDB 组织名称，或在查询中提供 org / orgID");
    const QJsonObject dialect{{"header",true}, {"delimiter",","}, {"dateTimeFormat","RFC3339Nano"},
        {"annotations", QJsonArray{"datatype","group","default"}}};
    const auto body = QJsonDocument(QJsonObject{{"query",query}, {"type","flux"}, {"dialect",dialect}})
        .toJson(QJsonDocument::Compact);
    return {QByteArray("/api/v2/query?") + (orgID.isEmpty() ? "org=" : "orgID=") + QUrl::toPercentEncoding(scope),
            body, "application/json", "application/csv"};
}

QueryResult decodeInfluxFlux(const QByteArray& body, QueryLimits limits, const Cancellation& cancel) {
    Collector current(limits);
    QVector<QueryResult> finished;
    qsizetype totalRows = 0;
    qint64 totalBytes = 0;
    const auto finish = [&] {
        if (current.result.columns.isEmpty()) return;
        totalRows += current.result.rows.size();
        totalBytes += current.result.cachedBytes;
        finished.append(std::move(current.result));
        current.result = {};
    };
    CsvReader reader(body);
    CsvRow row, types, defaults;
    qsizetype expectedCells = 0;
    bool expectHeader = true;
    bool stopped = false;
    bool errorTable = false;
    QString activeResult;
    while (reader.next(row, cancel)) {
        const auto& tag = row.front().value;
        if (row.size() == 1 && tag.isEmpty()) {
            expectHeader = true;
            continue;
        }
        if (tag == "#datatype") {
            types = row;
            defaults.clear();
            expectHeader = true;
            continue;
        }
        if (tag == "#default") {
            defaults = row;
            continue;
        }
        if (tag == "#group") continue;
        if (!tag.isEmpty()) fail("Flux CSV 含无效的注解列");
        if (expectHeader) {
            if (row.size() < 2 || (!types.isEmpty() && types.size() != row.size()) ||
                (!defaults.isEmpty() && defaults.size() != row.size()))
                fail("Flux CSV 的列定义不完整");
            expectedCells = row.size();
            expectHeader = false;
            errorTable = row.size() == 3 && row[1].value == "error" && row[2].value == "reference";
            if (errorTable) continue;
            QStringList columns, declarations;
            for (qsizetype i = 1; i < row.size(); ++i) {
                columns << QString::fromUtf8(row[i].value);
                declarations << fluxColumnType(types.value(i).value);
            }
            if (columns.contains(QString{}) || QStringList(columns).removeDuplicates() > 0)
                fail("Flux CSV 列名为空或重复");
            if (current.result.columns != columns || current.result.columnTypes != declarations) {
                finish();
                if (finished.size() >= 64) { stopped = true; break; }
                current.result.columns = std::move(columns);
                current.result.columnTypes = std::move(declarations);
                activeResult.clear();
            }
            continue;
        }
        if (row.size() != expectedCells) fail("Flux CSV 数据行的字段数与列定义不符");
        if (errorTable) fail(QString::fromUtf8(row[1].value.left(2048)));
        const auto columns = current.result.columns;
        const auto declarations = current.result.columnTypes;
        const auto resultColumn = columns.indexOf("result");
        if (resultColumn >= 0) {
            const auto index = resultColumn + 1;
            const auto name = QString::fromUtf8((row[index].value.isEmpty() && !row[index].quoted)
                ? defaults.value(index).value : row[index].value);
            if (!current.result.rows.isEmpty() && activeResult != name) {
                finish();
                if (finished.size() >= 64) { stopped = true; break; }
                current.result.columns = columns;
                current.result.columnTypes = declarations;
            }
            activeResult = name;
        }
        if (totalRows + current.result.rows.size() >= limits.maxRows ||
            limits.maxBytes - totalBytes <= current.result.cachedBytes) {
            stopped = true;
            break;
        }
        QVector<QVariant> values;
        values.reserve(row.size() - 1);
        for (qsizetype i = 1; i < row.size(); ++i) {
            if (row[i].value.isEmpty() && !row[i].quoted && !defaults.value(i).value.isEmpty()) row[i] = defaults[i];
            values.push_back(fluxValue(row[i], types.value(i).value, limits, current.result.cellTruncated));
        }
        current.limits.maxBytes = limits.maxBytes - totalBytes;
        if (!current.add(std::move(values))) { stopped = true; break; }
    }
    finish();
    if (finished.isEmpty()) current.result.truncated = stopped;
    else {
        current.result = std::move(finished.front());
        finished.removeFirst();
        if (finished.isEmpty()) current.result.truncated |= stopped;
        else finished.back().truncated |= stopped;
        current.result.moreResults = std::move(finished);
    }
    current.result.cancelled = cancel->load();
    return std::move(current.result);
}

TimeSeriesHttpQuery influxQlV1Query(const QString& script, const QString& database) {
    auto query = script;
    auto db = database.trimmed();
    if (script.trimmed().startsWith('{')) {
        const auto document = QJsonDocument::fromJson(script.toUtf8());
        if (!document.isObject()) fail("InfluxQL 查询命令需要有效的 JSON 对象");
        const auto command = document.object();
        const QSet<QString> keys{"operation","query","db"};
        for (const auto& key : command.keys())
            if (!keys.contains(key)) fail("未知的 InfluxQL 查询参数：" + key);
        if (stringOption(command,"operation") != "query") fail("InfluxQL JSON 命令的 operation 应为 query");
        query = stringOption(command, "query");
        if (command.contains("db")) db = stringOption(command, "db").trimmed();
    }
    if (query.trimmed().isEmpty() || query.contains(QChar(0)) || db.contains(QChar(0)))
        fail("请输入有效的 InfluxQL 查询和数据库名称");
    const auto target = QByteArray("/query?q=") + QUrl::toPercentEncoding(query) +
        (db.isEmpty() ? QByteArray{} : QByteArray("&db=") + QUrl::toPercentEncoding(db));
    return {target, {}, {}, "application/json", "GET"};
}

QueryResult decodeInfluxQlV1(const QByteArray& body, QueryLimits limits, const Cancellation& cancel) {
    Collector current(limits);
    const auto root = QJsonDocument::fromJson(body).object();
    if (root.value("error").isString()) fail(root.value("error").toString().left(2048));
    if (!root.value("results").isArray()) fail("InfluxQL 返回了无效的查询结果");
    const auto exact = jsonNumberLexemes(body).object().value("results").toArray();
    const auto results = root.value("results").toArray();
    QVector<QueryResult> finished;
    qsizetype totalRows = 0;
    qint64 totalBytes = 0;
    bool stopped = false;
    for (qsizetype result = 0; result < results.size() && !cancel->load() && !stopped; ++result) {
        const auto statement = results.at(result).toObject();
        if (statement.value("error").isString()) fail(statement.value("error").toString().left(2048));
        const auto series = statement.value("series").toArray();
        const auto exactSeries = exact.at(result).toObject().value("series").toArray();
        for (qsizetype index = 0; index < series.size() && !cancel->load(); ++index) {
            if (finished.size() >= 64) { stopped = true; break; }
            const auto entry = series.at(index).toObject();
            const auto columns = entry.value("columns").toArray();
            const auto rows = entry.value("values").toArray();
            const auto lexemes = exactSeries.at(index).toObject().value("values").toArray();
            if (columns.isEmpty() || columns.size() > 4096 || rows.size() != lexemes.size())
                fail("InfluxQL 返回的序列格式无效");
            current.result = {};
            current.limits.maxBytes = limits.maxBytes - totalBytes;
            for (const auto& column : columns) {
                if (!column.isString() || column.toString().isEmpty()) fail("InfluxQL 返回了空列名");
                current.result.columns << column.toString();
                current.result.columnTypes << QString{};
            }
            auto label = QString("__measurement");
            while (current.result.columns.contains(label, Qt::CaseInsensitive)) label += '_';
            current.result.columns << label;
            current.result.columnTypes << "TEXT";
            const auto name = entry.value("name").toString();
            const auto tags = entry.value("tags").toObject();
            if (!tags.isEmpty()) {
                label = "__tags";
                while (current.result.columns.contains(label, Qt::CaseInsensitive)) label += '_';
                current.result.columns << label;
                current.result.columnTypes << "TEXT";
            }
            for (qsizetype row = 0; row < rows.size() && !cancel->load(); ++row) {
                if (totalRows + current.result.rows.size() >= limits.maxRows) { stopped = true; break; }
                const auto cells = rows.at(row).toArray();
                const auto exactCells = lexemes.at(row).toArray();
                if (cells.size() != columns.size() || cells.size() != exactCells.size())
                    fail("InfluxQL 返回的数据行与列定义不符");
                QVector<QVariant> values;
                values.reserve(current.result.columns.size());
                for (qsizetype column = 0; column < columns.size(); ++column)
                    values << jsonSeriesCell(cells.at(column), exactCells.at(column), limits,
                                             current.result.columnTypes[column], current.result.cellTruncated);
                values << fluxValue({name.toUtf8(),true}, {}, limits, current.result.cellTruncated);
                if (!tags.isEmpty())
                    values << fluxValue({QJsonDocument(tags).toJson(QJsonDocument::Compact),true}, {}, limits, current.result.cellTruncated);
                if (!current.add(std::move(values))) { stopped = true; break; }
            }
            totalRows += current.result.rows.size();
            totalBytes += current.result.cachedBytes;
            finished << std::move(current.result);
            if (stopped) break;
        }
    }
    QueryResult out;
    if (!finished.isEmpty()) {
        out = std::move(finished.front());
        finished.removeFirst();
        if (stopped && !finished.isEmpty()) finished.back().truncated = true;
        out.moreResults = std::move(finished);
    }
    if (out.moreResults.isEmpty()) out.truncated |= stopped;
    out.cancelled = cancel->load();
    return out;
}

TimeSeriesHttpQuery influxV3Query(const QString& script, const QString& database, bool readOnly) {
    auto query = script;
    auto db = database.trimmed();
    QString language = "sql";
    QJsonObject params;
    if (script.trimmed().startsWith('{')) {
        const auto document = QJsonDocument::fromJson(script.toUtf8());
        if (!document.isObject()) fail("InfluxDB 3.x 查询命令需要有效的 JSON 对象");
        const auto command = document.object();
        const QSet<QString> keys{"operation", "query", "db", "language", "params"};
        for (const auto& key : command.keys())
            if (!keys.contains(key)) fail("未知的 InfluxDB 3.x 查询参数：" + key);
        if (stringOption(command, "operation") != "query") fail("查询命令的 operation 应为 query");
        query = stringOption(command, "query");
        if (command.contains("db")) db = stringOption(command, "db").trimmed();
        if (command.contains("language")) language = stringOption(command, "language").trimmed().toLower();
        if (command.contains("params") && !command.value("params").isObject()) fail("params 需要一个 JSON 对象");
        params = command.value("params").toObject();
    }
    if (language != "sql" && language != "influxql") fail("查询语言应为 SQL 或 InfluxQL");
    if (query.trimmed().isEmpty() || query.contains(QChar(0)) || db.contains(QChar(0)))
        fail("请输入有效的查询及数据库名称");
    if (db.isEmpty() && language == "sql") fail("请在连接设置填写数据库名称，或在查询中提供 db");
    if (readOnly) {
        const auto bytes = query.toUtf8().toStdString();
        validate(query, sql::Dialect::InfluxDb3);
        const auto lexed = sql::lex(bytes, sql::Dialect::InfluxDb3);
        bool first = true;
        const QSet<QByteArray> reads{"SELECT", "WITH", "SHOW", "DESCRIBE", "EXPLAIN", "VALUES", "TABLE"};
        const QSet<QByteArray> writes{"INTO", "INSERT", "UPDATE", "DELETE", "CREATE", "DROP", "ALTER",
            "TRUNCATE", "MERGE", "COPY", "SET", "GRANT", "REVOKE", "EXECUTE", "CALL"};
        for (const auto& token : lexed.tokens) {
            if (token.kind == sql::TokenKind::Comment) continue;
            const auto word = token.kind == sql::TokenKind::Word
                ? QByteArray(bytes.data() + token.begin, token.end - token.begin).toUpper() : QByteArray{};
            if ((first && !reads.contains(word)) || writes.contains(word))
                fail("只读连接只允许查询语句");
            first = false;
        }
        if (first) fail("请输入只读查询语句");
    }
    QJsonObject request{{"q", query}, {"format", "jsonl"}};
    if (!db.isEmpty()) request["db"] = db;
    if (!params.isEmpty()) request["params"] = params;
    return {language == "sql" ? QByteArray("/api/v3/query_sql") : QByteArray("/api/v3/query_influxql"),
            QJsonDocument(request).toJson(QJsonDocument::Compact), "application/json", "application/jsonl"};
}

QueryResult decodeInfluxV3(const QByteArray& body, QueryLimits limits, const Cancellation& cancel) {
    Collector out(limits);
    QHash<QString,int> indexes;
    qsizetype position = 0;
    while (position < body.size() && !cancel->load()) {
        auto end = body.indexOf('\n', position);
        if (end < 0) end = body.size();
        const auto line = body.mid(position, end - position).trimmed();
        position = end + 1;
        if (line.isEmpty()) continue;
        if (out.result.rows.size() >= limits.maxRows) { out.result.truncated = true; break; }
        const auto document = QJsonDocument::fromJson(line);
        if (!document.isObject()) fail("InfluxDB 3.x 返回了无效的 JSONL 行");
        const auto object = document.object();
        QStringList names;
        const auto exact = jsonNumberLexemes(line, &names).object();
        if (names.size() != object.size() || object.size() != exact.size())
            fail("InfluxDB 3.x 返回了重复字段名或无效的数字");
        for (const auto& name : names) {
            if (indexes.contains(name)) continue;
            if (out.result.columns.size() >= 4096) fail("InfluxDB 3.x 返回过多字段");
            // JSONL can omit null fields. Charge backfilled NULL cells to the same cache.
            const auto backfill = qint64(out.result.rows.size()) * 48;
            if (out.result.cachedBytes + backfill > limits.maxBytes) {
                out.result.truncated = true;
                break;
            }
            indexes.insert(name, int(out.result.columns.size()));
            out.result.columns << name;
            out.result.columnTypes << QString{};
            for (auto& existing : out.result.rows) existing.append(QVariant{});
            out.result.cachedBytes += backfill;
        }
        if (out.result.truncated) break;
        QVector<QVariant> row(out.result.columns.size());
        for (const auto& name : names) {
            const auto index = indexes.value(name);
            row[index] = jsonSeriesCell(object.value(name), exact.value(name), limits,
                                        out.result.columnTypes[index], out.result.cellTruncated);
        }
        if (!out.add(std::move(row))) break;
    }
    out.result.cancelled = cancel->load();
    return std::move(out.result);
}

}
