#pragma once

#include "quesail/catalog.hpp"
#include <QJsonObject>
#include <QSet>

namespace quesail {

struct VectorServiceRequest {
    QByteArray method, path;
    QJsonObject body;
    QVector<QPair<QByteArray, QByteArray>> headers;
    QString operation;
    bool writes = false;
    QString selectedField;
    QByteArray wireBody;
    QVariantMap recordScope;
};

// Match the maximum cell size accepted by the native result collector.
inline constexpr QueryLimits vectorRecordReadLimits{2,4*1024*1024,1024*1024};

struct VectorServiceTemplate {
    QString label;
    QJsonObject command;
    bool writes;
};

bool supportsVectorService(DatabaseKind kind);
bool vectorUsesDatabaseNamespace(DatabaseKind kind);
QString vectorProfileNamespace(const ConnectionProfile&);
bool vectorCatalogWrite(DatabaseKind kind, const QString& operation);
QJsonObject parseVectorServiceCommand(DatabaseKind kind, const QByteArray& json);
VectorServiceRequest vectorServiceRequest(const ConnectionProfile&, const QJsonObject&, QueryLimits);
QueryResult decodeVectorServiceResult(DatabaseKind, const VectorServiceRequest&, int status, const QByteArray&,
                                      QueryLimits, const Cancellation&);
QJsonObject vectorServiceCommand(DatabaseKind, const CatalogNode&, bool definition = false);
QVector<VectorServiceTemplate> vectorServiceTemplates(DatabaseKind, const CatalogNode&);
QString vectorServiceCommandText(const QJsonObject&);
struct MilvusRecordSchema {
    QString collectionId, primaryKey, primaryType;
    QSet<QString> fields, requiredVectors, generatedFields;
    bool autoId = false, partitionKey = false;
};
MilvusRecordSchema milvusRecordSchema(const QueryResult&,const QString& collection);
QJsonObject milvusRecordRead(const CatalogNode&,const MilvusRecordSchema&);
QJsonObject milvusRecordChange(const CatalogNode&,const MilvusRecordSchema&,const QJsonObject& changes,bool remove);
QJsonObject qdrantRecordRead(const CatalogNode&);
QJsonObject qdrantRecordChange(const CatalogNode&,const QString& operation,const QJsonObject& changes);
QJsonObject qdrantRecordPatch(const QJsonObject& snapshot,const QJsonObject& edited);
QJsonObject weaviateRecordRead(const CatalogNode&);
QJsonObject weaviateRecordPatch(const QJsonObject& snapshot,const QJsonObject& edited);
QJsonObject weaviateRecordChange(const CatalogNode&,const QJsonObject& changes,bool remove);
QJsonObject chromaRecordRead(const CatalogNode&);
QJsonObject chromaRecordChange(const CatalogNode&,const QString& readToken,const QJsonObject& changes,bool remove);

}
