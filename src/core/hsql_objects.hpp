#pragma once

#include "navidog/catalog.hpp"

namespace navidog {
bool hsqlWritableBaseTable(Database&, const CatalogNode&, const Cancellation&);
QStringList readHsqlStructure(Database&, const CatalogNode&, const Cancellation&);
}
