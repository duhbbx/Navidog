#pragma once
#include "table_design.hpp"
#include "background_tasks.hpp"

namespace navidog {
bool hasOlapWorkbench(DatabaseKind);
QString olapName(const ConnectionProfile&,const CatalogNode&);
QString olapString(QString);
QString olapValue(const QVariant&,const QString& type);
TableDefinition readOlapTable(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&,bool details);
QStringList olapTableChanges(const ConnectionProfile&,const TableDefinition&,const TableDefinition&);
QString exportOlapDatabase(const ConnectionProfile&,const CatalogNode&,const QString& destination,const TaskContext&);
}
