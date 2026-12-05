#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

namespace navidog {
QString exportCqlSchema(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                        const TaskContext&);
}
