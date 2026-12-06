#pragma once
#include "types.hpp"

namespace navidog {
bool supportsCachedSqlWhere(DatabaseKind);
QVector<int> filterCachedDocuments(const QueryResult&, const QString& filter, const Cancellation&, int column = 0);
QVector<int> filterCachedResult(const QueryResult&, DatabaseKind, const QString& where, const Cancellation&);
}
