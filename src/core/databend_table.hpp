#pragma once
#include "quesail/table_design.hpp"

namespace quesail {
QString databendTableName(const ConnectionProfile&, const CatalogNode&);
QString databendString(QString);
QString databendScalar(const QVariant&, const QString& type);
TableDefinition readDatabendTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
QStringList databendTableChanges(const ConnectionProfile&, const TableDefinition&, const TableDefinition&);
}
