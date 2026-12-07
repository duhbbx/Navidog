#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
struct PgDatabaseOptionInfo {
  PgDatabaseOptionKind kind;
  std::string_view name;
  int major;
  bool alterable;
  bool openGauss = false;
};
const PgDatabaseOptionInfo &postgresDatabaseOption(PgDatabaseOptionKind);
std::string_view postgresNamespaceActionName(PgNamespaceAction);
}
