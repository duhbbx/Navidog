#pragma once
#include "background_tasks.hpp"
#include "catalog.hpp"

namespace navidog {
QString exportTimescaleSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                            const TaskContext&, bool withData);
}
