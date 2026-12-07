#pragma once

#include "table_design.hpp"

namespace quesail {
QString manticoreName(const QString&, bool column = false);
QString manticoreCreatedName(QString);
QString manticoreText(const QString&);
QString manticoreValue(const QVariant&, const TableColumn&, bool predicate = false);
bool manticoreLocalRt(const CatalogNode&);
bool manticoreStoredColumn(const TableColumn&);
bool manticoreWritableColumn(const TableColumn&);
bool manticoreReadOnlySql(const QString&);
CatalogResult loadManticoreCatalog(Database&, const CatalogNode&, const Cancellation&);
TableDefinition readManticoreTable(Database&, const CatalogNode&, const Cancellation&, bool details);
QString manticorePreview(const CatalogNode&, bool definition = false);
struct ManticoreIngestionView {
    QString definition, selectSql, target;
    bool suspended=false;
};
ManticoreIngestionView readManticoreIngestionView(Database&, const CatalogNode&, const Cancellation&);
QString manticoreMaterializedTarget(Database&, const CatalogNode&, const Cancellation&);
QString manticoreCreateTable(const TableDefinition&);
QStringList manticoreTableChanges(const TableDefinition&, const TableDefinition&);
QString manticoreTableName(const CatalogNode&);
}
