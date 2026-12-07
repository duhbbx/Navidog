#pragma once

#include "navidog/source_design.hpp"
#include "../drivers/http_json.hpp"

namespace navidog {
struct AtelierClassMember {
    QString document, owner, category, name, bodyElement, created, changed, body;
};

struct AtelierClassSource {
    QString xml;
    QByteArray version;
};

using AtelierRequest = std::function<native::HttpResponse(
    const QByteArray& method, const QByteArray& path, const QByteArray& body,
    const native::HttpHeaders& headers, const Cancellation& cancel)>;

QString atelierClassMemberXml(const QString& xml, const AtelierClassMember& expected,
                              const std::optional<QString>& replacement = {});
AtelierClassMember cacheAtelierMember(const SourceDefinition&);
struct AtelierConnection {
    AtelierRequest request;
    std::function<QNetworkRequest(const QByteArray&, const native::HttpHeaders&)> websocket;
};

AtelierConnection connectAtelier(const ConnectionProfile&);
QJsonObject atelierReply(const native::HttpResponse&, const Cancellation&);
AtelierClassSource readAtelierClass(const AtelierRequest&, const QString& nameSpace,
                                   const AtelierClassMember&, const Cancellation&);
void writeAtelierClass(const AtelierRequest&, const QString& nameSpace, const AtelierClassMember&,
                       const AtelierClassSource&, const QString& xml, const Cancellation&);
void compileAtelierClass(const AtelierRequest&, const QString& nameSpace,
                         const AtelierClassMember&, const Cancellation&);
}
