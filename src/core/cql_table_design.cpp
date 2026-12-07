#include "quesail/cql_table_design.hpp"
#include "quesail/cql_views.hpp"
#include "quesail/namespace_design.hpp"

#include <algorithm>
#include <QRegularExpression>
#include <QSet>
#include <QUuid>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }

QString identifier(const QString& name, DatabaseKind driver) {
    if (name.isEmpty() || name.trimmed().isEmpty() || name.toUtf8().size() > 1024 ||
        name.contains(QChar(0)) || name.contains('\r') || name.contains('\n'))
        fail("请输入有效的字段或键空间名称。");
    return quoteIdentifier(name, driver);
}

bool keyColumn(CqlColumnRole role) {
    return role == CqlColumnRole::PartitionKey || role == CqlColumnRole::ClusteringAsc ||
           role == CqlColumnRole::ClusteringDesc;
}

bool nativeKeyColumn(const CatalogNode& column) {
    const auto role = column.tableProperties.value("cqlColumnKind").toString();
    return role == "partition_key" || role == "clustering";
}

const QSet<QString> scalarTypes{"ascii", "bigint", "blob", "boolean", "counter", "date", "decimal", "double",
    "duration", "float", "inet", "int", "smallint", "text", "time", "timestamp", "timeuuid",
    "tinyint", "uuid", "varchar", "varint"};

class TypeInput {
public:
    TypeInput(const QString& input, DatabaseKind driver) : input_(input), driver_(driver) {}
    QString parse() {
        if (input_.size() > 1024) fail("字段类型输入过长。");
        const auto type = readType(0);
        whitespace();
        if (pos_ != input_.size()) fail("字段类型中包含多余内容。");
        return type;
    }

private:
    void whitespace() {
        while (pos_ < input_.size() && input_.at(pos_).isSpace()) ++pos_;
    }

    bool take(QChar ch) {
        whitespace();
        if (pos_ == input_.size() || input_.at(pos_) != ch) return false;
        ++pos_;
        return true;
    }

