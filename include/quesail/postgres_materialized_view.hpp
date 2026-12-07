#pragma once

#include "source_design.hpp"

namespace quesail {
SourceDefinition readPostgresMaterializedView(Database&, const ConnectionProfile&, const CatalogNode&,
                                              const Cancellation&);
QString postgresMaterializedViewScript(const SourceDefinition&);
SourceDesignResult replacePostgresMaterializedView(Database&, const ConnectionProfile&, const SourceDefinition&,
                                                   const CatalogNode&, const QString&, const Cancellation&);
}
