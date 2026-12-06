#pragma once

#include "background_tasks.hpp"
#include "table_design.hpp"

namespace navidog {
struct MetadataSnapshot;
struct SourceDefinition;

QString impalaQualifiedName(const ConnectionProfile&, const CatalogNode&);
CatalogResult loadImpalaCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readImpalaTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
QString impalaDefinitionText(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDefinition readImpalaSource(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
MetadataSnapshot collectImpalaMetadata(Database&,const ConnectionProfile&,const Cancellation&,bool definitions);
CatalogNode impalaFunctionIdentity(CatalogNode,const QString& definition);
QString impalaFunctionDropSql(const ConnectionProfile&,const CatalogNode&);
QString exportImpalaDatabase(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
}
