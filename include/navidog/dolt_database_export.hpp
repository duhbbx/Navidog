#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

namespace navidog {
QString exportDoltDatabaseSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                              bool withData, const TaskContext&);
}
