#pragma once

namespace navidog::sql::compiler {
struct Compilation;
struct ModelStatement;

void bindSqlServerDynamicParameters(Compilation &, ModelStatement &);
}
