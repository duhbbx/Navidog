#include "quesail/cql_views.hpp"
#include "quesail/namespace_design.hpp"

#include <algorithm>
#include <QJsonDocument>
#include <QHash>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

void verifyRows(const QueryResult& result, const Cancellation& cancel) {
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("目录返回不完整，请缩小范围后重试。");
}

QString qualified(const QString& keyspace, const QString& name, DatabaseKind driver) {
    if (keyspace.isEmpty() || name.isEmpty() || keyspace.contains(QChar(0)) || name.contains(QChar(0)))
        fail("请选择键空间下的有效对象。");
    return quoteIdentifier(keyspace, driver) + "." + quoteIdentifier(name, driver);
}

QString cqlString(QString value) {
    if (value.contains(QChar(0)) || value.toUtf8().size() > 8192) fail("注释须在 8192 字节以内。");
    value.replace("'", "''");
    return "'" + value + "'";
}

bool isKeyColumn(const QString& role) { return role == "partition_key" || role == "clustering"; }

QStringList quotedList(const QStringList& values, DatabaseKind driver) {
    QStringList quoted;
    for (const auto& value : values) quoted << quoteIdentifier(value, driver);
    return quoted;
}

void verifyWriteScope(const ConnectionProfile& profile, const CatalogNode& node) {
    if (!isCqlFamily(profile.driver) || profile.readOnly || profile.http.enabled ||
        node.schema.isEmpty() || isSystemKeyspace(node.schema))
        fail("请选择可写的用户键空间。");
    if (node.tableProperties.value("indexStorageView").toBool())
        fail("索引内部视图请通过索引管理。");
}

QStringList viewOptions(const CqlViewRequest& request) {
    QStringList options;
    if (request.previous ? request.comment != request.previous->comment : !request.comment.isEmpty())
        options << "comment = " + cqlString(request.comment);
    if (request.gcGraceSeconds &&
        (!request.previous || *request.gcGraceSeconds != request.previous->gcGraceSeconds)) {
        if (*request.gcGraceSeconds <= 0) fail("墓碑保留期必须大于 0 秒。");
        options << "gc_grace_seconds = " + QString::number(*request.gcGraceSeconds);
    }
    return options;
}

QString createView(const ConnectionProfile& profile, const CatalogNode& node, const CqlViewRequest& request) {
    static const QRegularExpression validName("^[A-Za-z0-9_]{1,48}$");
    if (!validName.match(request.name).hasMatch()) fail("物化视图名称须为 1–48 个英文字母、数字或下划线。");
    if (request.source.kind != "table" || request.source.schema != node.schema || QUuid(request.source.key).isNull())
        fail("请选择当前键空间中的源表。");

    QHash<QString, QString> roles;
    QSet<QString> required;
    for (const auto& column : request.sourceColumns) {
        const auto role = column.tableProperties.value("cqlColumnKind").toString();
        if (isKeyColumn(role)) required.insert(column.name);
        if (role == "regular" || isKeyColumn(role)) roles.insert(column.name, role);
    }
    if (required.isEmpty()) fail("未读到源表主键。");
    if (request.partitionColumns < 1 || request.partitionColumns > request.keyColumns.size())
        fail("请为物化视图指定至少一个分区字段。");
    const QSet<QString> projection(request.projection.cbegin(), request.projection.cend());
    const QSet<QString> keys(request.keyColumns.cbegin(), request.keyColumns.cend());
    if (projection.size() != request.projection.size() || keys.size() != request.keyColumns.size())
        fail("选择的字段不可重复。");
    if (!keys.contains(required) || !projection.contains(keys))
        fail("视图主键须包含源表全部主键，输出字段须包含视图主键。");
    if (keys.size() - required.size() > 1)
        fail("视图主键最多包含一个源表的普通字段。");
    for (const auto& column : request.projection)
        if (column.isEmpty() || column.contains(QChar(0)) || !roles.contains(column))
            fail("所选字段已变化或不能用于物化视图。");

    const auto keysQuoted = quotedList(request.keyColumns, profile.driver);
    QStringList partition = keysQuoted.mid(0, request.partitionColumns);
    QStringList clustering = keysQuoted.mid(request.partitionColumns);
    auto primaryKey = partition.size() == 1 ? partition.front() : "(" + partition.join(", ") + ")";
    if (!clustering.isEmpty()) primaryKey += ", " + clustering.join(", ");
    QStringList predicates;
    for (const auto& column : keysQuoted) predicates << column + " IS NOT NULL";
    auto sql = "CREATE MATERIALIZED VIEW " + qualified(node.schema, request.name, profile.driver) +
        "\nAS SELECT " + quotedList(request.projection, profile.driver).join(", ") +
        "\nFROM " + qualified(request.source.schema, request.source.object, profile.driver) +
        "\nWHERE " + predicates.join(" AND ") + "\nPRIMARY KEY (" + primaryKey + ")";
    const auto options = viewOptions(request);
    if (!options.isEmpty()) sql += "\nWITH " + options.join(" AND ");
    return sql + ";";
}
} // namespace

QJsonObject readCqlRelationMetadata(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.kind != "view" && node.kind != "table") fail("请选择表或物化视图。");
    const QString fields = "id,comment,default_time_to_live,gc_grace_seconds,compaction,compression,caching";
    const QString query = node.kind == "view"
        ? "SELECT JSON " + fields + ",base_table_name,where_clause,include_all_columns FROM system_schema.views "
            "WHERE keyspace_name=? AND view_name=?"
        : "SELECT JSON " + fields + " FROM system_schema.tables WHERE keyspace_name=? AND table_name=?";
    const auto result = db.executeBound(query, {node.schema, node.object}, {2, 1024*1024, 262144}, cancel);
    verifyRows(result, cancel);
    if (result.rows.size() != 1) fail("未能完整读取此对象的目录信息，请刷新后重试。");
    const auto entry = QJsonDocument::fromJson(result.rows.front().value(0).toString().toUtf8()).object();
    const auto identity = QUuid(entry.value("id").toString());
    if (identity.isNull()) fail("未能读取对象标识，请刷新目录。");
    if (!node.key.isEmpty() && QUuid(node.key) != identity)
        fail("对象已变化，请刷新目录后重新选择。");
    return entry;
}

