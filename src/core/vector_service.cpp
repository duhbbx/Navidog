#include "vector_service_internal.hpp"
#include "../drivers/collector.hpp"
#include <QJsonDocument>
#include <QSet>
#include <cmath>

namespace navidog {

bool supportsVectorService(DatabaseKind kind) {
    return kind == DatabaseKind::Milvus || kind == DatabaseKind::Qdrant || kind == DatabaseKind::Weaviate ||
        kind == DatabaseKind::ChromaDb;
}

bool vectorUsesDatabaseNamespace(DatabaseKind kind) {
    return kind == DatabaseKind::Milvus || kind == DatabaseKind::ChromaDb;
}

QString vectorProfileNamespace(const ConnectionProfile& profile) {
    if (profile.driver == DatabaseKind::ChromaDb) return vector_service::chromaProfileNamespace(profile);
    if (profile.driver == DatabaseKind::Milvus) return profile.database.isEmpty() ? QString("default") : profile.database;
    return {};
}

bool vectorCatalogWrite(DatabaseKind kind, const QString& operation) {
    if (kind == DatabaseKind::ChromaDb) {
        static const QSet<QString> changes{"createDatabase","dropDatabase","createCollection","updateCollection",
            "dropCollection","forkCollection","createTenant","updateTenant"};
        return changes.contains(operation);
    }
    if (kind == DatabaseKind::Weaviate) {
        static const QSet<QString> changes{"createCollection","updateCollection","dropCollection","addField",
            "createAlias","retargetAlias","dropAlias","createTenant","updateTenant","dropTenant","upsertPropertyIndex",
            "dropPropertyIndex","rebuildPropertyIndex","cancelPropertyIndex"};
        return changes.contains(operation);
    }
    if (kind == DatabaseKind::Qdrant) {
        static const QSet<QString> qdrantChanges{"createCollection","updateCollection","dropCollection",
            "createIndex","dropIndex","createAlias","renameAlias","dropAlias"};
        return qdrantChanges.contains(operation);
    }
    if (kind != DatabaseKind::Milvus) return false;
    static const QSet<QString> changes{"createDatabase","alterDatabase","dropDatabase","createCollection","alterCollection",
        "renameCollection","dropCollection","createPartition","dropPartition","addField","alterField",
        "createIndex","alterIndex","dropIndex"};
    return changes.contains(operation);
}

VectorServiceRequest vectorServiceRequest(const ConnectionProfile& profile, const QJsonObject& command, QueryLimits limits) {
    if (profile.driver == DatabaseKind::Milvus) return vector_service::milvusRequest(profile, command, limits);
    if (profile.driver == DatabaseKind::Qdrant) return vector_service::qdrantRequest(profile, command, limits);
    if (profile.driver == DatabaseKind::Weaviate) return vector_service::weaviateRequest(profile, command, limits);
    if (profile.driver == DatabaseKind::ChromaDb) return vector_service::chromaRequest(profile, command, limits);
    native::fail("此连接类型没有向量查询工作区。");
}

QueryResult decodeVectorServiceResult(DatabaseKind kind, const VectorServiceRequest& request, int status,
                                      const QByteArray& body, QueryLimits limits, const Cancellation& cancel) {
    if (kind == DatabaseKind::Milvus) return vector_service::decodeMilvusResult(request, status, body, limits, cancel);
    if (kind == DatabaseKind::Qdrant) return vector_service::decodeQdrantResult(request, status, body, limits, cancel);
    if (kind == DatabaseKind::Weaviate) return vector_service::decodeWeaviateResult(request, status, body, limits, cancel);
    if (kind == DatabaseKind::ChromaDb) return vector_service::decodeChromaResult(request, status, body, limits, cancel);
    native::fail("此连接类型没有向量查询工作区。");
}

QJsonObject vectorServiceCommand(DatabaseKind kind, const CatalogNode& node, bool definition) {
    if (kind == DatabaseKind::Milvus) return vector_service::milvusCommand(node, definition);
    if (kind == DatabaseKind::Qdrant) return vector_service::qdrantCommand(node, definition);
    if (kind == DatabaseKind::Weaviate) return vector_service::weaviateCommand(node, definition);
    if (kind == DatabaseKind::ChromaDb) return vector_service::chromaCommand(node, definition);
    return {{"operation", "info"}};
}

QVector<VectorServiceTemplate> vectorServiceTemplates(DatabaseKind kind, const CatalogNode& node) {
    if (kind == DatabaseKind::Milvus) return vector_service::milvusTemplates(node);
    if (kind == DatabaseKind::Qdrant) return vector_service::qdrantTemplates(node);
    if (kind == DatabaseKind::Weaviate) return vector_service::weaviateTemplates(node);
    if (kind == DatabaseKind::ChromaDb) return vector_service::chromaTemplates(node);
    return {};
}

QJsonObject chromaRecordRead(const CatalogNode& node) {
    return {{"operation","conditionalRecord"},{"tenant",node.schema},{"database",node.database},
        {"collectionId",node.object},{"ids",QJsonArray{node.key}},
        {"include",QJsonArray{"documents","metadatas","embeddings","uris"}}};
}

QJsonObject chromaRecordChange(const CatalogNode& node,const QString& readToken,const QJsonObject& changes,bool remove) {
    const QJsonArray ids{node.key};
    QJsonObject payload{{"ids",ids}};
    for (auto field=changes.constBegin();!remove && field!=changes.constEnd();++field) {
        if (field.key()=="ids") native::fail("记录 ID 由当前结果行确定。");
        payload[field.key()]=QJsonArray{field.value()};
    }
    const QJsonObject action{{"operation",remove?"delete":"update"},{"payload",payload}};
    return {{"operation","conditionalCommit"},{"tenant",node.schema},{"database",node.database},
        {"collectionId",node.object},{"read_ids",ids},{"read_token",readToken},
        {"operations",QJsonArray{action}},{"confirm",node.schema+'/'+node.database+'/'+node.object}};
}

QString vectorServiceCommandText(const QJsonObject& command) {
    return QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Indented)).trimmed();
}

