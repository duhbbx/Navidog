#pragma once
#include "navidog/table_design.hpp"

namespace navidog {
QString clickHouseTableName(const ConnectionProfile&, const CatalogNode&);
bool clickHouseCachedScalar(const QString&);
QString clickHouseCachedValue(const QVariant&, const QString&);
bool clickHouseStoredField(const TableColumn&);
TableDefinition readClickHouseTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
QStringList clickHouseTableChanges(const ConnectionProfile&, const TableDefinition&, const TableDefinition&);
}
