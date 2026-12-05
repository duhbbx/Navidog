#pragma once
#include "database.hpp"

namespace navidog {
// Resolve only a complete, simple SELECT against the same session that ran it.
// The destination always loads fresh rows through the table data workspace.
std::optional<QueryDataSource> queryDataSource(Database&, const ConnectionProfile&, const QString&,
                                               const Cancellation&);
}
