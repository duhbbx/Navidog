#pragma once
#include "navidog/database.hpp"
#include <QJsonObject>

namespace navidog {
bool supportsHttpDocumentEditor(DatabaseKind, const QString& nodeKind);
bool isHttpDocumentOperation(const QString& operation);
QJsonObject httpDocumentScope(DatabaseKind, const CatalogNode&);

struct HttpDocumentRequest {
    QByteArray method, path;
    QJsonObject body;
    QVector<QPair<QByteArray,QByteArray>> headers;
};

HttpDocumentRequest httpDocumentRequest(const ConnectionProfile&, const QJsonObject&);
QueryResult decodeHttpDocumentResult(DatabaseKind, const QJsonObject&, int status, const QByteArray& body, QueryLimits);
}
