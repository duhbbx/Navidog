#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

class QIODevice;

namespace navidog {
void writeSqlServerSchemaSql(Database&, const ConnectionProfile&, const CatalogNode&,
                             QIODevice&, const TaskContext&);
QString exportSqlServerSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                                 const TaskContext&);
}
