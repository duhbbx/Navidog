#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

class QIODevice;

namespace quesail {
QStringList readSqlServerViewIndexReplay(Database&, const CatalogNode&, int objectId, const Cancellation&);
void writeSqlServerSchemaSql(Database&, const ConnectionProfile&, const CatalogNode&,
                             QIODevice&, const TaskContext&, bool withData = false);
qint64 copySqlServerTable(Database&, const ConnectionProfile&, const CatalogNode&, const QString& targetName,
                          const TaskContext&, bool withData);
QString exportSqlServerSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                                 const TaskContext&, bool withData = false);
}
