#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {

std::shared_ptr<const ModelDb2iLabel> lowerDb2iLabel(Compilation &, const Db2iLabelSyntax &,
    const NameResolutionContext &, const CatalogSnapshot *);
void validateDb2iRecordNumbers(Compilation &);
void validateDb2iNames(Compilation &, const DdlSyntax &, const ModelDdl &);

} // namespace navidog::sql::compiler
