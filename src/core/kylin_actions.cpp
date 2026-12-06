#include "navidog/kylin_catalog.hpp"
#include "navidog/sql.hpp"
#include <QJsonArray>
#include <QRegularExpression>
#include <stdexcept>

namespace navidog {
namespace {
using A=KylinAction;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString name(QString value) {
    value=value.trimmed();
    if (value.isEmpty() || value.size()>255 || value.contains(QRegularExpression("[\\x00-\\x1f\\x7f]")))
        fail("请选择有效的 Kylin 对象名称。");
    return value;
}

QJsonArray values(const QStringList& items) {
    QJsonArray result;
    for (const auto& item:items) result<<name(item);
    return result;
}

QString selectText(QString sql) {
    sql=sql.trimmed();
    if (sql.size()>1024*1024 || sql.contains(QChar(0))) fail("Kylin 逻辑视图的查询过长或无效。");
    const auto bytes=sql.toUtf8();
    const std::string_view text(bytes.constData(),bytes.size());
    const auto dialect=sql::Dialect::SparkSql;
    const auto statements=sql::splitStatements(text,dialect);
    const auto tokens=sql::lex(text,dialect).tokens;
    if (statements.size()!=1 || tokens.empty()) fail("请输入一条完整的 SELECT 查询。");
    auto start=tokens.begin();
    while (start!=tokens.end() && start->kind==sql::TokenKind::Comment) ++start;
    if (start==tokens.end() || start->kind!=sql::TokenKind::Word) fail("请输入一条完整的 SELECT 查询。");
    const auto keyword=QString::fromUtf8(bytes.constData()+start->begin,int(start->end-start->begin)).toUpper();
    if (keyword!="SELECT" && keyword!="WITH") fail("逻辑视图需要 SELECT 或 WITH 查询。");
    if (sql.endsWith(';')) sql.chop(1);
    return sql.trimmed();
}
}

QString kylinActionName(A action) {
    switch (action) {
    case A::CreateProject: return "新建项目";
    case A::DeleteProject: return "删除项目";
    case A::LoadSource: return "加载来源表";
    case A::ReloadSource: return "重新加载来源表";
    case A::UnloadSource: return "卸载来源表";
    case A::SampleSource: return "提交采样任务";
    case A::CreateView: return "新建逻辑视图";
    case A::ReplaceView: return "替换逻辑视图";
    case A::DropView: return "删除逻辑视图";
    case A::CreateInternal: return "创建内部表";
    case A::EditInternal: return "编辑内部表";
    case A::LoadInternal: return "加载内部表数据";
    case A::TruncateInternal: return "清空内部表";
    case A::DropInternal: return "删除内部表";
    case A::AddProjectAccess: return "授予项目权限";
    case A::EditProjectAccess: return "修改项目权限";
    case A::RevokeProjectAccess: return "撤销项目权限";
    case A::CreateUser: return "新建用户";
    case A::UpdateUser: return "修改用户";
    case A::DeleteUser: return "删除用户";
    case A::CreateGroup: return "新建用户组";
    case A::DeleteGroup: return "删除用户组";
    case A::InspectTableAccess: return "查看表权限";
    case A::SetTableAccess: return "设置表访问权限";
    case A::InspectInternalPartitions: return "查看内部表分区";
    }
    return {};
}

KylinApiRequest kylinActionRequest(const ConnectionProfile& profile,const KylinTask& task) {
    const auto endpoint=kylinEndpoint(profile);
    const auto project=name(task.node.database.isEmpty() ? endpoint.project : task.node.database);
    const QList<QPair<QString,QString>> scope{{"project",project}};
    const auto object=[&] { return name(task.node.object.isEmpty() ? task.name : task.node.object); };
    const auto schema=[&] { return name(task.node.schema); };
    const auto relation=[&] { return schema()+'.'+object(); };
    switch (task.action) {
    case A::CreateProject: {
        const auto target=scopeKylinProject(profile,name(task.name)).database;
        return kylinApiRequest("POST",{"projects"},{},{{"name",target},{"description",task.value.trimmed()},
            {"maintain_model_type","MANUAL_MAINTAIN"}});
    }
    case A::DeleteProject:
        return kylinApiRequest("DELETE",{"projects",project});
    case A::LoadSource:
        return kylinApiRequest("POST",{"tables"},{},{{"project",project},{"need_sampling",false},
            {"tables",QJsonArray{relation()}}});
    case A::ReloadSource:
        return kylinApiRequest("POST",{"tables","reload"},{},{{"project",project},{"table",relation()},
            {"need_sampling",false},{"need_building",false}});
    case A::UnloadSource: {
        auto query=scope;
        if (task.cascade) query<<qMakePair(QString("cascade"),QString("true"));
        return kylinApiRequest("DELETE",{"tables",schema(),object()},query);
    }
    case A::SampleSource:
        if (task.rows<10000 || task.rows>20000000) fail("采样行数应介于 10000 与 20000000。");
        return kylinApiRequest("POST",{"tables","sampling_jobs"},{},{{"project",project},
            {"qualified_table_name",relation()},{"rows",task.rows},{"priority",3}});
    case A::CreateInternal:
    case A::EditInternal: {
        if (!QStringList{"PARQUET","GLUTEN"}.contains(task.value))
            fail("请选择 Kylin 支持的内部表存储格式。");
        const QJsonObject body{{"partition_cols",values(task.partitionColumns)},
            {"date_partition_format",task.dateFormat.trimmed()},{"tbl_properties",QJsonObject{}},
            {"storage_type",name(task.value)}};
        return kylinApiRequest(task.action==A::CreateInternal ? "POST" : "PUT",
            {"internal_tables",schema(),object()},scope,body);
    }
    case A::LoadInternal:
        return kylinApiRequest("POST",{"internal_tables",project,schema(),object()},{},
            {{"incremental",false},{"refresh",false}});
    case A::TruncateInternal:
        return kylinApiRequest("DELETE",{"internal_tables","truncate_internal_table"},
            {{"project",project},{"database",schema()},{"table",object()}});
    case A::InspectInternalPartitions:
        return kylinApiRequest("GET",{"internal_tables",schema(),object()},
            {{"project",project},{"page_offset","0"},{"page_size","100"}});
    case A::DropInternal:
        return kylinApiRequest("DELETE",{"internal_tables",schema(),object()},scope);
    case A::CreateView:
    case A::ReplaceView:
    case A::DropView: {
        const bool drop=task.action==A::DropView;
        const bool replace=task.action==A::ReplaceView;
        const auto identifier=quoteIdentifier(object(),DatabaseKind::SparkSql);
        const auto ddl=drop ? "DROP LOGICAL VIEW "+quoteIdentifier(schema(),DatabaseKind::SparkSql)+'.'+identifier
            : (replace ? QString("REPLACE LOGICAL VIEW ") : QString("CREATE LOGICAL VIEW "))+identifier+" AS "+selectText(task.sql);
        return kylinApiRequest("POST",{"logical_view","ddl"},{},{{"project",project},{"sql",ddl},
            {"restrict",replace ? "replaceLogicalView" : "logic"}});
    }
    case A::AddProjectAccess:
    case A::EditProjectAccess:
    case A::RevokeProjectAccess: {
        const auto sid=name(task.name);
        const auto type=task.group ? "group" : "user";
        if (task.action==A::RevokeProjectAccess)
            return kylinApiRequest("DELETE",{"access","project"},{{"project",project},{"type",type},{"name",sid}});
        const auto level=task.value.trimmed().toUpper();
        if (!QStringList{"ADMINISTRATION","MANAGEMENT","OPERATION","READ"}.contains(level))
            fail("请选择有效的 Kylin 项目权限。");
        QJsonObject body{{"project",project},{"type",type},{"permission",level}};
        if (task.action==A::AddProjectAccess) body["names"]=QJsonArray{sid};
        else body["name"]=sid;
        return kylinApiRequest(task.action==A::AddProjectAccess ? "POST" : "PUT",{"access","project"},{},body);
    }
    case A::CreateUser:
    case A::UpdateUser: {
        QJsonObject body{{"username",object()},{"disabled",!task.enabled},{"authorities",values(task.members)}};
        if (task.action==A::CreateUser) {
            if (task.password.isEmpty()) fail("请输入新用户密码。");
            body["password"]=task.password;
        }
        return kylinApiRequest(task.action==A::CreateUser ? "POST" : "PUT",{"user"},{},body);
    }
    case A::DeleteUser:
        return kylinApiRequest("DELETE",{"user",object()});
    case A::InspectTableAccess:
    case A::SetTableAccess: {
        const auto type=task.group ? "Group" : "User";
        auto request=kylinApiRequest(task.action==A::InspectTableAccess ? "GET" : "PUT",
            {"acl","sid",type,name(task.name)},scope);
        if (task.action==A::SetTableAccess) {
            QJsonObject relation{{"table_name",object()},{"authorized",task.enabled}};
            request.body=QJsonArray{QJsonObject{{"database_name",schema()},{"tables",QJsonArray{relation}}}};
        }
        return request;
    }
    case A::CreateGroup:
    case A::DeleteGroup:
        return kylinApiRequest(task.action==A::CreateGroup ? "POST" : "DELETE",{"user_group",object()});
    }
    fail("Kylin 操作无效。");
}
}
