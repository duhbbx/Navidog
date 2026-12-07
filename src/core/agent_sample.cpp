#include "agent_sample.hpp"
#include "quesail/catalog.hpp"
#include "quesail/database.hpp"
#include <QJsonArray>
#include <stdexcept>

namespace quesail {
namespace {
AgentToolResult error(const QString &code, const QString &message) { return {{}, code, message}; }

QStringList mysqlColumns(Database &db, const QString &database, const QString &table,
                         const Cancellation &cancel) {
    const auto result = db.executeBound(
        "SELECT c.column_name FROM information_schema.tables t "
        "INNER JOIN information_schema.columns c ON c.table_schema=t.table_schema AND c.table_name=t.table_name "
        "WHERE BINARY t.table_schema=BINARY ? AND BINARY t.table_name=BINARY ? "
        "AND t.table_type='BASE TABLE' AND t.engine='InnoDB' "
        "AND (c.generation_expression IS NULL OR c.generation_expression='') "
        "ORDER BY c.ordinal_position",
        {database, table}, {1024, 256 * 1024, 512}, cancel);
    if (result.cancelled || !result.error.isEmpty())
        throw std::runtime_error("Could not read table columns.");
    QStringList columns;
    for (const auto &row : result.rows)
        columns.append(row.value(0).toString());
    return columns;
}

QStringList postgresColumns(Database &db, const QString &schema, const QString &table,
                            const Cancellation &cancel) {
    const auto result = db.executeBound(
        "SELECT a.attname FROM pg_catalog.pg_class c "
        "JOIN pg_catalog.pg_namespace n ON n.oid=c.relnamespace "
        "JOIN pg_catalog.pg_attribute a ON a.attrelid=c.oid "
        "JOIN pg_catalog.pg_type t ON t.oid=a.atttypid "
        "JOIN pg_catalog.pg_namespace tn ON tn.oid=t.typnamespace "
        "WHERE n.nspname=$1 AND c.relname=$2 AND c.relkind='r' AND NOT c.relhasrules "
        "AND NOT c.relrowsecurity AND a.attnum>0 AND NOT a.attisdropped "
        "AND (pg_catalog.to_jsonb(a)->>'attgenerated' IS DISTINCT FROM 'v') "
        "AND tn.nspname='pg_catalog' AND t.typtype='b' "
        "AND pg_catalog.has_column_privilege(c.oid,a.attnum,'SELECT') "
        "ORDER BY a.attnum",
        {schema, table}, {1024, 256 * 1024, 512}, cancel);
    if (result.cancelled || !result.error.isEmpty())
        throw std::runtime_error("Could not read table columns.");
    QStringList columns;
    for (const auto &row : result.rows)
        columns.append(row.value(0).toString());
    return columns;
}
}

bool agentSupportsSample(DatabaseKind kind) {
    return kind == DatabaseKind::SQLite || kind == DatabaseKind::MySQL ||
           kind == DatabaseKind::MariaDB || kind == DatabaseKind::PostgreSQL;
}

AgentToolResult sampleAgentTable(Database &db, const ConnectionProfile &profile,
                                 const QJsonObject &args, const Cancellation &cancel) {
    const auto kind = profile.driver;
    const bool sqlite = kind == DatabaseKind::SQLite;
    const bool postgres = kind == DatabaseKind::PostgreSQL;
    const QString table = args.value("object").toString();
    QString schema = args.value("schema").toString();
    if (schema.isEmpty())
        schema = sqlite ? QString("main") : postgres ? QString("public") : profile.database;
    if ((sqlite && schema != "main") || (!sqlite && !postgres && schema != profile.database) ||
        (postgres && (schema.startsWith("pg_") || schema == "information_schema")))
        return error("SCOPE_DENIED", "Select a user schema in the authorized database.");

    QStringList columns;
    for (const auto &column : args.value("columns").toArray())
        columns.append(column.toString());
    if (!sqlite) {
        const auto transaction = db.execute(postgres ? "BEGIN ISOLATION LEVEL REPEATABLE READ READ ONLY" :
                                                      "START TRANSACTION READ ONLY", {}, cancel);
        if (transaction.cancelled || !transaction.error.isEmpty())
            return error("READ_ONLY_REQUIRED", "Could not start a server-side read-only transaction.");
        const auto available = postgres ? postgresColumns(db, schema, table, cancel) :
                                         mysqlColumns(db, profile.database, table, cancel);
        if (available.isEmpty())
            return error("TABLE_NOT_SAMPLEABLE", "The table is not available for sampling. Select a supported base table and review column access.");
        for (const auto &column : std::as_const(columns))
            if (!available.contains(column))
                return error("COLUMN_NOT_SAMPLEABLE", "One of the requested columns is unavailable for sampling.");
    }

    for (auto &column : columns)
        column = quoteIdentifier(column, kind);
    const auto rowLimit = args.value("limit").toInt(20);
    const auto sql = QStringLiteral("SELECT %1 FROM %2%3.%4 LIMIT %5")
        .arg(columns.join(", "), postgres ? "ONLY " : "", quoteIdentifier(schema, kind),
             quoteIdentifier(table, kind), QString::number(rowLimit + 1));
    const QueryLimits limits{rowLimit, 128 * 1024, 4096};
    const auto result = sqlite ? db.executeAgentRead(sql, limits, cancel) : db.execute(sql, limits, cancel);
    // The caller owns a short-lived connection. Its destruction closes the read-only transaction.
    if (result.cancelled || cancel->load())
        return error("TIMEOUT", "Table sampling exceeded its time limit.");
    if (!result.error.isEmpty())
        return error("SAMPLE_FAILED", "Table sampling failed. Check the exact names and SELECT privileges.");
    return {agentResultData(result), {}, {}};
}
}
