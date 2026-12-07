#include "quesail/analytical_jdbc.hpp"
#include "quesail/database_tools.hpp"
#include "quesail/data_edit.hpp"
#include "table_design_internal.hpp"

#include <algorithm>
#include <QFileInfo>
#include <QSaveFile>

namespace quesail {
namespace {
constexpr auto kind=DatabaseKind::Phoenix;
using design::fail;

QueryResult read(Database& db,const QString& sql,const TaskContext& task,QueryLimits limits={10000,32*1024*1024,1024*1024},
                 const QVector<QVariant>& parameters={}) {
    if (task.cancel->load()) fail("Phoenix 读取已停止。");
    const auto result=db.executeDefinition(sql,limits,task.cancel,parameters);
    if (task.cancel->load() || result.cancelled) fail("Phoenix 读取已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Phoenix 结果超过完整读取上限。");
    return result;
}

QString quoted(const QString& name) {
    design::name(name);
    return quoteIdentifier(name,kind);
}

QString scopePredicate(const CatalogNode& node) {
    return node.schema.isEmpty()?QString("TABLE_SCHEM IS NULL"):"TABLE_SCHEM="+phoenixLiteral(node.schema);
}

void writeSql(QIODevice& output,QString sql) {
    sql=sql.trimmed();
    if (sql.isEmpty()) fail("Phoenix 对象没有可导出的定义。");
    if (!sql.endsWith(';')) sql+=';';
    const auto bytes=sql.toUtf8()+"\n\n";
    if (output.write(bytes)!=bytes.size()) fail(output.errorString());
}

bool isWord(const QVector<design::Token>& tokens,qsizetype at,const QString& word) {
    return tokens.value(at).kind==sql::TokenKind::Word &&
        tokens.value(at).text.compare(word,Qt::CaseInsensitive)==0;
}

QString readName(const QVector<design::Token>& tokens,qsizetype& at) {
    const auto token=tokens.value(at++);
    if (token.kind==sql::TokenKind::Identifier) return design::unquote(token.text);
    if (token.kind==sql::TokenKind::Word) return token.text.toUpper();
    fail("Phoenix 定义缺少受支持的限定名称。");
}

CatalogNode readTarget(const QVector<design::Token>& tokens,qsizetype& at,const CatalogNode& original) {
    auto target=original;
    target.schema.clear();
    target.name=target.object=readName(tokens,at);
    if (tokens.value(at).text==".") {
        target.schema=target.object;
        ++at;
        target.name=target.object=readName(tokens,at);
    }
    return target;
}

bool sameName(const CatalogNode& a,const CatalogNode& b) {
    return a.schema==b.schema && a.object==b.object;
}

QString replaceTarget(Database& db,const ConnectionProfile& profile,const CatalogNode& source,const CatalogNode& target,
                      const TaskContext& task,const CatalogNode& oldTable={},const CatalogNode& newTable={}) {
    auto ddl=phoenixNativeDdl(db,profile,source,task.cancel);
    const auto tokens=design::tokens(ddl,kind);
    const bool index=source.kind=="index";
    qsizetype first=index && isWord(tokens,1,"LOCAL")?3:2;
    if (isWord(tokens,first,"IF")) fail("Phoenix 源对象定义包含 IF NOT EXISTS，无法确认复制范围。");
    auto next=first;
    const auto found=readTarget(tokens,next,source);
    const auto nameEnd=next-1;
    if (found.object!=source.object || (!found.schema.isEmpty() && found.schema!=source.schema))
        fail("Phoenix 返回了其他对象的定义。");
    auto sourceBytes=ddl.toUtf8();
    if (index) {
        if (!isWord(tokens,next++,"ON")) fail("Phoenix 索引定义缺少目标表。");
        const auto tableStart=next;
        const auto table=readTarget(tokens,next,oldTable);
        if (table.object!=oldTable.object || (!table.schema.isEmpty() && table.schema!=oldTable.schema))
            fail("Phoenix 返回了其他表的索引定义。");
        sourceBytes.replace(tokens[tableStart].begin,tokens[next-1].end-tokens[tableStart].begin,
                            analyticalJdbcName(profile,newTable).toUtf8());
    }
    sourceBytes.replace(tokens[first].begin,tokens[nameEnd].end-tokens[first].begin,
                        (index?quoted(target.object):analyticalJdbcName(profile,target)).toUtf8());
    return QString::fromUtf8(sourceBytes);
}

QVector<CatalogNode> indexes(Database& db,const CatalogNode& table,const TaskContext& task) {
    const auto rows=read(db,"SELECT TABLE_SCHEM,TABLE_NAME FROM SYSTEM.CATALOG WHERE "+scopePredicate(table)+
        " AND DATA_TABLE_NAME=? AND TENANT_ID IS NULL AND TABLE_TYPE='i' "
        "AND COLUMN_NAME IS NULL AND COLUMN_FAMILY IS NULL ORDER BY TABLE_NAME",task,
        {10000,16*1024*1024,16384},{table.object}).rows;
    QVector<CatalogNode> result;
    for (const auto& row:rows) {
        auto node=table;
        node.kind="index";
        node.schema=row.value(0).toString();
        node.name=node.object=row.value(1).toString();
        if (node.object.isEmpty()) fail("Phoenix 索引目录缺少名称。");
        result<<node;
    }
    return result;
}

void requireAvailable(Database& db,const CatalogNode& target,const TaskContext& task) {
    const auto existing=read(db,"SELECT TABLE_TYPE FROM SYSTEM.CATALOG WHERE "+scopePredicate(target)+
        " AND TABLE_NAME=? AND TENANT_ID IS NULL AND COLUMN_NAME IS NULL AND COLUMN_FAMILY IS NULL",task,
        {2,8192,1024},{target.object});
    if (!existing.rows.isEmpty()) fail("Phoenix 目标对象已存在："+target.object);
}

QStringList names(const TableDefinition& table) {
    QStringList result;
    for (const auto& column:table.columns) result<<phoenixColumnName(column);
    return result;
}

QPair<CatalogNode,QString> viewDdl(Database& db,const ConnectionProfile& profile,const CatalogNode& view,const TaskContext& task) {
    const auto ddl=phoenixNativeDdl(db,profile,view,task.cancel);
    const auto tokens=design::tokens(ddl,kind);
    int depth=0;
    for (qsizetype i=2;i<tokens.size();++i) {
        if (tokens[i].text=="(") ++depth;
        else if (tokens[i].text==")") --depth;
        else if (depth==0 && isWord(tokens,i,"FROM")) {
            ++i;
            return {readTarget(tokens,i,view),ddl};
        }
    }
    return {{},ddl};
}
} // namespace

void preparePhoenixCopy(Database& db,const ConnectionProfile& profile,const CatalogNode& source,const CatalogNode& target,
                        const TaskContext& task,PhoenixCopySql& plan) {
    if (!phoenixGlobalSession(db,task.cancel) || isSystemCatalogNode(kind,source) || isSystemCatalogNode(kind,target))
        fail("请在 Phoenix 全局会话中复制用户表。");
    if (sameName(source,target)) fail("请输入不同的 Phoenix 目标表名。");
    requireAvailable(db,target,task);
    plan.create=replaceTarget(db,profile,source,target,task);
    for (const auto& index:indexes(db,source,task)) {
        auto newIndex=index;
        newIndex.object=target.object+"_"+index.object;
        requireAvailable(db,newIndex,task);
        plan.indexes<<replaceTarget(db,profile,index,newIndex,task,source,target);
    }
}

qint64 writePhoenixTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,QIODevice& output,
                         bool withData,int maximumRows,const TaskContext& task) {
    if (!phoenixGlobalSession(db,task.cancel) || isSystemCatalogNode(kind,node))
        fail("请在 Phoenix 全局会话中导出用户表。");
    writeSql(output,phoenixNativeDdl(db,profile,node,task.cancel));
    for (const auto& index:indexes(db,node,task)) writeSql(output,phoenixNativeDdl(db,profile,index,task.cancel));
    if (!withData) return 0;
    const auto definition=readTableDefinition(db,profile,node,task.cancel,false);
    const auto fields=names(definition);
    QStringList keys;
    for (const auto index:primaryKeyColumns(definition)) keys<<fields[index];
    if (keys.isEmpty() || fields.isEmpty())
        fail("无法确认 Phoenix 导出数据的完整行键和字段。");
    maximumRows=std::clamp(maximumRows,1,100000);
    const auto relation=analyticalJdbcName(profile,node);
    const auto result=read(db,"SELECT "+fields.join(", ")+" FROM "+relation+" ORDER BY "+keys.join(", ")+
        " LIMIT "+QString::number(maximumRows),task,{maximumRows,32*1024*1024,1024*1024});
    const auto prefix="UPSERT INTO "+relation+" ("+fields.join(", ")+") VALUES (";
    qint64 done=0;
    for (const auto& row:result.rows) {
        if (task.cancel->load()) fail("Phoenix 导出已停止。");
        if (row.size()!=definition.columns.size()) fail("Phoenix 返回的字段数与定义不一致。");
        QStringList values;
        for (qsizetype i=0;i<row.size();++i)
            values<<phoenixScalarSql(row[i],definition.columns[i].type);
        writeSql(output,prefix+values.join(", ")+")");
        if (task.report && ++done%100==0)
            task.report({done,result.rows.size(),TaskUnit::Rows,"正在写入 Phoenix 行脚本"});
    }
    return result.rows.size();
}

