#pragma once

#include "database_types.hpp"
#include <QJsonObject>

namespace navidog {
constexpr bool supportsSearchIndexManagement(DatabaseKind kind) {
    return kind == DatabaseKind::Elasticsearch;
}

struct SearchIndexChange {
    QByteArray method, path, body;
    QString name, expectedUuid;
};

bool isSearchIndexChange(const QString& operation);
SearchIndexChange searchIndexChange(DatabaseKind, bool readOnly, const QJsonObject&);
QString searchIndexUuid(const QString& name, const QJsonObject& settings);
}
