#include "vector_service_internal.hpp"
#include "../drivers/collector.hpp"
#include <QJsonDocument>
#include <QSet>

namespace navidog {

bool supportsVectorService(DatabaseKind kind) {
    return kind == DatabaseKind::Milvus;
}

bool vectorCatalogWrite(DatabaseKind kind, const QString& operation) {
    if (kind != DatabaseKind::Milvus) return false;
    static const QSet<QString> changes{"createDatabase","alterDatabase","dropDatabase","createCollection","alterCollection",
        "renameCollection","dropCollection","createPartition","dropPartition","addField","alterField",
        "createIndex","alterIndex","dropIndex"};
    return changes.contains(operation);
}

VectorServiceRequest vectorServiceRequest(const ConnectionProfile& profile, const QJsonObject& command, QueryLimits limits) {
    if (profile.driver == DatabaseKind::Milvus) return vector_service::milvusRequest(profile, command, limits);
    native::fail("此连接类型没有向量查询工作区。");
}

QueryResult decodeVectorServiceResult(DatabaseKind kind, const VectorServiceRequest& request, int status,
                                      const QByteArray& body, QueryLimits limits, const Cancellation& cancel) {
    if (kind == DatabaseKind::Milvus) return vector_service::decodeMilvusResult(request, status, body, limits, cancel);
    native::fail("此连接类型没有向量查询工作区。");
}

QJsonObject vectorServiceCommand(DatabaseKind kind, const CatalogNode& node, bool definition) {
    if (kind == DatabaseKind::Milvus) return vector_service::milvusCommand(node, definition);
    return {{"operation", "info"}};
}

QVector<VectorServiceTemplate> vectorServiceTemplates(DatabaseKind kind, const CatalogNode& node) {
    if (kind == DatabaseKind::Milvus) return vector_service::milvusTemplates(node);
    return {};
}

QString vectorServiceCommandText(const QJsonObject& command) {
    return QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Indented)).trimmed();
}

namespace vector_service {
namespace {

QString fieldType(const QJsonValue& value) {
    switch (value.type()) {
    case QJsonValue::Bool: return "BOOLEAN";
    case QJsonValue::Double: {
        const auto type = value.toVariant().typeId();
        return type == QMetaType::LongLong || type == QMetaType::Int ? "BIGINT" : "DOUBLE";
    }
    case QJsonValue::String: return "TEXT";
    case QJsonValue::Array: case QJsonValue::Object: return "JSON";
    default: return {};
    }
}

QVariant fieldValue(const QJsonValue& value, native::Collector& out) {
    if (value.isNull() || value.isUndefined()) return {};
    QString text;
    if (value.isArray())
        text = QString::fromUtf8(QJsonDocument(value.toArray()).toJson(QJsonDocument::Compact));
    else if (value.isObject())
        text = QString::fromUtf8(QJsonDocument(value.toObject()).toJson(QJsonDocument::Compact));
    else if (value.isString()) text = value.toString();
    else return value.toVariant();

    const auto size = out.limits.maxCellBytes / int(sizeof(QChar));
    if (text.size() > size) {
        text.truncate(size);
        if (!text.isEmpty() && text.back().isHighSurrogate()) text.chop(1);
        out.result.cellTruncated = true;
    }
    return text;
}

}

QueryResult objectRows(const QJsonArray& values, const QStringList& preferredFields, QueryLimits limits,
                       const Cancellation& cancel) {
    native::Collector out(limits);
    QStringList fields;
    QSet<QString> present;
    QHash<QString, QString> types;
    const auto count = qMin<qsizetype>(values.size(), limits.maxRows);
    for (qsizetype row = 0; row < count; ++row) {
        if (cancel->load()) { out.result.cancelled = true; return std::move(out.result); }
        if (!values.at(row).isObject()) native::fail("向量服务返回了无效的结果行。");
        const auto object = values.at(row).toObject();
        for (auto field = object.constBegin(); field != object.constEnd(); ++field) {
            if (!present.contains(field.key())) {
                if (fields.size() == 512) native::fail("结果字段超过 512 个，请缩小返回字段范围。");
                if (field.key().isEmpty() || field.key().size() > 4096 || field.key().contains(QChar(0)))
                    native::fail("向量服务返回了无效的字段名称。");
                fields << field.key();
                present.insert(field.key());
            }
            const auto type = fieldType(field.value());
            if (type.isEmpty()) continue;
            auto& aggregate = types[field.key()];
            if (aggregate.isEmpty()) aggregate = type;
            else if (aggregate != type) {
                if ((aggregate == "BIGINT" || aggregate == "DOUBLE") && (type == "BIGINT" || type == "DOUBLE"))
                    aggregate = "DOUBLE";
                else aggregate = "ANY";
            }
        }
    }
    for (const auto& field : preferredFields) {
        if (present.contains(field) || values.isEmpty()) {
            if (!out.result.columns.contains(field)) out.result.columns << field;
            fields.removeAll(field);
        }
    }
    if (values.isEmpty() && out.result.columns.isEmpty()) return std::move(out.result);
    out.result.columns << fields;
    for (const auto& field : out.result.columns) out.result.columnTypes << types.value(field);
    out.result.truncated = values.size() > count;
    for (qsizetype row = 0; row < count; ++row) {
        if (cancel->load()) { out.result.cancelled = true; break; }
        const auto object = values.at(row).toObject();
        QVector<QVariant> cells;
        cells.reserve(out.result.columns.size());
        for (const auto& field : out.result.columns) cells << fieldValue(object.value(field), out);
        if (!out.add(std::move(cells))) break;
    }
    return std::move(out.result);
}

}
}
