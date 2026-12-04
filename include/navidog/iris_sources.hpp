#pragma once
#include "source_design.hpp"
namespace navidog {
CatalogResult loadIrisSources(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
SourceDefinition readIrisSource(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString irisSourceTemplate(const ConnectionProfile&,const CatalogNode&);
QString irisSourceDropSql(const ConnectionProfile&,const CatalogNode&);
QString irisSourceCreateSql(const ConnectionProfile&,const CatalogNode&,const QString&);
SourceDesignResult applyIrisSource(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,const QString&,bool,const Cancellation&);
QueryResult compileIrisSource(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
}
