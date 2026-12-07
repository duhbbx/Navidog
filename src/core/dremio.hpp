#pragma once
#include "quesail/source_design.hpp"
#include "quesail/metadata_cache.hpp"
#include "quesail/table_design.hpp"

namespace quesail {
QStringList dremioPathParts(const QString&);
QString dremioQualifiedPath(const QStringList&);
QString dremioObjectName(const CatalogNode&);
QString dremioString(QString);
bool dremioScalarType(const QString&);
QString dremioScalarSql(const QVariant&,const QString& type);
bool dremioIcebergTable(Database&,const CatalogNode&,const Cancellation&);
QString dremioIcebergSnapshot(Database&,const CatalogNode&,const Cancellation&);
MetadataSnapshot collectDremioMetadata(Database&,const ConnectionProfile&,const QString&,const Cancellation&,bool fields,bool definitions);
CatalogResult loadDremioCatalog(Database&, const CatalogNode&, const Cancellation&);
TableDefinition readDremioTable(Database&, const CatalogNode&, const Cancellation&, bool details);
QStringList dremioTableChanges(const TableDefinition&, const TableDefinition&);
SourceDefinition readDremioFunction(Database&, const CatalogNode&, const Cancellation&);
QString dremioFunctionCall(const SourceDefinition&, const QStringList& arguments);
}
