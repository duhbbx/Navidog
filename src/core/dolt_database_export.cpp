#include "navidog/dolt_database_export.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/data_edit.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/result_export.hpp"
#include "navidog/table_design.hpp"
#include "dolt_catalog.hpp"

#include <QFileInfo>
#include <QScopeGuard>
#include <QTemporaryFile>

namespace navidog {
namespace {

constexpr auto driver = DatabaseKind::Dolt;
constexpr qsizetype pageSize = 128;

[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

QString identifier(const QString& name) {
    return quoteIdentifier(name,driver);
}

QueryResult read(Database& db, const QString& sql, const TaskContext& task,
                 int maxRows = 20000) {
    if (task.cancel->load()) fail("导出已停止。");
    const QueryLimits limits{maxRows,32*1024*1024,4*1024*1024};
    const auto result = db.execute(sql,limits,task.cancel);
    if (result.cancelled || task.cancel->load()) fail("导出已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("目录或数据超过完整导出上限。");
    return result;
}

QString definition(Database& db, const QString& type, const QString& object, const TaskContext& task) {
    const auto result = read(db,"SHOW CREATE " + type + ' ' + identifier(object),task,2);
    const auto heading = type == "TRIGGER" ? QString("SQL Original Statement") : "Create " + type;
    int column = -1;
    for (int i = 0; i < result.columns.size(); ++i)
        if (result.columns[i].compare(heading,Qt::CaseInsensitive) == 0) column = i;
    const auto ddl = column < 0 ? QString{} : result.rows.value(0).value(column).toString().trimmed();
    if (result.rows.size() != 1 || ddl.isEmpty()) fail("无法获得对象的完整定义：" + object);
    return ddl;
}

void write(QIODevice& output, const QByteArray& bytes) {
    if (output.write(bytes) != bytes.size()) fail(output.errorString());
}

void writeDefinition(QIODevice& output, QString ddl, bool compound = false) {
    if (ddl.endsWith(';')) ddl.chop(1);
    if (!compound) {
        write(output,ddl.toUtf8() + ";\n\n");
        return;
    }
    const auto bytes = ddl.toUtf8();
    QByteArray delimiter = "__NAVIDOG_DOLT_END__";
    while (bytes.contains(delimiter)) delimiter += '_';
    write(output,"DELIMITER " + delimiter + '\n' + bytes + '\n' + delimiter + "\nDELIMITER ;\n\n");
}

void writeData(Database& db, const ConnectionProfile& profile, const CatalogNode& table,
               QIODevice& output, const TaskContext& task, qint64& count) {
    const auto schema = readTableDefinition(db,profile,table,task.cancel,false);
    QStringList columns, ordering;
    for (const auto& column : schema.columns) {
        if (column.attributes.contains("GENERATED",Qt::CaseInsensitive) &&
            column.generatedExpression.isEmpty())
            fail("无法确定生成字段：" + table.object + '.' + column.name);
        if (column.generatedExpression.isEmpty() && column.generation.isEmpty())
            columns << identifier(column.name);
    }
    for (const auto index : primaryKeyColumns(schema))
        ordering << identifier(schema.columns[index].name);
    if (columns.isEmpty()) fail("无法确定该表的插入字段：" + table.object);
    // Dolt scans keyless tables in storage order within a pinned transaction.
    const auto base = "SELECT " + columns.join(", ") + " FROM " + identifier(table.object) +
        (ordering.isEmpty() ? QString{} : " ORDER BY " + ordering.join(", ")) +
        " LIMIT " + QString::number(pageSize) + " OFFSET ";
    for (qint64 offset = 0;; offset += pageSize) {
        const auto result = read(db,base + QString::number(offset),task,pageSize);
        if (result.rows.isEmpty()) break;
        write(output,exportInsertRows(result,driver,{},table.object,task.cancel));
        count += result.rows.size();
        if (task.report) task.report({count,0,TaskUnit::Rows,"正在导出 Dolt 数据"});
        if (result.rows.size() < pageSize) break;
    }
}

QStringList orderedViews(Database& db, const QString& database, const QStringList& names,
                         const TaskContext& task) {
    using namespace sql::compiler;
    if (names.isEmpty()) return {};
    const auto definitions = read(db,"SELECT TABLE_NAME, VIEW_DEFINITION FROM information_schema.VIEWS "
                                     "WHERE TABLE_SCHEMA=DATABASE()",task);
    QSet<QString> pending(names.cbegin(),names.cend());
    QMap<QString,QSet<QString>> prerequisites;
    for (const auto& row : definitions.rows) {
        const auto view = row.value(0).toString();
        if (!pending.contains(view)) continue;
        LanguageOptions options;
        options.extension = SqlExtension::Dolt;
        options.shouldStop = [token = task.cancel] { return token->load(); };
        const auto plan = compile(Dialect::MySQL,row.value(1).toString().toStdString(),options);
        if (!plan->syntaxValid || plan->model.roots.empty()) fail("无法核对视图依赖：" + view);
        auto& dependencies = prerequisites[view];
        for (const auto& query : plan->model)
            for (const auto& relation : query.tables) {
                if (relation.name.empty() || relation.query || relation.pseudo || relation.doltRevision) continue;
                if (relation.name.size() > 1) {
                    const auto owner = QString::fromStdString(relation.name[relation.name.size()-2]);
                    if (owner.compare(database,Qt::CaseInsensitive) != 0) continue;
                }
                const auto name = QString::fromStdString(relation.name.back());
                for (const auto& candidate : names)
                    if (candidate.compare(name,Qt::CaseInsensitive) == 0) dependencies.insert(candidate);
            }
    }
    if (prerequisites.size() != pending.size()) fail("视图目录不完整，无法确认恢复顺序。");
    QStringList ordered;
    while (!pending.isEmpty()) {
        const auto count = ordered.size();
        for (const auto& view : names) {
            if (!pending.contains(view)) continue;
            bool ready = true;
            for (const auto& source : prerequisites.value(view))
                if (pending.contains(source)) ready = false;
            if (!ready) continue;
            pending.remove(view);
            ordered << view;
        }
        if (ordered.size() == count) fail("视图存在循环依赖，请检查源数据库。");
    }
    return ordered;
}

} // namespace

void writeDoltDatabaseContents(Database& db, const ConnectionProfile& target, const CatalogNode& node,
                               QIODevice& output, bool withData, const TaskContext& task) {
    const auto tables = read(db,"SHOW FULL TABLES",task);
    QStringList regular, views;
    for (const auto& row : tables.rows) {
        CatalogNode relation;
        relation.object = row.value(0).toString();
        relation.database = node.database;
        if (relation.object.isEmpty() || isSystemCatalogNode(driver,relation)) continue;
        const auto type = row.value(1).toString();
        if (type == "BASE TABLE") regular << relation.object;
        else if (type == "VIEW") views << relation.object;
    }
    const auto viewOrder = orderedViews(db,node.database,views,task);
    write(output,"-- Navidog Dolt SQL export of one repository revision.\n"
                 "-- Restore to an empty repository using the original database names for qualified references.\n"
                 "SET @navidog_dump_fk = @@SESSION.foreign_key_checks;\n"
                 "SET SESSION foreign_key_checks = 0;\n\n");
    for (const auto& table : regular)
        writeDefinition(output,definition(db,"TABLE",table,task));
    qint64 rows = 0;
    if (withData)
        for (const auto& table : regular) {
            auto relation = node;
            relation.kind = "table";
            relation.object = table;
            writeData(db,target,relation,output,task,rows);
        }
    write(output,"SET SESSION foreign_key_checks = @navidog_dump_fk;\n\n");
    for (const auto& view : viewOrder)
        writeDefinition(output,definition(db,"VIEW",view,task));

    const auto append = [&](const QString& inventory, const QString& type) {
        for (const auto& row : read(db,inventory,task).rows)
            writeDefinition(output,definition(db,type,row.value(0).toString(),task),true);
    };
    append("SELECT ROUTINE_NAME FROM information_schema.ROUTINES WHERE ROUTINE_SCHEMA=DATABASE() "
           "AND ROUTINE_TYPE='PROCEDURE' ORDER BY ROUTINE_NAME","PROCEDURE");
    append("SELECT TRIGGER_NAME FROM information_schema.TRIGGERS WHERE TRIGGER_SCHEMA=DATABASE() "
           "ORDER BY EVENT_OBJECT_TABLE,ACTION_TIMING,EVENT_MANIPULATION,ACTION_ORDER","TRIGGER");
    append("SELECT EVENT_NAME FROM information_schema.EVENTS WHERE EVENT_SCHEMA=DATABASE() ORDER BY EVENT_NAME","EVENT");
}

QString exportDoltDatabaseSql(const ConnectionProfile& profile, const CatalogNode& node,
                              const QString& destination, bool withData, const TaskContext& task) {
    try {
        if (profile.driver != driver || profile.http.enabled || node.kind != "database" ||
            node.database.isEmpty() || isSystemCatalogNode(driver,node))
            fail("请选择直连或 SSH 会话中的 Dolt 用户数据库。");
        if (QFileInfo::exists(destination)) fail("转储目标已存在，请选择新文件名。");
        auto target = scopeDatabase(profile,node);
        target.advanced.initialSql.clear();
        auto db = connectDatabase(target);
        read(*db,"START TRANSACTION",task,1);
        auto rollback = qScopeGuard([&] {
            try { db->execute("ROLLBACK",{},cancellation()); } catch (...) {}
        });
        const auto selected = read(*db,"SELECT DATABASE()",task,1).rows.value(0).value(0).toString();
        if (selected.compare(node.database,Qt::CaseInsensitive) != 0)
            fail("无法确认 Dolt 转储对象所在的数据库和版本。");

        QTemporaryFile output(QFileInfo(destination).absolutePath() + "/.navidog-dolt-XXXXXX");
        if (!output.open()) fail(output.errorString());
        writeDoltDatabaseContents(*db,target,node,output,withData,task);
        read(*db,"ROLLBACK",task,1);
        rollback.dismiss();
        if (!output.flush()) fail(output.errorString());
        output.close();
        if (task.cancel->load()) fail("导出已停止。");
        if (!output.rename(QFileInfo(destination).absoluteFilePath())) fail(output.errorString());
        output.setAutoRemove(false);
        return {};
    } catch (const std::exception& e) {
        return QString::fromUtf8(e.what());
    }
}

} // namespace navidog