void writePhoenixSchema(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                        QIODevice& output,const TaskContext& task) {
    if (profile.driver!=kind || node.kind!="schema" || node.schema.isEmpty() ||
        isSystemCatalogNode(kind,node) || !phoenixGlobalSession(db,task.cancel))
        fail("请在 Phoenix 全局会话中选择用户 Schema。");
    writeSql(output,"CREATE SCHEMA "+quoted(node.schema));
    const auto objects=read(db,"SELECT TABLE_NAME,TABLE_TYPE FROM SYSTEM.CATALOG WHERE "+scopePredicate(node)+
        " AND TENANT_ID IS NULL AND COLUMN_NAME IS NULL AND COLUMN_FAMILY IS NULL ORDER BY TABLE_NAME",task);
    QMap<QString,QPair<CatalogNode,QString>> views;
    QStringList secondary;
    for (const auto& row:objects.rows) {
        auto object=node;
        object.name=object.object=row.value(0).toString();
        if (object.object.isEmpty()) continue;
        const auto type=row.value(1).toString();
        if (type=="u") {
            object.kind="table";
            writeSql(output,phoenixNativeDdl(db,profile,object,task.cancel));
        } else if (type=="v") {
            object.kind="view";
            views.insert(object.object,viewDdl(db,profile,object,task));
        } else if (type=="i") {
            object.kind="index";
            secondary<<phoenixNativeDdl(db,profile,object,task.cancel);
        } else
            fail("Phoenix 此类型需要专用导出："+object.object+" ("+type+")。");
    }
    while (!views.isEmpty()) {
        auto ready=views.cbegin();
        for (;ready!=views.cend();++ready) {
            const auto& parent=ready.value().first;
            if ((!parent.schema.isEmpty() && parent.schema!=node.schema) || !views.contains(parent.object))
                break;
        }
        if (ready==views.cend()) fail("Phoenix 视图依赖成环，无法确定恢复顺序。");
        const auto name=ready.key();
        writeSql(output,views.take(name).second);
    }
    for (const auto& definition:secondary) writeSql(output,definition);
}

QString exportPhoenixSchema(const ConnectionProfile& profile,const CatalogNode& node,
                            const QString& destination,const TaskContext& task) {
    try {
        if (profile.driver!=kind || profile.http.enabled) fail("请选择直连或 SSH 的 Phoenix 连接。");
        if (QFileInfo::exists(destination)) fail("Phoenix 转储目标已存在，请选择新文件名。");
        auto connection=profile;
        connection.advanced.initialSql.clear();
        const auto db=connectDatabase(connection);
        QSaveFile output(destination);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        writePhoenixSchema(*db,connection,node,output,task);
        if (task.cancel->load()) fail("Phoenix 导出已停止。");
        if (!output.commit()) fail(output.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
} // namespace quesail
