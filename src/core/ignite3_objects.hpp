#pragma once

#include "quesail/table_design.hpp"
#include "quesail/table_actions.hpp"

namespace quesail {
QString ignite3TableId(Database&, const CatalogNode&, const Cancellation&);
QString ignite3ColumnType(const QString& nativeType, int precision, int scale, int length);
QString ignite3Identifier(const QString&);
bool ignite3ScalarColumn(const TableColumn&);
bool ignite3SqlTemporalPrecisionSupported(const QString& type);
bool ignite3WritableColumn(const TableColumn&);
QString ignite3BoundValue(const QString& marker, QVariant&, const TableColumn&);
TableDefinition readIgnite3Table(Database&, const CatalogNode&, const Cancellation&, bool details);
QString ignite3CreateTable(const TableDefinition&);
QStringList ignite3TableScript(const TableDefinition&,const CatalogNode& destination);
QStringList readIgnite3SchemaScript(Database&,const CatalogNode&,const TaskContext&);
TableTaskResult exportIgnite3Table(Database&,const TableTask&,const TaskContext&);
TableTaskResult copyIgnite3Table(Database&,const TableTask&,const TaskContext&);
QStringList ignite3TableChanges(const TableDefinition&, const TableDefinition&);
QString ignite3IndexSql(const CatalogNode&, const TableObject&, const QSet<QString>* allowed=nullptr);
}
