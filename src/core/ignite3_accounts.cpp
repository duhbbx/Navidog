#include "ignite3_accounts.hpp"
#include "server_accounts_internal.hpp"
#include "quesail/ssh_tunnel.hpp"
#include "../drivers/http_json.hpp"
#include <QHostAddress>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <algorithm>
#include <tuple>

namespace quesail {
namespace {
using A=AccountAction;
using accounts::fail;
const QByteArray configuration="/management/v1/configuration/cluster/";
const QByteArray providersPath=configuration+"ignite.security.authentication.providers";
const QByteArray enabledPath=configuration+"ignite.security.enabled";

QString entryName(const QJsonObject& object,const QString& key) {
    const auto value=object.value(key).toString();
    if (value.isEmpty() || value.toUtf8().size()>256 || value.contains(QChar::Null) ||
        std::any_of(value.cbegin(),value.cend(),[](QChar c) { return c.category()==QChar::Other_Control; }))
        fail("Ignite 3 认证目录返回无效名称。");
    return value;
}

class Ignite3Accounts final:public Database {
public:
    Ignite3Accounts(ConnectionProfile profile,std::unique_ptr<SshTunnel> tunnel)
        : profile_(std::move(profile)),tunnel_(std::move(tunnel)),transport_(profile_) {}

    QueryResult execute(const QString&,QueryLimits,const Cancellation&) override {
        fail("Ignite 3 管理端点只提供账号配置操作。");
    }

    QueryResult executeBound(const QString& text,const QVector<QVariant>& parameters,
                             QueryLimits,const Cancellation& cancel) override {
        const auto command=QJsonDocument::fromJson(text.toUtf8()).object();
        const auto op=command.value("operation").toString();
        if (op=="ignite3Accounts") {
            if (!parameters.isEmpty()) fail("Ignite 3 账号读取参数无效。");
            const auto registered=catalog(cancel);
            QueryResult result;
            result.columns=QStringList{"provider","username"};
            for (const auto& provider:registered.providers) result.rows<<QVector<QVariant>{provider,QVariant{}};
            for (const auto& user:registered.principals) result.rows<<QVector<QVariant>{user.host,user.name};
            return result;
        }
        if (op!="ignite3AccountChange" || profile_.readOnly)
            fail("Ignite 3 账号更新需要可写的管理端点。");
        const auto action=command.value("action").toString();
        ServerAccountChange change;
        if (action=="create") change.action=A::Create;
        else if (action=="password") change.action=A::Password;
        else if (action=="drop") change.action=A::Drop;
        else fail("Ignite 3 账号操作无效。");
        change.principal.name=command.value("username").toString();
        change.principal.host=command.value("provider").toString();
        if (parameters.size()!=(change.action==A::Drop?0:1))
            fail("Ignite 3 账号更新参数不完整。");
        if (!parameters.isEmpty()) change.password=parameters.front().toString();
        const auto current=catalog(cancel);
        if (change.principal.name.compare(profile_.user,Qt::CaseInsensitive)==0)
            fail("请使用其他 Ignite 3 账号执行此变更。");
        if (!current.providers.contains(change.principal.host))
            fail("Ignite 3 认证提供方已变化，请刷新账号目录。");
        const auto matches=[&](const auto& account) {
            return account.host==change.principal.host && account.name==change.principal.name;
        };
        const auto existing=std::find_if(current.principals.cbegin(),current.principals.cend(),matches);
        if ((change.action==A::Create)==(existing!=current.principals.cend()))
            fail("Ignite 3 账号已变化，请刷新列表后重试。");
        if (existing!=current.principals.cend() && existing->fixed)
            fail("请选择其他账号。");
        if (change.action==A::Drop &&
            std::count_if(current.principals.cbegin(),current.principals.cend(),[&](const auto& account) {
                return account.host==change.principal.host;
            })<=1) fail("请保留当前认证提供方的至少一个账号。");
        QueryResult result;
        if (cancel->load()) { result.cancelled=true; return result; }
        const auto payload=QJsonDocument(ignite3AccountPatch(change,false)).toJson(QJsonDocument::Compact);
        try {
            request("PATCH",configuration,payload,cancel);
        } catch (const PatchRejected&) {
            result.error="Ignite 3 管理端点拒绝账号变更。";
            return result;
        } catch (const std::exception&) {
            result.executionUnknown=true;
            return result;
        }
        result.affectedRows=1;
        return result;
    }

    QStringList tables() override { return {}; }
    QString serverVersion() override { return {}; }

private:
    struct PatchRejected {};
    ConnectionProfile profile_;
    std::unique_ptr<SshTunnel> tunnel_;
    native::HttpJsonTransport transport_;

