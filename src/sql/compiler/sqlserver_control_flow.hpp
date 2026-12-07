#pragma once

#include "quesail/sql/compiler/conversion.hpp"

namespace quesail::sql::compiler {
struct SqlServerControlBatch {
  RoutineCompilation procedure;
  std::vector<std::shared_ptr<const SqlServerBatchAnalysis>> leafResults;
};

SqlServerControlBatch compileSqlServerControlBatch(const std::string &, LanguageOptions,
                                                  const CatalogSnapshot *, NameResolutionContext);
SqlServerBatchAnalysis describeSqlServerControlBatch(const SqlServerControlBatch &, const LanguageOptions &);
}
