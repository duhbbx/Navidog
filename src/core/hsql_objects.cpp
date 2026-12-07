#include "hsql_objects.hpp"
#include "quesail/database_tools.hpp"
#include "table_design_internal.hpp"
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

using Tokens = QVector<design::Token>;
constexpr auto kind = DatabaseKind::HsqlDb;

bool word(const Tokens& tokens, int index, const char* text) {
    const auto token = tokens.value(index);
    return token.kind == sql::TokenKind::Word && token.text.compare(QLatin1String(text), Qt::CaseInsensitive) == 0;
}

QString identifier(const Tokens& tokens, int index) {
    const auto token = tokens.value(index);
    if (token.kind == sql::TokenKind::Word) return token.text.toUpper();
    if (!token.text.startsWith('"') || !token.text.endsWith('"')) return {};
    auto value = token.text.mid(1, token.text.size() - 2);
    return value.replace("\"\"", "\"");
}

bool target(const Tokens& tokens, int index, const CatalogNode& node, bool entireSchema) {
    if (tokens.value(index + 1).text != "." || identifier(tokens, index) != node.schema) return false;
    const auto name = identifier(tokens, index + 2);
    return !name.isEmpty() && (entireSchema || name == node.object);
}
}

bool hsqlWritableBaseTable(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.kind != "table" || node.schema.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(kind, node))
        return false;
    const auto result = db.executeBound(
        "SELECT HSQLDB_TYPE,READ_ONLY FROM INFORMATION_SCHEMA.SYSTEM_TABLES "
        "WHERE TABLE_SCHEM=? AND TABLE_NAME=? AND TABLE_TYPE='TABLE' AND COMMIT_ACTION IS NULL",
        {node.schema,node.object}, {2,8192,1024}, cancel);
    if (result.cancelled || cancel->load()) fail("HyperSQL 表目录读取已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated || result.rows.size() != 1) return false;
    const auto row = result.rows.front();
    return row.size() == 2 && row[1].isValid() && !row[1].isNull() && !row[1].toBool() &&
        (row[0] == "MEMORY" || row[0] == "CACHED");
}

QStringList readHsqlStructure(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.schema.isEmpty() || node.schema.contains(QChar::Null) || node.object.contains(QChar::Null) ||
        isSystemCatalogNode(kind,node) ||
        !QStringList{"schema","table","trigger"}.contains(node.kind))
        fail("请选择有效的 HyperSQL 用户对象。");
    const auto result = db.execute("SCRIPT", {20000,32*1024*1024,1024*1024}, cancel);
    if (result.cancelled || cancel->load()) fail("HyperSQL 定义读取已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("HyperSQL 原生结构脚本超出读取上限。");

    const bool schema = node.kind == "schema", trigger = node.kind == "trigger";
    bool found = false;
    QStringList statements;
    for (const auto& row : result.rows) {
        const auto ddl = row.value(0).toString().trimmed();
        // Native SCRIPT also returns account declarations and authentication
        // settings. Match only known structural statements on the requested object.
        const auto tokens = design::tokens(ddl,kind);
        const bool create = word(tokens,0,"CREATE");
        const bool alter = word(tokens,0,"ALTER");
        if (schema && create && word(tokens,1,"SCHEMA") && identifier(tokens,2)==node.schema) {
            found = true;
            if (node.schema != "PUBLIC") statements << ddl;
        } else if (trigger) {
            if (create && word(tokens,1,"TRIGGER") && target(tokens,2,node,false)) {
                if (found) fail("HyperSQL 返回多个同名触发器定义。");
                statements << ddl;
                found = true;
            }
        } else if (create) {
            auto type = 1;
            if (word(tokens,1,"MEMORY") || word(tokens,1,"CACHED") || word(tokens,1,"TEXT")) type = 2;
            if (word(tokens,1,"GLOBAL") && word(tokens,2,"TEMPORARY")) type = 3;
            if (word(tokens,type,"TABLE") && target(tokens,type + 1,node,schema)) {
                statements << ddl;
                if (!schema) found = true;
            } else {
                if (word(tokens,1,"UNIQUE")) type = 2;
                if (word(tokens,type,"INDEX")) {
                    for (int i=type+2; i<tokens.size(); ++i) {
                        if (!word(tokens,i,"ON")) continue;
                        if (target(tokens,i+1,node,schema)) statements << ddl;
                        break;
                    }
                } else if (schema) {
                    const auto name = word(tokens,1,"SPECIFIC") ? 3 : 2;
                    if ((word(tokens,name-1,"VIEW") || word(tokens,name-1,"TRIGGER") || word(tokens,name-1,"SEQUENCE") ||
                         word(tokens,name-1,"FUNCTION") || word(tokens,name-1,"PROCEDURE") ||
                         word(tokens,name-1,"TYPE") || word(tokens,name-1,"DOMAIN")) && target(tokens,name,node,true))
                        statements << ddl;
                }
            }
        } else if (alter && word(tokens,1,"TABLE") && target(tokens,2,node,schema)) {
            if (word(tokens,5,"ADD") || word(tokens,5,"SET")) statements << ddl;
        } else if (schema && alter && word(tokens,1,"SPECIFIC") &&
                   (word(tokens,2,"FUNCTION") || word(tokens,2,"PROCEDURE") || word(tokens,2,"ROUTINE")) && target(tokens,3,node,true)) {
            statements << ddl;
        } else if (word(tokens,0,"COMMENT") && word(tokens,1,"ON") &&
                   (word(tokens,2,"TABLE") || word(tokens,2,"COLUMN")) && target(tokens,3,node,schema)) {
            statements << ddl;
        }
    }
    if (!found) fail("HyperSQL 未返回所选对象的完整定义。");
    return statements;
}
}
