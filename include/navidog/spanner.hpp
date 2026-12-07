#pragma once

#include "table_design.hpp"
#include "background_tasks.hpp"

namespace navidog {
struct MetadataSnapshot;
MetadataSnapshot collectSpannerMetadata(Database&,const ConnectionProfile&,const QString&,const Cancellation&,bool);
QString spannerObjectName(const ConnectionProfile&,const CatalogNode&);
QStringList readSpannerDatabaseDdl(Database&,const Cancellation&);
QStringList spannerTableCopySql(const ConnectionProfile&,const CatalogNode&,const CatalogNode&,const QStringList&);
QStringList spannerTableDdl(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
QString exportSpannerSchema(const ConnectionProfile&,const CatalogNode&,const QString&,const TaskContext&);
QString readSpannerObjectDdl(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&);
TableDefinition readSpannerTable(Database&,const ConnectionProfile&,const CatalogNode&,const Cancellation&,bool details);
QStringList spannerTableChanges(const ConnectionProfile&,const TableDefinition&,const TableDefinition&);
bool spannerScalarColumn(const TableColumn&);
bool spannerPostgresScalarColumn(const TableColumn&);
}
