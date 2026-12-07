#pragma once

#include "quesail/sql/compiler/compiler.hpp"
#include <map>

namespace quesail::sql::compiler {

bool db2zImplicitDatabase(std::string_view name);
unsigned db2zBufferPoolPageSize(std::string_view name);

class Db2zScriptStorage {
public:
  std::optional<Diagnostic> observe(const ModelStatement &statement);
  std::optional<Diagnostic> checkTable(const Db2zTableOptions &, const ModelDdl &) const;

private:
  struct Database {
    std::optional<bool> workFile;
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
  struct TableSpace {
    std::optional<Db2zSpaceLayout> layout;
    std::optional<Db2zPageNumbering> pageNumbering;
    std::optional<Db2zEncoding> encoding;
    std::optional<bool> logged;
    unsigned pageSize = 0;
    std::optional<std::uint64_t> initialPartitions, maxPartitions, dataSetSize;
    std::optional<std::string> group;
    std::map<std::uint64_t, std::string> partitionGroups;
    std::map<std::uint64_t, std::uint64_t> partitionSizes;
  };
  std::optional<Diagnostic> observeTableSpace(StatementKind kind, const Db2zIdentifier &name,
                                              const Db2zTableSpaceOptions &options);
  std::optional<Diagnostic> checkGroup(const Db2zIdentifier &group) const;
  using SpaceKey = std::pair<std::string, std::string>; // Physical database, space name.
  std::map<SpaceKey, std::optional<TableSpace>> spaces_;
  std::map<std::string, std::optional<Database>> databases_;
  std::map<std::string, std::optional<StorageGroup>> groups_;
};

} // namespace quesail::sql::compiler
