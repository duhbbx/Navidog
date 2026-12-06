#pragma once

#include "object_management.hpp"
#include <QJsonObject>

namespace navidog {
struct CqlViewOptions {
    QString comment;
    int gcGraceSeconds = 0;
};
struct CqlViewRequest {
    QString name;
    CatalogNode source;
    QVector<CatalogNode> sourceColumns;
    QStringList projection;
    QStringList keyColumns;
    int partitionColumns = 1;
    QString comment;
    std::optional<int> gcGraceSeconds;
    std::optional<CqlViewOptions> previous;
};

QJsonObject readCqlRelationMetadata(Database&, const CatalogNode&, const Cancellation&);
bool isScyllaCdcLog(DatabaseKind, const QString&, const QVector<CatalogNode>& columns);
void requireWritableCqlTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
void verifyCqlViewStorage(Database&, DatabaseKind, const CatalogNode&, const QString& baseTable, const Cancellation&);
QString cqlViewSql(const ConnectionProfile&, const CatalogNode&, const CqlViewRequest&);
CatalogObjectChangeResult applyCqlView(const ConnectionProfile&, const CatalogNode&, const CqlViewRequest&, const Cancellation&);
}
