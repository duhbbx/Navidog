#pragma once
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog::sql::compiler {
bool mysqlNdbEngine(std::string_view name);
std::pair<std::shared_ptr<const MySqlNdbTableOptions>, const char *> readMySqlNdbTableOptions(
    const std::optional<std::string> &, SourceRange, bool deprecatedPartitioning);
std::pair<std::shared_ptr<const MySqlNdbBlobOptions>, const char *> readMySqlNdbBlobOptions(
    std::string_view, SourceRange, std::string_view typeName);
void validateMySqlNdbDdl(Compilation &, ModelStatement &, const CatalogSnapshot &);
} // namespace navidog::sql::compiler
