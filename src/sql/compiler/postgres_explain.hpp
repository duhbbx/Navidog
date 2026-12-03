#pragma once
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
struct PgExplainOptionSpec {
  PgExplainOptionKind kind;
  std::string_view spelling;
  unsigned since; // Zero means available on all supported versions.
};
inline constexpr PgExplainOptionSpec pgExplainOptions[] = {
    {PgExplainOptionKind::Analyze, "ANALYZE", 0},
    {PgExplainOptionKind::Verbose, "VERBOSE", 0},
    {PgExplainOptionKind::Costs, "COSTS", 0},
    {PgExplainOptionKind::Settings, "SETTINGS", 12},
    {PgExplainOptionKind::GenericPlan, "GENERIC_PLAN", 16},
    {PgExplainOptionKind::Buffers, "BUFFERS", 0},
    {PgExplainOptionKind::Serialize, "SERIALIZE", 17},
    {PgExplainOptionKind::Wal, "WAL", 13},
    {PgExplainOptionKind::Timing, "TIMING", 0},
    {PgExplainOptionKind::Summary, "SUMMARY", 0},
    {PgExplainOptionKind::Memory, "MEMORY", 17},
    {PgExplainOptionKind::Io, "IO", 19},
    {PgExplainOptionKind::Format, "FORMAT", 0},
};
std::string_view pgExplainOptionName(PgExplainOptionKind);
std::string_view pgExplainFormatName(PgExplainFormat);
std::string_view pgExplainSerializeName(PgExplainSerialize);
}
