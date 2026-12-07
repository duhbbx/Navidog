#pragma once

#include "quesail/database_types.hpp"

namespace quesail {

// PostgreSQL-derived servers expose the same catalog relationships under
// different schemas and prefixes. The names passed here are SQL constants.
struct PostgresCatalogNames {
    explicit PostgresCatalogNames(DatabaseKind kind)
        : schema(kind == DatabaseKind::Kingbase ? "sys_catalog" :
                 kind == DatabaseKind::UxDb ? "ux_catalog" : "pg_catalog"),
          prefix(kind == DatabaseKind::Kingbase ? "sys_" :
                 kind == DatabaseKind::UxDb ? "ux_" : "pg_") {}

    QString object(const QString& suffix) const { return schema + '.' + prefix + suffix; }
    QString builtin(const QString& name) const { return schema + '.' + name; }

    QString relationNameSql(const QString& suffix) const {
        if (prefix=="ux_") {
            // Both UXDB identifier modes expose the same catalog relations.
            return "(SELECT relname FROM " + object("class") + " WHERE oid='" + object(suffix) + "'::regclass)";
        }
        return "'" + prefix + suffix + "'";
    }

    QString qualifyCatalogSql(QString sql) const {
        if (schema != "pg_catalog") {
            sql.replace("pg_catalog.pg_", schema + '.' + prefix);
            sql.replace("pg_catalog.", schema + '.');
            for (auto suffix:{"class","proc","trigger","tablespace"})
                sql.replace("'pg_" + QString::fromLatin1(suffix) + "'",relationNameSql(QString::fromLatin1(suffix)));
        }
        return sql;
    }

    QString schema;
    QString prefix;
};

}
