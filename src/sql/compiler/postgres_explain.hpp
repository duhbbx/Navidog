#pragma once
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
enum class PgExplainOptionProfile { Shared, PostgreSql, Yugabyte, YugabytePlanIds };
struct PgExplainOptionSpec {
  PgExplainOptionKind kind;
  std::string_view spelling;
  unsigned since; // PostgreSQL major release. YugabyteDB tracks its own feature versions.
  PgExplainOptionProfile profile = PgExplainOptionProfile::Shared;
};
inline constexpr PgExplainOptionSpec pgExplainOptions[] = {
    {PgExplainOptionKind::Analyze, "ANALYZE", 0},
    {PgExplainOptionKind::Verbose, "VERBOSE", 0},
    {PgExplainOptionKind::Costs, "COSTS", 0},
    {PgExplainOptionKind::Settings, "SETTINGS", 12},
    {PgExplainOptionKind::GenericPlan, "GENERIC_PLAN", 16, PgExplainOptionProfile::PostgreSql},
    {PgExplainOptionKind::Buffers, "BUFFERS", 0},
    {PgExplainOptionKind::Serialize, "SERIALIZE", 17, PgExplainOptionProfile::PostgreSql},
    {PgExplainOptionKind::Wal, "WAL", 13},
    {PgExplainOptionKind::Timing, "TIMING", 0},
    {PgExplainOptionKind::Summary, "SUMMARY", 0},
    {PgExplainOptionKind::Memory, "MEMORY", 17, PgExplainOptionProfile::PostgreSql},
    {PgExplainOptionKind::Io, "IO", 19, PgExplainOptionProfile::PostgreSql},
    {PgExplainOptionKind::Format, "FORMAT", 0},
    {PgExplainOptionKind::Dist, "DIST", 0, PgExplainOptionProfile::Yugabyte},
    {PgExplainOptionKind::Debug, "DEBUG", 0, PgExplainOptionProfile::Yugabyte},
    {PgExplainOptionKind::QueryIdentifier, "QUERYID", 0, PgExplainOptionProfile::YugabytePlanIds},
    {PgExplainOptionKind::PlanIdentifier, "PLANID", 0, PgExplainOptionProfile::YugabytePlanIds},
};
std::string_view pgExplainOptionName(PgExplainOptionKind);
std::string_view pgExplainFormatName(PgExplainFormat);
std::string_view pgExplainSerializeName(PgExplainSerialize);
}
