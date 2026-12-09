#pragma once

#include "quesail/table_design.hpp"

namespace quesail {
QString derbyTableId(Database &, const CatalogNode &, const Cancellation &);
QStringList derbyColumnOrdinals(const QString &descriptor,
                                const QVector<TableColumn> &,
                                bool withDirection = false);
void readDerbyTableDetails(Database &, const ConnectionProfile &,
                           TableDefinition &, const Cancellation &);
QStringList derbyViewGrants(Database &, const ConnectionProfile &,
                            const CatalogNode &, const Cancellation &);
QStringList derbyTableStructure(Database &, const ConnectionProfile &,
                                const CatalogNode &, const Cancellation &,
                                QStringList *delayedForeignKeys = nullptr);
} // namespace quesail
