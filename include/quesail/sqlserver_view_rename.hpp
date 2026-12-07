#pragma once

#include "object_management.hpp"

namespace quesail {
void validateSqlServerViewRename(const ConnectionProfile&, const CatalogNode&, const QString& newName);
CatalogObjectChangeResult renameSqlServerView(const ConnectionProfile&, const CatalogNode&,
                                              const QString& newName, const Cancellation&);
}
