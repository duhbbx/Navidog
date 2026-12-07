#pragma once

#include "navidog/catalog.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/metadata_cache.hpp"
#include "navidog/table_design.hpp"

namespace navidog {
bool genericJdbcTransactionalProduct(const QString&);
DatabaseKind genericJdbcStructuralDialect(const QString& product,const QString& version);
struct GenericJdbcNames {
    QString catalog, currentSchema, quote, separator, product, version;
    bool catalogFirst = true, usesCatalog = false, usesSchema = false;
    bool serializable = false, writable = false;

    QString identifier(const QString&) const;
    QString relation(const CatalogNode&) const;
};
GenericJdbcNames readGenericJdbcNames(Database&, const Cancellation&);
bool genericJdbcPostgresScope(const GenericJdbcNames&, const CatalogNode&, bool writable = false);
void requireGenericJdbcPostgresScope(Database&, const CatalogNode&, const Cancellation&, bool writable = false);
TableDefinition readGenericJdbcTable(Database&, const CatalogNode&, const Cancellation&, bool details = false);
bool genericJdbcTableCanEdit(const ConnectionProfile&, const GenericJdbcNames&, const TableDefinition&);
DataCommitResult writeGenericJdbcRows(Database&, const ConnectionProfile&, const TableDefinition&,
                                      const QVector<DataRowChange>&, const Cancellation&);

constexpr bool usesVerifiedJdbcBaseTables(DatabaseKind kind) {
    return kind==DatabaseKind::SunDb || kind==DatabaseKind::Oscar || kind==DatabaseKind::XuguDb || kind==DatabaseKind::Redshift;
}
QString verifiedJdbcTableIdentity(Database&, DatabaseKind, const CatalogNode&, const Cancellation&);
QString verifiedJdbcWriteLockSql(DatabaseKind, const QString& qualifiedTable, bool exclusive);
bool jdbcEditableScalarColumn(const TableColumn&);

QString requirePostgresJdbcDatabase(Database&, const QString& expected, const Cancellation&,
                                    DatabaseKind = DatabaseKind::OpenGauss);
void gaussTransaction(Database&, TransactionAction, const Cancellation&);
CatalogResult loadJdbcCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
MetadataSnapshot collectJdbcMetadata(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool);
MetadataSnapshot collectTrinoMetadata(Database&, const ConnectionProfile&, const QString&, const Cancellation&, bool);
bool trinoScalarType(const QString& type);
bool isPrestoSqlMaterializedStorage(const QString& name);
QueryResult readPrestoSqlMaterializedViews(Database&,const CatalogNode&,QueryLimits,const Cancellation&);
std::optional<EditableQuerySnapshot> trinoEditableQuerySnapshot(Database&,const ConnectionProfile&,
    const CatalogNode&,const QString& filter,const QueryResult&,const Cancellation&);
QueryResult readTrinoMaterializedViews(Database&, const QString& catalog, const QString& schema,
                                       QueryLimits, const Cancellation&);
TableDefinition readJdbcTable(Database&, const CatalogNode&, const Cancellation&, bool readPrimaryKeys=true, bool exactScope=false);
}
