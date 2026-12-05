#pragma once

#include "object_management.hpp"

namespace navidog {
struct SqlServerIndexedViewState {
    QString objectId, identity, error;
    QStringList columns;
    QVector<QPair<QString, QString>> indexes;
    bool schemaBound = false, indexed = false;
};

struct SqlServerIndexedViewDraft {
    QString select, indexName;
    QStringList keys;
    QString expectedIdentity;
};

bool supportsSqlServerIndexedViewTarget(DatabaseKind, const CatalogNode&);
SqlServerIndexedViewState readSqlServerIndexedView(Database&, const CatalogNode&, const Cancellation&);
SqlServerIndexedViewState inspectSqlServerIndexedView(const ConnectionProfile&, const CatalogNode&,
                                                      const QString& select, const Cancellation&);
QStringList sqlServerIndexedViewStatements(const ConnectionProfile&, const CatalogNode&, const SqlServerIndexedViewDraft&);
CatalogObjectChangeResult createSqlServerIndexedView(const ConnectionProfile&, const CatalogNode&,
                                                     const SqlServerIndexedViewDraft&, const Cancellation&);
}

Q_DECLARE_METATYPE(navidog::SqlServerIndexedViewState)
