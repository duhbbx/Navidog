#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

class QIODevice;

namespace navidog {
void writeOracleSchemaSql(Database&, const QString& owner, QIODevice&, const TaskContext&, bool withData);
qint64 writeOracleTableInsertSql(Database&, const QString& owner, const QString& table, const TaskContext&,
                                const std::function<void(const QByteArray&)>& write);
QString exportOracleSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                              const TaskContext&, bool withData = false);
}
