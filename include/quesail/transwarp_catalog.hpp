#pragma once

#include "catalog.hpp"
#include "table_design.hpp"

namespace quesail {

constexpr bool usesHiveFieldDdl(DatabaseKind driver) {
    return driver==DatabaseKind::Hive || usesTranswarpWarehouse(driver);
}

QString transwarpSchema(const ConnectionProfile&, const CatalogNode&);
QString transwarpQualifiedName(const ConnectionProfile&, const CatalogNode&);
QString transwarpSqlLiteral(QString);
CatalogResult loadTranswarpCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readTranswarpTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
QString transwarpTransactionType(DatabaseKind, const TableDefinition&);
QStringList argoRowKey(const TableDefinition&);
bool argoInsertRejectsDuplicates(const TableDefinition&);

}
