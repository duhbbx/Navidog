#pragma once

#include "navidog/catalog.hpp"
#include <QJsonObject>

namespace navidog {

struct VectorServiceRequest {
    QByteArray method, path;
    QJsonObject body;
    QVector<QPair<QByteArray, QByteArray>> headers;
    QString operation;
    bool writes = false;
    QString selectedField;
};

struct VectorServiceTemplate {
    QString label;
    QJsonObject command;
    bool writes;
};

bool supportsVectorService(DatabaseKind kind);
bool vectorCatalogWrite(DatabaseKind kind, const QString& operation);
VectorServiceRequest vectorServiceRequest(const ConnectionProfile&, const QJsonObject&, QueryLimits);
QueryResult decodeVectorServiceResult(DatabaseKind, const VectorServiceRequest&, int status, const QByteArray&,
                                      QueryLimits, const Cancellation&);
QJsonObject vectorServiceCommand(DatabaseKind, const CatalogNode&, bool definition = false);
QVector<VectorServiceTemplate> vectorServiceTemplates(DatabaseKind, const CatalogNode&);
QString vectorServiceCommandText(const QJsonObject&);

}