bool isScyllaCdcLog(DatabaseKind driver, const QString& name, const QVector<CatalogNode>& columns) {
    if (driver != DatabaseKind::ScyllaDb || !name.endsWith("_scylla_cdc_log")) return false;
    const auto match = [&](const QString& field, const QString& role, const QString& type) {
        return std::any_of(columns.cbegin(), columns.cend(), [&](const auto& column) {
            return column.name == field && column.tableProperties.value("cqlColumnKind") == role &&
                column.tableProperties.value("cqlColumnType") == type;
        });
    };
    return match("cdc$stream_id", "partition_key", "blob") && match("cdc$time", "clustering", "timeuuid");
}

void requireWritableCqlTable(Database& db, const ConnectionProfile& profile, const CatalogNode& table,
                             const Cancellation& cancel) {
    if (profile.driver != DatabaseKind::ScyllaDb || !table.object.endsWith("_scylla_cdc_log")) return;
    auto folder = table;
    folder.kind = "columns";
    const auto columns = loadCatalog(db, profile, folder, cancel);
    if (columns.cancelled || cancel->load()) fail("操作已停止。");
    if (!columns.error.isEmpty() || columns.truncated || columns.nodes.isEmpty())
        fail("无法确认 ScyllaDB 表类型，请刷新目录。");
    if (isScyllaCdcLog(profile.driver, table.object, columns.nodes))
        fail("ScyllaDB CDC 日志由源表管理，只能在数据页读取。");
}

void verifyCqlViewStorage(Database& db, DatabaseKind driver, const CatalogNode& node,
                          const QString& baseTable, const Cancellation& cancel) {
    if (node.tableProperties.value("indexStorageView").toBool())
        fail("索引内部视图请通过索引管理。");
    if (driver != DatabaseKind::ScyllaDb || !node.object.endsWith("_index")) return;
    if (baseTable.isEmpty()) fail("无法确认此视图的源表。");
    const auto indexes = db.executeBound("SELECT index_name FROM system_schema.indexes "
        "WHERE keyspace_name=? AND table_name=? AND index_name=?",
        {node.schema, baseTable, node.object.chopped(6)}, {2, 4096, 1024}, cancel);
    verifyRows(indexes, cancel);
    if (!indexes.rows.isEmpty()) fail("索引内部视图请通过索引管理。");
}

QString cqlViewSql(const ConnectionProfile& profile, const CatalogNode& node, const CqlViewRequest& request) {
    verifyWriteScope(profile, node);
    if (!request.previous) {
        if (node.kind != "views" && node.kind != "table") fail("请选择物化视图目录或源表。");
        if (node.kind == "table" && (node.object != request.source.object || node.key != request.source.key))
            fail("源表必须与当前选中的表一致。");
        return createView(profile, node, request);
    }
    if (node.kind != "view" || QUuid(node.key).isNull())
        fail("请刷新目录并选择具有对象标识的物化视图。");
    const auto options = viewOptions(request);
    if (options.isEmpty()) fail("请修改至少一个设置。");
    return "ALTER MATERIALIZED VIEW " + qualified(node.schema, node.object, profile.driver) +
        "\nWITH " + options.join(" AND ") + ";";
}

CatalogObjectChangeResult applyCqlView(const ConnectionProfile& profile, const CatalogNode& node,
                                     const CqlViewRequest& request, const Cancellation& cancel) {
    CatalogObjectChangeResult result;
    try {
        const auto sql = cqlViewSql(profile, node, request);
        if (cancel->load()) { result.cancelled = true; return result; }
        auto target = profile;
        target.database.clear();
        const auto db = connectDatabase(target);
        if (request.previous) {
            const auto current = readCqlRelationMetadata(*db, node, cancel);
            verifyCqlViewStorage(*db, profile.driver, node, current.value("base_table_name").toString(), cancel);
            const auto& previous = *request.previous;
            if (current.value("comment").toString() != previous.comment ||
                current.value("gc_grace_seconds").toInt(-1) != previous.gcGraceSeconds)
                fail("物化视图设置已变化，请重新打开编辑。");
        } else {
            readCqlRelationMetadata(*db, request.source, cancel);
            requireWritableCqlTable(*db, target, request.source, cancel);
            auto columns = request.source;
            columns.kind = "columns";
            const auto current = loadCatalog(*db, target, columns, cancel);
            if (!current.error.isEmpty()) fail(current.error);
            if (current.cancelled || cancel->load()) { result.cancelled = true; return result; }
            if (current.truncated || current.nodes.size() != request.sourceColumns.size())
                fail("源表字段已变化，请重新读取。");
            for (qsizetype i = 0; i < current.nodes.size(); ++i) {
                const auto& before = request.sourceColumns[i];
                const auto& now = current.nodes[i];
                if (now.name != before.name || now.detail != before.detail ||
                    now.tableProperties != before.tableProperties)
                    fail("源表字段已变化，请重新读取。");
            }
        }
        if (cancel->load()) { result.cancelled = true; return result; }
        const auto executed = db->executeDefinition(sql, {}, cancel);
        result.error = executed.error;
        result.cancelled = executed.cancelled || cancel->load();
        result.applied = result.error.isEmpty() && !result.cancelled;
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(error.what());
    }
    return result;
}
}
