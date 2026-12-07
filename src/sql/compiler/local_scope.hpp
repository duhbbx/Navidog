#pragma once

#include "quesail/sql/compiler/compiler.hpp"

namespace quesail::sql::compiler {
inline std::vector<std::string> canonicalLocalName(std::vector<std::string> name, DialectProfile profile) {
  if (isMySqlDialect(profile.dialect) || profile.dialect == Dialect::SQLServer ||
      profile.dialect == Dialect::SqlAnywhere || profile.extension == SqlExtension::DuckDb)
    for (auto &part : name)
      for (auto &ch : part)
        if (ch >= 'A' && ch <= 'Z') ch += 'a' - 'A';
  return name;
}

class LocalBindingIndex {
  std::map<std::vector<std::string>, std::size_t> names, records;

public:
  void add(const ExternalSymbol &symbol, std::size_t ordinal, DialectProfile profile) {
    names.try_emplace(canonicalLocalName(symbol.name, profile), ordinal);
    if (symbol.record) records.try_emplace(symbol.name, ordinal);
  }

  const ExternalSymbol *find(const std::vector<ExternalSymbol> &symbols,
                            const std::vector<std::string> &name, bool record) const {
    const auto &index = record ? records : names;
    const auto found = index.find(name);
    return found == index.end() ? nullptr : &symbols[found->second];
  }
};

class LocalBindingScope {
  std::vector<ExternalSymbol> entries;
  LocalBindingIndex names;
  std::map<std::uint32_t, const SqlType *> types;

public:
  LocalBindingScope(std::vector<ExternalSymbol> symbols, DialectProfile profile,
                    const std::function<void()> &checkStop)
      : entries(std::move(symbols)) {
    for (std::size_t i = 0; i < entries.size(); ++i) {
      if ((i & 255u) == 0) checkStop();
      const auto &symbol = entries[i];
      names.add(symbol, i, profile);
      const auto *type = symbol.sqlType.get();
      auto [found, inserted] = types.try_emplace(symbol.symbol, type);
      if (!inserted && (!found->second || !type || *found->second != *type))
        found->second = nullptr;
    }
  }

  const std::vector<ExternalSymbol> &symbols() const { return entries; }
  const ExternalSymbol *find(const std::vector<std::string> &name, bool record) const {
    return names.find(entries, name, record);
  }
  const SqlType *type(std::uint32_t id) const {
    const auto found = types.find(id);
    return found == types.end() ? nullptr : found->second;
  }
};
} // namespace quesail::sql::compiler
