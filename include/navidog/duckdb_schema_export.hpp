#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

namespace navidog {
QString exportDuckDbSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                              const TaskContext&);
}
