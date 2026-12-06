#include "navidog/search_index.hpp"
#include "collector.hpp"
#include "http_json.hpp"

#include <QJsonDocument>
#include <QRegularExpression>
#include <QUrl>

namespace navidog {
namespace {
using native::fail;

bool concreteIndex(const QString& name) {
    static const QRegularExpression pattern(R"(\A[\p{L}\p{N}][\p{L}\p{N}_.-]*\z)");
    return name.toLower()==name && name!="_all" && name.toUtf8().size()<=255 && pattern.match(name).hasMatch();
}

bool validUuid(const QString& uuid) {
    static const QRegularExpression pattern(R"(\A[A-Za-z0-9_-]{8,128}\z)");
    return pattern.match(uuid).hasMatch();
}
}

QByteArray searchServiceAuthorization(const QString& user, const QString& password) {
    if (!user.isEmpty()) {
        if (user.contains(':')) fail("搜索服务用户名不能包含冒号。");
        return native::HttpJsonTransport::basicAuth(user,password);
    }
    return password.isEmpty() ? QByteArray{} : "ApiKey " + password.toUtf8();
}

bool isSearchIndexChange(const QString& operation) {
    return operation=="createIndex" || operation=="updateIndexSettings" ||
        operation=="updateIndexMapping" || operation=="deleteIndex";
}

SearchIndexChange searchIndexChange(DatabaseKind driver, bool readOnly, const QJsonObject& command) {
    if (!supportsSearchIndexManagement(driver) || readOnly) fail("请选择可管理索引的可写连接。");
    const auto operation = command.value("operation").toString();
    if (!isSearchIndexChange(operation)) fail("不支持此索引操作。");
    SearchIndexChange request;
    request.name = command.value("index").toString();
    if (!concreteIndex(request.name)) fail("请输入具体的用户索引名称，最长 255 字节。");
    request.path = '/' + QUrl::toPercentEncoding(request.name);
    if (operation!="createIndex") {
        request.expectedUuid = command.value("uuid").toString();
        if (!validUuid(request.expectedUuid)) fail("请刷新目录并选择具有 UUID 的索引。");
    }
    if (operation=="deleteIndex") {
        if (command.value("confirm").toString()!=request.name)
            fail("请在 confirm 中输入完整索引名称确认删除。");
        request.method = "DELETE";
        return request;
    }
    const auto body = command.value("body");
    if (!body.isObject()) fail("索引操作需要 JSON 对象作为 body。");
    const auto definition = body.toObject();
    if (operation=="createIndex") {
        for (const auto& key : definition.keys())
            if ((key!="settings" && key!="mappings" && key!="aliases") || !definition.value(key).isObject())
                fail("新建索引的 body 支持 settings、mappings 和 aliases 对象。");
    } else {
        if (definition.isEmpty()) fail("请输入要更新的索引设置或映射。");
        request.path += operation=="updateIndexSettings" ? "/_settings" : "/_mapping";
    }
    request.method = "PUT";
    request.body = QJsonDocument(definition).toJson(QJsonDocument::Compact);
    if (request.body.size()>256*1024) fail("索引定义超过 256 KiB。");
    return request;
}

QString searchIndexUuid(const QString& name, const QJsonObject& settings) {
    if (!concreteIndex(name) || settings.size()!=1 || !settings.contains(name)) return {};
    const auto index = settings.value(name).toObject().value("settings").toObject();
    const auto flat = index.value("index.uuid").toString();
    const auto uuid = flat.isEmpty() ? index.value("index").toObject().value("uuid").toString() : flat;
    return validUuid(uuid) ? uuid : QString{};
}
}
