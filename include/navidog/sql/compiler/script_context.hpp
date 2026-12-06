#pragma once
#include "compiler.hpp"
#include <memory>

namespace navidog::sql::compiler {
struct RoutineCompilation;
// One analysis operation owns one context. It overlays declarations made by a
// hypothetical script on an immutable catalog; it never changes that catalog,
// persists state, opens a connection, or assumes the script has been executed.
class ScriptContext final : public CatalogSnapshot {
public:
  ScriptContext(Dialect, const CatalogSnapshot *, NameResolutionContext = {});
  ~ScriptContext();
  ScriptContext(const ScriptContext &) = delete;
  ScriptContext &operator=(const ScriptContext &) = delete;

  std::optional<Diagnostic> observe(const ModelProgram &, QueryId);
  std::optional<Diagnostic> observe(const RoutineCompilation &);
  std::optional<Diagnostic> declareRoutine(const std::vector<std::string> &,
                                           RoutineDefinition, SourceRange = {},
                                           bool ifNotExists = false);
  // Unmodeled namespace or transaction changes remove assumptions.
  void invalidate();
  std::vector<std::string> preparedNames(std::size_t limit) const;
  const SqlType *ydbParameterType(std::string_view) const;
  std::vector<std::string> cursorNames(std::size_t limit) const;
  struct MySqlHandlerBinding {
    std::string alias;
    std::vector<std::string> table;
    bool open = false;
  };
  std::optional<MySqlHandlerBinding> mysqlHandler(std::string_view alias) const;
  std::shared_ptr<const RoutineDefinition> duckDbMacro(const NameResolutionContext &,
      const std::vector<std::string> &, bool table) const;
  std::vector<MySqlHandlerBinding> mysqlHandlers(std::size_t limit) const;
  std::vector<std::string> mysqlUserVariables(std::size_t limit) const;
  std::vector<std::string> postgresNotificationChannels(std::size_t limit) const;
  std::vector<std::string> sqlServerCursorNames(bool globalOnly, std::size_t limit) const;
  void sqlServerBatchBoundary();
  void endPinotRequest();
  std::optional<bool> cubridSerialPresence(const NameResolutionContext &,
                                          const std::vector<std::string> &) const;
  struct H2SequenceBinding {
    std::shared_ptr<const SqlType> type;
    bool dropped = false;
  };
  H2SequenceBinding findH2Sequence(const NameResolutionContext &, const std::vector<std::string> &) const;
  bool sqlAnywhereVariableWasDropped(const NameResolutionContext &,
                                     const std::vector<std::string> &) const;
  void applyLanguageOptions(LanguageOptions &) const;
  NameResolutionContext namesAtStatement(NameResolutionContext) const;
  bool current() const override;
  bool relationNameEquals(std::string_view, std::string_view) const override;
  bool columnNameEquals(std::string_view, std::string_view) const override;
  std::optional<TableDefinition>
  findTable(const NameResolutionContext &,
            const std::vector<std::string> &) const override;
  bool tableLookupComplete(const NameResolutionContext &,
                           const std::vector<std::string> &) const override;
  struct OracleRelation {
    std::optional<TableDefinition> table;
    OracleSynonymResolution synonym = OracleSynonymResolution::None;
  };
  OracleRelation resolveOracleRelation(const NameResolutionContext &, const std::vector<std::string> &) const;
  OracleRelation resolveEdbRelation(const NameResolutionContext &, const std::vector<std::string> &) const;
  std::optional<CatalogObjectDefinition> findOracleSynonym(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::optional<CatalogObjectDefinition> findPostgresType(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::optional<CatalogObjectDefinition> findSqlServerType(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::optional<SqlType> findMariaDbSequenceType(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  bool hasSpannerChangeStream(const NameResolutionContext &, const std::vector<std::string> &) const override;
  std::optional<bool> spannerChangeStreamPresence(const NameResolutionContext &,
                                                  const std::vector<std::string> &) const override;
  std::vector<PackageVariableDefinition> findEdbPackageVariables(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::vector<PackageTypeDefinition> findEdbPackageTypes(const NameResolutionContext &,
      const std::vector<std::string> &) const override;
  std::vector<RoutineDefinition> findRoutines(const NameResolutionContext &,
                                              const std::vector<std::string> &,
                                              bool) const override;
  bool routineLookupComplete(const NameResolutionContext &,
                             const std::vector<std::string> &,
                             bool) const override;
  std::vector<CatalogObjectDefinition> listObjects(const NameResolutionContext&,CatalogObjectKind,std::size_t) const override;
  std::vector<std::string> listTableIndexes(const NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const override;
  std::vector<std::string> listTableStatistics(const NameResolutionContext &,
      const std::vector<std::string> &, std::size_t) const override;
  std::vector<std::string> tableIndexKeys(const NameResolutionContext &,
      const std::vector<std::string> &, std::string_view) const override;
  std::vector<TableDefinition> listRelations(const NameResolutionContext &,
                                             std::size_t) const override;
  std::vector<RoutineDefinition> listRoutines(const NameResolutionContext &,
                                              bool, std::size_t) const override;
  std::vector<TableDefinition> matchingRelations(const NameResolutionContext &,std::size_t,
                                                 const RelationNameFilter &) const override;
  std::vector<RoutineDefinition> matchingRoutines(const NameResolutionContext &,bool,std::size_t,
                                                  const RoutineNameFilter &) const override;

private:
  std::optional<Diagnostic> observeStatement(const ModelProgram &, QueryId);
  std::pair<std::optional<TableDefinition>, bool>
  postgresPathRelation(const NameResolutionContext &, const std::string &) const;
  std::pair<std::optional<TableDefinition>, bool>
  db2iLibraryRelation(const NameResolutionContext &, const std::string &) const;
  std::vector<std::string> listRelationObjects(const NameResolutionContext &, const std::vector<std::string> &,
      std::size_t limit, CatalogObjectKind) const;
  struct Impl;
  std::unique_ptr<Impl> d;
};
} // namespace navidog::sql::compiler
