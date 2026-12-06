#include "navidog/meilisearch.hpp"
#include "collector.hpp"

#include <QCryptographicHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <cmath>
#include <limits>

namespace navidog {
namespace {
using native::fail;

bool validUid(const QString& name) {
    static const QRegularExpression pattern(R"(\A[A-Za-z0-9_-]{1,400}\z)");
    return pattern.match(name).hasMatch();
}

QJsonObject indexProperties(const QJsonObject& requested, bool allowRename) {
    QJsonObject body;
    for (auto it=requested.constBegin();it!=requested.constEnd();++it) {
        if (it.key()=="uid" && allowRename && validUid(it.value().toString())) body.insert(it.key(),it.value());
        else if (it.key()=="primaryKey" && !it.value().toString().trimmed().isEmpty() && it.value().toString().size()<=512)
            body.insert(it.key(),it.value());
        else fail("请填写有效的索引 UID 或主键字段。");
    }
    return body;
}
}

QByteArray meiliIndexPath(const QString& uid) {
    if (!validUid(uid)) fail("请输入具体的 Meilisearch 索引 UID。");
    return "/indexes/"+uid.toLatin1();
}

QString meiliIndexIdentity(const QString& uid, const QJsonObject& definition) {
    static const QRegularExpression timestamp(R"(\A\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(?:\.\d{1,9})?(?:Z|[+-]\d{2}:\d{2})\z)");
    const auto created=definition.value("createdAt").toString();
    if (!validUid(uid) || definition.value("uid").toString()!=uid || !timestamp.match(created).hasMatch()) return {};
    const auto identity=QJsonDocument(QJsonArray{uid,created}).toJson(QJsonDocument::Compact);
    return QString::fromLatin1(QCryptographicHash::hash(identity,QCryptographicHash::Sha256).toHex());
}

MeiliIndexChange meiliIndexChange(bool readOnly, const QJsonObject& command) {
    if (readOnly) fail("请选择可写的 Meilisearch 连接。");
    const auto operation=command.value("operation").toString();
    MeiliIndexChange change;
    change.name=command.value("index").toString();
    change.path=meiliIndexPath(change.name);
    if (operation!="createIndex") {
        change.identity=command.value("uuid").toString();
        static const QRegularExpression identity(R"(\A[a-f0-9]{64}\z)");
        if (!identity.match(change.identity).hasMatch()) fail("请刷新目录并重新选择具体索引。");
    }
    if (operation=="deleteIndex") {
        if (command.value("confirm").toString()!=change.name) fail("请在 confirm 中输入完整 UID 确认删除。");
        change.method="DELETE";
        return change;
    }
    const auto requested=command.value("body");
    if (!requested.isObject()) fail("索引操作的 body 必须为 JSON 对象。");
    auto body=requested.toObject();
    if (QJsonDocument(body).toJson(QJsonDocument::Compact).size()>256*1024) fail("索引定义超过 256 KiB。");
    if (operation=="createIndex") {
        body=indexProperties(body,false);
        body["uid"]=change.name;
        change.method="POST";
        change.path="/indexes";
    } else {
        if (body.isEmpty()) fail("请输入要修改的索引设置。");
        change.method="PATCH";
        if (operation=="updateIndexSettings") change.path+="/settings";
        else if (operation=="updateIndexMapping") body=indexProperties(body,true);
        else fail("Meilisearch 不支持此索引管理操作。");
    }
    change.body=body;
    return change;
}

QJsonObject meiliSearchBody(const QJsonObject& command, int maximumRows, int& visibleRows) {
    const auto requested=command.value("body");
    if (!requested.isUndefined() && !requested.isObject()) fail("搜索 body 必须为 JSON 对象。");
    const auto body=requested.toObject();
    const auto offset=body.value("offset").toInt(body.contains("offset") ? -1 : 0);
    const auto limit=body.value("limit").toInt(body.contains("limit") ? -1 : maximumRows);
    if (offset<0 || offset>1000000 || limit<0 || body.contains("page") || body.contains("hitsPerPage"))
        fail("搜索分页请使用非负的 offset 和 limit。");
    visibleRows=qMin(maximumRows,limit);
    QJsonObject request{{"q",""},{"offset",offset},{"limit",visibleRows+(limit>visibleRows ? 1 : 0)}};
    for (const auto& key : {"q","filter","sort","facets","attributesToRetrieve","attributesToHighlight",
        "attributesToCrop","cropLength","matchingStrategy","attributesToSearchOn","showMatchesPosition",
        "showRankingScore","locales","distinct","highlightPreTag","highlightPostTag"})
        if (body.contains(key)) request[key]=body.value(key);
    return request;
}

quint32 meiliTaskUid(const QJsonValue& value) {
    const auto uid=value.toDouble(-1);
    if (uid<0 || uid>std::numeric_limits<quint32>::max() || std::trunc(uid)!=uid)
        fail("Meilisearch 任务 UID 无效。");
    return static_cast<quint32>(uid);
}

MeiliTask meiliTask(const QJsonObject& response, bool submitted) {
    MeiliTask task;
    task.uid=meiliTaskUid(response.value(submitted ? "taskUid" : "uid"));
    task.status=response.value("status").toString();
    task.type=response.value("type").toString();
    task.index=response.value("indexUid").toString();
    task.reason=response.value("error").toObject().value("message").toString();
    if (!task.pending() && task.status!="succeeded" && task.status!="failed" && task.status!="canceled")
        fail("Meilisearch 返回未知任务状态。");
    return task;
}

bool MeiliTask::pending() const { return status=="enqueued" || status=="processing"; }
bool MeiliTask::changesIndex() const {
    return type=="settingsUpdate" || type=="indexCreation" || type=="indexUpdate" || type=="indexDeletion";
}
}
