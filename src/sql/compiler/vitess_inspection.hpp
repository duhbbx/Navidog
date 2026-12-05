#pragma once

#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {

std::string_view vitessShowName(VitessShowKind);
std::string_view vitessExplainName(VitessExplainMode);
TableDefinition vitessShowOutput(const ModelVitessShow &);
TableDefinition vitessExplainOutput(VitessExplainMode);

} // namespace navidog::sql::compiler
