#pragma once

#include "navidog/source_design.hpp"
#include "navidog/table_design.hpp"

namespace navidog {
QString sunDbCurrentSchema(Database&, const Cancellation&);
QString sunDbTableIdentity(Database&, const CatalogNode&, const Cancellation&);
bool sunDbScalarColumn(const TableColumn&);
SourceDefinition readSunDbView(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
}
