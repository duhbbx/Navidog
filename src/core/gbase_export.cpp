#include "navidog/analytical_jdbc.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/mysql_event_design.hpp"
#include "navidog/sql/compiler/compiler.hpp"
#include "navidog/source_design.hpp"
#include "navidog/tablespaces.hpp"
#include "table_design_internal.hpp"

#include <algorithm>
#include <QFileInfo>
#include <QRegularExpression>
#include <QSaveFile>

namespace navidog {
namespace {
constexpr auto kind=DatabaseKind::GBase8a;
using design::fail;

QString quoted(const QString& name) {
    design::name(name);
    return quoteIdentifier(name,kind);
}

QueryResult read(Database& db,const QString& sql,const TaskContext& task,int rows=10000) {
    if (task.cancel->load()) fail("GBase 8a 导出已停止。");
    const auto result=db.executeDefinition(sql,{rows,32*1024*1024,1024*1024},task.cancel);
    if (task.cancel->load() || result.cancelled) fail("GBase 8a 导出已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("GBase 8a 目录或定义超出完整读取上限。");
    return result;
}

int heading(const QueryResult& result,const QString& name) {
    for (int i=0;i<result.columns.size();++i)
        if (result.columns[i].compare(name,Qt::CaseInsensitive)==0) return i;
    return -1;
}

QString showCreate(Database& db,const QString& type,const QString& target,const TaskContext& task) {
    const auto result=read(db,"SHOW CREATE "+type+' '+target,task,2);
    const auto field=heading(result,"Create "+type);
    const auto sql=field<0?QString{}:result.rows.value(0).value(field).toString();
    if (result.rows.size()!=1 || sql.trimmed().isEmpty()) fail("无法完整读取 GBase 8a 定义："+target);
    return sql;
}

void write(QIODevice& output,const QByteArray& bytes) {
    if (output.write(bytes)!=bytes.size()) fail(output.errorString());
}

void writeSql(QIODevice& output,QString sql,bool compound=false) {
    sql=sql.trimmed();
    if (sql.isEmpty()) fail("GBase 8a 对象缺少定义。");
    if (sql.endsWith(';')) sql.chop(1);
    const auto bytes=sql.toUtf8();
    if (!compound) {
        write(output,bytes+";\n\n");
        return;
    }
    QByteArray delimiter="__NAVIDOG_GBASE_END__";
    while (bytes.contains(delimiter)) delimiter+='_';
    write(output,"DELIMITER "+delimiter+'\n'+bytes+'\n'+delimiter+"\nDELIMITER ;\n\n");
}

void tablespaces(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                 QIODevice& output,const TaskContext& task) {
    const auto result=loadTablespaces(db,profile,task.cancel);
    if (result.cancelled || task.cancel->load()) fail("GBase 8a 导出已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated) fail("GBase 8a 表空间目录超出完整读取上限。");
    auto generator=profile;
    generator.readOnly=false;
    auto folder=node;
    folder.kind="tablespaces";
    QString defaultSpace;
    for (const auto& space:result.nodes) {
        if (space.tableProperties.value("default").toBool()) defaultSpace=space.object;
        if (space.object=="sys_tablespace") continue;
        TablespaceRequest request;
        request.name=space.object;
        request.location=space.tableProperties.value("location").toString();
        writeSql(output,tablespaceSql(generator,folder,request));
    }
    if (defaultSpace.isEmpty()) fail("无法确认 GBase 8a 数据库的默认表空间。");
    if (defaultSpace!="sys_tablespace") {
        TablespaceRequest request;
        request.action=TablespaceAction::SetDatabaseDefault;
        request.name=defaultSpace;
        request.expectedDefault="sys_tablespace";
        writeSql(output,tablespaceSql(generator,node,request));
    }
}

void emitViews(QIODevice& output,const QString& database,QMap<QString,QString> views,const TaskContext& task) {
    QMap<QString,QSet<QString>> dependencies;
    using namespace sql::compiler;
    for (auto it=views.cbegin();it!=views.cend();++it) {
        const auto tokens=design::tokens(it.value(),kind);
        const auto first=std::find_if(tokens.cbegin(),tokens.cend(),[](const auto& token) {
            return token.kind==sql::TokenKind::Word && token.text.compare("VIEW",Qt::CaseInsensitive)==0;
        });
        const auto select=std::find_if(first,tokens.cend(),[](const auto& token) {
            return token.kind==sql::TokenKind::Word && token.text.compare("AS",Qt::CaseInsensitive)==0;
        });
        if (select==tokens.cend()) fail("无法确认 GBase 8a 视图定义："+it.key());
        LanguageOptions options;
        options.extension=SqlExtension::GBase8a;
        options.shouldStop=[cancel=task.cancel] {return cancel->load();};
        const auto query=design::slice(it.value(),select->end,it.value().toUtf8().size());
        const auto plan=compile(Dialect::MySQL,query.toStdString(),options);
        if (!plan->syntaxValid || plan->model.roots.empty()) fail("无法核对 GBase 8a 视图依赖："+it.key());
        auto& required=dependencies[it.key()];
        for (const auto& scope:plan->model)
            for (const auto& relation:scope.tables) {
                if (relation.name.empty() || relation.query || relation.pseudo) continue;
                if (relation.name.size()>1 && QString::fromStdString(relation.name[relation.name.size()-2])!=database)
                    continue;
                const auto name=QString::fromStdString(relation.name.back());
                if (views.contains(name)) required.insert(name);
            }
    }
    while (!views.isEmpty()) {
        if (task.cancel->load()) fail("GBase 8a 导出已停止。");
        auto ready=views.cbegin();
        for (;ready!=views.cend();++ready) {
            const auto& required=dependencies[ready.key()];
            if (std::none_of(required.cbegin(),required.cend(),[&](const auto& name) {return views.contains(name);}))
                break;
        }
        if (ready==views.cend()) fail("GBase 8a 视图存在循环依赖。");
        const auto name=ready.key();
        writeSql(output,views.take(name));
    }
}

void emitRoutines(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                  const QString& type,QIODevice& output,const TaskContext& task) {
    const auto catalogue=read(db,"SHOW "+type+" STATUS",task);
    const auto database=heading(catalogue,"Db");
    const auto name=heading(catalogue,"Name");
    const auto virtualCluster=heading(catalogue,"Vc");
    const auto active=gbaseSessionVirtualCluster(db,task.cancel);
    if (database<0 || name<0 || (!active.isEmpty() && virtualCluster<0))
        fail("GBase 8a 例程目录缺少名称、数据库或虚拟集群。");
    QSet<QString> exported;
    for (const auto& row:catalogue.rows) {
        if (row.value(database).toString()!=node.database ||
            (!active.isEmpty() && row.value(virtualCluster).toString()!=active)) continue;
        auto routine=node;
        routine.kind=type.toLower();
        routine.name=routine.object=row.value(name).toString();
        if (exported.contains(routine.object)) fail("GBase 8a 例程目录包含跨虚拟集群同名对象："+routine.object);
        exported.insert(routine.object);
        const auto source=readSourceDefinition(db,profile,routine,task.cancel);
        if (!source.exists || source.sql.trimmed().isEmpty()) fail("无法读取 GBase 8a 例程："+routine.object);
        if (!QRegularExpression(R"(^[A-Za-z0-9_, ]{0,1024}$)").match(source.sqlMode).hasMatch())
            fail("GBase 8a 例程的 SQL 模式不可恢复："+routine.object);
        writeSql(output,"SET SESSION sql_mode='"+source.sqlMode+"'");
        writeSql(output,source.sql,true);
        writeSql(output,"SET SESSION sql_mode=@navidog_sql_mode");
    }
}

void emitEvents(Database& db,const ConnectionProfile& profile,QIODevice& output,const TaskContext& task) {
    const auto catalogue=read(db,"SHOW EVENTS",task);
    auto name=heading(catalogue,"Name");
    if (name<0) name=heading(catalogue,"EVENT_NAME");
    if (name<0) fail("GBase 8a 事件目录缺少名称。");
    for (const auto& row:catalogue.rows) {
        const auto source=readMysqlEvent(db,profile,row.value(name).toString(),task.cancel);
        const auto statements=gbaseEventRestoreSql(source);
        for (qsizetype i=0;i<statements.size();++i)
            writeSql(output,statements[i],i==statements.size()-1);
        writeSql(output,"SET SESSION sql_mode=@navidog_sql_mode");
        writeSql(output,"SET SESSION time_zone=@navidog_time_zone");
    }
}
} // namespace

void writeGbaseStructure(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                         QIODevice& output,const TaskContext& task) {
    if (profile.driver!=kind || node.kind!="database" || isSystemCatalogNode(kind,node))
        fail("请选择 GBase 8a 用户数据库。");
    const auto database=quoted(node.database);
    const auto selected=read(db,"SELECT DATABASE()",task,1);
    if (selected.rows.value(0).value(0).toString()!=node.database) fail("GBase 8a 会话未打开目标数据库。");

    write(output,"-- GBase 8a database structure. Restore into an empty database using the original name.\n"
                 "-- User-defined tablespaces use server-local paths. Review them before running the script.\n"
                 "-- Scheduled events are restored disabled. Review their schedule before enabling them.\n\n");
    const auto mode=read(db,"SELECT @@SESSION.sql_mode",task,1).rows.value(0).value(0).toString();
    if (!QRegularExpression(R"(^[A-Za-z0-9_, ]{0,1024}$)").match(mode).hasMatch())
        fail("无法恢复 GBase 8a 数据库的 SQL 模式。");
    writeSql(output,"SET @navidog_original_sql_mode=@@SESSION.sql_mode");
    writeSql(output,"SET @navidog_time_zone=@@SESSION.time_zone");
    writeSql(output,"SET @navidog_sql_mode='"+mode+"'");
    writeSql(output,"SET SESSION sql_mode=@navidog_sql_mode");
    writeSql(output,showCreate(db,"DATABASE",database,task));
    writeSql(output,"USE "+database);
    tablespaces(db,profile,node,output,task);

    const auto inventory=read(db,"SHOW FULL TABLES FROM "+database,task);
    QMap<QString,QString> views;
    int completed=0;
    for (const auto& row:inventory.rows) {
        const auto name=row.value(0).toString();
        const auto type=row.value(1).toString().toUpper();
        const auto target=database+'.'+quoted(name);
        if (type=="VIEW") views.insert(name,showCreate(db,"VIEW",target,task));
        else if (type=="BASE TABLE") writeSql(output,showCreate(db,"TABLE",target,task));
        else fail("GBase 8a 结构导出无法确认对象类型："+name+" ("+type+")。");
        if (task.report) task.report({++completed,inventory.rows.size(),TaskUnit::Items,"正在读取 GBase 8a 对象"});
    }
    emitRoutines(db,profile,node,"FUNCTION",output,task);
    emitViews(output,node.database,std::move(views),task);
    emitRoutines(db,profile,node,"PROCEDURE",output,task);
    emitEvents(db,profile,output,task);
    writeSql(output,"SET SESSION sql_mode=@navidog_original_sql_mode");
}

QString exportGbaseStructure(const ConnectionProfile& profile,const CatalogNode& node,
                             const QString& destination,const TaskContext& task) {
    try {
        if (profile.driver!=kind || profile.http.enabled) fail("请选择 GBase 8a 直连或 SSH 连接。");
        if (QFileInfo::exists(destination)) fail("转储目标已存在，请选择新文件名。");
        auto connection=scopeDatabase(profile,node);
        connection.advanced.initialSql.clear();
        const auto db=connectDatabase(connection);
        QSaveFile output(destination);
        if (!output.open(QIODevice::WriteOnly)) fail(output.errorString());
        writeGbaseStructure(*db,connection,node,output,task);
        if (task.cancel->load()) fail("GBase 8a 导出已停止。");
        if (!output.commit()) fail(output.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
} // namespace navidog
