#include "quesail/cql_indexes.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/data_edit.hpp"
#include "quesail/cql_views.hpp"
#include <QJsonDocument>
#include <QRegularExpression>
#include <QVersionNumber>
#include <algorithm>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

CatalogNode currentIndex(Database& db, const CatalogNode& original, const Cancellation& cancel) {
    const auto indexes = loadCqlIndexes(db, original, cancel);
    if (!indexes.error.isEmpty()) fail(indexes.error);
    if (indexes.cancelled) fail("操作已停止");
    const auto match = std::find_if(indexes.nodes.cbegin(), indexes.nodes.cend(), [&](const auto& candidate) {
        return candidate.name == original.name;
    });
    if (indexes.truncated || match == indexes.nodes.cend() || match->detail != original.detail ||
        match->tableProperties.value("options") != original.tableProperties.value("options"))
        fail("索引已变化，请刷新目录后重新选择。");
    return *match;
}
}

CatalogResult loadCqlIndexes(Database& db, const CatalogNode& table, const Cancellation& cancel) {
    CatalogResult out;
    try {
        const auto rows = db.executeBound(
            "SELECT JSON index_name,kind,options FROM system_schema.indexes WHERE keyspace_name=? AND table_name=?",
            {table.schema, table.object}, {1000, 4 * 1024 * 1024, 16384}, cancel);
        out.error = rows.error;
        out.cancelled = rows.cancelled || cancel->load();
        out.truncated = rows.truncated || rows.cellTruncated;
        if (out.cancelled || !out.error.isEmpty()) return out;
        for (const auto& row : rows.rows) {
            const auto entry = QJsonDocument::fromJson(row.value(0).toString().toUtf8()).object();
            auto node = table;
            node.kind = "index";
            node.name = node.key = entry.value("index_name").toString();
            node.detail = entry.value("kind").toString();
            node.expandable = false;
            const auto options = entry.value("options");
            if (node.name.isEmpty() || node.detail.isEmpty() || !options.isObject()) {
                out.truncated = true;
                continue;
            }
            node.tableProperties = {{"options", options.toObject().toVariantMap()}};
            out.nodes << std::move(node);
        }
        std::sort(out.nodes.begin(), out.nodes.end(), [](const auto& a, const auto& b) { return a.name < b.name; });
    } catch (const std::exception& e) {
        out.cancelled = cancel->load();
        if (!out.cancelled) out.error = QString::fromUtf8(e.what());
    }
    return out;
}

CatalogObjectDetails readCqlIndexDetails(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    CatalogObjectDetails details;
    try {
        const auto index = currentIndex(db, node, cancel);
        details.properties = {{"名称", index.name}, {"类型", index.detail},
                              {"键空间", index.schema}, {"所属表", index.object}};
        const auto options = index.tableProperties.value("options").toMap();
        for (auto option = options.cbegin(); option != options.cend(); ++option)
            details.properties << qMakePair(option.key() == "target" ? QString("索引目标") : option.key(),
                                            option.value().toString());
    } catch (const std::exception& e) {
        details.cancelled = cancel->load();
        if (!details.cancelled) details.error = QString::fromUtf8(e.what());
    }
    return details;
}

QString cqlIndexSql(const ConnectionProfile& profile, const CatalogNode& node, const CqlIndexRequest& request) {
    if (!isCqlFamily(profile.driver) || profile.readOnly || isSystemKeyspace(node.schema) ||
        node.schema.isEmpty() || node.object.isEmpty() || node.schema.contains(QChar(0)) || node.object.contains(QChar(0)))
        fail("请选择可修改的用户表或索引。");
    const auto quote = [&](const QString& value) { return quoteIdentifier(value, profile.driver); };
    if (request.drop) {
        if (node.kind != "index" || node.name.isEmpty() || node.name.contains(QChar(0))) fail("请选择要删除的索引。");
        return "DROP INDEX " + quote(node.schema) + "." + quote(node.name) + ";";
    }
    if (node.kind != "table" && node.kind != "indexes") fail("请选择要添加索引的表。");
    static const QRegularExpression validName("^[A-Za-z0-9_]{1,48}$");
    if (!validName.match(request.name).hasMatch()) fail("索引名称须为 1–48 个英文字母、数字或下划线。");
    if (request.column.isEmpty() || request.column.contains(QChar(0))) fail("请从表字段中选择索引目标。");
    if (request.kind == CqlIndexKind::StorageAttached && profile.driver != DatabaseKind::Cassandra)
        fail("此连接不支持 Cassandra SAI 索引。");
    QString target = quote(request.column);
    if (request.kind == CqlIndexKind::LocalSecondary) {
        if (profile.driver != DatabaseKind::ScyllaDb || request.partitionFields.isEmpty() ||
            request.partitionFields.contains(request.column))
            fail("请选择 ScyllaDB 分区键之外的本地索引字段。");
        QStringList partition;
        for (const auto& name : request.partitionFields) {
            if (name.isEmpty() || name.contains(QChar(0))) fail("未能完整读取分区键。");
            partition << quote(name);
        }
        target = '(' + partition.join(", ") + "), " + target;
    }
    const auto storage = request.kind == CqlIndexKind::StorageAttached ? QString(" USING 'sai'") : QString{};
    return "CREATE INDEX " + quote(request.name) + " ON " + quote(node.schema) + "." + quote(node.object) +
        " (" + target + ")" + storage + ";";
}

CatalogObjectChangeResult applyCqlIndex(const ConnectionProfile& profile, const CatalogNode& node,
                                       const CqlIndexRequest& request, const Cancellation& cancel) {
    CatalogObjectChangeResult result;
    try {
        const auto sql = cqlIndexSql(profile, node, request);
        if (cancel->load()) { result.cancelled = true; return result; }
        auto target = profile;
        target.database.clear();
        const auto db = connectDatabase(target);
        requireWritableCqlTable(*db, target, node, cancel);
        if (request.drop) {
            currentIndex(*db, node, cancel);
        } else {
            if (request.kind == CqlIndexKind::StorageAttached && QVersionNumber::fromString(db->serverVersion()).majorVersion() < 5)
                fail("SAI 需要 Cassandra 5.0 或更高版本。");
            auto relation = node;
            relation.kind = "table";
            const auto table = readCqlDataSchema(*db, target, relation, cancel);
            if (cancel->load()) { result.cancelled = true; return result; }
            const auto column = std::find_if(table.columns.cbegin(), table.columns.cend(), [&](const auto& field) {
                return field.name == request.column;
            });
            if (column == table.columns.cend()) fail("目标字段已变化，请重新读取表结构。");
            if (request.kind == CqlIndexKind::LocalSecondary &&
                (table.node.tableProperties.value("cqlPartitionFields").toStringList() != request.partitionFields ||
                 table.node.tableProperties.value("cqlStaticColumns").toStringList().contains(request.column) ||
                 column->type == "counter" || column->type == "duration"))
                fail("分区键或索引字段不符合本地索引要求，请重新读取表结构。");
        }
        const auto executed = db->executeDefinition(sql, {}, cancel);
        result.error = executed.error;
        result.cancelled = executed.cancelled || cancel->load();
        result.applied = result.error.isEmpty() && !result.cancelled;
    } catch (const std::exception& e) {
        result.cancelled = cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(e.what());
    }
    return result;
}
}
