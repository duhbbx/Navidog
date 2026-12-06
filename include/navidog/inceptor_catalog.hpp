#pragma once

#include "catalog.hpp"
#include "table_design.hpp"

namespace navidog {

constexpr bool usesHiveFieldDdl(DatabaseKind driver) {
    return driver==DatabaseKind::Hive || driver==DatabaseKind::Inceptor;
}

QString inceptorSchema(const ConnectionProfile&, const CatalogNode&);
QString inceptorQualifiedName(const ConnectionProfile&, const CatalogNode&);
QString inceptorSqlLiteral(QString);
CatalogResult loadInceptorCatalog(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&);
TableDefinition readInceptorTable(Database&, const ConnectionProfile&, const CatalogNode&, const Cancellation&, bool details);
bool inceptorTransactionalTable(const TableDefinition&);

}
