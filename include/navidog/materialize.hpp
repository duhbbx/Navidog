#pragma once

#include "data_edit.hpp"
#include "metadata_cache.hpp"
#include "source_design.hpp"

namespace navidog {
struct TaskContext;
CatalogResult loadMaterializeCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
MetadataSnapshot collectMaterializeMetadata(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool searchOnly);
TableDefinition readMaterializeTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
QString materializeDefinitionSql(const CatalogNode&);
QString materializeQualifiedName(const CatalogNode&);
QStringList materializeTableChanges(const ConnectionProfile&, const TableDefinition&, const TableDefinition&);
QString materializeCopyTableSql(const CatalogNode&, const QString&, const CatalogNode& destination);
QString materializeCopyIndexSql(const CatalogNode&, const QString&, const CatalogNode& destination, const QString& index);
bool canWriteMaterializeTable(const ConnectionProfile&, const TableDefinition&);
bool canEditMaterializeRows(const ConnectionProfile&, const TableDefinition&);
DataCommitResult writeMaterializeRows(Database&, const ConnectionProfile&, const TableDefinition&, const QVector<DataRowChange>&, const Cancellation&);
bool materializeSourceKind(const QString&);
QString materializeSourceTemplate(const CatalogNode&);
QString rewriteMaterializeSource(const CatalogNode&, const QString&);
SourceDefinition readMaterializeSource(Database&, const CatalogNode&, const Cancellation&);
QString materializeReplacementSql(const CatalogNode&, const QString& definition, const QString& stagingName);
SourceDesignResult applyMaterializeSource(const ConnectionProfile&, const SourceDefinition&, const CatalogNode&, const QString&, bool remove, const Cancellation&);
QString materializeObjectSql(const CatalogNode&, bool drop, const QString& newName = {}, bool cascade = false);
QString exportMaterializeStructure(const ConnectionProfile&, const CatalogNode&, const QString&, const TaskContext&);
} // namespace navidog
