#pragma once
#include "navidog/table_design.hpp"
#include "navidog/background_tasks.hpp"

namespace navidog {
bool hasAnalyticalJdbcWorkbench(DatabaseKind);
bool analyticalJdbcDatabaseScope(DatabaseKind);
QString analyticalJdbcName(const ConnectionProfile&,const CatalogNode&);
QString analyticalJdbcDefinitionSql(const ConnectionProfile&,const CatalogNode&);
QString exportVerticaSchema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString verticaWritableTableId(Database&,const CatalogNode&,const Cancellation&,bool requirePrimaryKey = true);
bool verticaScalarColumn(const TableColumn&);
QString analyticalJdbcSchemaSql(DatabaseKind,const QString&);
TableDefinition readAnalyticalJdbcTable(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&,bool details);
QString phoenixScalarSql(const QVariant&,const QString& type);
QStringList analyticalJdbcTableChanges(const ConnectionProfile&,const TableDefinition&,const TableDefinition&);
}
