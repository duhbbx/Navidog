#pragma once
#include "navidog/sql/compiler/compiler.hpp"
#include <array>
#include <string_view>

namespace navidog::sql::compiler {
struct PgRoleFlagSpelling {
  PgRoleAttribute kind;
  std::string_view enabled, disabled;
};
inline constexpr std::array postgresRoleFlags = {
    PgRoleFlagSpelling{PgRoleAttribute::Superuser, "SUPERUSER", "NOSUPERUSER"},
    PgRoleFlagSpelling{PgRoleAttribute::CreateDb, "CREATEDB", "NOCREATEDB"},
    PgRoleFlagSpelling{PgRoleAttribute::CreateRole, "CREATEROLE", "NOCREATEROLE"},
    PgRoleFlagSpelling{PgRoleAttribute::Inherit, "INHERIT", "NOINHERIT"},
    PgRoleFlagSpelling{PgRoleAttribute::Login, "LOGIN", "NOLOGIN"},
    PgRoleFlagSpelling{PgRoleAttribute::Replication, "REPLICATION", "NOREPLICATION"},
    PgRoleFlagSpelling{PgRoleAttribute::BypassRls, "BYPASSRLS", "NOBYPASSRLS"},
};
ModelPgRole lowerPostgresRole(Compilation &, const PgRoleSyntax &);
} // namespace navidog::sql::compiler
