#include "navidog/tdsql_table.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/database_sql.hpp"
#include "table_design_internal.hpp"

#include <QCryptographicHash>
#include <QRegularExpression>
#include <QSet>
#include <QVersionNumber>
#include <algorithm>

namespace navidog {
namespace {
constexpr auto driver = DatabaseKind::TdSql;

[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

QueryResult read(Database& db, const QString& sql, const Cancellation& cancel, int rows = 2,
                 const QVector<QVariant>& arguments = {}) {
    if (cancel->load()) fail("操作已停止。");
    const QueryLimits limits{rows,4*1024*1024,2*1024*1024};
    const auto result = arguments.isEmpty() ? db.execute(sql,limits,cancel)
                                            : db.executeBound(sql,arguments,limits,cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("TDSQL 目录返回的信息不完整。");
    return result;
}

bool isFieldName(const design::Token& token) {
    return token.kind == sql::TokenKind::Word || token.kind == sql::TokenKind::Identifier;
}
}

TdSqlRouting tdSqlTableRouting(const QString& createSql) {
    const auto fields = design::tokens(createSql,driver);
    if (fields.size() < 6 || fields[0].text.compare("CREATE",Qt::CaseInsensitive) != 0 ||
        fields[1].text.compare("TABLE",Qt::CaseInsensitive) != 0)
        fail("无法确认 TDSQL 普通表的创建定义。");
    int depth = 0;
    bool closedColumns = false;
    TdSqlRouting routing{"single",{}};
    for (int i = 2; i < fields.size(); ++i) {
        const auto token = fields.at(i);
        if (token.kind == sql::TokenKind::Symbol && token.text == "(") {
            ++depth;
            continue;
        }
        if (token.kind == sql::TokenKind::Symbol && token.text == ")") {
            if (--depth == 0) closedColumns = true;
            continue;
        }
        if (depth || !closedColumns || token.kind != sql::TokenKind::Word) continue;
        const auto keyword = token.text.toUpper();
        if (keyword == "SHARDKEY") {
            if (fields.value(i+1).text != "=" || !isFieldName(fields.value(i+2)))
                fail("无法确认分表键。");
            const auto key = design::unquote(fields[i+2].text);
            if (key.compare("noshardkey_allset",Qt::CaseInsensitive) == 0) routing = {"broadcast",{}};
            else if (key.compare("noshardkey",Qt::CaseInsensitive) == 0) routing = {"single",{}};
            else routing = {"hash",key};
            i += 2;
        } else if (keyword == "TDSQL_DISTRIBUTED") {
            const auto layout = fields.value(i+2).text.toLower();
            if (fields.value(i+1).text.compare("BY",Qt::CaseInsensitive) != 0 ||
                !QStringList{"range","list"}.contains(layout) || fields.value(i+3).text != "(" ||
                !isFieldName(fields.value(i+4)) || fields.value(i+5).text != ")")
                fail("无法确认范围或列表分区的路由字段。");
            routing = {layout,design::unquote(fields[i+4].text)};
            i += 5;
        }
    }
    if (!closedColumns || depth) fail("TDSQL 表定义缺少完整字段表。");
    return routing;
}

void readTdSqlTableRouting(Database& db, const ConnectionProfile& profile, TableDefinition& table,
                          const Cancellation& cancel) {
    if (table.rawSql.isEmpty()) {
        const auto ddl = read(db,"SHOW CREATE TABLE " + tableQualifiedName(profile,table.node),cancel);
        if (ddl.rows.size() != 1) fail("无法读取 TDSQL 表的路由定义。");
        table.rawSql = ddl.rows[0].value(1).toString();
    }
    const auto routing = tdSqlTableRouting(table.rawSql);
    table.tdSqlLayout = routing.layout;
    table.tdSqlShardKey = routing.key;
}

QString tdSqlTableSuffix(const TableDefinition& definition) {
    const auto mode = definition.tdSqlLayout.isEmpty() ? QString("single") : definition.tdSqlLayout;
    if (mode == "single") return {};
    if (mode == "broadcast") return " SHARDKEY=noshardkey_allset";
    if (mode == "hash") {
        const auto& field = definition.tdSqlShardKey;
        if (field.isEmpty() || field.compare("noshardkey",Qt::CaseInsensitive) == 0 ||
            field.compare("noshardkey_allset",Qt::CaseInsensitive) == 0)
            fail("请选择有效的哈希分表键。");
        return " SHARDKEY=" + quoteIdentifier(field,driver);
    }
    fail("范围和列表分区需要完整的 TDSQL_DISTRIBUTED BY 定义，请在 SQL 工作区创建。");
}

void validateTdSqlTableDesign(const TableDefinition& before, const TableDefinition& after) {
    const auto& key = after.tdSqlShardKey;
    if (before.exists && (after.tdSqlLayout != before.tdSqlLayout || key != before.tdSqlShardKey))
        fail("已有表的路由类型和分表键不能在结构设计器中迁移。");
    if (!before.exists) tdSqlTableSuffix(after);
    if (!key.isEmpty()) {
        const auto field = std::find_if(after.columns.cbegin(),after.columns.cend(),[&](const auto& column) {
            return column.name == key;
        });
        if (field == after.columns.cend() || !field->primaryKey || field->nullable)
            fail("分表键必须是非空主键字段。");
        if (before.exists && field->originalName != key)
            fail("不能改名、删除或替换已有分表键。");
    }
    for (const auto& object : after.objects) {
        if (object.kind == TableObjectKind::ForeignKey || object.kind == TableObjectKind::Trigger)
            fail("TDSQL 分布式 MySQL 不支持外键或触发器。");
        if (object.kind != TableObjectKind::Index) continue;
        if (object.method.compare("FULLTEXT",Qt::CaseInsensitive) == 0)
            fail("TDSQL 分布式 MySQL 不支持全文索引。");
        if (key.isEmpty() || !object.unique) continue;
        const auto index = design::tokens(object.expression,driver);
        bool hasShardKey = false;
        bool first = true;
        int depth = 0;
        for (const auto& token : index) {
            if (token.text == "(") ++depth;
            if (token.text == ")") --depth;
            if (token.text == "," && depth == 0) { first = true; continue; }
            if (!first) continue;
            hasShardKey |= isFieldName(token) && design::unquote(token.text) == key;
            first = false;
        }
        if (!hasShardKey) fail("每一个唯一索引都必须包含分表键。");
    }
}

QStringList readTdSqlSets(Database& db, const Cancellation& cancel, QString* cluster) {
    const auto result = read(db,"/*proxy*/show status",cancel,2048);
    const auto columns = result.columns;
    if (columns.size() < 2 || columns[0].compare("status_name",Qt::CaseInsensitive) != 0 ||
        columns[1].compare("value",Qt::CaseInsensitive) != 0)
        fail("无法识别 SQL 网关返回的 TDSQL 分片状态。");
    QStringList sets;
    QString clusterName;
    QMap<QString,QString> ranges;
    for (const auto& row : result.rows) {
        const auto name = row.value(0).toString();
        const auto value = row.value(1).toString();
        if (name == "cluster") clusterName = value;
        else if (name == "set") sets = value.split(',');
        else if (name.endsWith(":hash_range")) ranges[name] = value;
    }
    static const QRegularExpression setName("^[A-Za-z0-9_]{1,96}$");
    for (auto& set : sets) {
        set = set.trimmed();
        if (!setName.match(set).hasMatch()) fail("TDSQL 网关返回了无法识别的分片名称。");
    }
    sets.removeDuplicates();
    std::sort(sets.begin(),sets.end());
    if (clusterName.isEmpty() || sets.isEmpty() || sets.size() > 128)
        fail("无法完整确认 TDSQL 集群和分片。");
    if (cluster) {
        *cluster = clusterName;
        for (const auto& set : sets) *cluster += '\n' + set + '=' + ranges.value(set+":hash_range");
    }
    return sets;
}

bool tdSqlSupportsDistributedTransactions(Database& db) {
    return QVersionNumber::fromString(db.serverVersion()) >= QVersionNumber(5,7);
}

QString tdSqlTableIdentity(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.database.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(driver,node)) return {};
    const auto version = QVersionNumber::fromString(db.serverVersion());
    if (version < QVersionNumber(5,7)) return {};
    QString cluster;
    const auto sets = readTdSqlSets(db,cancel,&cluster);
    ConnectionProfile profile;
    profile.driver = driver;
    TableDefinition table;
    table.node = node;
    readTdSqlTableRouting(db,profile,table,cancel);
    const bool single = table.tdSqlLayout == "single";
    const auto dictionary = version >= QVersionNumber(8,0) ? "INNODB_TABLES" : "INNODB_SYS_TABLES";
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData(cluster.toUtf8() + '\0' + table.rawSql.toUtf8() + '\0');
    int found = 0;
    for (const auto& set : sets) {
        const auto rows = read(db,"/*sets:" + set + "*/SELECT @@server_uuid, i.TABLE_ID FROM information_schema." +
            dictionary + " i JOIN information_schema.TABLES t ON BINARY t.TABLE_SCHEMA=? AND BINARY t.TABLE_NAME=? "
            "WHERE t.TABLE_TYPE='BASE TABLE' AND t.ENGINE='InnoDB' AND "
            "BINARY i.NAME=CONCAT(CAST(CONVERT(t.TABLE_SCHEMA USING filename) AS BINARY),"
            "'/',CAST(CONVERT(t.TABLE_NAME USING filename) AS BINARY))",cancel,2,{node.database,node.object});
        if (rows.rows.isEmpty()) continue;
        const auto instance = rows.rows.front().value(0).toByteArray();
        bool valid = false;
        const auto id = rows.rows.front().value(1).toULongLong(&valid);
        if (rows.rows.size() != 1 || instance.isEmpty() || !valid || !id) return {};
        ++found;
        hash.addData(set.toUtf8() + '\0' + instance + '\0' + QByteArray::number(id) + '\0');
    }
    if (single ? found != 1 : found != sets.size()) return {};
    return QString::fromLatin1(hash.result().toHex());
}

} // namespace navidog
