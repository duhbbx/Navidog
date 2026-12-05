#pragma once
#include "catalog.hpp"

namespace navidog {
QString sqlServerCascadePreview(const ConnectionProfile&, const CatalogNode&);
QStringList sqlServerCascadeStatements(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
void executeSqlServerCascade(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
}
