#pragma once

#include "navidog/catalog.hpp"

class QIODevice;

namespace navidog {
struct TaskContext;

// A named branch is required for writes. A tag, commit, or other detached
// revision can still be browsed, but it must never be reconnected for editing.
QString doltWorkingBranch(Database&, const QString& expectedDatabase, const Cancellation&);
void prepareDoltWrite(Database&, const QString& expectedDatabase, const Cancellation&);
QString doltgresWorkingBranch(Database&, const QString& expectedDatabase, const Cancellation&);
void prepareDoltgresWrite(Database&, const QString& expectedDatabase, const Cancellation&);

void writeDoltDatabaseContents(Database&, const ConnectionProfile&, const CatalogNode&,
                               QIODevice&, bool withData, const TaskContext&);

} // namespace navidog
