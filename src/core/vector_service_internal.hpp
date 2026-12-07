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

QueryResult objectRows(const QJsonArray&, const QStringList& preferredFields, QueryLimits, const Cancellation&);

}
