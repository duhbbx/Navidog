#pragma once

#include "background_tasks.hpp"
#include "data_edit.hpp"
#include "source_design.hpp"

namespace navidog {

QString iotdbPath(const QString& path);
QString iotdbNamespaceName(const ConnectionProfile&, const QString& database);
QString iotdbObjectName(const ConnectionProfile&, const CatalogNode&);
QString iotdbLiteral(const QVariant&, const QString& type);
QString iotdbPreviewSql(const ConnectionProfile&, const CatalogNode&);
QString iotdbDefinitionSql(const ConnectionProfile&, const CatalogNode&);
CatalogResult loadIoTDbCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readIoTDbTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
QString iotdbCopyTable(const TableDefinition&,const CatalogNode& destination);
QStringList iotdbTableChanges(const TableDefinition& before, const TableDefinition& after);
QString iotdbColumnName(const ConnectionProfile&, const TableColumn&);
QString iotdbSelect(const ConnectionProfile&, const TableDefinition&, const QString& where,
                    const QStringList& order, int fetch, qint64 offset);
void iotdbNormalizeResult(const ConnectionProfile&, const TableDefinition&, QueryResult&);
bool iotdbCanWrite(const ConnectionProfile&, const TableDefinition&);
DataCommitResult writeIoTDbRows(Database&, const ConnectionProfile&, const TableDefinition&,
                               const QVector<DataRowChange>&, const Cancellation&);
TaskResult exportIoTDbCachedSql(const QString& path,const ConnectionProfile&,const CatalogNode&,
                               const QueryResult&,const TableDefinition*,const TaskContext&);
QString exportIoTDbSql(const ConnectionProfile&, const CatalogNode&, const QString& path,
                       const TaskContext&, bool withData);
QString iotdbSourceDrop(const ConnectionProfile&, const CatalogNode&);
QString iotdbSourceCall(const ConnectionProfile&, const CatalogNode&);
QString iotdbSourceTemplate(const ConnectionProfile&, const CatalogNode&);
QString iotdbSourceStatement(const ConnectionProfile&, const CatalogNode&, const QString&, bool existing, bool rewriteTarget = false);
SourceDefinition readIoTDbSource(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
SourceDesignResult applyIoTDbSource(const ConnectionProfile&, const SourceDefinition&, const CatalogNode&,
                                   const QString&, bool remove, const Cancellation&);

} // namespace navidog
