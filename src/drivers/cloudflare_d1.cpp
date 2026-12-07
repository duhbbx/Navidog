#include "quesail/remote_sqlite.hpp"
#include "quesail/json_integer.hpp"
#include "collector.hpp"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <cmath>
#include <limits>

namespace quesail {
namespace {
using native::fail;

QByteArray parameterSql(const QVariant& value, QJsonArray& args) {
    if (value.userType() == QMetaType::QByteArray) {
        const auto bytes = value.toByteArray();
        if (bytes.size()>50000) fail("D1 BLOB 参数超过 REST SQL 字面量大小上限。");
        return "X'" + bytes.toHex() + "'";
    }
    if (!value.isValid() || value.isNull()) return "NULL";
    switch (value.userType()) {
    case QMetaType::ULongLong:
        if (value.toULongLong() > quint64(std::numeric_limits<qint64>::max()))
            fail("D1 整数参数超出 SQLite 的 64 位有符号整数范围。");
        [[fallthrough]];
    case QMetaType::Bool:
    case QMetaType::UInt:
    case QMetaType::Int:
    case QMetaType::LongLong:
        args.append(QString::number(value.toLongLong()));
        return "CAST(? AS INTEGER)";
    case QMetaType::Float:
    case QMetaType::Double:
        if (!std::isfinite(value.toDouble())) fail("D1 参数不支持非有限实数。");
        args.append(QString::number(value.toDouble(),'g',17));
        return "CAST(? AS REAL)";
    default:
        args.append(value.toString());
        return "?";
    }
}

QString apiError(const QJsonObject& envelope) {
    QStringList errors;
    for (const auto& entry : envelope.value("errors").toArray()) {
        const auto error = entry.toObject();
        const auto message = error.value("message").toString();
        if (!message.isEmpty()) errors << QString("%1: %2").arg(error.value("code").toInt()).arg(message);
        if (errors.size()==6) break;
    }
    return errors.join("\n");
}

QVariant resultValue(const QJsonValue& value, native::Collector& out) {
    if (value.isNull()) return {};
    if (value.isArray()) {
        const auto data = value.toArray();
        QByteArray bytes;
        bytes.reserve(qMin<qsizetype>(data.size(), out.limits.maxCellBytes));
        for (qsizetype i=0; i<data.size(); ++i) {
            const auto byte = data.at(i).toInt(-1);
            if (byte<0 || byte>255) fail("D1 返回了无效 BLOB 字节。");
            if (i<out.limits.maxCellBytes) bytes.append(char(byte));
        }
        out.result.cellTruncated |= data.size()>out.limits.maxCellBytes;
        return bytes;
    }
    if (value.isString()) {
        const auto text = value.toString();
        const auto bytes = text.toUtf8();
        if (bytes.size()<=out.limits.maxCellBytes) return text;
        out.result.cellTruncated = true;
        auto size = out.limits.maxCellBytes;
        while (size > 0 && (quint8(bytes.at(size)) & 0xc0) == 0x80) --size;
        return QString::fromUtf8(bytes.constData(),size);
    }
    if (value.isBool()) return value.toBool();
    if (value.isDouble()) {
        const auto number = value.toDouble();
        if (std::abs(number)>9007199254740991.0 && std::trunc(number)==number)
            out.result.cellTruncated = true;
        return value.toVariant();
    }
    fail("D1 REST 返回了不支持的字段类型。");
}
}

QByteArray cloudflareD1DatabasePath(const QString& database) {
    static const QRegularExpression identifier(
        R"(\A([0-9a-fA-F]{32})/([0-9a-fA-F]{8}(?:-[0-9a-fA-F]{4}){3}-[0-9a-fA-F]{12})\z)");
    const auto match = identifier.match(database);
    if (!match.hasMatch()) fail("请填写 Cloudflare 账户 ID / D1 数据库 UUID。");
    return "/client/v4/accounts/" + match.captured(1).toLatin1() + "/d1/database/" + match.captured(2).toLatin1();
}

SqliteHttpRequest cloudflareD1SqlRequest(const QString& database, const QString& sql, const QVector<QVariant>& parameters,
                                        bool readOnly, bool definition) {
    const auto path = cloudflareD1DatabasePath(database);
    if (parameters.size()>100 || sql.toUtf8().size()>100000)
        fail("D1 REST 单条 SQL 上限为 100,000 字节和 100 个绑定参数。");
    validateSqliteHttpStatement(sql, parameters.size(), readOnly, definition);
    const auto bytes = sql.toUtf8();
    const auto parsed = sql::lex(bytes.toStdString(), sql::Dialect::SQLite);
    QByteArray rewritten;
    QJsonArray args;
    qsizetype offset = 0;
    int highest = 0;
    for (const auto& token : parsed.tokens) {
        if (token.kind != sql::TokenKind::Symbol || qsizetype(token.begin) < offset) continue;
        const auto start = qsizetype(token.begin);
        const auto marker = bytes.at(start);
        if (marker==':' || marker=='@' || marker=='$')
            fail("D1 REST 参数请选择 ? 或 ?数字。");
        if (marker!='?') continue;
        auto end = start + 1;
        while (end<bytes.size() && bytes.at(end)>='0' && bytes.at(end)<='9') ++end;
        bool validNumber = true;
        const auto index = end==start+1 ? highest+1 : bytes.mid(start+1, end-start-1).toInt(&validNumber);
        if (!validNumber || index<1 || index>parameters.size()) fail("D1 SQL 中的参数编号与绑定值不符。");
        highest = qMax(highest,index);
        rewritten += bytes.mid(offset,start-offset);
        rewritten += parameterSql(parameters.at(index-1),args);
        if (rewritten.size()>100000 || args.size()>100)
            fail("D1 REST 单条 SQL 上限为 100,000 字节和 100 个绑定参数。");
        offset = end;
    }
    if (highest!=parameters.size()) fail("D1 SQL 中的参数数量与绑定值不符。");
    rewritten += bytes.mid(offset);
    if (rewritten.size()>100000 || args.size()>100)
        fail("D1 REST 单条 SQL 上限为 100,000 字节和 100 个绑定参数。");
    const auto body = QJsonDocument(QJsonObject{{"sql",QString::fromUtf8(rewritten)},{"params",args}}).toJson(QJsonDocument::Compact);
    if (body.size()>8*1024*1024) fail("D1 REST 参数总量超过 8 MiB。");
    return {path+"/raw",body};
}

QueryResult decodeCloudflareD1Result(const QByteArray& bytes, QueryLimits limits, const Cancellation& cancel) {
    native::Collector out(limits);
    const auto document = QJsonDocument::fromJson(bytes);
    if (!document.isObject()) fail("D1 REST 返回了无效 JSON。");
    const auto envelope = document.object();
    if (!envelope.value("success").toBool()) {
        out.result.error = apiError(envelope);
        if (out.result.error.isEmpty()) out.result.error = "D1 REST 请求失败。";
        return out.result;
    }
    const auto results = envelope.value("result").toArray();
    if (results.size()!=1 || !results.first().isObject()) fail("D1 REST 未返回对应这条语句的唯一结果。");
    const auto result = results.first().toObject();
    if (!result.value("success").toBool()) {
        out.result.error = result.value("error").toString();
        if (out.result.error.isEmpty()) out.result.error = apiError(result);
        if (out.result.error.isEmpty()) out.result.error = "D1 SQL 执行失败。";
        return out.result;
    }
    out.result.affectedRows = jsonInteger(result.value("meta").toObject().value("changes"));
    const auto rows = result.value("results").toObject();
    const auto columns = rows.value("columns").toArray();
    if (columns.size()>100) fail("D1 查询结果列数超过 100。");
    for (const auto& name : columns) {
        if (!name.isString()) fail("D1 返回了无效列名。");
        out.result.columns << name.toString();
        out.result.columnTypes << QString{};
    }
    for (const auto& item : rows.value("rows").toArray()) {
        if (cancel->load()) { out.result.cancelled = true; out.result.rows.clear(); return out.result; }
        if (out.result.rows.size()>=limits.maxRows) { out.result.truncated=true; break; }
        const auto fields = item.toArray();
        if (!item.isArray() || fields.size()!=columns.size()) fail("D1 REST 返回的字段数量与列不符。");
        QVector<QVariant> values;
        for (const auto& value : fields) values << resultValue(value,out);
        if (!out.add(std::move(values))) break;
    }
    return out.result;
}
}
