#pragma once
#include "database.hpp"

namespace navidog {
struct OceanBaseDumpObjects {
    QStringList ignoredTables;
    QByteArray definitions;
    bool events = false;
};

// Materialized views share the table namespace on OceanBase but cannot be
// passed to mysqldump as tables. Preserve the native definitions separately.
OceanBaseDumpObjects readOceanBaseDumpObjects(Database&, const ConnectionProfile&, const Cancellation&);
}
