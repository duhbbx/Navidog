#pragma once

#include "background_tasks.hpp"
#include "catalog.hpp"

namespace navidog {
qsizetype firebirdDataInsertOffset(const QByteArray& script);
QString exportFirebirdSchemaSql(const ConnectionProfile&, const CatalogNode&, const QString& destination,
                                const TaskContext&, bool withData = false);
}
