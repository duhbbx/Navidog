#pragma once
#include "catalog.hpp"
#include "background_tasks.hpp"
#include <QIODevice>

namespace navidog {
QString exportCockroachSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString&, const TaskContext&, bool withData);
qint64 copyCockroachTable(Database&, const CatalogNode&, const QString& destination, const TaskContext&, bool withData);
void writeCockroachSchemaSql(Database&, const ConnectionProfile&, const CatalogNode&,
                            QIODevice&, const TaskContext&, bool withData);
}
