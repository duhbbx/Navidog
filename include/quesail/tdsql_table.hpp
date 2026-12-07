#pragma once

#include "table_design.hpp"

namespace quesail {
struct TdSqlRouting {
    QString layout;
    QString key;
};
TdSqlRouting tdSqlTableRouting(const QString& createSql);
void readTdSqlTableRouting(Database&, const ConnectionProfile&, TableDefinition&, const Cancellation&);
void validateTdSqlTableDesign(const TableDefinition& before, const TableDefinition& after);
QString tdSqlTableSuffix(const TableDefinition&);
QStringList readTdSqlSets(Database&, const Cancellation&, QString* cluster = nullptr);
bool tdSqlSupportsDistributedTransactions(Database&);
QString tdSqlTableIdentity(Database&, const CatalogNode&, const Cancellation&);
}
