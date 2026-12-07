#include "quesail/goldendb.hpp"
#include "quesail/database_tools.hpp"
#include "table_design_internal.hpp"

#include <QCryptographicHash>
#include <QRegularExpression>
#include <QSet>

namespace quesail {
namespace {
constexpr auto driver = DatabaseKind::GoldenDb;

bool identifier(const design::Token& token) {
    return token.kind == sql::TokenKind::Word || token.kind == sql::TokenKind::Identifier;
}

bool keyword(const design::Token& token, const char* word) {
    return token.kind == sql::TokenKind::Word && token.text.compare(QLatin1String(word),Qt::CaseInsensitive) == 0;
}

int readNameList(const QVector<design::Token>& tokens, int first, QStringList& names) {
    if (tokens.value(first).text != "(") return -1;
    for (int i=first+1; i+1<tokens.size(); i+=2) {
        if (!identifier(tokens[i])) return -1;
        names << design::unquote(tokens[i].text);
        if (tokens[i+1].text == ")") return i+1;
        if (tokens[i+1].text != ",") return -1;
    }
    return -1;
}

bool complete(const QueryResult& result, const Cancellation& cancel) {
    if (result.cancelled || cancel->load()) design::fail("操作已停止。");
    return result.error.isEmpty() && !result.truncated && !result.cellTruncated;
}
}

bool goldenDbCatalogAvailable(Database& db, const QString& statement, const Cancellation& cancel) {
    if (cancel->load()) return false;
    try {
        const auto result = db.execute(statement,{1,8192,1024},cancel);
        return complete(result,cancel) && !result.columns.isEmpty();
    } catch (const std::exception&) {
        if (cancel->load()) throw;
        return false;
    }
}

bool goldenDbMaterializedViewsAvailable(Database& db, const Cancellation& cancel) {
    return goldenDbCatalogAvailable(db,"SELECT owner,mview_name,query FROM all_mviews WHERE 1=0",cancel);
}

void verifyGoldenDbMaterializedView(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.database.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(driver,node))
        design::fail("请选择 GoldenDB 用户物化视图。");
    const auto found = db.executeBound("SELECT owner,mview_name FROM all_mviews WHERE owner=? AND mview_name=?",
                                       {node.database,node.object},{2,8192,2048},cancel);
    if (!complete(found,cancel) || found.rows.size()!=1 ||
        found.rows.front().value(0).toString()!=node.database || found.rows.front().value(1).toString()!=node.object)
        design::fail("无法确认 GoldenDB 物化视图，请刷新目录和检查权限后重试。");
}

bool goldenDbMaterializedViewRefreshAvailable(Database& db, const Cancellation& cancel) {
    try {
        const auto capability = db.execute("SELECT procedure_name FROM all_procedures "
            "WHERE owner='SYS' AND object_name='DBMS_MVIEW' AND procedure_name='REFRESH'",
            {8,8192,1024},cancel);
        return complete(capability,cancel) && !capability.rows.isEmpty();
    } catch (const std::exception&) {
        if (cancel->load()) throw;
        return false;
    }
}

bool goldenDbTablespacesAvailable(Database& db, const Cancellation& cancel) {
    return goldenDbCatalogAvailable(db,"SELECT tablespace_name,contents,status FROM dba_tablespaces WHERE 1=0",cancel) ||
           goldenDbCatalogAvailable(db,"SELECT tablespace_name,contents,status FROM user_tablespaces WHERE 1=0",cancel) ||
           goldenDbCatalogAvailable(db,"SELECT tablespace_name FROM information_schema.FILES WHERE 1=0",cancel);
}

std::optional<bool> goldenDbTriggerState(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.database.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(driver,node))
        return {};
    try {
        const auto found = db.executeBound("SELECT owner,trigger_name,status FROM all_triggers "
            "WHERE owner=? AND trigger_name=?",{node.database,node.object},{2,8192,2048},cancel);
        if (!complete(found,cancel) || found.rows.size()!=1) return {};
        const auto& row = found.rows.front();
        if (row.value(0).toString()!=node.database || row.value(1).toString()!=node.object) return {};
        const auto status = row.value(2).toString();
        if (status=="ENABLED" || status=="DISABLED") return status=="ENABLED";
    } catch (const std::exception&) {
        if (cancel->load()) throw;
    }
    return {};
}

