#pragma once

#include "table_design.hpp"
#include "background_tasks.hpp"

namespace navidog {
QString bigQueryIdentifier(QString);
QString bigQueryString(QString);
QString bigQueryDatasetName(const QString& project,const QString& dataset);
QString bigQueryRelationName(const ConnectionProfile&,const CatalogNode&);
QString bigQueryInfo(const ConnectionProfile&,const CatalogNode&,const QString& view);
struct MetadataSnapshot;
MetadataSnapshot collectBigQueryMetadata(Database&,const ConnectionProfile&,const QString&,const Cancellation&,
                                         bool fields,bool code,bool indexes);
QString exportBigQueryDataset(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString bigQueryValueSql(const QVariant&,const QString& type);
QVector<TableObject> readBigQueryIndexes(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString bigQueryFieldType(const QJsonObject&);
bool bigQueryReadOnlySql(const QString&);
bool bigQueryTransactionScript(const QString&);
CatalogNode readBigQueryMetadata(Database&,const CatalogNode&,const Cancellation&);
TableDefinition readBigQueryTable(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&,bool details);
QStringList bigQueryTableChanges(const ConnectionProfile&,const TableDefinition&,const TableDefinition&);
bool bigQueryScalarColumn(const TableColumn&);
QString bigQueryDataValue(const TableColumn&);
}
