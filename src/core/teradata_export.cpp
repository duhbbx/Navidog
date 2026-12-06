#include "navidog/analytical_jdbc.hpp"
#include "teradata_source.hpp"
#include "table_design_internal.hpp"

#include <QSaveFile>

namespace navidog {
namespace {
constexpr auto kind=DatabaseKind::Teradata;
using design::fail;

QueryResult read(Database& db,const QString& statement,const Cancellation& cancel,
                 const QVector<QVariant>& args={}) {
    const auto result=db.executeDefinition(statement,{10000,32*1024*1024,8*1024*1024},cancel,args);
    if (result.cancelled || cancel->load()) fail("Teradata 导出已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("Teradata 目录或定义超过导出读取上限。");
    return result;
}

QString quoted(const QString& name) {
    design::name(name);
    return quoteIdentifier(name,kind);
}

QString ddlText(const QueryResult& part) {
    if (!part.error.isEmpty()) fail(part.error);
    if (part.truncated || part.cellTruncated || part.cancelled) fail("Teradata DDL 读取不完整。");
    QString text;
    for (const auto& row:part.rows) text+=row.value(0).toString();
    return text.trimmed();
}

void writeStatement(QIODevice& file,QString ddl) {
    ddl=ddl.trimmed();
    if (ddl.isEmpty()) fail("未读取到完整的 Teradata 定义。");
    if (!ddl.endsWith(';')) ddl+=';';
    const auto bytes=ddl.toUtf8()+"\n\n";
    if (file.write(bytes)!=bytes.size()) fail(file.errorString());
}

struct Object {
    QString name;
    QString show;
    QSet<QString> dependencies;
    QString statement;
};

void writeOrdered(QIODevice& file,const QMap<QString,Object>& objects,const Cancellation& cancel) {
    enum class State { Unseen, Visiting, Written };
    QHash<QString,State> state;
    const auto visit=[&](const auto& self,const QString& key)->void {
        if (cancel->load()) fail("Teradata 导出已停止。");
        if (state.value(key)==State::Written) return;
        if (state.value(key)==State::Visiting) fail("Teradata 导出发现循环依赖："+objects.value(key).name);
        state[key]=State::Visiting;
        const auto& item=objects.find(key).value();
        auto dependencies=item.dependencies.values();
        dependencies.sort();
        for (const auto& dependency:dependencies) {
            if (!objects.contains(dependency)) fail("目录未返回所需对象："+dependency);
            if (dependency!=key) self(self,dependency);
        }
        writeStatement(file,item.statement);
        state[key]=State::Written;
    };
    for (auto it=objects.cbegin();it!=objects.cend();++it) visit(visit,it.key());
}

void readViewDependencies(Database& db,const QString& database,const QString& scope,
                          QMap<QString,Object>& views,const Cancellation& cancel) {
    for (auto it=views.begin();it!=views.end();++it) {
        const auto result=read(db,"SHOW QUALIFIED SELECT * FROM "+scope+"."+quoted(it->name),cancel);
        QStringList ddls{ddlText(result)};
        for (const auto& part:result.moreResults) ddls<<ddlText(part);
        bool foundView=false;
        for (const auto& ddl:ddls) {
            const auto source=ddl.toStdString();
            for (const auto& statement:sql::splitStatements(source,sql::Dialect::Teradata)) {
                const auto tokens=design::tokens(QString::fromStdString(source.substr(statement.begin,statement.end-statement.begin)),kind);
                int first=0;
                while (tokens.value(first).kind==sql::TokenKind::Comment && first<tokens.size()) ++first;
                if (tokens.value(first+1).text.compare("VIEW",Qt::CaseInsensitive)!=0) continue;
                const auto qualifier=design::unquote(tokens.value(first+2).text);
                if (tokens.value(first+3).text!="." || qualifier.compare(database,Qt::CaseInsensitive)!=0)
                    continue;
                const auto key=design::unquote(tokens.value(first+4).text).toCaseFolded();
                if (key==it.key()) foundView=true;
                else it->dependencies.insert(key);
            }
        }
        if (!foundView) fail("无法确认 Teradata 视图依赖："+it->name);
    }
}

void loadDefinitions(Database& db,const QString& scope,QMap<QString,Object>& objects,const Cancellation& cancel) {
    for (auto& object:objects) {
        const auto result=read(db,"SHOW "+object.show+" "+scope+"."+quoted(object.name),cancel);
        if (!result.moreResults.isEmpty()) fail("对象返回了多组 DDL，无法确认完整定义："+object.name);
        object.statement=ddlText(result);
    }
}
}

void writeTeradataStructure(Database& db,const CatalogNode& node,QIODevice& file,const TaskContext& task) {
    if (node.kind!="database" || isSystemCatalogNode(kind,node)) fail("请选择 Teradata 用户数据库。");
    const auto scope=quoted(node.database);
    const auto definitions=read(db,"SELECT DBKind,OwnerName,PermSpace,SpoolSpace,TempSpace "
        "FROM DBC.DatabasesVX WHERE DatabaseName=?",task.cancel,{node.database});
    if (definitions.rows.size()!=1) fail("无法确认 Teradata 数据库身份和空间配置。");
    const auto& database=definitions.rows.front();
    if (database.value(0).toString()=="D") {
        const auto size=[&](int field) {
            bool valid=false;
            const auto value=database.value(field).toLongLong(&valid);
            if (!valid || value<0) fail("无法读取完整的 Teradata 数据库空间配置。");
            return QString::number(value)+" BYTES";
        };
        writeStatement(file,"CREATE DATABASE "+scope+" FROM "+quoted(database.value(1).toString())+
            " AS PERMANENT = "+size(2)+", SPOOL = "+size(3)+", TEMPORARY = "+size(4));
    } else if (database.value(0).toString()!="U") fail("此 Teradata 数据库类型不支持结构导出。");
    writeStatement(file,"DATABASE "+scope);

    QMap<QString,Object> tables,views,other;
    const auto catalog=read(db,"SELECT TableName,TableKind FROM DBC.TablesVX WHERE DatabaseName=? ORDER BY 1,2",
        task.cancel,{node.database});
    for (const auto& row:catalog.rows) {
        const auto name=row.value(0).toString();
        const auto code=row.value(1).toString();
        const auto key=name.toCaseFolded();
        if (code=="T" || code=="O" || code=="Q") tables[key]={name,"TABLE",{},{}};
        else if (code=="V") views[key]={name,"VIEW",{},{}};
        else if (code=="M") other["1"+key]={name,"MACRO",{},{}};
        else if (code=="I" || code=="N") other["2"+key]={name,code=="I"?"JOIN INDEX":"HASH INDEX",{},{}};
        else if (!QStringList{"F","G","P"}.contains(code))
            fail("Teradata 目录包含需要专用迁移的对象："+name+" ("+code+")。");
    }
    const auto functions=read(db,"SELECT FunctionName,SpecificName,ExternalName,FunctionType "
        "FROM DBC.FunctionsVX WHERE DatabaseName=? ORDER BY 1,2",task.cancel,{node.database});
    for (const auto& row:functions.rows) {
        if (row.value(2).toString().trimmed()!="SQLUDF" || row.value(3).toString()!="F")
            fail("Teradata 函数需要专用迁移："+row.value(0).toString());
        auto function=node;
        function.kind="function";
        function.name=function.object=row.value(0).toString();
        function.key=row.value(1).toString();
        writeStatement(file,readTeradataSource(db,function,task.cancel).sql);
    }
    for (const auto& row:read(db,"SELECT DISTINCT ChildTable,ParentTable FROM DBC.All_RI_ParentsVX "
         "WHERE ChildDB=? AND ParentDB=?",task.cancel,{node.database,node.database}).rows) {
        const auto child=row.value(0).toString().toCaseFolded();
        const auto parent=row.value(1).toString().toCaseFolded();
        if (!tables.contains(child) || !tables.contains(parent)) fail("Teradata 外键依赖的可见目录不完整。");
        tables[child].dependencies.insert(parent);
    }
    loadDefinitions(db,scope,tables,task.cancel);
    writeOrdered(file,tables,task.cancel);

    loadDefinitions(db,scope,views,task.cancel);
    readViewDependencies(db,node.database,scope,views,task.cancel);
    writeOrdered(file,views,task.cancel);

    auto folder=node;
    folder.object.clear();
    folder.kind="procedures";
    for (const auto& procedure:loadTeradataSources(db,folder,task.cancel).nodes)
        writeStatement(file,readTeradataSource(db,procedure,task.cancel).sql);
    loadDefinitions(db,scope,other,task.cancel);
    writeOrdered(file,other,task.cancel);
    folder.kind="triggers";
    for (const auto& trigger:loadTeradataSources(db,folder,task.cancel).nodes)
        writeStatement(file,readTeradataSource(db,trigger,task.cancel).sql);
}

QString exportTeradataStructure(const ConnectionProfile& profile,const CatalogNode& node,const QString& destination,const TaskContext& task) {
    try {
        if (profile.driver!=kind) fail("请选择 Teradata 连接。");
        auto connection=profile;
        connection.advanced.initialSql.clear();
        connection.database=node.database;
        const auto db=connectDatabase(connection);
        QSaveFile file(destination);
        if (!file.open(QIODevice::WriteOnly)) fail(file.errorString());
        writeTeradataStructure(*db,node,file,task);
        if (task.cancel->load()) fail("Teradata 导出已停止。");
        if (!file.commit()) fail(file.errorString());
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
