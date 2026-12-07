#pragma once
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
enum class PgExplainOptionProfile { Shared, PostgreSql, Yugabyte, YugabytePlanIds };
struct PgExplainOptionSpec {
  PgExplainOptionKind kind;
  std::string_view spelling;
  unsigned since; // PostgreSQL major release. YugabyteDB tracks its own feature versions.
  PgExplainOptionProfile profile;
};
inline constexpr PgExplainOptionSpec pgExplainOptions[] = {
    {PgExplainOptionKind::Analyze, "ANALYZE", 0, PgExplainOptionProfile::Shared},
    {PgExplainOptionKind::Verbose, "VERBOSE", 0, PgExplainOptionProfile::Shared},
    {PgExplainOptionKind::Costs, "COSTS", 0, PgExplainOptionProfile::Shared},
    {PgExplainOptionKind::Settings, "SETTINGS", 12, PgExplainOptionProfile::Shared},
    {PgExplainOptionKind::GenericPlan, "GENERIC_PLAN", 16, PgExplainOptionProfile::PostgreSql},
    {PgExplainOptionKind::Buffers, "BUFFERS", 0, PgExplainOptionProfile::Shared},
    {PgExplainOptionKind::Serialize, "SERIALIZE", 17, PgExplainOptionProfile::PostgreSql},
    {PgExplainOptionKind::Wal, "WAL", 13, PgExplainOptionProfile::Shared},
    {PgExplainOptionKind::Timing, "TIMING", 0, PgExplainOptionProfile::Shared},
    {PgExplainOptionKind::Summary, "SUMMARY", 0, PgExplainOptionProfile::Shared},
    {PgExplainOptionKind::Memory, "MEMORY", 17, PgExplainOptionProfile::PostgreSql},
    {PgExplainOptionKind::Io, "IO", 19, PgExplainOptionProfile::PostgreSql},
    {PgExplainOptionKind::Format, "FORMAT", 0, PgExplainOptionProfile::Shared},
    {PgExplainOptionKind::Dist, "DIST", 0, PgExplainOptionProfile::Yugabyte},
    {PgExplainOptionKind::Debug, "DEBUG", 0, PgExplainOptionProfile::Yugabyte},
    {PgExplainOptionKind::QueryIdentifier, "QUERYID", 0, PgExplainOptionProfile::YugabytePlanIds},
    {PgExplainOptionKind::PlanIdentifier, "PLANID", 0, PgExplainOptionProfile::YugabytePlanIds},
};
std::string_view pgExplainOptionName(PgExplainOptionKind);
std::string_view pgExplainFormatName(PgExplainFormat);
std::string_view pgExplainSerializeName(PgExplainSerialize);
}
