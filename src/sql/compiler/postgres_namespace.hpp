#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
struct PgDatabaseOptionInfo {
  PgDatabaseOptionKind kind;
  std::string_view name;
  int major;
  bool alterable;
};
const PgDatabaseOptionInfo &postgresDatabaseOption(PgDatabaseOptionKind);
std::string_view postgresNamespaceActionName(PgNamespaceAction);
}
