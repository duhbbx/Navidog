#pragma once
#include "types.hpp"

namespace navidog {
bool supportsCachedSqlWhere(DatabaseKind);
QVector<int> filterCachedResult(const QueryResult&, DatabaseKind, const QString& where, const Cancellation&);
}
