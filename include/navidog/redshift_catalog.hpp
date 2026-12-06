#pragma once
#include "source_design.hpp"

namespace navidog {
QString redshiftCurrentDatabase(Database&, const QString& expected, const Cancellation&);
CatalogResult loadRedshiftRelations(Database&, const CatalogNode&, const Cancellation&);
SourceDefinition readRedshiftView(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
}
