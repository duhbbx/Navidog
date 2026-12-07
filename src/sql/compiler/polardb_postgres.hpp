#pragma once

#include <string_view>

namespace quesail::sql::compiler {

inline constexpr std::string_view polarSkipPartitionValidationParameter =
    "polar_enable_skip_partition_constraint_check";

} // namespace quesail::sql::compiler