void readGoldenDbPlacement(Database& db, const ConnectionProfile& profile, TableDefinition& table,
                           const Cancellation& cancel) {
    const auto result = db.execute("SHOW CREATE TABLE " + tableQualifiedName(profile,table.node),
                                   {2,4*1024*1024,2*1024*1024,true},cancel);
    if (!complete(result,cancel) || result.rows.size() != 1)
        design::fail(result.error.isEmpty() ? QString("无法完整读取 GoldenDB 建表定义。") : result.error);
    table.rawSql = result.rows.front().value(1).toString();
    const auto tokens = design::tokens(table.rawSql,driver);
    if (tokens.size()<6 || !keyword(tokens.value(0),"CREATE") || !keyword(tokens.value(1),"TABLE"))
        design::fail("无法确认 GoldenDB 普通表及其分布定义。");
    int depth = 0;
    bool columns = false;
    bool placement = false;
    for (int i=2; i<tokens.size(); ++i) {
        const auto& token = tokens[i];
        if (token.text == "(") ++depth;
        if (token.text == ")" && --depth == 0) columns = true;
        if (!columns || depth || !keyword(token,"DISTRIBUTED") || !keyword(tokens.value(i+1),"BY"))
            continue;
        if (placement) design::fail("GoldenDB 路由定义存在多个分布子句。");
        placement = true;
        table.goldenDbPlacement = QString::fromUtf8(table.rawSql.toUtf8().mid(token.begin)).trimmed();
        QStringList fields, groups;
        if (!keyword(tokens.value(i+2),"HASH")) continue;
        const auto fieldsEnd = readNameList(tokens,i+3,fields);
        if (fieldsEnd < 0) continue;
        const auto groupsEnd = readNameList(tokens,fieldsEnd+1,groups);
        if (groupsEnd < 0) continue;
        table.goldenDbShardKeys = fields;
        table.goldenDbGroups = groups;
    }
    if (!columns || depth) design::fail("GoldenDB 表定义缺少完整字段表。");
}

QString goldenDbTableSuffix(const TableDefinition& table) {
    if (!table.goldenDbPlacement.isEmpty()) design::fail("请在 SQL 工作区创建原生分布定义。");
    if (table.goldenDbShardKeys.isEmpty() && table.goldenDbGroups.isEmpty()) return {};
    if (table.goldenDbShardKeys.size()!=1 || table.goldenDbGroups.isEmpty() || table.goldenDbGroups.size()>128)
        design::fail("哈希分布需要一个分表键和至少一个有效分片组。");
    static const QRegularExpression groupPattern("^[A-Za-z_][A-Za-z0-9_]{0,63}$");
    QSet<QString> unique;
    for (const auto& group : table.goldenDbGroups) {
        const auto folded = group.toCaseFolded();
        if (!groupPattern.match(group).hasMatch() || unique.contains(folded))
            design::fail("分片组请填写互不重复的 DBGroup 名称，多个名称用逗号分隔。");
        unique << folded;
    }
    return " DISTRIBUTED BY HASH(" + quoteIdentifier(table.goldenDbShardKeys.front(),driver) +
           ")(" + table.goldenDbGroups.join(", ") + ")";
}

void validateGoldenDbTableDesign(const TableDefinition& before, const TableDefinition& after) {
    if (before.exists) {
        if (before.goldenDbPlacement != after.goldenDbPlacement ||
            before.goldenDbShardKeys != after.goldenDbShardKeys || before.goldenDbGroups != after.goldenDbGroups)
            design::fail("不能通过表设计器迁移 GoldenDB 的分布方式或分片组。");
        if (!before.goldenDbPlacement.isEmpty() && before.goldenDbShardKeys.isEmpty() &&
            before.columns != after.columns)
            design::fail("此表采用高级分布方式，请通过原生 SQL 修改字段。");
    } else {
        goldenDbTableSuffix(after);
    }
    for (const auto& key : after.goldenDbShardKeys) {
        const auto field = std::find_if(after.columns.cbegin(),after.columns.cend(),
                                       [&](const TableColumn& column) { return column.name == key; });
        if (field == after.columns.cend() || !field->primaryKey || field->nullable)
            design::fail("GoldenDB 分表键必须保留在非空主键中。");
        if (before.exists) {
            const auto prior = std::find_if(before.columns.cbegin(),before.columns.cend(),
                                           [&](const TableColumn& column) { return column.name == key; });
            if (prior == before.columns.cend() || field->originalName != key ||
                prior->type != field->type || prior->collation != field->collation ||
                prior->attributes != field->attributes || prior->generatedExpression != field->generatedExpression)
                design::fail("请保留已有 GoldenDB 分表键的名称、类型和属性。");
        }
    }
}

