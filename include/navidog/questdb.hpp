#pragma once
#include "table_design.hpp"
#include "source_design.hpp"
#include "data_edit.hpp"

namespace navidog {
QString questDbRelease(const QString& build);
bool questDbDesignated(const TableColumn&);
bool questDbDedupKey(const TableColumn&);
void setQuestDbColumnStorage(TableColumn&, bool designatedTimestamp, bool dedupKey);
QString questDbName(const CatalogNode&);
QString questDbInsertLiteral(const QVariant&, const QString& type);
QString questDbDedupRestoreSql(const TableDefinition&, const CatalogNode& destination);
QString questDbDefinitionSql(const CatalogNode&);
CatalogResult loadQuestDbCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readQuestDbTable(Database&, const CatalogNode&, const Cancellation&, bool details);
QString questDbViewTemplate(const CatalogNode&);
QString questDbViewStatement(const CatalogNode&, const QString& sql, const SourceDefinition& before = {});
SourceDefinition readQuestDbSource(Database&, const CatalogNode&, const Cancellation&);
SourceDesignResult applyQuestDbSource(const ConnectionProfile&, const SourceDefinition&, const CatalogNode&,
                                      const QString&, bool remove, const Cancellation&);
bool canUpdateQuestDbRow(const ConnectionProfile&, const TableDefinition&);
bool canInsertQuestDbRows(const ConnectionProfile&, const TableDefinition&);
DataCommitResult writeQuestDbRows(Database&, const ConnectionProfile&, const TableDefinition&,
                                  const QVector<DataRowChange>&, const Cancellation&);
QStringList questDbTableChanges(const TableDefinition& before, const TableDefinition& after);
}
