#pragma once

#include "quesail/metadata_cache.hpp"
#include <functional>

namespace quesail::metadata_detail {
// Stored in the existing object kind/type and member columns. Older caches
// carry the names without a shape.
inline constexpr auto postgresComposite = "postgres-composite";
inline constexpr auto postgresEnum = "postgres-enum";
// Attribute alias a. Keep the catalog identity of both scalar user types
// and their array elements independent of the reader's search_path.
inline constexpr auto postgresAttributeTypeSql =
    "CASE WHEN t.typtype IN('c','e') AND tn.nspname<>'pg_catalog' "
    "THEN pg_catalog.format('%I.%I',tn.nspname,t.typname) "
    "WHEN et.typtype IN('c','e') AND et.typarray=t.oid AND en.nspname<>'pg_catalog' "
    "THEN pg_catalog.format('%I.%I[]',en.nspname,et.typname) "
    "ELSE pg_catalog.format_type(a.atttypid,a.atttypmod) END";
inline constexpr auto postgresAttributeTypeJoins =
    " LEFT JOIN pg_catalog.pg_type t ON t.oid=a.atttypid"
    " LEFT JOIN pg_catalog.pg_namespace tn ON tn.oid=t.typnamespace"
    " LEFT JOIN pg_catalog.pg_type et ON et.oid=t.typelem"
    " LEFT JOIN pg_catalog.pg_namespace en ON en.oid=et.typnamespace ";

void appendPostgresTypeMetadata(
    MetadataSnapshot &, const QString &schema,
    const std::function<QueryResult(const QString &, int)> &read);
}
