#pragma once

#include "navidog/background_tasks.hpp"
#include "navidog/table_design.hpp"

namespace navidog {

TableDefinition readHanaTable(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&,bool details);
QString hanaTableIdentity(Database&,const CatalogNode&,const Cancellation&);
bool hanaScalarColumn(const TableColumn&);
QString hanaValueSql(const QVariant&,const QString&);
QString readHanaViewDefinition(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString exportHanaSchema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);

}
