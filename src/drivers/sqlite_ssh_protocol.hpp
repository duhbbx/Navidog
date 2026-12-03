#pragma once

#include <QByteArray>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QString>
#include <QVariant>
#include <limits>
#include <stdexcept>

namespace navidog::sqlite_worker {
constexpr auto command = "navidog-sqlite-worker --stdio-v1";
constexpr int maxRequestBytes = 4 * 1024 * 1024;
constexpr int maxReplyBytes = 16 * 1024 * 1024;
constexpr int maxResultBytes = 6 * 1024 * 1024;
constexpr int maxColumnCount = 1024;

[[noreturn]] inline void fail(const QString &error) {
    throw std::runtime_error(error.toStdString());
}

inline QJsonValue encode(const QVariant &value) {
    if (!value.isValid() || value.isNull()) return QJsonValue::Null;
    switch (value.userType()) {
    case QMetaType::QByteArray:
        return QJsonObject{{"bytes",QString::fromLatin1(value.toByteArray().toBase64())}};
    case QMetaType::Bool:
    case QMetaType::Int:
    case QMetaType::LongLong:
        return QJsonObject{{"integer",QString::number(value.toLongLong())}};
    case QMetaType::Double:
        return QJsonObject{{"real",QString::number(value.toDouble(),'g',17)}};
    default:
        return value.toString();
    }
}

inline QVariant decode(const QJsonValue &value) {
    if (value.isNull()) return {};
    if (value.isString()) return value.toString();
    const auto typed = value.toObject();
    if (typed.size() != 1) fail("SQLite worker 返回了无效数据类型");
    if (typed.contains("bytes")) {
        const auto ascii = typed.value("bytes").toString().toLatin1();
        const auto bytes = QByteArray::fromBase64(ascii);
        if (bytes.toBase64() != ascii) fail("SQLite worker 二进制编码无效");
        return bytes;
    }
    bool valid = false;
    if (typed.contains("integer")) {
        const auto number = typed.value("integer").toString().toLongLong(&valid);
        if (valid) return QVariant::fromValue<qlonglong>(number);
    }
    if (typed.contains("real")) {
        const auto string = typed.value("real").toString();
        const auto number = string.toDouble(&valid);
        if (valid) return number;
        if (string == "inf") return std::numeric_limits<double>::infinity();
        if (string == "-inf") return -std::numeric_limits<double>::infinity();
    }
    fail("SQLite worker 数值编码无效");
}

inline QByteArray line(const QJsonObject &object) {
    return QJsonDocument(object).toJson(QJsonDocument::Compact) + '\n';
}

inline QJsonObject parse(const QByteArray &message) {
    const auto json = QJsonDocument::fromJson(message);
    if (!json.isObject()) fail("SQLite worker 响应不是有效 JSON 对象");
    return json.object();
}
}
