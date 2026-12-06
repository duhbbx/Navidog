#pragma once

#include "background_tasks.hpp"
#include "data_edit.hpp"

namespace navidog {

QString cnosDbIdentifier(const QString& value);
QString cnosDbName(const CatalogNode& node);
QString cnosDbLiteral(const QVariant&, const QString& type = {});
QString cnosDbColumnType(const QString& nativeType);
QString cnosDbDefinitionSql(const CatalogNode&);
CatalogResult loadCnosDbCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readCnosDbTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
QStringList cnosDbTableChanges(const TableDefinition& before, const TableDefinition& after);
QString cnosDbSelect(const TableDefinition&, const QString& where, const QStringList& order, int limit, qint64 offset);
void cnosDbTypeRows(QueryResult&, const TableDefinition&);
bool cnosDbCanWrite(const ConnectionProfile&, const TableDefinition&);
DataCommitResult writeCnosDbRows(Database&, const ConnectionProfile&, const TableDefinition&,
                                const QVector<DataRowChange>&, const Cancellation&);
QString exportCnosDbSql(const ConnectionProfile&, const CatalogNode&, const QString& path, const TaskContext&, bool data);

} // namespace navidog
