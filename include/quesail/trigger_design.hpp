#pragma once
#include "source_design.hpp"
namespace quesail {
bool supportsCrossDatabaseTriggers(DatabaseKind);
bool usesPostgresTriggers(DatabaseKind);
bool usesOracleTriggers(DatabaseKind);
bool supportsTriggerState(DatabaseKind);
QString triggerDesignHint(DatabaseKind);
QString triggerTemplate(const ConnectionProfile &, const CatalogNode &);
QString triggerDefinitionSql(const ConnectionProfile &, const CatalogNode &);
QString triggerDropSql(const ConnectionProfile &, const CatalogNode &);
QString triggerStateSql(const ConnectionProfile &, const SourceDefinition &, bool enabled);
QString rewriteTriggerTarget(const QString &, const ConnectionProfile &, const CatalogNode &);
CatalogResult loadTriggerCatalog(Database &, const ConnectionProfile &, const CatalogNode &,
                                 const Cancellation &);
SourceDefinition readTriggerDefinition(Database &, const ConnectionProfile &, const CatalogNode &,
                                       const Cancellation &);
SourceDesignResult applyTriggerChanges(const ConnectionProfile &, const SourceDefinition &,
                                       const CatalogNode &, const QString &, bool,
                                       const Cancellation &);
} // namespace quesail
