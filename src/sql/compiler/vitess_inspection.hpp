#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {

std::string_view vitessShowName(VitessShowKind);
std::string_view vitessExplainName(VitessExplainMode);
TableDefinition vitessShowOutput(const ModelVitessShow &);
TableDefinition vitessExplainOutput(VitessExplainMode);

} // namespace quesail::sql::compiler
