#pragma once

#include "navidog/source_design.hpp"

namespace navidog {
CatalogResult loadTeradataSources(Database&,const CatalogNode&,const Cancellation&);
QString teradataSourceTemplate(const CatalogNode&);
QString teradataSourceDropSql(const CatalogNode&);
bool teradataTriggerEnabled(Database&,const CatalogNode&,const Cancellation&);
QString teradataSourceCallSql(const SourceDefinition&);
QString rewriteTeradataSource(const QString&,const CatalogNode&);
SourceDefinition readTeradataSource(Database&,const CatalogNode&,const Cancellation&);
SourceDesignResult applyTeradataSource(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,
                                      const QString&,bool,const Cancellation&);
}
