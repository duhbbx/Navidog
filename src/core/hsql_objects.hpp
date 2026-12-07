#pragma once

#include "quesail/catalog.hpp"

namespace quesail {
bool hsqlWritableBaseTable(Database&, const CatalogNode&, const Cancellation&);
QStringList readHsqlStructure(Database&, const CatalogNode&, const Cancellation&);
}