    QString readType(int depth) {
        if (depth > 12) fail("字段类型嵌套过深。");
        whitespace();
        static const QRegularExpression word(QStringLiteral(R"cql("(?:[^"\r\n]|"")+"|[a-zA-Z_][a-zA-Z_0-9]*)cql"));
        const auto matched = word.match(input_, pos_, QRegularExpression::NormalMatch,
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
                                       QRegularExpression::AnchorAtOffsetMatchOption);
#else
                                       QRegularExpression::AnchoredMatchOption);
#endif
        if (!matched.hasMatch()) fail("请输入有效的 CQL 字段类型。");
        auto name = matched.captured(0);
        pos_ = matched.capturedEnd();
        if (name.startsWith('"')) {
            name = name.mid(1, name.size() - 2).replace("\"\"", "\"");
            return identifier(name, driver_);
        }
        name = name.toLower();
        const bool tuple = name == "tuple";
        const int arguments = name == "map" ? 2 :
            name == "list" || name == "set" || name == "frozen" || tuple ? 1 : 0;
        if (!arguments) return scalarTypes.contains(name) ? name : identifier(name, driver_);
        if (!take('<')) fail("集合、元组和 frozen 类型需要尖括号内的类型参数。");
        QStringList types{readType(depth + 1)};
        while (take(',')) types << readType(depth + 1);
        if (!take('>') || (!tuple && types.size() != arguments))
            fail("集合或元组类型参数不完整。");
        return name + '<' + types.join(", ") + '>';
    }

    const QString& input_;
    DatabaseKind driver_;
    qsizetype pos_ = 0;
};

QString columnSql(const CqlColumnDraft& column, DatabaseKind driver, bool& counter) {
    const auto name = identifier(column.name, driver);
    const auto type = TypeInput(column.type, driver).parse();
    counter = type == "counter";
    if (keyColumn(column.role) && (counter || type == "duration" ||
        type.startsWith("list<") || type.startsWith("set<") || type.startsWith("map<")))
        fail("主键需要可排序的类型，集合须先使用 frozen。");
    return name + ' ' + type + (column.role == CqlColumnRole::Static ? " STATIC" : "");
}

QStringList optionsSql(const CqlTableRequest& request, bool counter) {
    if (!request.options) return {};
    const auto& options = *request.options;
    if (options.comment.toUtf8().size() > 8192 || options.comment.contains(QChar(0)))
        fail("注释最多 8192 字节，且不能包含空字符。");
    if (options.ttl < 0 || options.ttl > 630720000 || options.gcGraceSeconds < 0)
        fail("默认 TTL 须为 0 至 630720000 秒，墓碑保留期不能为负数。");
    if (counter && options.ttl) fail("计数器表不能设置默认 TTL。");
    const auto& previous = request.previousOptions;
    QStringList result;
    if (previous ? previous->comment != options.comment : !options.comment.isEmpty())
        result << "comment = '" + QString(options.comment).replace("'", "''") + "'";
    if (previous ? previous->ttl != options.ttl : options.ttl != 0)
        result << "default_time_to_live = " + QString::number(options.ttl);
    if (previous ? previous->gcGraceSeconds != options.gcGraceSeconds : options.gcGraceSeconds != 864000)
        result << "gc_grace_seconds = " + QString::number(options.gcGraceSeconds);
    return result;
}

QString createTable(const ConnectionProfile& profile, const CatalogNode& scope, const CqlTableRequest& request) {
    static const QRegularExpression tableName("^[A-Za-z0-9_]{1,48}$");
    if (!tableName.match(request.name).hasMatch())
        fail("表名须为 1 至 48 个英文字母、数字或下划线。");
    if (request.columns.isEmpty() || request.columns.size() > 300)
        fail("请为表设置 1 至 300 个字段。");
    QStringList definitions, partition, clustering, order;
    QSet<QString> seen;
    int counters = 0, nonKeys = 0, staticColumns = 0;
    for (const auto& draft : request.columns) {
        if (seen.contains(draft.name)) fail("字段名不能重复。");
        seen.insert(draft.name);
        const auto name = identifier(draft.name, profile.driver);
        bool counter = false;
        definitions << columnSql(draft, profile.driver, counter);
        if (counter) ++counters;
        if (!keyColumn(draft.role)) ++nonKeys;
        if (draft.role == CqlColumnRole::Static) ++staticColumns;
        if (draft.role == CqlColumnRole::PartitionKey) partition << name;
        if (draft.role == CqlColumnRole::ClusteringAsc || draft.role == CqlColumnRole::ClusteringDesc) {
            clustering << name;
            order << name + (draft.role == CqlColumnRole::ClusteringDesc ? " DESC" : " ASC");
        }
    }
    if (partition.isEmpty()) fail("请至少选择一个分区键。");
    if (staticColumns && clustering.isEmpty()) fail("静态字段需要至少一个聚簇键。");
    if (counters && counters != nonKeys) fail("计数器表的非主键字段必须全部为 counter 类型。");
    auto primaryKey = partition.size() == 1 ? partition.front() : "(" + partition.join(", ") + ")";
    if (!clustering.isEmpty()) primaryKey += ", " + clustering.join(", ");
    definitions << "PRIMARY KEY (" + primaryKey + ")";
    auto options = optionsSql(request, counters != 0);
    if (!order.isEmpty()) options.prepend("CLUSTERING ORDER BY (" + order.join(", ") + ")");
    return "CREATE TABLE " + identifier(scope.schema, profile.driver) + '.' + identifier(request.name, profile.driver) +
           " (\n    " + definitions.join(",\n    ") + "\n)" +
           (options.isEmpty() ? QString{} : "\nWITH " + options.join("\n  AND ")) + ';';
}

QVector<CatalogNode> tableColumns(Database& database, const ConnectionProfile& profile, CatalogNode scope,
                                 const Cancellation& cancel) {
    scope.kind = "columns";
    const auto current = loadCatalog(database, profile, scope, cancel);
    if (current.cancelled || cancel->load()) fail("操作已停止。");
    if (!current.error.isEmpty()) fail(current.error);
    if (current.truncated || current.nodes.isEmpty()) fail("未能完整读取当前字段，请刷新目录。");
    return current.nodes;
}
}

bool supportsCqlTableAction(DatabaseKind driver, const CatalogNode& scope, CqlTableAction action) {
    if (!isCqlFamily(driver) || scope.schema.isEmpty() || isSystemKeyspace(scope.schema)) return false;
    if (action == CqlTableAction::Create) return scope.kind == "schema" || scope.kind == "tables";
    return scope.kind == "table" && !QUuid(scope.key).isNull() &&
        !scope.tableProperties.value("scyllaCdcLog").toBool();
}

QString cqlTableSql(const ConnectionProfile& profile, const CatalogNode& scope, const CqlTableRequest& request) {
    if (!supportsCqlTableAction(profile.driver, scope, request.action) || profile.readOnly || profile.http.enabled)
        fail("请选择可写的用户键空间或当前表。");
    if (request.action == CqlTableAction::Create) return createTable(profile, scope, request);
    const auto alter = "ALTER TABLE " + identifier(scope.schema, profile.driver) + '.' +
                       identifier(scope.object, profile.driver);
    if (request.action == CqlTableAction::EditOptions) {
        if (!request.previousOptions) fail("请先读取现有表设置。");
        const auto options = optionsSql(request, false);
        if (options.isEmpty()) fail("请修改至少一个设置。");
        return alter + "\nWITH " + options.join("\n  AND ") + ';';
    }
    if (request.action == CqlTableAction::AddColumn) {
        if (request.columns.size() != 1 || keyColumn(request.columns.front().role))
            fail("请填写一个普通字段或静态字段。");
        bool counter = false;
        return alter + " ADD " + columnSql(request.columns.front(), profile.driver, counter) + ';';
    }
    const auto& selected = request.selectedColumn;
    if (selected.kind != "column" || selected.schema != scope.schema || selected.object != scope.object ||
        selected.key != scope.key || selected.tableProperties.value("cqlColumnKind").toString().isEmpty())
        fail("请从当前表选择字段。");
    const auto oldName = identifier(selected.name, profile.driver);
    if (request.action == CqlTableAction::DropColumn) {
        if (nativeKeyColumn(selected)) fail("分区键和聚簇键不能删除。");
        return alter + " DROP " + oldName + ';';
    }
    if (!nativeKeyColumn(selected)) fail("CQL 只允许重命名主键字段。");
    if (request.name == selected.name) fail("请输入不同的字段名。");
    return alter + " RENAME " + oldName + " TO " + identifier(request.name, profile.driver) + ';';
}

CatalogObjectChangeResult applyCqlTable(const ConnectionProfile& profile, const CatalogNode& scope,
                                        const CqlTableRequest& request, const Cancellation& cancel) {
    CatalogObjectChangeResult result;
    bool submitted = false;
    try {
        const auto sql = cqlTableSql(profile, scope, request);
        if (request.action == CqlTableAction::DropColumn && request.confirmation != request.selectedColumn.name)
            fail("请输入完整字段名确认删除。");
        if (cancel->load()) fail("操作已停止。");
        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        const auto db = connectDatabase(target);
        if (request.action != CqlTableAction::Create) {
            const auto metadata = readCqlRelationMetadata(*db, scope, cancel);
            requireWritableCqlTable(*db, target, scope, cancel);
            if (request.action == CqlTableAction::EditOptions) {
                const auto& old = *request.previousOptions;
                if (metadata.value("comment").toString() != old.comment ||
                    metadata.value("default_time_to_live").toInt(-1) != old.ttl ||
                    metadata.value("gc_grace_seconds").toInt(-1) != old.gcGraceSeconds)
                    fail("表设置已变化，请重新打开编辑。");
            } else {
                const auto columns = tableColumns(*db, target, scope, cancel);
                if (request.action == CqlTableAction::DropColumn || request.action == CqlTableAction::RenameKeyColumn) {
                    const auto found = std::find_if(columns.cbegin(), columns.cend(), [&](const auto& column) {
                        return column.name == request.selectedColumn.name &&
                               column.tableProperties == request.selectedColumn.tableProperties;
                    });
                    if (found == columns.cend()) fail("字段定义已变化，请刷新目录。");
                }
                const auto next = request.action == CqlTableAction::AddColumn ? request.columns.front().name :
                                  request.action == CqlTableAction::RenameKeyColumn ? request.name : QString{};
                if (!next.isEmpty() && std::any_of(columns.cbegin(), columns.cend(), [&](const auto& column) {
                    return column.name == next;
                })) fail("同名字段已存在，请刷新目录。");
            }
        }
        if (cancel->load()) fail("操作已停止。");
        submitted = true;
        const auto executed = db->executeDefinition(sql, {}, cancel);
        result.cancelled = executed.cancelled || cancel->load();
        result.error = executed.error;
        result.applied = result.error.isEmpty() && !result.cancelled;
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(error.what());
    }
    if (result.cancelled && submitted) result.error = "操作已停止，服务端可能已应用变更。请刷新目录核对。";
    return result;
}
}
