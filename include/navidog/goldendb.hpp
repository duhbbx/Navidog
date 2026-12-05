#pragma once
#include "table_design.hpp"

namespace navidog {

void readGoldenDbPlacement(Database&, const ConnectionProfile&, TableDefinition&, const Cancellation&);
QString goldenDbTableSuffix(const TableDefinition&);
void validateGoldenDbTableDesign(const TableDefinition& before, const TableDefinition& after);
void readGoldenDbIndexes(TableDefinition&);
QString goldenDbTableIdentity(Database&, const CatalogNode&, const Cancellation&);
bool goldenDbCatalogAvailable(Database&, const QString& statement, const Cancellation&);
bool goldenDbMaterializedViewsAvailable(Database&, const Cancellation&);
void verifyGoldenDbMaterializedView(Database&, const CatalogNode&, const Cancellation&);
bool goldenDbMaterializedViewRefreshAvailable(Database&, const Cancellation&);
bool goldenDbTablespacesAvailable(Database&, const Cancellation&);
std::optional<bool> goldenDbTriggerState(Database&, const CatalogNode&, const Cancellation&);

} // namespace navidog
