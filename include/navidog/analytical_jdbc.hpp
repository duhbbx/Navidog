#pragma once
#include "navidog/table_design.hpp"
#include "navidog/background_tasks.hpp"

class QIODevice;

namespace navidog {
bool hasAnalyticalJdbcWorkbench(DatabaseKind);
bool analyticalJdbcDatabaseScope(DatabaseKind);
QString analyticalJdbcName(const ConnectionProfile&,const CatalogNode&);
QString analyticalJdbcDefinitionSql(const ConnectionProfile&,const CatalogNode&);
void writeTeradataStructure(Database&,const CatalogNode&,QIODevice&,const TaskContext&);
QString exportTeradataStructure(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
void writeExasolStructure(Database&,const ConnectionProfile&,const CatalogNode&,QIODevice&,const TaskContext&);
QString exportExasolStructure(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
void writeGbaseStructure(Database&,const ConnectionProfile&,const CatalogNode&,QIODevice&,const TaskContext&);
QString exportGbaseStructure(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString exportVerticaSchema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString verticaWritableTableId(Database&,const CatalogNode&,const Cancellation&,bool requirePrimaryKey = true);
bool verticaScalarColumn(const TableColumn&);
QString teradataWritableTableId(Database&,const CatalogNode&,const Cancellation&,bool requirePrimaryKey = true);
bool teradataScalarColumn(const TableColumn&);
QString teradataWriteLockSql(const QString& qualifiedTable);
QString exasolWritableTableId(Database&,const CatalogNode&,const Cancellation&,bool requirePrimaryKey=true);
bool exasolScalarColumn(const TableColumn&);
QString gbaseWritableTableId(Database&,const CatalogNode&,const Cancellation&,bool requirePrimaryKey=true);
QString gbaseSessionVirtualCluster(Database&,const Cancellation&);
bool gbaseStandardTransactions(Database&,const Cancellation&);
void setGbaseBackslashEscaping(Database&,const Cancellation&);
bool gbaseScalarColumn(const TableColumn&);
QString analyticalJdbcSchemaSql(DatabaseKind,const QString&);
TableDefinition readAnalyticalJdbcTable(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&,bool details);
QString phoenixScalarSql(const QVariant&,const QString& type);
QStringList analyticalJdbcTableChanges(const ConnectionProfile&,const TableDefinition&,const TableDefinition&);
}
