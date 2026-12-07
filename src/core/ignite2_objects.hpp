#pragma once

#include "navidog/table_design.hpp"
#include "navidog/table_actions.hpp"

namespace navidog {
QString ignite2TableIdentity(Database&, const CatalogNode&, const Cancellation&);
bool ignite2TransactionalTable(Database&, const CatalogNode&, const Cancellation&);
bool ignite2ScalarColumn(const TableColumn&);
QString ignite2BoundValue(const QString& marker, QVariant&, const TableColumn&);
TableDefinition readIgnite2Table(Database&, const CatalogNode&, const Cancellation&, bool details);
QString ignite2CreateTable(const TableDefinition&);
QStringList readIgnite2SchemaScript(Database&,const CatalogNode&,const TaskContext&);
QStringList ignite2TableScript(const TableDefinition&,const CatalogNode& destination);
TableTaskResult exportIgnite2Table(Database&,const TableTask&,const TaskContext&);
TableTaskResult copyIgnite2Table(Database&,const TableTask&,const TaskContext&);
QStringList ignite2TableChanges(const TableDefinition&, const TableDefinition&);
QString ignite2IndexSql(const CatalogNode&, const TableObject&);
QString ignite2ViewQuery(Database&, const CatalogNode&, const Cancellation&);
}