void readGoldenDbIndexes(TableDefinition& table) {
    const auto tokens = design::tokens(table.rawSql,driver);
    int depth = 0;
    bool start = false;
    for (int i=0; i<tokens.size(); ++i) {
        const auto& token = tokens[i];
        if (token.text == "(") { ++depth; start = depth==1; continue; }
        if (token.text == ")") { if (--depth==0) break; continue; }
        if (depth != 1 || token.kind == sql::TokenKind::Comment) continue;
        if (token.text == ",") { start=true; continue; }
        if (!start) continue;
        start=false;
        int j=i;
        const bool global=keyword(tokens.value(j),"GLOBAL");
        if (global) ++j;
        if (keyword(tokens.value(j),"UNIQUE")) ++j;
        const bool carriesGlobal = global || keyword(tokens.value(j),"GLOBAL");
        if (!global && carriesGlobal) ++j;
        if (!carriesGlobal || !(keyword(tokens.value(j),"KEY") || keyword(tokens.value(j),"INDEX")) ||
            !identifier(tokens.value(j+1))) continue;
        const auto name=design::unquote(tokens[j+1].text);
        auto found = std::find_if(table.objects.begin(),table.objects.end(),[&](const TableObject& object) {
            return object.kind == TableObjectKind::Index && object.name == name;
        });
        if (found != table.objects.end()) {
            found->method = "GLOBAL";
            found->protectedReason = "全局索引请使用原生 SQL 管理，避免改变分布及原有索引选项。";
        }
    }
}

QString goldenDbTableIdentity(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    if (node.database.isEmpty() || node.object.isEmpty() || isSystemCatalogNode(driver,node)) return {};
    const auto identity = db.executeBound(
        "SELECT @@server_uuid,o.OBJECT_ID,o.DATA_OBJECT_ID FROM ALL_OBJECTS o "
        "JOIN information_schema.TABLES t ON BINARY t.TABLE_SCHEMA=BINARY o.OWNER "
        "AND BINARY t.TABLE_NAME=BINARY o.OBJECT_NAME "
        "WHERE BINARY o.OWNER=? AND BINARY o.OBJECT_NAME=? AND o.OBJECT_TYPE='TABLE' "
        "AND o.SUBOBJECT_NAME IS NULL AND t.TABLE_TYPE='BASE TABLE' "
        "AND NOT EXISTS (SELECT 1 FROM ALL_OBJECTS m WHERE BINARY m.OWNER=BINARY o.OWNER "
        "AND BINARY m.OBJECT_NAME=BINARY o.OBJECT_NAME AND m.OBJECT_TYPE='MATERIALIZED VIEW')",
        {node.database,node.object},{2,8192,1024},cancel);
    if (!complete(identity,cancel) || identity.rows.size()!=1) return {};
    const auto& row = identity.rows.front();
    bool objectIdValid=false, dataIdValid=false;
    const auto objectId = row.value(1).toULongLong(&objectIdValid);
    const auto dataId = row.value(2).toULongLong(&dataIdValid);
    const auto instance = row.value(0).toByteArray();
    if (instance.isEmpty() || !objectIdValid || !objectId || !dataIdValid || !dataId) return {};
    return QString::fromLatin1(QCryptographicHash::hash(instance + '\0' + QByteArray::number(objectId) + '\0' +
                                QByteArray::number(dataId),QCryptographicHash::Sha256).toHex());
}

} // namespace quesail
