#include "quesail/cql_schema_export.hpp"
#include "quesail/namespace_design.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sql.hpp"

#include <QFileInfo>
#include <QTemporaryFile>
#include <QUuid>
#include <algorithm>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QueryResult read(Database& database, const QString& sql, QueryLimits limits, const Cancellation& cancel) {
    if (cancel->load()) fail("操作已停止。");
    const auto result = database.execute(sql, limits, cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("键空间定义超出导出上限。");
    return result;
}

QUuid schemaVersion(Database& database, const Cancellation& cancel) {
    const auto version = QUuid(read(database, "SELECT schema_version FROM system.local",
                                  {2,4096,256}, cancel).rows.value(0).value(0).toString());
    if (version.isNull()) fail("未能确认 CQL 目录版本。");
    return version;
}
}

QString cqlCopyDefinition(const ConnectionProfile& profile, const CatalogNode& node, const QString& ddl,
                          const QString& target) {
    if (!isCqlFamily(profile.driver) || target.toUtf8().size()>48 ||
        target.contains(QChar(0)) || node.schema.isEmpty() || isSystemKeyspace(node.schema))
        fail("请选择有效的 CQL 复制目标。");
    const auto bytes=ddl.toUtf8();
    auto parsed=sql::lex(bytes.toStdString(),scriptDialect(profile.driver));
    if (!parsed.diagnostics.empty()) fail("原建表定义无法解析。");
    auto& tokens=parsed.tokens;
    tokens.erase(std::remove_if(tokens.begin(),tokens.end(),[](const auto& token) {
        return token.kind==sql::TokenKind::Comment;
    }),tokens.end());
    const auto value=[&](size_t index) {
        return index<tokens.size() ? QString::fromUtf8(bytes.mid(tokens[index].begin,tokens[index].end-tokens[index].begin)) : QString{};
    };
    const auto identifierText=[](QString word) {
        return word.startsWith('"') ? word.mid(1,word.size()-2).replace("\"\"","\"") : word.toLower();
    };
    if (value(0).toUpper()!="CREATE" || value(1).toUpper()!="TABLE") fail("源对象没有可复制的 CREATE TABLE 定义。");
    size_t index=2;
    if (value(index).toUpper()=="IF" && value(index+1).toUpper()=="NOT" && value(index+2).toUpper()=="EXISTS")
        index+=3;
    auto source=identifierText(value(index++));
    if (value(index)==".") {
        if (source!=node.schema) fail("CQL 建表定义的键空间已改变。");
        ++index;
        source=identifierText(value(index++));
    }
    if (source!=node.object || value(index)!="(") fail("CQL 建表定义与源表不符。");
    for (size_t i=index; i+1<tokens.size(); ++i)
        if (value(i)==";") fail("CQL 建表定义包含额外语句。");
    return "CREATE TABLE "+quoteIdentifier(node.schema,profile.driver)+"."+
        quoteIdentifier(target.isEmpty() ? node.object : target,profile.driver)+
        " "+QString::fromUtf8(bytes.mid(tokens[index].begin)).trimmed();
}

QString exportCqlSchema(const ConnectionProfile& profile, const CatalogNode& node, const QString& destination,
                        const TaskContext& task) {
    try {
        if (!isCqlFamily(profile.driver) || profile.http.enabled || node.kind != "schema" ||
            node.schema.isEmpty() || node.schema.contains(QChar(0)) || isSystemKeyspace(node.schema))
            return "请选择用户键空间。";
        if (destination.isEmpty() || QFileInfo::exists(destination)) return "请选择尚不存在的 CQL 文件。";
        if (task.cancel->load()) return "操作已停止。";

        auto target = profile;
        target.database.clear();
        target.advanced.initialSql.clear();
        // The generic CQL driver delegates access control to the server. This path submits only fixed metadata reads.
        target.readOnly = false;
        const auto database = connectDatabase(target);
        if (task.report) task.report({0, 0, TaskUnit::Items, "正在读取键空间结构"});
        const auto before = schemaVersion(*database, task.cancel);
        const auto quoted = quoteIdentifier(node.schema, profile.driver);
        const auto ddl = read(*database, "DESCRIBE KEYSPACE " + quoted, {10000,32 * 1024 * 1024,1048576}, task.cancel);
        const auto keyspace = ddl.columns.indexOf("keyspace_name"), type = ddl.columns.indexOf("type");
        const auto name = ddl.columns.indexOf("name"), create = ddl.columns.indexOf("create_statement");
        if (ddl.rows.isEmpty() || keyspace < 0 || type < 0 || name < 0 || create < 0)
            fail("服务器未返回可恢复的键空间结构。");
        const auto isSelected = [&](const QVariant& value) {
            return value.toString() == node.schema || value.toString() == quoted;
        };
        if (ddl.rows.front().value(type).toString() != "keyspace" || !isSelected(ddl.rows.front().value(name)))
            fail("服务器没有返回所选键空间的定义。");
        if (schemaVersion(*database, task.cancel) != before)
            fail("读取期间目录发生变化，请重新导出。");

        QTemporaryFile file(QFileInfo(destination).absolutePath() + "/.quesail-cql-schema-XXXXXX");
        if (!file.open() || !file.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner))
            return file.errorString();
        const auto write = [&](const QByteArray& bytes) {
            if (file.write(bytes) != bytes.size()) fail(file.errorString());
        };
        write("-- Run against a cluster where the target keyspace is absent. Review replication settings before replay.\n\n");
        for (const auto& row : ddl.rows) {
            if (task.cancel->load()) return "操作已停止。";
            if (!isSelected(row.value(keyspace))) fail("服务器返回了键空间范围外的定义。");
            auto statement = row.value(create).toString().trimmed();
            if (statement.isEmpty() || statement.contains(QChar(0)))
                fail("服务器返回了不完整的 CQL 定义。");
            if (!statement.endsWith(';')) statement += ';';
            write(statement.toUtf8());
            write("\n\n");
        }
        if (!file.flush()) return file.errorString();
        file.close();
        if (task.cancel->load()) return "操作已停止。";
        if (!file.rename(destination)) return file.errorString();
        file.setAutoRemove(false);
        if (task.report) task.report({ddl.rows.size(), ddl.rows.size(), TaskUnit::Items, "键空间结构已导出"});
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
