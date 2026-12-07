#include "quesail/db2_schema_export.hpp"
#include "quesail/database_tools.hpp"

#include <QFileInfo>
#include <QTemporaryFile>

namespace quesail {
QString exportDb2SchemaSql(const ConnectionProfile& profile, const CatalogNode& node, const QString& destination,
                           const TaskContext& task) {
    try {
        if (profile.driver != DatabaseKind::Db2 || node.kind != "schema" || node.schema.isEmpty() ||
            isSystemCatalogNode(profile.driver, node) || profile.readOnly || profile.http.enabled)
            return "请选择可读取目录并执行结构导出过程的 Db2 用户 Schema。";
        if (destination.isEmpty() || QFileInfo::exists(destination)) return "请选择尚不存在的 SQL 文件。";
        if (task.cancel->load()) return "操作已停止。";

        auto connection = scopeDatabase(profile, node);
        connection.advanced.initialSql.clear();
        const auto database = connectDatabase(connection);
        if (task.report) task.report({0, 0, TaskUnit::Items, "正在读取 Db2 Schema 结构"});
        const auto ddl = database->readDb2SchemaDdl(node.schema, task.cancel);
        if (ddl.isEmpty() || ddl.contains(QChar(0))) return "Db2 返回了无效的结构 SQL。";
        if (task.cancel->load()) return "操作已停止。";

        QTemporaryFile temporary(QFileInfo(destination).absolutePath() + "/.quesail-db2-schema-XXXXXX");
        if (!temporary.open()) return temporary.errorString();
        if (!temporary.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner)) return temporary.errorString();
        const auto script = QString("-- Db2 LUW structure export. Run in the target database using db2 -td@ -vf.\n"
                                    "-- Create referenced tablespaces and external dependencies before running this script.\n\n")
                                + ddl;
        const auto bytes = script.toUtf8();
        if (temporary.write(bytes) != bytes.size() || !temporary.flush()) return temporary.errorString();
        temporary.close();
        if (task.cancel->load()) return "操作已停止。";
        if (!temporary.rename(destination)) return temporary.errorString();
        temporary.setAutoRemove(false);
        if (task.report) task.report({1, 1, TaskUnit::Items, "Db2 Schema 结构已导出"});
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
