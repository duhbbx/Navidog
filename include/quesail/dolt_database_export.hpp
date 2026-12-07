#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

namespace quesail {
QString exportDoltDatabaseSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                              bool withData, const TaskContext&);
}
