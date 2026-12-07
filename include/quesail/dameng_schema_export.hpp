#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

class QIODevice;

namespace quesail {
void writeDamengSchemaSql(Database&, const QString& schema, QIODevice&, const TaskContext&);
QString exportDamengSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                              const TaskContext&);
}
