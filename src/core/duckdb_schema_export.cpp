#include "navidog/duckdb_schema_export.hpp"
#include "navidog/sql.hpp"

#include <algorithm>
#include <set>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QTemporaryFile>

namespace navidog {
namespace {
constexpr auto driver = DatabaseKind::DuckDb;

[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }

QueryResult read(Database& db, const QString& statement, const Cancellation& cancel,
                 const QVector<QVariant>& args = {}, int rows = 6000) {
    if (cancel->load()) fail("操作已停止。");
    const QueryLimits limits{rows, 24 * 1024 * 1024, 1048576};
    const auto result = args.isEmpty() ? db.execute(statement, limits, cancel) : db.executeBound(statement, args, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("DuckDB 目录超过完整导出上限。");
    return result;
}

QString ident(const QString& name) {
    if (name.isEmpty() || name.contains(QChar(0)) || name.contains('\r') || name.contains('\n'))
        fail("DuckDB 对象名称包含无法导出的字符。");
    return quoteIdentifier(name, driver);
}
QString literal(QString value) {
    if (value.contains(QChar(0))) fail("DuckDB 注释包含空字符。");
    return "'" + value.replace("'", "''") + "'";
}
QString qualified(const QString& schema, const QString& name) { return ident(schema) + '.' + ident(name); }

struct Object {
    qint64 id = 0;
    QString name, type, ddl, description;
};

QString viewQuery(const QString& ddl) {
    const auto bytes = ddl.toUtf8();
    const auto lexed = sql::lex(std::string_view(bytes.constData(), bytes.size()), sql::Dialect::PostgreSQL);
    int parentheses = 0;
    for (const auto& token : lexed.tokens) {
        const auto value = bytes.mid(token.begin, token.end - token.begin);
        if (token.kind == sql::TokenKind::Symbol && value == "(") ++parentheses;
        if (token.kind == sql::TokenKind::Symbol && value == ")") --parentheses;
        if (!parentheses && token.kind == sql::TokenKind::Word && value.toUpper() == "AS")
            return QString::fromUtf8(bytes.mid(token.end)).trimmed();
    }
    fail("未能识别 DuckDB 视图查询。");
}

void addViewReferences(QJsonValue value, const QString& database, const QString& schema,
                       QSet<QString> ctes, QSet<QString>& references, int levels = 0) {
    if (levels > 128) fail("DuckDB 视图查询嵌套过深。");
    if (value.isArray()) {
        for (const auto& entry : value.toArray())
            addViewReferences(entry, database, schema, ctes, references, levels + 1);
    }
    if (!value.isObject()) return;
    const auto object = value.toObject();
    for (const auto& entry : object.value("cte_map").toObject().value("map").toArray())
        ctes.insert(entry.toObject().value("key").toString().toLower());
    if (object.value("type").toString() == "BASE_TABLE") {
        const auto catalog = object.value("catalog_name").toString();
        const auto owner = object.value("schema_name").toString();
        const auto name = object.value("table_name").toString().toLower();
        if (!name.isEmpty() && (catalog.isEmpty() || catalog.compare(database, Qt::CaseInsensitive) == 0) &&
            (owner.isEmpty() || owner.compare(schema, Qt::CaseInsensitive) == 0) &&
            (!owner.isEmpty() || !catalog.isEmpty() || !ctes.contains(name)))
            references.insert(name);
    }
    for (auto it = object.constBegin(); it != object.constEnd(); ++it)
        addViewReferences(it.value(), database, schema, ctes, references, levels + 1);
}

QVector<int> orderedObjects(Database& db, const QVector<Object>& objects, const QString& database,
                            const QString& schema, const Cancellation& cancel) {
    QHash<qint64, int> ids;
    QHash<QString, int> names;
    QVector<QSet<int>> prereqs(objects.size());
    QVector<QVector<int>> dependents(objects.size());
    for (int i = 0; i < objects.size(); ++i) {
        ids.insert(objects[i].id, i);
        if (objects[i].type == "TABLE" || objects[i].type == "VIEW") names.insert(objects[i].name.toLower(), i);
    }
    const auto require = [&](int dependent, int parent) {
        if (dependent < 0 || parent < 0 || dependent == parent || prereqs[dependent].contains(parent)) return;
        prereqs[dependent].insert(parent);
        dependents[parent] << dependent;
    };
    for (const auto& row : read(db, "SELECT objid,refobjid FROM duckdb_dependencies()", cancel, {}, 35000).rows)
        require(ids.value(row[1].toLongLong(), -1), ids.value(row[0].toLongLong(), -1));

    for (int i = 0; i < objects.size(); ++i) {
        const auto& object = objects[i];
        if (object.type != "VIEW") continue;
        const auto ast = read(db, "SELECT json_serialize_sql(CAST(? AS VARCHAR))::VARCHAR", cancel, {viewQuery(object.ddl)}, 1);
        const auto tree = QJsonDocument::fromJson(ast.rows.value(0).value(0).toString().toUtf8()).object();
        if (tree.value("error").toBool(true) || !tree.value("statements").isArray())
            fail("无法解析视图 " + qualified(schema, object.name) + " 的依赖。");
        QSet<QString> references;
        addViewReferences(tree, database, schema, {}, references);
        for (const auto& name : references) require(i, names.value(name, -1));
    }

    std::set<int> ready;
    for (int i = 0; i < prereqs.size(); ++i)
        if (prereqs[i].isEmpty()) ready.insert(i);
    QVector<int> ordered;
    while (!ready.empty()) {
        const auto next = *ready.begin();
        ready.erase(ready.begin());
        ordered << next;
        for (const auto dep : dependents[next]) {
            prereqs[dep].remove(next);
            if (prereqs[dep].isEmpty()) ready.insert(dep);
        }
    }
    if (ordered.size() != objects.size()) fail("DuckDB 源 Schema 存在循环依赖，请先整理对象定义。");
    return ordered;
}

void writeSchema(Database& db, const CatalogNode& node, QIODevice& output, const TaskContext& task) {
    const auto current = read(db, "SELECT current_database()", task.cancel, {}, 1).rows.value(0).value(0).toString();
    if (current.isEmpty() || (!node.database.isEmpty() && node.database != current))
        fail("当前连接的 DuckDB 文件与选定 Schema 不一致。");
    read(db, "BEGIN TRANSACTION", task.cancel);
    const auto schema = read(db, "SELECT comment FROM duckdb_schemas() "
        "WHERE database_name=current_database() AND schema_name=? AND (NOT internal OR schema_name='main')", task.cancel, {node.schema}, 1);
    if (schema.rows.size() != 1) fail("请刷新目录并选择 DuckDB 用户 Schema。");
    const auto objects = read(db,
        "WITH objects AS ("
        "SELECT sequence_oid AS oid,sequence_name AS name,'SEQUENCE' AS kind,sql,comment FROM duckdb_sequences() "
        "WHERE database_name=current_database() AND schema_name=? AND NOT temporary "
        "UNION ALL SELECT table_oid,table_name,'TABLE',sql,comment FROM duckdb_tables() "
        "WHERE database_name=current_database() AND schema_name=? AND NOT internal AND NOT temporary "
        "UNION ALL SELECT view_oid,view_name,'VIEW',sql,comment FROM duckdb_views() "
        "WHERE database_name=current_database() AND schema_name=? AND NOT internal AND NOT temporary "
        "UNION ALL SELECT index_oid,index_name,'INDEX',sql,comment FROM duckdb_indexes() "
        "WHERE database_name=current_database() AND schema_name=?) "
        "SELECT * FROM objects ORDER BY CASE kind WHEN 'SEQUENCE' THEN 1 WHEN 'TABLE' THEN 2 WHEN 'VIEW' THEN 3 ELSE 4 END,oid",
        task.cancel, {node.schema,node.schema,node.schema,node.schema});
    QVector<Object> entries;
    for (const auto& row : objects.rows) {
        if (row.value(0).toLongLong() <= 0 || row.value(3).toString().trimmed().isEmpty())
            fail("未能读取对象 " + qualified(node.schema, row.value(1).toString()) + " 的定义。");
        entries << Object{row[0].toLongLong(), row[1].toString(), row[2].toString(), row[3].toString(), row[4].toString()};
    }
    const auto order = orderedObjects(db, entries, current, node.schema, task.cancel);
    const auto types = read(db,
        "SELECT type_name,logical_type,to_json(labels)::VARCHAR,comment FROM duckdb_types() "
        "WHERE database_name=current_database() AND schema_name=? AND NOT internal ORDER BY type_oid",
        task.cancel, {node.schema});
    const auto macros = read(db,
        "SELECT DISTINCT function_name FROM duckdb_functions() "
        "WHERE database_name=current_database() AND schema_name=? AND NOT internal ORDER BY 1", task.cancel, {node.schema});
    const auto comments = read(db,
        "SELECT table_name,column_name,comment FROM duckdb_columns() "
        "WHERE database_name=current_database() AND schema_name=? AND NOT internal AND comment IS NOT NULL "
        "ORDER BY table_name,column_index", task.cancel, {node.schema}, 24000);
    read(db, "COMMIT", task.cancel);

    qint64 bytesWritten = 0;
    const auto write = [&](const QString& sql) {
        if (task.cancel->load()) fail("操作已停止。");
        const auto bytes = sql.toUtf8();
        if (bytesWritten + bytes.size() > 64 * 1024 * 1024) fail("DuckDB 结构 SQL 超过 64 MiB。");
        if (output.write(bytes) != bytes.size()) fail(output.errorString());
        bytesWritten += bytes.size();
    };
    const auto schemaName = ident(node.schema);
    write("-- Navidog DuckDB Schema 结构导出\n-- 源 Schema " + schemaName +
          "\n-- 请在目标 DuckDB 文件中执行。跨 Schema 的依赖、宏、自定义复合类型和数据需单独迁移。\n\n");
    write("CREATE SCHEMA IF NOT EXISTS " + schemaName + ";\nSET schema = " + literal(node.schema) + ";\n\n");
    const auto schemaComment = schema.rows.front().value(0).toString();
    if (!schemaComment.isEmpty()) write("COMMENT ON SCHEMA " + schemaName + " IS " + literal(schemaComment) + ";\n");
    for (const auto& row : macros.rows) write("-- 需预先提供函数或宏 " + qualified(node.schema, row[0].toString()) + '\n');
    for (const auto& row : types.rows) {
        const auto name = qualified(node.schema, row[0].toString());
        if (row[1].toString() != "ENUM") {
            write("-- 需单独迁移类型 " + name + '\n');
            continue;
        }
        QStringList labels;
        for (const auto& label : QJsonDocument::fromJson(row[2].toString().toUtf8()).array())
            labels << literal(label.toString());
        if (labels.isEmpty()) fail("未能读取枚举类型 " + name + " 的标签。");
        write("CREATE TYPE " + name + " AS ENUM (" + labels.join(", ") + ");\n");
        if (!row[3].toString().isEmpty()) write("COMMENT ON TYPE " + name + " IS " + literal(row[3].toString()) + ";\n");
    }
    write("\n");
    for (int i = 0; i < order.size(); ++i) {
        const auto& object = entries[order[i]];
        if (task.report) task.report({i, order.size(), TaskUnit::Items, "正在导出 " + object.name});
        write(object.ddl.trimmed() + (object.ddl.trimmed().endsWith(';') ? "\n" : ";\n"));
        if (!object.description.isEmpty())
            write("COMMENT ON " + object.type + " " + qualified(node.schema, object.name) + " IS " +
                  literal(object.description) + ";\n");
        write("\n");
    }
    for (const auto& row : comments.rows)
        write("COMMENT ON COLUMN " + qualified(node.schema, row[0].toString()) + '.' +
              ident(row[1].toString()) + " IS " + literal(row[2].toString()) + ";\n");
    write("RESET schema;\n");
}
}

QString exportDuckDbSchemaSql(const ConnectionProfile& profile, const CatalogNode& node, const QString& destination,
                              const TaskContext& task) {
    try {
        if (profile.driver != driver || node.kind != "schema" || node.schema.isEmpty() || profile.http.enabled ||
            isSystemCatalogNode(driver, node))
            fail("请选择 DuckDB 文件中的用户 Schema。");
        if (destination.isEmpty() || QFileInfo::exists(destination)) fail("请选择尚不存在的 SQL 文件。");
        QTemporaryFile staging(QFileInfo(destination).absolutePath() + "/.navidog-schema-XXXXXX");
        if (!staging.open()) fail(staging.errorString());
        staging.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        auto connection = profile;
        connection.advanced.initialSql.clear();
        const auto database = connectDatabase(connection);
        writeSchema(*database, node, staging, task);
        if (!staging.flush()) fail(staging.errorString());
        staging.close();
        if (task.cancel->load()) fail("操作已停止。");
        if (!staging.rename(destination)) fail(staging.errorString());
        staging.setAutoRemove(false);
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
