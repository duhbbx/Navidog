#pragma once

#include <string_view>

namespace navidog::sql::compiler {

inline constexpr std::string_view polarSkipPartitionValidationParameter =
    "polar_enable_skip_partition_constraint_check";

} // namespace navidog::sql::compiler
