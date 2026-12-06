#pragma once

#include "table_design.hpp"
#include "source_design.hpp"
#include "data_edit.hpp"

namespace navidog {
QString kwdbQualifiedName(const CatalogNode&);
QString kwdbSchemaName(const CatalogNode&);
bool kwdbTimeSeries(const CatalogNode&);
CatalogResult loadKwDbCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
void readKwDbRelationalDetails(Database&, TableDefinition&, const Cancellation&);
TableDefinition readKwDbTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
QString kwdbDatabaseMode(Database&, const QString&, const Cancellation&);
QStringList kwdbTimeSeriesTableSql(const TableDefinition&, const TableDefinition&);
DataCommitResult appendKwDbTimeSeries(Database&,const ConnectionProfile&,const TableDefinition&,
                                      const QVector<DataRowChange>&,const Cancellation&);
QString kwdbCopyTableSql(const TableDefinition&,const CatalogNode&);
QString kwdbDefinitionSql(const CatalogNode&);
QString kwdbSourceTemplate(const CatalogNode&);
QString kwdbRewriteSource(const CatalogNode&,const QString&);
QString kwdbSourceDrop(const CatalogNode&);
QString kwdbSourceCall(const SourceDefinition&);
SourceDefinition readKwDbSource(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDesignResult applyKwDbSource(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,
                                 const QString&,bool remove,const Cancellation&);
}
