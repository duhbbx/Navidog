#pragma once

#include "navidog/metadata_cache.hpp"
#include <functional>

namespace navidog::metadata_detail {
// Stored in the existing object kind/type and member columns. Older caches
// carry the names without a shape.
inline constexpr auto postgresComposite = "postgres-composite";
inline constexpr auto postgresEnum = "postgres-enum";
// Attribute alias a; type and namespace aliases t and tn. Keep the
// catalog identity of a user type independent of the reader's search_path.
inline constexpr auto postgresAttributeTypeSql =
    "CASE WHEN t.typtype IN('c','e') AND tn.nspname<>'pg_catalog' "
    "THEN pg_catalog.format('%I.%I',tn.nspname,t.typname) "
    "ELSE pg_catalog.format_type(a.atttypid,a.atttypmod) END";

void appendPostgresTypeMetadata(
    MetadataSnapshot &, const QString &schema,
    const std::function<QueryResult(const QString &, int)> &read);
}
