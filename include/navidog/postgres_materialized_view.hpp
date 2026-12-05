#pragma once

#include "source_design.hpp"

namespace navidog {
SourceDefinition readPostgresMaterializedView(Database&, const ConnectionProfile&, const CatalogNode&,
                                              const Cancellation&);
QString postgresMaterializedViewScript(const SourceDefinition&);
SourceDesignResult replacePostgresMaterializedView(Database&, const ConnectionProfile&, const SourceDefinition&,
                                                   const CatalogNode&, const QString&, const Cancellation&);
}
