#pragma once

#include "navidog/vector_service.hpp"
#include "navidog/types.hpp"
#include <QJsonArray>

namespace navidog::vector_service {

VectorServiceRequest milvusRequest(const ConnectionProfile&, const QJsonObject&, QueryLimits);
QueryResult decodeMilvusResult(const VectorServiceRequest&, int status, const QByteArray&, QueryLimits,
                              const Cancellation&);
QJsonObject milvusCommand(const CatalogNode&, bool definition);
QVector<VectorServiceTemplate> milvusTemplates(const CatalogNode&);

VectorServiceRequest qdrantRequest(const ConnectionProfile&, const QJsonObject&, QueryLimits);
QueryResult decodeQdrantResult(const VectorServiceRequest&, int status, const QByteArray&, QueryLimits,
                               const Cancellation&);
QJsonObject qdrantCommand(const CatalogNode&, bool definition);
QVector<VectorServiceTemplate> qdrantTemplates(const CatalogNode&);
VectorServiceRequest weaviateRequest(const ConnectionProfile&, const QJsonObject&, QueryLimits);
QueryResult decodeWeaviateResult(const VectorServiceRequest&, int status, const QByteArray&, QueryLimits,
                                 const Cancellation&);
QJsonObject weaviateCommand(const CatalogNode&, bool definition);
QVector<VectorServiceTemplate> weaviateTemplates(const CatalogNode&);
VectorServiceRequest chromaRequest(const ConnectionProfile&, const QJsonObject&, QueryLimits);
QueryResult decodeChromaResult(const VectorServiceRequest&, int status, const QByteArray&, QueryLimits,
                               const Cancellation&);
QJsonObject chromaCommand(const CatalogNode&, bool definition);
QVector<VectorServiceTemplate> chromaTemplates(const CatalogNode&);
QString chromaProfileNamespace(const ConnectionProfile&);
QByteArray preserveWideJsonIntegers(const QByteArray&,bool doublePrecision = false);

QueryResult objectRows(const QJsonArray&, const QStringList& preferredFields, QueryLimits, const Cancellation&);

}
