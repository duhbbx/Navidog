#include "navidog/solr.hpp"
#include "collector.hpp"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrlQuery>

namespace navidog {
namespace {
using native::fail;

bool validName(const QString& name) {
    static const QRegularExpression pattern(R"(\A[A-Za-z0-9_][A-Za-z0-9_.-]{0,254}\z)");
    return pattern.match(name).hasMatch();
}

QByteArray adminPath(SolrMode mode, QUrlQuery query) {
    query.addQueryItem("wt", "json");
    return (mode == SolrMode::Cloud ? QByteArray("/solr/admin/collections?") : QByteArray("/solr/admin/cores?")) +
        query.toString(QUrl::FullyEncoded).toUtf8();
}

int integerOption(const QJsonObject& object, const char* key, int initial, int minimum, int maximum) {
    const auto value=object.value(QLatin1String(key));
    const auto number=value.isUndefined() ? initial : value.toInt(-1);
    if (number<minimum || number>maximum) fail(QString("Solr 参数 %1 超出取值范围。").arg(key));
    return number;
}
}

SolrMode solrMode(const QJsonObject& systemInfo) {
    const auto mode = systemInfo.value("mode").toString();
    if (mode=="solrcloud") return SolrMode::Cloud;
    if (mode=="std") return SolrMode::Standalone;
    return SolrMode::Unknown;
}

void verifySolrResponse(const QJsonObject& response) {
    if (response.value("responseHeader").toObject().value("status").toInt(-1)==0 &&
        !response.contains("error") && !response.contains("failure")) return;
    const auto error=response.value("error").toObject().value("msg").toString();
    fail(error.isEmpty() ? QString("Solr 返回无效或失败的操作结果。") : error);
}

QByteArray solrResourcePath(const QString& index) {
    if (!validName(index)) fail("请选择具体的 Solr 集合、核心或别名。");
    return "/solr/"+QUrl::toPercentEncoding(index);
}

QByteArray solrIndexCatalogPath(SolrMode mode, const QString& name) {
    if (mode==SolrMode::Unknown) fail("无法识别 Solr 的部署模式。");
    if (!name.isEmpty() && !validName(name)) fail("Solr 对象名无效。");
    QUrlQuery query;
    if (mode==SolrMode::Cloud) {
        query.addQueryItem("action","CLUSTERSTATUS");
        if (!name.isEmpty()) query.addQueryItem("collection",name);
    } else {
        query.addQueryItem("action","STATUS");
        query.addQueryItem("indexInfo","false");
        if (!name.isEmpty()) query.addQueryItem("core",name);
    }
    return adminPath(mode,query);
}

QJsonObject solrIndexCatalog(SolrMode mode, const QJsonObject& response) {
    verifySolrResponse(response);
    const auto entries = mode == SolrMode::Cloud ? response.value("cluster").toObject().value("collections")
                                               : response.value("status");
    if (!entries.isObject()) fail("Solr 返回无效的目录格式。");
    return entries.toObject();
}

QString solrIndexIdentity(SolrMode mode, const QString& name, const QJsonObject& entry) {
    QJsonArray components{name};
    if (mode==SolrMode::Cloud) {
        const auto time=entry.value("creationTimeMillis").toDouble();
        if (time<=0 || time>9007199254740991.0) return {};
        components<<"cloud"<<time;
    } else if (mode==SolrMode::Standalone) {
        const auto started=entry.value("startTime").toString();
        const auto dir=entry.value("instanceDir").toString();
        if (entry.value("name").toString()!=name || started.isEmpty() || dir.isEmpty()) return {};
        components<<"core"<<started<<dir<<entry.value("dataDir").toString();
    } else return {};
    return QString::fromLatin1(QCryptographicHash::hash(QJsonDocument(components).toJson(QJsonDocument::Compact),
                                                       QCryptographicHash::Sha256).toHex());
}

SolrIndexChange solrIndexChange(SolrMode mode, bool readOnly, const QJsonObject& command) {
    if (readOnly) fail("请选择可写的 Solr 连接。");
    if (mode==SolrMode::Unknown) fail("无法识别 Solr 的部署模式。");
    const auto operation=command.value("operation").toString();
    const auto name=command.value("index").toString();
    if (!validName(name)) fail("请输入具体的 Solr 集合或核心名称。");
    const bool cloud=mode==SolrMode::Cloud;
    SolrIndexChange change;
    change.name=name;
    QUrlQuery query;
    const auto body=command.value("body").toObject();
    if (operation=="createIndex") {
        const auto config=body.value("configSet").toString();
        if (!validName(config)) fail("请输入 Solr 上已有的 configSet 名称。");
        query.addQueryItem("action","CREATE");
        query.addQueryItem("name",name);
        query.addQueryItem(cloud ? "collection.configName" : "configSet",config);
        if (cloud) {
            query.addQueryItem("numShards",QString::number(integerOption(body,"numShards",1,1,128)));
            query.addQueryItem("replicationFactor",QString::number(integerOption(body,"replicationFactor",1,1,16)));
            query.addQueryItem("waitForFinalState","true");
        } else change.vacantCore=name;
    } else {
        change.identity=command.value("uuid").toString();
        static const QRegularExpression identity(R"(\A[a-f0-9]{64}\z)");
        if (!identity.match(change.identity).hasMatch()) fail("请刷新 Solr 目录后重新选择对象。");
        if (operation=="deleteIndex") {
            if (command.value("confirm").toString()!=name) fail("请在 confirm 中输入完整名称确认删除。");
            query.addQueryItem("action",cloud ? "DELETE" : "UNLOAD");
            query.addQueryItem(cloud ? "name" : "core",name);
            if (cloud) query.addQueryItem("followAliases","false");
            else query.addQueryItem("deleteIndex","true");
        } else if (operation=="updateIndexSettings" && cloud) {
            query.addQueryItem("action","MODIFYCOLLECTION");
            query.addQueryItem("collection",name);
            if (body.isEmpty()) fail("请输入要修改的集合属性。");
            for (auto it=body.constBegin();it!=body.constEnd();++it) {
                if (it.key()=="readOnly" && it.value().isBool())
                    query.addQueryItem(it.key(),it.value().toBool() ? "true" : "false");
                else if (it.key()=="replicationFactor")
                    query.addQueryItem(it.key(),QString::number(integerOption(body,"replicationFactor",1,1,16)));
                else fail("集合支持更新 readOnly 和 replicationFactor。");
            }
        } else if (operation=="updateIndexSettings") {
            const auto renamed=body.value("name").toString();
            if (!validName(renamed) || renamed==name) fail("请输入新的 Solr 核心名称。");
            query.addQueryItem("action","RENAME");
            query.addQueryItem("core",name);
            query.addQueryItem("other",renamed);
            change.vacantCore=renamed;
        } else fail("Solr 不支持此索引管理操作。");
    }
    change.path=adminPath(mode,query);
    return change;
}

QJsonObject solrSearchBody(const QJsonObject& command, int maximumRows, int& visibleRows) {
    const auto requested=command.value("body");
    if (!requested.isUndefined() && !requested.isObject()) fail("搜索 body 必须为 JSON 对象。");
    const auto body=requested.toObject();
    const auto offset=integerOption(body,"offset",0,0,10000);
    const auto limit=integerOption(body,"limit",maximumRows,0,10000);
    visibleRows=qMin(maximumRows,limit);
    if (offset+visibleRows>10000) fail("请缩小 Solr 搜索范围或减少分页偏移量。");
    QJsonObject request{{"query","*:*"},{"offset",offset},
                        {"limit",visibleRows+(limit>visibleRows && offset+visibleRows<10000 ? 1 : 0)}};
    for (const auto& key : {"query","filter","fields","sort","facet"})
        if (body.contains(key)) request[key]=body.value(key);
    return request;
}
}
