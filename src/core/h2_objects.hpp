#pragma once
#include "navidog/table_design.hpp"
#include "navidog/source_design.hpp"

namespace navidog {
bool h2MaterializedViews(const QString& serverVersion);
bool h2WritableMaterializedViews(const ConnectionProfile&,const QString& serverVersion);
bool h2WritableBaseTable(Database&,const CatalogNode&,const Cancellation&);
CatalogResult readH2Relations(Database&,const CatalogNode&,const Cancellation&);
TableDefinition readH2MaterializedColumns(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDefinition readH2MaterializedSource(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString h2ScriptSql(const ConnectionProfile&,const CatalogNode&,bool withData);
QStringList readH2Script(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&,bool withData);
}
