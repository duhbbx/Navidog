#pragma once
#include "optimizer.hpp"

namespace quesail::sql::optimizer {
// Serialize a selected logical root to PostgreSQL SQL. Scan bindings must
// come from the destination database's current schema, and the SQL must run
// in the same name-resolution context. Unsupported plans return diagnostics
// with an empty SQL string. The renderer never contacts a database.
compiler::GeneratedSql generatePlanSql(const LogicalPlan &, RelId root,
                                       compiler::GenerationOptions = {});
// Prefer a distinct, serializable logical root chosen by the cost planner.
// Otherwise render the heuristic root. Physical choices inside that root
// (such as an index scan) still belong to the native database planner.
compiler::GeneratedSql generatePlanSql(const OptimizationResult &,
                                       compiler::GenerationOptions = {});
}
