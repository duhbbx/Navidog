#include "navidog/remote_sqlite.hpp"
#include "navidog/json_integer.hpp"
#include "collector.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cmath>
#include <limits>

namespace navidog {
namespace {
using native::fail;

QJsonObject parameter(const QVariant& value) {
    if (value.userType() == QMetaType::QByteArray)
        return {{"type","blob"},{"base64",QString::fromLatin1(value.toByteArray().toBase64())}};
    if (!value.isValid() || value.isNull()) return {{"type","null"}};
    switch (value.userType()) {
    case QMetaType::Bool:
    case QMetaType::Int:
    case QMetaType::UInt:
    case QMetaType::LongLong:
        return {{"type","integer"},{"value",QString::number(value.toLongLong())}};
    case QMetaType::ULongLong:
        if (value.toULongLong() > quint64(std::numeric_limits<qint64>::max()))
            fail("Turso 整数参数超出 64 位有符号整数范围。");
        return {{"type","integer"},{"value",QString::number(value.toLongLong())}};
    case QMetaType::Double:
    case QMetaType::Float:
        if (!std::isfinite(value.toDouble())) fail("Turso HTTP 参数不支持非有限浮点数。");
        return {{"type","float"},{"value",value.toDouble()}};
    default:
        return {{"type","text"},{"value",value.toString()}};
    }
}

QVariant readValue(const QJsonValue& item, native::Collector& out) {
    const auto cell = item.toObject();
    const auto type = cell.value("type").toString();
    const auto value = cell.value("value");
    if (type == "null") return {};
    if (type == "integer" && value.isString()) {
        bool parsed = false;
        const auto number = value.toString().toLongLong(&parsed);
        if (parsed) return QVariant::fromValue(number);
    }
    if (type == "float" && value.isDouble()) return value.toDouble();
    if (type == "text" && value.isString()) {
        const auto text = value.toString();
        const auto bytes = text.toUtf8();
        if (bytes.size() <= out.limits.maxCellBytes) return text;
        out.result.cellTruncated = true;
        auto size = out.limits.maxCellBytes;
        while (size > 0 && (quint8(bytes.at(size)) & 0xc0) == 0x80) --size;
        return QString::fromUtf8(bytes.constData(), size);
    }
    if (type == "blob" && cell.value("base64").isString()) {
        auto data = cell.value("base64").toString().toLatin1();
        while (data.size()%4 != 0) data += '=';
        const auto binary = QByteArray::fromBase64Encoding(data, QByteArray::AbortOnBase64DecodingErrors);
        if (!binary) fail("Turso 返回了无效的 Base64 BLOB。");
        if (binary.decoded.size() <= out.limits.maxCellBytes) return binary.decoded;
        out.result.cellTruncated = true;
        return binary.decoded.left(out.limits.maxCellBytes);
    }
    fail("Turso 返回了无法识别的字段类型。");
}
}

SqliteHttpRequest tursoSqlRequest(const QString& sql, const QVector<QVariant>& parameters, bool readOnly,
                                  bool definition) {
    validateSqliteHttpStatement(sql, parameters.size(), readOnly, definition);
    QJsonArray args;
    for (const auto& item : parameters) args.append(parameter(item));
    const QJsonObject statement{{"sql",sql},{"args",args},{"want_rows",true}};
    const QJsonArray pipeline{QJsonObject{{"type","execute"},{"stmt",statement}},QJsonObject{{"type","close"}}};
    const auto body = QJsonDocument(QJsonObject{{"requests",pipeline}}).toJson(QJsonDocument::Compact);
    if (body.size() > 8*1024*1024) fail("Turso HTTP 参数总量超过 8 MiB。");
    return {"/v2/pipeline",body};
}

QueryResult decodeTursoResult(const QByteArray& body, QueryLimits limits, const Cancellation& cancel) {
    native::Collector out(limits);
    const auto json = QJsonDocument::fromJson(body);
    if (!json.isObject()) fail("Turso 返回了无效 JSON。");
    const auto pipeline = json.object().value("results").toArray();
    if (pipeline.size() != 2 || !pipeline.first().isObject()) fail("Turso 没有返回完整的执行结果。");
    const auto execution = pipeline.first().toObject();
    if (execution.value("type") == "error") {
        const auto error = execution.value("error").toObject();
        out.result.error = error.value("message").toString("Turso 未提供错误详情。");
        return out.result;
    }
    const auto reply = execution.value("response").toObject();
    if (execution.value("type") != "ok" || reply.value("type") != "execute" || !reply.value("result").isObject())
        fail("Turso 没有返回 SQL 执行结果。");
    const auto result = reply.value("result").toObject();
    out.result.affectedRows = jsonInteger(result.value("affected_row_count"));
    const auto cols = result.value("cols").toArray();
    if (cols.size() > 2000) fail("Turso 结果列数超过 2000。");
    for (const auto& entry : cols) {
        if (!entry.isObject()) fail("Turso 返回了无效列信息。");
        const auto field = entry.toObject();
        out.result.columns << field.value("name").toString();
        out.result.columnTypes << field.value("decltype").toString();
    }
    for (const auto& row : result.value("rows").toArray()) {
        if (cancel->load()) { out.result.cancelled = true; out.result.rows.clear(); return out.result; }
        if (out.result.rows.size() >= limits.maxRows) { out.result.truncated = true; break; }
        const auto fields = row.toArray();
        if (!row.isArray() || fields.size()!=cols.size()) fail("Turso 结果字段数量与列不一致。");
        QVector<QVariant> values;
        for (const auto& field : fields) values << readValue(field, out);
        if (!out.add(std::move(values))) break;
    }
    return out.result;
}
}
