#pragma once
#include "navidog/sql/compiler/compiler.hpp"
#include <map>

namespace navidog::sql::compiler {
bool mysqlNdbEngine(std::string_view name);
std::pair<std::shared_ptr<const MySqlNdbTableOptions>, const char *> readMySqlNdbTableOptions(
    const std::optional<std::string> &, SourceRange, bool deprecatedPartitioning);
std::pair<std::shared_ptr<const MySqlNdbBlobOptions>, const char *> readMySqlNdbBlobOptions(
    std::string_view, SourceRange, std::string_view typeName);
void validateMySqlNdbDdl(Compilation &, ModelStatement &, const CatalogSnapshot &);
class MySqlNdbDiskCatalog {
public:
  explicit MySqlNdbDiskCatalog(const MySqlNdbDiskCatalog *parent) : parent_(parent) {}
  std::optional<Diagnostic> observe(const ModelStatement &);
  std::optional<bool> isTablespace(std::string_view name) const;

private:
  struct Entry {
    MySqlNdbStorageObject kind;
    std::string owner;
  };
  using State = std::optional<Entry>; // An empty state is a known deletion.
  const State *lookup(std::string_view name) const;
  std::vector<std::string> children(std::string_view owner) const;

  const MySqlNdbDiskCatalog *parent_;
  std::map<std::string, State, std::less<>> objects_;
};

} // namespace navidog::sql::compiler
