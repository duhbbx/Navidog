#pragma once

#include "object_management.hpp"

namespace navidog {
bool canRenameSqliteView(const CatalogNode&);
QString sqliteViewRenamePreview(const CatalogNode&, const QString& name);
CatalogObjectChangeResult renameSqliteView(const ConnectionProfile&, const CatalogNode&, const QString& name,
                                          const Cancellation&);
}
