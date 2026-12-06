#pragma once

#include "navidog/database_types.hpp"

namespace navidog {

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

    QString qualifyCatalogSql(QString sql) const {
        if (schema != "pg_catalog") {
            sql.replace("pg_catalog.pg_", schema + '.' + prefix);
            sql.replace("pg_catalog.", schema + '.');
            sql.replace("'pg_class'", "'" + prefix + "class'");
            sql.replace("'pg_proc'", "'" + prefix + "proc'");
            sql.replace("'pg_trigger'", "'" + prefix + "trigger'");
        }
        return sql;
    }

    QString schema;
    QString prefix;
};

}