    QByteArray request(const QByteArray& method,const QByteArray& path,const QByteArray& payload,const Cancellation& cancel) {
        const native::HttpHeaders headers{{"Accept","text/plain"},{"Content-Type","text/plain"},
            {"Authorization",native::HttpJsonTransport::basicAuth(profile_.user,profile_.password)}};
        const auto response=transport_.request(method,path,payload,headers,cancel,
            qBound(1,profile_.advanced.readTimeout,25)*1000);
        if (response.cancelled || cancel->load()) fail("Ignite 3 账号操作已停止。");
        if (response.status>=200 && response.status<300) return response.body;
        if (method=="PATCH" && response.status>=400 && response.status<500) throw PatchRejected{};
        fail(QString("Ignite 3 管理端点请求未成功（HTTP %1）。").arg(response.status));
    }

    ServerAccountCatalog catalog(const Cancellation& cancel) {
        if (request("GET",enabledPath,{},cancel).trimmed()!="true")
            fail("请在启用认证的 Ignite 3 集群中管理账号。");
        QJsonParseError error;
        const auto document=QJsonDocument::fromJson(request("GET",providersPath,{},cancel),&error);
        if (error.error!=QJsonParseError::NoError || !document.isArray())
            fail("Ignite 3 认证目录格式不受支持。");
        return ignite3AccountCatalog(document.array(),profile_.user);
    }
};
}

ServerAccountCatalog ignite3AccountCatalog(const QJsonValue& value,const QString& currentUser) {
    if (!value.isArray() || value.toArray().size()>256)
        fail("Ignite 3 认证提供方目录格式无效或超出读取上限。");
    ServerAccountCatalog result;
    QSet<QString> allProviders;
    for (const auto& item:value.toArray()) {
        if (!item.isObject()) fail("Ignite 3 认证提供方目录格式无效。");
        const auto provider=item.toObject();
        const auto name=entryName(provider,"name");
        if (allProviders.contains(name)) fail("Ignite 3 认证提供方名称重复。");
        allProviders.insert(name);
        if (entryName(provider,"type")!="basic") continue;
        if (!provider.value("users").isArray()) fail("Ignite 3 本地账号目录格式无效。");
        result.providers<<name;
        QSet<QString> users;
        for (const auto& item:provider.value("users").toArray()) {
            if (!item.isObject() || result.principals.size()>=5000) fail("Ignite 3 账号目录未完整读取。");
            const auto user=entryName(item.toObject(),"username");
            if (users.contains(user)) fail("Ignite 3 本地账号名称重复。");
            users.insert(user);
            result.principals<<ServerPrincipal{user,name,PrincipalKind::User,"Basic",
                user.compare(currentUser,Qt::CaseInsensitive)==0};
        }
    }
    result.providers.sort(Qt::CaseInsensitive);
    std::sort(result.principals.begin(),result.principals.end(),[](const auto& left,const auto& right) {
        return std::tie(left.host,left.name)<std::tie(right.host,right.name);
    });
    return result;
}

QJsonObject ignite3AccountPatch(const ServerAccountChange& change,bool preview) {
    const auto& principal=change.principal;
    accounts::checkName(principal.name,128);
    accounts::checkName(principal.host,128);
    if (principal.kind!=PrincipalKind::User || principal.fixed ||
        (change.action!=A::Create && change.action!=A::Password && change.action!=A::Drop))
        fail("请选择需要变更的 Ignite 3 本地账号。");
    QJsonValue user(QJsonValue::Null);
    if (change.action!=A::Drop) {
        accounts::checkName(change.password,1024);
        user=QJsonObject{{"password",preview?QString("[密码已隐藏]"):change.password}};
    }
    const QJsonObject users{{principal.name,user}};
    const QJsonObject provider{{"users",users}};
    const QJsonObject auth{{"providers",QJsonObject{{principal.host,provider}}}};
    return {{"ignite",QJsonObject{{"security",QJsonObject{{"authentication",auth}}}}}};
}

std::unique_ptr<Database> connectIgnite3AccountManagement(const ConnectionProfile& profile) {
    if (profile.driver!=DatabaseKind::Ignite3 || profile.http.enabled || profile.port<1 || profile.port>65535 ||
        profile.user.trimmed().isEmpty() || profile.user.contains(':') || profile.password.isEmpty())
        fail("请选择已配置账号的 Ignite 3 管理端点。");
    auto target=profile;
    target.transportHost.clear();
    target.transportPort=0;
    auto host=target.host;
    if (host.startsWith('[') && host.endsWith(']')) host=host.mid(1,host.size()-2);
    const bool loopback=QHostAddress(host).isLoopback() || host.compare("localhost",Qt::CaseInsensitive)==0;
    if (!target.tls && !target.ssh.enabled && !loopback)
        fail("远程 Ignite 3 管理端点需要 HTTPS 或 SSH 隧道。");
    std::unique_ptr<SshTunnel> tunnel;
    if (target.ssh.enabled) {
        tunnel=openSshTunnel(target);
        target.transportHost="127.0.0.1";
        target.transportPort=tunnel->port();
    }
    return std::make_unique<Ignite3Accounts>(std::move(target),std::move(tunnel));
}
}
