#pragma once

#include "navidog/sql/compiler/compiler.hpp"
#include <map>

namespace navidog::sql::compiler {

unsigned db2zBufferPoolPageSize(std::string_view name);

class Db2zScriptStorage {
public:
  std::optional<Diagnostic> observe(const ModelStatement &statement);

private:
  struct Database {
    bool workFile = false;
    std::optional<std::string> member;
    std::optional<Db2zIdentifier> storageGroup, bufferPool;
    std::optional<Db2zEncoding> encoding;
    std::optional<std::uint64_t> ccsid;
  };
  struct StorageGroup {
    bool volumesKnown = false;
    std::map<std::string, std::size_t> volumes;
  };

  std::optional<Diagnostic> observeDatabase(StatementKind kind, const Db2zIdentifier &name,
                                           const Db2zDatabaseOptions &options);
  std::optional<Diagnostic> observeStorageGroup(StatementKind kind, const Db2zIdentifier &name,
                                               const Db2zStorageGroupOptions &options);
  std::map<std::string, std::optional<Database>> databases_;
  std::map<std::string, std::optional<StorageGroup>> groups_;
};

} // namespace navidog::sql::compiler
