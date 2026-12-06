#pragma once
#include "navidog/table_design.hpp"

namespace navidog {
QString databendTableName(const ConnectionProfile&, const CatalogNode&);
QString databendString(QString);
QString databendScalar(const QVariant&, const QString& type);
TableDefinition readDatabendTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
QStringList databendTableChanges(const ConnectionProfile&, const TableDefinition&, const TableDefinition&);
}
