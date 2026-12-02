#pragma once
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
inline bool supportsMySqlIndexHints(Dialect dialect, SqlExtension extension) {
  return extension == SqlExtension::None && isMySqlDialect(dialect);
}
inline bool supportsDeleteTargetIndexHints(Dialect dialect) {
  return dialect == Dialect::SQLite || dialect == Dialect::TiDB || dialect == Dialect::OceanBase;
}
std::optional<SqlServerTableHintKind> sqlServerTableHintKind(std::string_view uppercase);
bool sqlServerLegacyTableHint(SqlServerTableHintKind);
bool sqlServerTableHintConflict(SqlServerTableHintKind, SqlServerTableHintKind);
void validateSqlServerTableHints(Compilation &, const TableSource &, const ModelTable &,
                                 StatementKind, const CatalogSnapshot *, const NameResolutionContext &);
}
