#include "quesail/remote_sqlite.hpp"
#include "quesail/json_integer.hpp"
#include "collector.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <cmath>
#include <limits>

namespace quesail {
namespace {
using native::fail;

QJsonValue parameter(const QVariant& value) {
    if (value.userType() == QMetaType::QByteArray) {
        const auto bytes = value.toByteArray();
        QJsonArray data;
        for (const unsigned char byte : bytes) data.append(int(byte));
        return data;
    }
    if (!value.isValid() || value.isNull()) return QJsonValue::Null;
    switch (value.userType()) {
    case QMetaType::Bool:
        return value.toBool();
    case QMetaType::Int:
    case QMetaType::LongLong:
    case QMetaType::UInt:
        return QJsonValue(value.toLongLong());
    case QMetaType::ULongLong:
        if (value.toULongLong() > quint64(std::numeric_limits<qint64>::max()))
            fail("rqlite 整数参数超出 64 位有符号整数范围。");
        return QJsonValue(value.toLongLong());
    case QMetaType::Double:
    case QMetaType::Float:
        if (!std::isfinite(value.toDouble())) fail("rqlite JSON 参数不支持非有限浮点数。");
        return value.toDouble();
    default:
        return value.toString();
    }
}

QString responseError(const QJsonObject& object) {
    const auto detail = object.value("error_v2").toObject();
    const auto message = detail.value("message").toString();
    return message.isEmpty() ? object.value("error").toString() : message;
}

QVariant decodeValue(const QJsonValue& value, native::Collector& out) {
    if (value.isNull()) return {};
    if (value.isArray()) {
        const auto cells = value.toArray();
        QByteArray bytes;
        bytes.reserve(qMin<qsizetype>(cells.size(), out.limits.maxCellBytes));
        for (qsizetype i = 0; i < cells.size(); ++i) {
            const auto byte = cells.at(i).toInt(-1);
            if (byte < 0 || byte > 255) fail("rqlite 返回了无效 BLOB 字节。");
            if (i < out.limits.maxCellBytes) bytes.append(char(byte));
        }
        out.result.cellTruncated |= cells.size() > out.limits.maxCellBytes;
        return bytes;
    }
    if (value.isString()) {
        const auto text = value.toString();
        const auto bytes = text.toUtf8();
        if (bytes.size() <= out.limits.maxCellBytes) return text;
        out.result.cellTruncated = true;
        auto size = out.limits.maxCellBytes;
        while (size > 0 && (quint8(bytes.at(size)) & 0xc0) == 0x80) --size;
        return QString::fromUtf8(bytes.constData(), size);
    }
    if (value.isBool() || value.isDouble()) return value.toVariant();
    fail("rqlite 返回了不支持的字段类型。");
}
}

SqliteHttpRequest rqliteSqlRequest(const QString& sqlText, const QVector<QVariant>& parameters, bool readOnly, int seconds,
                                   bool definition) {
    const auto read = validateSqliteHttpStatement(sqlText, parameters.size(), readOnly, definition);
    QJsonArray values{sqlText};
    for (const auto& value : parameters) values.append(parameter(value));
    QJsonArray requests;
    requests.append(values);
    const auto body = QJsonDocument(requests).toJson(QJsonDocument::Compact);
    if (body.size() > 8*1024*1024) fail("rqlite JSON 参数总量超过 8 MiB。");
    const QByteArray path = read ? "/db/query?level=strong&blob_array&db_timeout=" : "/db/request?blob_array&db_timeout=";
    return {path + QByteArray::number(qBound(1, seconds, 300)) + "s", body};
}

QueryResult decodeRqliteResult(const QByteArray& bytes, QueryLimits limits, const Cancellation& cancel) {
    native::Collector out(limits);
    const auto body = QJsonDocument::fromJson(bytes);
    if (!body.isObject()) fail("rqlite 返回了无效 JSON。");
    const auto envelope = body.object();
    const auto error = responseError(envelope);
    if (!error.isEmpty()) { out.result.error = error; return out.result; }
    const auto results = envelope.value("results").toArray();
    if (results.size() != 1 || !results.first().isObject())
        fail("rqlite 未返回对应这条语句的唯一结果。");
    const auto result = results.first().toObject();
    out.result.error = responseError(result);
    if (!out.result.error.isEmpty()) return out.result;
    out.result.affectedRows = jsonInteger(result.value("rows_affected"));
    const auto fields = result.value("columns").toArray();
    const auto types = result.value("types").toArray();
    if (fields.size() > 2000) fail("rqlite 结果列数超过 2000。");
    for (qsizetype i = 0; i < fields.size(); ++i) {
        if (!fields.at(i).isString()) fail("rqlite 返回了无效列名。");
        out.result.columns << fields.at(i).toString();
        out.result.columnTypes << (i < types.size() ? types.at(i).toString() : QString{});
    }
    for (const auto& row : result.value("values").toArray()) {
        if (cancel->load()) { out.result.cancelled = true; out.result.rows.clear(); return out.result; }
        if (out.result.rows.size() >= limits.maxRows) { out.result.truncated = true; break; }
        const auto values = row.toArray();
        if (!row.isArray() || values.size() != fields.size())
            fail("rqlite 结果字段数量与列不一致。");
        QVector<QVariant> decoded;
        for (const auto& value : values) decoded << decodeValue(value, out);
        if (!out.add(std::move(decoded))) break;
    }
    return out.result;
}
}
