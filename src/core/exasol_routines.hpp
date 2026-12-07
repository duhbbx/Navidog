#pragma once

#include "quesail/source_design.hpp"

namespace quesail {
CatalogResult loadExasolRoutines(Database&,const CatalogNode&,const Cancellation&);
QString exasolFunctionTemplate(const CatalogNode&);
QString exasolFunctionCall(const SourceDefinition&);
QString exasolFunctionDrop(const CatalogNode&);
QString rewriteExasolFunction(const QString&,const CatalogNode&);
SourceDefinition readExasolFunction(Database&,const CatalogNode&,const Cancellation&);
SourceDesignResult applyExasolFunction(const ConnectionProfile&,const SourceDefinition&,const CatalogNode&,
                                       const QString&,bool,const Cancellation&);
}
