#include "quesail/oracle_schema_export.hpp"
#include "quesail/result_export.hpp"

#include <algorithm>
#include <set>
#include <QFileInfo>
#include <QHash>
#include <QSet>
#include <QScopeGuard>
#include <QTemporaryFile>

namespace quesail {
namespace {
constexpr auto oracle = DatabaseKind::Oracle;
constexpr int maximumObjects = 6000;
constexpr qint64 maximumBytes = 256 * 1024 * 1024;

[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }

QueryResult read(Database& db, const QString& sql, const QVector<QVariant>& args, const Cancellation& cancel,
                 int maximumRows = maximumObjects) {
    if (cancel->load()) fail("操作已停止");
    const QueryLimits limits{maximumRows, 16 * 1024 * 1024, 1024 * 1024};
    const auto result = args.isEmpty() ? db.execute(sql, limits, cancel) : db.executeBound(sql, args, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Oracle 目录或定义超过导出上限。");
    return result;
}

QString identifier(const QString& name) {
    if (name.isEmpty() || name.contains(QChar(0)) || name.contains('\r') || name.contains('\n'))
        fail("Oracle 对象名称包含无法导出的字符。");
    return quoteIdentifier(name, oracle);
}

QString qualified(const QString& owner, const QString& name) { return identifier(owner) + '.' + identifier(name); }
QString literal(QString value) { return "'" + value.replace("'", "''") + "'"; }

const QHash<QString, QString> metadataTypes = {
    {"TABLE", "TABLE"}, {"VIEW", "VIEW"}, {"MATERIALIZED VIEW", "MATERIALIZED_VIEW"},
    {"SEQUENCE", "SEQUENCE"}, {"SYNONYM", "SYNONYM"}, {"INDEX", "INDEX"},
    {"FUNCTION", "FUNCTION"}, {"PROCEDURE", "PROCEDURE"}, {"TRIGGER", "TRIGGER"},
    {"PACKAGE", "PACKAGE_SPEC"}, {"PACKAGE BODY", "PACKAGE_BODY"},
    {"TYPE", "TYPE_SPEC"}, {"TYPE BODY", "TYPE_BODY"}
};

struct Object {
    QString name, type, table;
};

using CatalogRows = QVector<QVector<QVariant>>;

CatalogRows inventory(Database& db, const QString& owner, const Cancellation& cancel) {
    return read(db,
        "SELECT o.object_name,o.object_type,o.object_id,TO_CHAR(o.last_ddl_time,'YYYY-MM-DD HH24:MI:SS'),"
        "o.status,i.table_name FROM all_objects o LEFT JOIN all_indexes i "
        "ON i.owner=o.owner AND i.index_name=o.object_name AND o.object_type='INDEX' "
        "WHERE o.owner=:1 AND o.subobject_name IS NULL AND o.generated='N' "
        "AND (o.object_type<>'TABLE' OR NOT EXISTS (SELECT 1 FROM all_mviews m "
        "WHERE m.owner=o.owner AND m.container_name=o.object_name)) "
        "AND (o.object_type<>'INDEX' OR (i.table_owner=o.owner AND i.index_type<>'LOB' "
        "AND NOT EXISTS (SELECT 1 FROM all_constraints c WHERE c.index_owner=i.owner AND c.index_name=i.index_name "
        "AND c.constraint_type IN ('P','U')))) "
        "ORDER BY o.object_type,o.object_name,o.object_id", {owner}, cancel).rows;
}

QString objectKey(const QString& name, const QString& type) { return type + QChar(0) + name; }

QVector<int> dependencyOrder(const QVector<Object>& objects, const CatalogRows& dependencies) {
    QHash<QString, int> index;
    QVector<QSet<int>> prerequisites(objects.size());
    QVector<QVector<int>> dependents(objects.size());
    for (int i = 0; i < objects.size(); ++i)
        index.insert(objectKey(objects[i].name, objects[i].type), i);
    const auto require = [&](int dependent, int dependency) {
        if (dependent < 0 || dependency < 0 || dependent == dependency ||
            prerequisites[dependent].contains(dependency))
            return;
        prerequisites[dependent].insert(dependency);
        dependents[dependency].append(dependent);
    };
    for (const auto& row : dependencies) {
        const auto dependent = index.value(objectKey(row[0].toString(), row[1].toString()), -1);
        auto dependency = index.value(objectKey(row[2].toString(), row[3].toString()), -1);
        if (dependency < 0 && row[3].toString() == "TABLE")
            dependency = index.value(objectKey(row[2].toString(), "MATERIALIZED VIEW"), -1);
        require(dependent, dependency);
    }
    for (int i = 0; i < objects.size(); ++i) {
        const auto& o = objects[i];
        if (o.type == "TYPE BODY" || o.type == "PACKAGE BODY")
            require(i, index.value(objectKey(o.name, o.type.section(' ', 0, 0)), -1));
        if (o.type == "INDEX") {
            const auto table = index.value(objectKey(o.table, "TABLE"), -1);
            require(i, table < 0 ? index.value(objectKey(o.table, "MATERIALIZED VIEW"), -1) : table);
        }
    }
    std::set<int> ready;
    for (int i = 0; i < prerequisites.size(); ++i)
        if (prerequisites[i].isEmpty()) ready.insert(i);
    QVector<int> ordered;
    ordered.reserve(objects.size());
    while (!ready.empty()) {
        const auto next = *ready.begin();
        ready.erase(ready.begin());
        ordered.append(next);
        for (const auto dependent : dependents[next]) {
            prerequisites[dependent].remove(next);
            if (prerequisites[dependent].isEmpty()) ready.insert(dependent);
        }
    }
    if (ordered.size() != objects.size()) {
        const auto cycle = std::find_if(prerequisites.cbegin(), prerequisites.cend(),
                                        [](const auto& edges) { return !edges.isEmpty(); });
        fail("Oracle 对象 " + identifier(objects[cycle - prerequisites.cbegin()].name) +
             " 存在循环依赖。请单独导出并重新编译相关定义。");
    }
    return ordered;
}

QString objectDdl(Database& db, const QString& owner, const QString& name, const QString& type,
                  const Cancellation& cancel) {
    try {
        const auto rows = read(db, "SELECT DBMS_METADATA.GET_DDL(:1,:2,:3) FROM dual", {type, name, owner}, cancel, 1).rows;
        const auto ddl = rows.value(0).value(0).toString().trimmed();
        if (ddl.isEmpty()) fail("服务器未返回对象定义。");
        return ddl;
    } catch (const std::exception& error) {
        fail("读取 " + qualified(owner, name) + " 的定义失败。\n" + QString::fromUtf8(error.what()));
    }
}

}

qint64 writeOracleTableInsertSql(Database& db, const QString& owner, const QString& table, const TaskContext& task,
                                const std::function<void(const QByteArray&)>& write) {
    const auto target = qualified(owner, table);
    const auto metadata = read(db, "SELECT t.temporary,t.nested,t.secondary,t.iot_type,"
        "CASE WHEN EXISTS (SELECT 1 FROM all_external_tables e WHERE e.owner=t.owner AND e.table_name=t.table_name) "
        "THEN 1 ELSE 0 END FROM all_tables t WHERE t.owner=:1 AND t.table_name=:2", {owner, table}, task.cancel, 2).rows;
    if (metadata.size() != 1) fail("找不到表 " + target + " 的数据导出属性。");
    const auto& tableType = metadata.front();
    if (tableType.value(0).toString() == "Y" || tableType.value(3).toString() == "IOT_OVERFLOW") return 0;
    if (tableType.value(1).toString() == "YES" || tableType.value(2).toString() == "Y" || tableType.value(4).toInt())
        fail("表 " + target + " 使用专用存储或外部文件，请单独迁移后导出结构。");

    const auto columns = read(db, "SELECT column_name FROM all_tab_cols WHERE owner=:1 AND table_name=:2 "
        "AND user_generated='YES' AND virtual_column='NO' ORDER BY internal_column_id",
        {owner, table}, task.cancel, 1024).rows;
    if (columns.isEmpty()) fail("表 " + target + " 没有可导出的数据列。");
    QStringList names, quoted;
    for (const auto& column : columns) {
        names << column.value(0).toString();
        quoted << identifier(names.constLast());
    }
    const auto identities = read(db, "SELECT column_name,generation_type FROM all_tab_identity_cols "
        "WHERE owner=:1 AND table_name=:2", {owner, table}, task.cancel, 2).rows;
    if (identities.size() > 1) fail("表 " + target + " 返回多个标识字段。");
    const auto identity = identities.value(0).value(0).toString();
    const auto generation = identities.value(0).value(1).toString();
    if (!identity.isEmpty() && (!names.contains(identity) ||
        (generation != "ALWAYS" && generation != "BY DEFAULT" && generation != "BY DEFAULT ON NULL")))
        fail("表 " + target + " 使用未识别的标识字段设置。");

    // The range and stable ROWID order are shared by all pages in the read-only transaction.
    QString rowNumber = "QUESAIL_EXPORT_ROW";
    while (names.contains(rowNumber, Qt::CaseInsensitive)) rowNumber += '_';
    const auto ordinal = identifier(rowNumber);
    const auto projection = quoted.join(", ");
    const auto sql = "SELECT " + projection + " FROM (SELECT " + projection +
        ", ROW_NUMBER() OVER (ORDER BY quesail_data.ROWID) " + ordinal + " FROM " + target +
        " quesail_data) WHERE " + ordinal + " BETWEEN :1 AND :2 ORDER BY " + ordinal;
    const auto alterIdentity = [&](const QString& mode, const QString& options = {}) {
        write(("ALTER TABLE " + target + " MODIFY (" + identifier(identity) + " GENERATED " + mode +
               " AS IDENTITY" + options + ");\n").toUtf8());
    };
    int pageSize = 128;
    qint64 offset = 0;
    for (;;) {
        if (task.cancel->load()) fail("操作已停止");
        const auto result = db.executeBound(sql, {offset + 1, offset + pageSize},
            {pageSize, 16 * 1024 * 1024, 1024 * 1024}, task.cancel);
        if (result.cancelled || task.cancel->load()) fail("操作已停止");
        if (!result.error.isEmpty()) fail(result.error);
        if (result.cellTruncated) fail("表 " + target + " 的字段超过完整导出上限。");
        if (result.truncated && pageSize > 1) {
            pageSize /= 2;
            continue;
        }
        if (result.truncated || result.columns != names) fail("无法完整读取表 " + target + " 的数据。");
        if (result.rows.isEmpty()) break;
        if (offset == 0 && generation == "ALWAYS") alterIdentity("BY DEFAULT");
        write(exportInsertRows(result, oracle, owner, table, task.cancel));
        offset += result.rows.size();
        if (task.report) task.report({offset, 0, TaskUnit::Rows, "正在导出 " + table + " 的数据"});
        if (result.rows.size() < pageSize) break;
    }
    if (offset > 0) {
        write("COMMIT;\n");
        if (!identity.isEmpty()) alterIdentity(generation, " (START WITH LIMIT VALUE)");
        write("\n");
    }
    return offset;
}

void writeOracleSchemaSql(Database& db, const QString& owner, QIODevice& output, const TaskContext& task, bool withData) {
    const auto access = read(db,
        "SELECT SYS_CONTEXT('USERENV','SESSION_USER'),"
        "(SELECT COUNT(*) FROM session_roles WHERE role='SELECT_CATALOG_ROLE') FROM dual", {}, task.cancel, 1).rows.value(0);
    if (access.value(0).toString() != owner && !access.value(1).toInt())
        fail("请使用此 Schema 的所有者或已启用 SELECT_CATALOG_ROLE 的账户导出。");
    const auto schemas = read(db, "SELECT username,oracle_maintained FROM all_users WHERE username=:1",
                              {owner}, task.cancel, 1).rows;
    if (schemas.size() != 1 || schemas.front().value(1).toString() != "N")
        fail("请选择当前 Oracle 容器中的用户 Schema。");
    const auto settings = db.executeDefinition(
        "BEGIN "
        "DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'SQLTERMINATOR', TRUE); "
        "DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'SEGMENT_ATTRIBUTES', FALSE); "
        "DBMS_METADATA.SET_TRANSFORM_PARAM(DBMS_METADATA.SESSION_TRANSFORM, 'REF_CONSTRAINTS', FALSE, 'TABLE'); "
        "END;", {1, 65536, 16384}, task.cancel);
    if (settings.cancelled || task.cancel->load()) fail("操作已停止");
    if (!settings.error.isEmpty()) fail(settings.error);
    bool inSnapshot = false;
    const auto finish = qScopeGuard([&] {
        if (inSnapshot) {
            try { db.transaction(TransactionAction::Rollback, cancellation()); }
            catch (const std::exception&) {}
        }
    });
    if (withData) {
        if (access.value(0).toString() == "SYS") fail("Oracle 一致性数据导出需要使用普通用户会话。");
        read(db, "SET TRANSACTION READ ONLY", {}, task.cancel, 1);
        inSnapshot = true;
    }
    const auto before = inventory(db, owner, task.cancel);
    QVector<Object> objects;
    QStringList skipped;
    QSet<QString> relations;
    for (const auto& row : before) {
        const auto name = row[0].toString();
        const auto type = row[1].toString();
        if (metadataTypes.contains(type)) {
            objects.append({name, type, row.value(5).toString()});
            if (type == "TABLE" || type == "VIEW" || type == "MATERIALIZED VIEW") relations.insert(name);
        } else {
            skipped.append(type + " " + identifier(name));
        }
    }
    const auto dependencies = read(db,
        "SELECT name,type,referenced_name,referenced_type FROM all_dependencies "
        "WHERE owner=:1 AND referenced_owner=:2 AND referenced_link_name IS NULL",
        {owner, owner}, task.cancel, 35000).rows;
    const auto order = dependencyOrder(objects, dependencies);
    const auto foreignKeys = read(db,
        "SELECT constraint_name FROM all_constraints WHERE owner=:1 AND constraint_type='R' ORDER BY constraint_name",
        {owner}, task.cancel).rows;
    const auto comments = read(db,
        "SELECT table_name,CAST(NULL AS VARCHAR2(128)),comments FROM all_tab_comments WHERE owner=:1 AND comments IS NOT NULL "
        "UNION ALL SELECT table_name,column_name,comments FROM all_col_comments WHERE owner=:2 AND comments IS NOT NULL",
        {owner, owner}, task.cancel, 25000).rows;
    const auto disabledTriggers = read(db,
        "SELECT trigger_name FROM all_triggers WHERE owner=:1 AND status='DISABLED' ORDER BY trigger_name",
        {owner}, task.cancel).rows;

    qint64 written = 0;
    const auto writeBytes = [&](const QByteArray& bytes) {
        if (task.cancel->load()) fail("操作已停止");
        if (written + bytes.size() > maximumBytes) fail("Oracle SQL 导出超过 256 MiB。");
        if (output.write(bytes) != bytes.size()) fail(output.errorString());
        written += bytes.size();
    };
    const auto write = [&](const QString& statement) { writeBytes(statement.toUtf8()); };
    write(QString(withData ? "-- Quesail Oracle Schema 结构和表数据导出\n-- 源 Schema " :
                             "-- Quesail Oracle Schema 结构导出\n-- 源 Schema ") + identifier(owner) +
          "\n-- 请在准备好的同名目标 Schema 中执行。跨 Schema 依赖需要在目标端预先准备。"
          + (withData ? "\n-- 物化视图内容由目标库刷新。标识列会从已导入数据确定后续值。"
                      : "\n-- 此文件只包含对象结构。") +
          "\n-- 账户、授权、表空间和物理存储设置需另行迁移。"
          "\n-- 使用 SQL*Plus 时，请先运行 SET DEFINE OFF 和 SET SQLBLANKLINES ON。\n\n");
    for (const auto& object : skipped) write("-- 本次未导出的对象 " + object + '\n');
    if (!skipped.isEmpty()) write("\n");

    const int total = order.size() + foreignKeys.size();
    int completed = 0;
    const auto exportObject = [&](const QString& name, const QString& type) {
        if (task.report) task.report({completed, total, TaskUnit::Items, "正在导出 " + name});
        write(objectDdl(db, owner, name, type, task.cancel) + "\n\n");
        ++completed;
    };
    for (const auto i : order) {
        const auto& object = objects[i];
        exportObject(object.name, metadataTypes.value(object.type));
        if (withData && object.type == "TABLE") writeOracleTableInsertSql(db, owner, object.name, task, writeBytes);
    }
    for (const auto& row : foreignKeys) exportObject(row[0].toString(), "REF_CONSTRAINT");
    for (const auto& row : comments) {
        const auto relation = row[0].toString();
        if (!relations.contains(relation)) continue;
        const auto target = qualified(owner, relation);
        write((row[1].isNull() ? "COMMENT ON TABLE " + target
                               : "COMMENT ON COLUMN " + target + '.' + identifier(row[1].toString())) +
              " IS " + literal(row[2].toString()) + ";\n");
    }
    for (const auto& row : disabledTriggers)
        write("ALTER TRIGGER " + qualified(owner, row[0].toString()) + " DISABLE;\n");

    if (inSnapshot) {
        const auto closed = db.transaction(TransactionAction::Rollback, task.cancel);
        if (!closed.error.isEmpty()) fail(closed.error);
        if (closed.cancelled || task.cancel->load()) fail("操作已停止");
        inSnapshot = false;
    }
    if (inventory(db, owner, task.cancel) != before)
        fail("导出期间 Oracle 对象结构发生变化，请重新导出。");
    if (task.report) task.report({total, total, TaskUnit::Items, "Oracle SQL 已导出"});
}

QString exportOracleSchemaSql(const ConnectionProfile& profile, const CatalogNode& scope, const QString& destination,
                              const TaskContext& task, bool withData) {
    try {
        if (profile.driver != oracle || scope.kind != "schema" || scope.schema.isEmpty() ||
            isSystemCatalogNode(oracle, scope) || profile.http.enabled)
            fail("请选择可直接读取目录的 Oracle 用户 Schema。");
        if (destination.isEmpty() || QFileInfo::exists(destination)) fail("请选择尚不存在的 SQL 文件。");
        QTemporaryFile staging(QFileInfo(destination).absolutePath() + "/.quesail-schema-XXXXXX");
        if (!staging.open()) fail(staging.errorString());
        staging.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        auto connection = profile;
        connection.advanced.initialSql.clear();
        const auto database = connectDatabase(connection);
        writeOracleSchemaSql(*database, scope.schema, staging, task, withData);
        if (!staging.flush()) fail(staging.errorString());
        staging.close();
        if (task.cancel->load()) fail("操作已停止");
        if (!staging.rename(destination)) fail(staging.errorString());
        staging.setAutoRemove(false);
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
