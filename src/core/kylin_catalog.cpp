#include "quesail/kylin_catalog.hpp"
#include "quesail/credentials.hpp"
#include "jdbc_catalog.hpp"
#include "../drivers/http_json.hpp"
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <stdexcept>

namespace quesail {
namespace {
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

bool safeProject(const QString& name) {
    static const QRegularExpression pattern("^[A-Za-z0-9_]{1,128}$");
    return pattern.match(name).hasMatch();
}

QUrl jdbcUrl(const ConnectionProfile& profile) {
    const auto source=profile.jdbcConnectionUrl.trimmed();
    const auto slash=source.indexOf("//");
    if (profile.driver!=DatabaseKind::Kylin || !source.startsWith("jdbc:kylin:") || slash<11)
        fail("请使用包含 Kylin 项目的 JDBC URL。");
    const auto url=QUrl::fromEncoded(("http:"+source.mid(slash)).toUtf8(),QUrl::StrictMode);
    if (!url.isValid() || url.host().isEmpty() || !url.userInfo().isEmpty() ||
        url.hasFragment() || !safeProject(url.path().mid(1)))
        fail("Kylin JDBC URL 需要有效的主机和项目。");
    return url;
}

CatalogNode child(const CatalogNode& scope, QString kind, QString name) {
    CatalogNode node=scope;
    node.kind=std::move(kind);
    node.name=std::move(name);
    node.object.clear();
    node.key.clear();
    node.detail.clear();
    node.comment.clear();
    node.tableProperties.clear();
    node.expandable=true;
    return node;
}

}

KylinEndpoint kylinEndpoint(const ConnectionProfile& profile) {
    const auto source=profile.jdbcConnectionUrl.trimmed();
    const auto url=jdbcUrl(profile);
    auto options=source.left(source.indexOf("//")).mid(11).split(';',Qt::SkipEmptyParts);
    for (const auto& [key,value]:QUrlQuery(url).queryItems(QUrl::FullyDecoded)) options<<key+'='+value;
    std::optional<bool> tls;
    for (const auto& option:options) {
        if (option.section('=',0,0).compare("ssl",Qt::CaseInsensitive)) continue;
        const auto value=option.section('=',1).toLower();
        if (value!="true" && value!="false") fail("Kylin JDBC ssl 参数应为 true 或 false。");
        if (tls && *tls!=(value=="true")) fail("Kylin JDBC 包含冲突的 ssl 参数。");
        tls=value=="true";
    }
    return {url.host(),url.path().mid(1),url.port(tls.value_or(false) ? 443 : 80),tls.value_or(false)};
}

ConnectionProfile scopeKylinProject(ConnectionProfile profile,const QString& project) {
    const auto url=jdbcUrl(profile);
    const auto selected=project.isEmpty() ? url.path().mid(1) : project;
    if (!safeProject(selected)) fail("Kylin 项目名称无效。");
    if (selected!=url.path().mid(1)) {
        const auto source=profile.jdbcConnectionUrl.trimmed();
        const auto start=source.indexOf('/',source.indexOf("//")+2);
        const auto query=source.indexOf('?',start);
        profile.jdbcConnectionUrl=source.left(start+1)+selected+(query<0 ? QString{} : source.mid(query));
    }
    profile.database=selected;
    return profile;
}

QString kylinQualifiedName(const CatalogNode& node) {
    if (node.schema.isEmpty() || node.object.isEmpty() || node.schema.contains(QChar(0)) || node.object.contains(QChar(0)))
        fail("请选择字段目录中的 Kylin Schema 和关系。");
    return quoteIdentifier(node.schema,DatabaseKind::Kylin)+'.'+quoteIdentifier(node.object,DatabaseKind::Kylin);
}

KylinApiRequest kylinApiRequest(const QByteArray& method,const QStringList& endpoint,
                                const QList<QPair<QString,QString>>& query,const QJsonObject& body) {
    if (endpoint.isEmpty() || !QList<QByteArray>{"GET","POST","PUT","DELETE"}.contains(method))
        fail("Kylin API 操作无效。");
    QByteArray target="/kylin/api";
    for (const auto& component:endpoint) {
        if (component.isEmpty() || component=="." || component==".." || component.contains('/') ||
            component.contains('\\') || component.contains(QChar(0)) || component.size()>512)
            fail("Kylin API 对象名称无效。");
        target+='/'+QUrl::toPercentEncoding(component);
    }
    char separator='?';
    for (const auto& [key,value]:query) {
        target+=separator+QUrl::toPercentEncoding(key)+'='+QUrl::toPercentEncoding(value);
        separator='&';
    }
    return {method,target,body};
}

QJsonValue parseKylinEnvelope(int status,const QByteArray& response) {
    QJsonParseError error;
    const auto content=QJsonDocument::fromJson(response,&error).object();
    if (status<200 || status>=300 || error.error!=QJsonParseError::NoError || content.value("code").toString()!="000") {
        const auto reason=content.value("msg").toString().simplified().left(700);
        fail(reason.isEmpty() ? QString("Kylin API 返回错误（HTTP %1）。").arg(status) : reason);
    }
    return content.value("data");
}

QJsonValue callKylinApi(const ConnectionProfile& profile,const KylinApiRequest& request,const Cancellation& cancel) {
    const auto endpoint=kylinEndpoint(profile);
    if (request.method!="GET" && profile.readOnly) fail("Kylin 只读连接不能修改项目。");
    auto connection=resolveCredentials(profile);
    connection.host=endpoint.host;
    connection.port=endpoint.port;
    connection.tls=endpoint.tls;
    if (connection.user.isEmpty() || connection.user.contains(':')) fail("Kylin API 需要有效的账号。");
    native::HttpJsonTransport transport(connection);
    const native::HttpHeaders headers{
        {"Accept","application/vnd.apache.kylin-v4-public+json"},
        {"Content-Type","application/json;charset=utf-8"},
        {"Accept-Language","en"},
        {"Authorization",native::HttpJsonTransport::basicAuth(connection.user,connection.password)}
    };
    const auto response=transport.request(request.method,request.target,
        request.body.isArray() ? QJsonDocument(request.body.toArray()).toJson(QJsonDocument::Compact)
            : request.body.toObject().isEmpty() ? QByteArray{}
            : QJsonDocument(request.body.toObject()).toJson(QJsonDocument::Compact),
        headers,cancel,qBound(1000,profile.advanced.readTimeout*1000,120000));
    if (response.cancelled || cancel->load()) fail("Kylin API 操作已停止。");
    return parseKylinEnvelope(response.status,response.body);
}

QJsonArray kylinApiList(const ConnectionProfile& profile,const QStringList& path,
                        QList<QPair<QString,QString>> parameters,const Cancellation& cancel,int limit) {
    if (limit<1 || limit>10000) fail("Kylin 目录读取范围无效。");
    constexpr int pageSize=100;
    QJsonArray rows;
    for (int page=0;rows.size()<limit;++page) {
        auto query=parameters;
        query<<qMakePair(QString("page_offset"),QString::number(page))
             <<qMakePair(QString("page_size"),QString::number(pageSize));
        const auto data=callKylinApi(profile,kylinApiRequest("GET",path,query),cancel);
        if (page==0 && data.isArray()) {
            if (data.toArray().size()>limit) fail("Kylin API 目录超过读取上限。");
            return data.toArray();
        }
        const auto object=data.toObject();
        if (!object.value("value").isArray()) fail("Kylin API 未返回有效的目录页。");
        const auto entries=object.value("value").toArray();
        const auto total=object.value("total_size").toInt(-1);
        if (total>limit || rows.size()+entries.size()>limit) fail("Kylin API 目录超过读取上限。");
        for (const auto& entry:entries) rows<<entry;
        if (total>=0 && rows.size()>=total) return rows;
        if (entries.size()<pageSize) {
            if (total>rows.size()) fail("Kylin API 目录页缺失。");
            return rows;
        }
    }
    fail("Kylin API 目录超过读取上限。");
}

CatalogResult loadKylinCatalog(Database& db,const ConnectionProfile& profile,const CatalogNode& parent,
                               const Cancellation& cancel) {
    CatalogResult result;
    try {
        const auto project=kylinEndpoint(profile).project;
        if (parent.kind.isEmpty() || parent.kind=="connection") {
            QSet<QString> projects;
            const auto append=[&](const QString& name,const QJsonObject& detail={}) {
                if (!safeProject(name) || projects.contains(name)) return;
                projects.insert(name);
                auto node=child(parent,"database",name);
                node.database=name;
                node.detail="Kylin Project";
                node.tableProperties=detail.toVariantMap();
                node.comment=detail.value("description").toString();
                result.nodes<<std::move(node);
            };
            try {
                for (const auto& item:kylinApiList(profile,{"projects"},{},cancel)) {
                    const auto detail=item.toObject();
                    append(detail.value("name").toString(),detail);
                }
            } catch (const std::exception&) {
                if (cancel->load()) throw;
            }
            append(project);
            result.nodes<<child(parent,"kylinUsers","用户")<<child(parent,"kylinGroups","用户组");
        } else if (parent.kind=="database") {
            if (parent.database!=project) fail("Kylin JDBC 会话所属项目已变化。");
            auto scope=parent;
            scope.kind="connection";
            result=loadJdbcCatalog(db,profile,scope,cancel);
            result.nodes<<child(parent,"kylinLogicalViews","逻辑视图")<<child(parent,"kylinInternalTables","内部表")
                <<child(parent,"kylinProjectAccess","项目权限");
        } else if (QStringList{"kylinLogicalViews","kylinInternalTables","kylinProjectAccess","kylinUsers","kylinGroups"}.contains(parent.kind)) {
            QStringList path;
            QList<QPair<QString,QString>> parameters;
            if (parent.kind=="kylinLogicalViews") path= QStringList{"spark_source","ddl","view_list"};
            else if (parent.kind=="kylinInternalTables") path= QStringList{"internal_tables"};
            else if (parent.kind=="kylinProjectAccess") path= QStringList{"access","project"};
            else if (parent.kind=="kylinUsers") path= QStringList{"user"};
            else path= QStringList{"user_group","groups"};
            if (parent.kind!="kylinUsers" && parent.kind!="kylinGroups") parameters<<qMakePair(QString("project"),project);
            if (parent.kind=="kylinInternalTables") parameters<<qMakePair(QString("need_details"),QString("true"));
            const auto items=parent.kind=="kylinLogicalViews"
                ? callKylinApi(profile,kylinApiRequest("GET",path,parameters),cancel).toArray()
                : kylinApiList(profile,path,parameters,cancel);
            for (const auto& item:items) {
                const auto detail=item.toObject();
                CatalogNode node;
                if (parent.kind=="kylinLogicalViews") {
                    const auto relation=detail.value("table_name").toString();
                    node=child(parent,"kylinLogicalView",relation.section('.',-1));
                    node.schema=relation.contains('.') ? relation.section('.',0,-2) : QString{};
                    node.object=node.name;
                } else if (parent.kind=="kylinInternalTables") {
                    node=child(parent,"kylinInternalTable",detail.value("table_name").toString());
                    node.schema=detail.value("database_name").toString();
                    node.object=node.name;
                    node.key=detail.value("uuid").toString();
                } else if (parent.kind=="kylinProjectAccess") {
                    auto sid=detail.value("name").toString();
                    if (sid.isEmpty()) sid=detail.value("username").toString();
                    node=child(parent,"kylinAccess",sid);
                    node.detail=detail.value("permission").toString();
                } else if (parent.kind=="kylinUsers") {
                    node=child(parent,"kylinUser",detail.value("username").toString());
                    node.object=node.name;
                } else {
                    node=child(parent,"kylinGroup",item.isString() ? item.toString() : detail.value("group_name").toString());
                    node.object=node.name;
                }
                if (node.name.isEmpty()) continue;
                node.tableProperties=detail.toVariantMap();
                node.expandable=false;
                result.nodes<<std::move(node);
            }
        } else if (parent.kind=="schema") {
            result.nodes<<child(parent,"tables","表")<<child(parent,"views","视图");
        } else if (parent.kind=="table" || parent.kind=="view") {
            auto columns=child(parent,"columns","字段");
            columns.object=parent.object;
            result.nodes<<std::move(columns);
        } else if (QStringList{"tables","views","columns"}.contains(parent.kind)) {
            result=loadJdbcCatalog(db,profile,parent,cancel);
        }
        for (auto& node:result.nodes) if (node.database.isEmpty()) node.database=project;
    } catch (const std::exception& error) {
        if (!cancel->load()) result.error=QString::fromUtf8(error.what());
    }
    result.cancelled|=cancel->load();
    return result;
}

MetadataSnapshot collectKylinMetadata(Database& db,const ConnectionProfile& profile,const QString& schema,
                                      const Cancellation& cancel) {
    auto scoped=scopeKylinProject(profile,{});
    auto snapshot=collectJdbcMetadata(db,scoped,schema,cancel,true);
    snapshot.schema=schema;
    snapshot.routinesComplete=true;
    snapshot.definitionsRead=snapshot.definitionsComplete=true;
    snapshot.commentsRead=snapshot.commentsComplete=snapshot.columnsComplete;
    if (!schema.isEmpty()) {
        snapshot.searchPath=QStringList{schema};
        snapshot.objects.erase(std::remove_if(snapshot.objects.begin(),snapshot.objects.end(),
            [&](const auto& object){return object.schema!=schema;}),snapshot.objects.end());
    }
    for (auto& object:snapshot.objects) object.database=scoped.database;
    return snapshot;
}

TableDefinition readKylinTable(Database& db,const ConnectionProfile& profile,const CatalogNode& node,
                               const Cancellation& cancel) {
    auto target=node;
    const auto project=kylinEndpoint(profile).project;
    if (!target.database.isEmpty() && target.database!=project) fail("Kylin JDBC 会话所属项目已变化。");
    target.database=project;
    if (target.schema.isEmpty()) fail("请选择 Kylin Schema。");
    auto result=readJdbcTable(db,target,cancel,false);
    result.engine="KYLIN";
    for (auto& column:result.columns) column.protectedReason="Kylin 来源表的结构由数据源管理";
    return result;
}

QString kylinTableDescription(const TableDefinition& table) {
    QStringList lines{"-- "+table.node.database+" / "+kylinQualifiedName(table.node),
        "-- Kylin JDBC 元数据"};
    for (const auto& column:table.columns) {
        const auto name=quoteIdentifier(column.name,DatabaseKind::Kylin);
        auto line="-- "+name+" "+column.type+(column.nullable ? " NULL" : " NOT NULL");
        if (!column.comment.isEmpty()) line+="  "+column.comment.simplified();
        lines<<line;
    }
    return lines.join('\n');
}
}
