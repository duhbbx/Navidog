#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

namespace quesail {
QString exportDuckDbSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                              const TaskContext&);
}
