#include "server_accounts_internal.hpp"
#include "navidog/vector_service.hpp"
#include <QJsonDocument>
#include <QRegularExpression>

namespace navidog::accounts {
QueryResult milvusAccountResult(Database& db, const QJsonObject& command, const Cancellation& cancel,
                                const QVector<QVariant>& parameters) {
    const auto result = db.executeBound(vectorServiceCommandText(command), parameters, {5001,4*1024*1024,16384}, cancel);
    if (result.executionUnknown) fail("Milvus 未能确认账号操作结果，请重新读取服务器状态。");
    if (result.cancelled || cancel->load()) fail("Milvus 账号操作已停止。");
    if (!result.error.isEmpty()) fail(parameters.isEmpty() ? result.error : QString("Milvus 拒绝密码操作。"));
    if (result.truncated || result.cellTruncated) fail("Milvus 账号目录已达到读取上限。");
    return result;
}

using E = AccountEngine;
using A = AccountAction;
using S = AccountScope;
using P = PrincipalKind;

namespace {

QString mongoDatabase(const ConnectionProfile &p) {
    return p.database.isEmpty() ? QString("admin") : p.database;
}

QString commandPassword(const ServerAccountChange &change, bool preview) {
    auto password=preview ? QString("[密码已隐藏]") : change.password;
    checkName(password,1024);
    return password;
}

QString mongoChange(const ConnectionProfile &p, const ServerAccountChange &change, bool preview) {
    const auto name=change.principal.name;
    const auto role=change.principal.kind==P::Role;
    switch (change.action) {
    case A::Create:
        if (role) return jsonCommand("createRole",name,{{"roles",QJsonArray{}},{"privileges",QJsonArray{}}});
        return jsonCommand("createUser",name,{{"roles",QJsonArray{}},{"pwd",commandPassword(change,preview)}});
    case A::Drop: return jsonCommand(role ? "dropRole" : "dropUser",name);
    case A::Password: return jsonCommand("updateUser",name,{{"pwd",commandPassword(change,preview)}});
    case A::Grant: case A::Revoke: {
        const auto grant=change.action==A::Grant;
        if (change.scope==S::Membership) {
            checkName(change.object);
            const auto database=change.extra.isEmpty() ? mongoDatabase(p) : change.extra;
            checkName(database,63);
            const auto verb=QString(grant ? "grantRolesTo" : "revokeRolesFrom")+(role ? "Role" : "User");
            return jsonCommand(verb,name,{{"roles",QJsonArray{QJsonObject{{"role",change.object},{"db",database}}}}});
        }
        if (change.scope==S::Relation) checkName(change.object,255);
        const QJsonObject resource{{"db",mongoDatabase(p)},{"collection",change.scope==S::Relation ? change.object : QString()}};
        const auto verb=grant ? "grantPrivilegesToRole" : "revokePrivilegesFromRole";
        return jsonCommand(verb,name,{{"privileges",QJsonArray{QJsonObject{{"resource",resource},
                                   {"actions",QJsonArray{change.privilege}}}}}});
    }
    default: fail("MongoDB 不支持该账号操作。");
    }
}

QString redisChange(const ServerAccountChange &change, bool preview) {
    const auto user=redisArg(change.principal.name);
    const auto set="ACL SETUSER "+user+" ";
    const auto password=[&] {
        return preview ? QString("\">[密码已隐藏]\"") : redisArg(">"+commandPassword(change,false));
    };
    switch (change.action) {
    case A::Create: return set+password();
    case A::Drop: return "ACL DELUSER "+user;
    case A::Password: return set+"resetpass "+password();
    case A::Enable: return set+"on";
    case A::Disable: return set+"off";
    case A::Grant: case A::Revoke: {
        const bool grant=change.action==A::Grant;
        if (change.scope==S::RedisCommand) {
            static const QRegularExpression command(R"(^@?[a-zA-Z][a-zA-Z0-9_.:-]*(?:\|[a-zA-Z0-9_.:-]+)?$)");
            if (change.object.size()>128 || !command.match(change.object).hasMatch())
                fail("请输入一个命令、命令类别（如 @read）或 command|subcommand。");
            return set+redisArg((grant ? "+" : "-")+change.object.toLower());
        }
        if (!grant)
            return set+(change.scope==S::RedisKeys ? "resetkeys" : "resetchannels");
        checkName(change.object,512);
        if (change.object.contains(' ') || change.object.contains('(') || change.object.contains(')'))
            fail("键或频道模式不能包含空格或括号。");
        return set+redisArg((change.scope==S::RedisKeys ? "~" : "&")+change.object);
    }
    default: fail("Redis ACL 不支持该账号操作。");
    }
}

QStringList jsonStrings(const QJsonArray &values) {
    QStringList out;
    for (const auto &value:values)
        out << value.toString();
    return out;
}
void appendRoles(ServerAccountDetails &out, const QJsonArray &roles, const QString &label) {
    for (const auto &value:roles) {
        const auto row=value.toObject();
        out.permissions << label+"  ·  "+row.value("db").toString()+"."+row.value("role").toString();
    }
}
void appendPrivileges(ServerAccountDetails &out, const QJsonArray &privileges, const QString &label) {
    for (const auto &value:privileges) {
        const auto row=value.toObject();
        const auto resource=QString::fromUtf8(QJsonDocument(row.value("resource").toObject()).toJson(QJsonDocument::Compact));
        out.permissions << label+"  ·  "+resource+"  ·  "+jsonStrings(row.value("actions").toArray()).join(", ");
    }
}

} // namespace

QString commandChange(const ConnectionProfile &p, const ServerAccountChange &change, bool preview) {
    checkName(change.principal.name);
    return accountEngine(p.driver)==E::Mongo ? mongoChange(p,change,preview) : redisChange(change,preview);
}

ServerAccountCatalog readCommandAccounts(Database &db, const ConnectionProfile &p, const Cancellation &cancel) {
    ServerAccountCatalog out;
    if (accountEngine(p.driver)==E::Redis) {
        const auto me=read(db,"ACL WHOAMI",cancel).rows.value(0).value(1).toString();
        for (const auto &row:read(db,"ACL USERS",cancel).rows) {
            const auto name=row.value(1).toString();
            out.principals << ServerPrincipal{name,{},P::User,{},name==me || name=="default"};
        }
        return out;
    }
    out.database=mongoDatabase(p);
    try {
        const auto users=mongoResponse(db,jsonCommand("usersInfo",1),cancel).value("users").toArray();
        if (users.size()>5000) fail("用户数超过 5000。");
        for (const auto &user:users) {
            const auto doc=user.toObject();
            out.principals << ServerPrincipal{doc.value("user").toString(),{},P::User,
                jsonStrings(doc.value("mechanisms").toArray()).join(", "),false};
        }
    } catch (const std::exception &error) {
        if (cancel->load()) throw;
        out.notice="用户目录 · "+QString::fromUtf8(error.what()).left(300);
    }
    try {
        const auto roles=mongoResponse(db,jsonCommand("rolesInfo",1,{{"showBuiltinRoles",true}}),cancel).value("roles").toArray();
        if (roles.size()>5000) fail("角色数超过 5000。");
        for (const auto &role:roles) {
            const auto doc=role.toObject();
            const bool fixed=doc.value("isBuiltin").toBool();
            const auto scope=p.driver==DatabaseKind::DocumentDb ? doc.value("db").toString() : QString();
            out.principals << ServerPrincipal{doc.value("role").toString(),scope,P::Role,fixed ? "内置角色" : "",fixed};
        }
    } catch (const std::exception &error) {
        if (cancel->load()) throw;
        if (!out.notice.isEmpty()) out.notice+="\n";
        out.notice+="角色目录 · "+QString::fromUtf8(error.what()).left(300);
    }
    return out;
}

ServerAccountDetails readCommandDetails(Database &db, const ConnectionProfile &p,
                                       const ServerPrincipal &principal, const Cancellation &cancel) {
    checkName(principal.name);
    ServerAccountDetails out;
    if (accountEngine(p.driver)==E::Redis) {
        const auto result=read(db,"ACL GETUSER "+redisArg(principal.name),cancel);
        QHash<int,QString> keys;
        for (const auto &row:result.rows) {
            const auto path=row.value(0).toString().split('/',Qt::SkipEmptyParts);
            const int group=path.value(0).toInt();
            const auto value=row.value(1).toString();
            if (path.size()==1 && group%2==1) {
                keys[group+1]=value;
                continue;
            }
            const auto key=keys.value(group);
            // The driver flattens RESP arrays. Only named non-credential fields
            // are allowed to reach the workspace, including on older Redis.
            if (QStringList{"flags","commands","keys","channels"}.contains(key) && !value.isEmpty())
                out.permissions << key+"  ·  "+value;
            if (key=="selectors" && value!="[]")
                out.notice="该账号还包含子选择器。此处显示顶层 ACL 规则。";
        }
        return out;
    }
    const auto isRole=principal.kind==P::Role;
    const auto database=p.driver==DatabaseKind::DocumentDb ? QString("admin") : mongoDatabase(p);
    const QJsonObject selector{{isRole ? "role" : "user",principal.name},{"db",database}};
    const auto result=mongoResponse(db,jsonCommand(isRole ? "rolesInfo" : "usersInfo",selector,{{"showPrivileges",true}}),cancel);
    const auto entries=result.value(isRole ? "roles" : "users").toArray();
    if (entries.isEmpty())
        fail("未找到账号或角色，请刷新列表。");
    const auto doc=entries.at(0).toObject();
    appendRoles(out,doc.value("roles").toArray(),"直接角色");
    if (isRole) appendPrivileges(out,doc.value("privileges").toArray(),"直接权限");
    appendPrivileges(out,doc.value("inheritedPrivileges").toArray(),"有效权限");
    return out;
}

} // namespace navidog::accounts