QJsonObject parseVectorServiceCommand(DatabaseKind kind, const QByteArray& json) {
    const auto document = QJsonDocument::fromJson(json);
    if (!document.isObject()) native::fail("请输入一个 JSON 对象作为向量查询命令。");
    if (kind == DatabaseKind::Qdrant)
        return QJsonDocument::fromJson(vector_service::preserveWideJsonIntegers(json)).object();
#if QT_VERSION < QT_VERSION_CHECK(6,0,0)
    if (vector_service::preserveWideJsonIntegers(json) != json)
        native::fail("此兼容版本不能精确提交大整数。请在 Milvus filter 中使用数值表达式，或使用当前版本的应用。");
#endif
    return document.object();
}

namespace vector_service {
QByteArray preserveWideJsonIntegers(const QByteArray& bytes) {
    QByteArray result;
    result.reserve(bytes.size());
    bool inString = false, escaped = false;
    const auto digit = [](char ch) { return ch >= '0' && ch <= '9'; };
    for (qsizetype i = 0; i < bytes.size();) {
        const char ch = bytes.at(i);
        if (inString) {
            result += ch;
            ++i;
            if (escaped) escaped = false;
            else if (ch == '\\') escaped = true;
            else if (ch == '"') inString = false;
        } else if (ch == '"') {
            inString = true;
            result += ch;
            ++i;
        } else if (digit(ch) || ch == '-') {
            const auto begin = i++;
            while (i < bytes.size() && (digit(bytes.at(i)) || QByteArrayLiteral(".eE+-").contains(bytes.at(i)))) ++i;
            const auto token = bytes.mid(begin, i - begin);
            const auto sign = token.startsWith('-') ? 1 : 0;
            const auto digits = token.mid(sign);
            const auto bound = QT_VERSION < QT_VERSION_CHECK(6,0,0) ? QByteArrayLiteral("9007199254740991") :
                sign ? QByteArrayLiteral("9223372036854775808") : QByteArrayLiteral("9223372036854775807");
            if (!token.contains('.') && !token.contains('e') && !token.contains('E') &&
                (digits.size() > bound.size() || (digits.size() == bound.size() && digits > bound))) {
                result += '"';
                result += token;
                result += '"';
            } else result += token;
        } else {
            result += ch;
            ++i;
        }
    }
    return result;
}

namespace {

QString fieldType(const QJsonValue& value) {
    switch (value.type()) {
    case QJsonValue::Bool: return "BOOLEAN";
    case QJsonValue::Double: {
        const auto type = value.toVariant().userType();
#if QT_VERSION < QT_VERSION_CHECK(6,0,0)
        if (std::floor(value.toDouble()) == value.toDouble() && std::abs(value.toDouble()) <= 9007199254740991.0)
            return "BIGINT";
#endif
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
