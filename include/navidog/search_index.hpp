#pragma once

#include "database_types.hpp"
#include <QJsonObject>

namespace navidog {
constexpr bool supportsSearchIndexManagement(DatabaseKind kind) {
    return kind == DatabaseKind::Elasticsearch || kind == DatabaseKind::OpenSearch || kind == DatabaseKind::Easysearch;
}

struct SearchIndexChange {
    QByteArray method, path, body;
    QString name, expectedUuid;
};

QByteArray searchServiceAuthorization(const QString& user, const QString& password);
bool isSearchIndexChange(const QString& operation);
SearchIndexChange searchIndexChange(DatabaseKind, bool readOnly, const QJsonObject&);
QString searchIndexUuid(const QString& name, const QJsonObject& settings);
}
