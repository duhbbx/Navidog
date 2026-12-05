#pragma once
#include "source_design.hpp"

namespace navidog {
SourceDefinition readCockroachMaterializedView(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
SourceDesignResult replaceCockroachMaterializedView(Database&, const ConnectionProfile&, const SourceDefinition&,
                                                    const QString& statement, const Cancellation&);
}
