#pragma once

#include "navidog/sql/compiler/compiler.hpp"

#include <map>
#include <set>

namespace navidog::sql::compiler {

std::shared_ptr<const ModelVitessVSchema> lowerVitessVSchema(const Compilation &, const VitessVSchemaSyntax &);

// VTGate topology changes are independent of the physical MySQL catalog.
class VitessScriptVSchema {
public:
  std::optional<Diagnostic> observe(const ModelStatement &, const CatalogSnapshot &);
  std::optional<Diagnostic> checkSequence(const ModelStatement &) const;

private:
  using Parameters = std::map<std::string, std::pair<VitessVindexValueKind, std::vector<std::string>>, std::less<>>;
  struct Vindex {
    std::string type;
    Parameters parameters;
    bool matches(const Vindex &other) const { return type == other.type && parameters == other.parameters; }
    bool ownedBy(std::string_view table) const;
  };
  enum class TableType { Table, Sequence, Unspecified };
  struct Table {
    TableType type = TableType::Unspecified;
    bool completeMappings = false;
    std::vector<std::string> mappings;
    std::set<std::string, std::less<>> detached;
    std::optional<bool> autoIncrement;
  };
  struct Keyspace {
    bool sharded = false;
    std::map<std::string, std::optional<Vindex>, std::less<>> vindexes;
    std::map<std::string, std::optional<Table>, std::less<>> tables;
  };
  std::map<std::string, Keyspace, std::less<>> keyspaces_;

  static Vindex definition(const ModelVitessVSchema &);
  static std::optional<std::string> invalidPrimary(const Vindex &, std::string_view table);
};

} // namespace navidog::sql::compiler
