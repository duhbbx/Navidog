#pragma once

#include "navidog/table_design.hpp"
#include "navidog/source_design.hpp"
#include "navidog/data_edit.hpp"

namespace navidog {
struct MetadataSnapshot;
struct TaskContext;
CatalogResult loadRisingWaveCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readRisingWaveTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
MetadataSnapshot collectRisingWaveMetadata(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool searchOnly);
QString risingWaveDefinitionSql(const CatalogNode&);
QString exportRisingWaveSchema(const ConnectionProfile&, const CatalogNode&, const QString&, const TaskContext&);
QString risingWaveQualifiedDefinition(const CatalogNode&, const QString&, const QString& replacement);
QString risingWaveIndexDefinition(const QString&, const CatalogNode& source, const CatalogNode& destination,
                                  const QString& indexName);
QStringList risingWaveTableChanges(const ConnectionProfile&, const TableDefinition&, const TableDefinition&);
SourceDefinition readRisingWaveSource(Database&, const CatalogNode&, const Cancellation&);
QString risingWaveDeploymentDefinition(const SourceDefinition&, const QString&);
QString risingWaveSourceTemplate(const CatalogNode&);
QString risingWaveSourceDrop(const CatalogNode&, bool cascade = false);
QString rewriteRisingWaveSource(const CatalogNode&, const QString&);
SourceDesignResult applyRisingWaveSource(const ConnectionProfile&, const SourceDefinition&, const CatalogNode&,
                                        const QString&, bool remove, const Cancellation&);
bool canInsertRisingWaveRows(const ConnectionProfile&, const TableDefinition&);
bool canChangeRisingWaveRows(const ConnectionProfile&, const TableDefinition&);
DataCommitResult writeRisingWaveRows(Database&, const ConnectionProfile&, const TableDefinition&,
                                    const QVector<DataRowChange>&, const Cancellation&);
}
