#pragma once
#include "http_json.hpp"

#include <QCryptographicHash>
#include <QDateTime>
#include <QMessageAuthenticationCode>

namespace navidog::native {
inline HttpHeaders awsJsonHeaders(const ConnectionProfile &profile, const QByteArray &payload,
                                  const QByteArray &service, const QByteArray &target) {
    const auto now = QDateTime::currentDateTimeUtc();
    const auto timestamp = now.toString("yyyyMMdd'T'HHmmss'Z'").toLatin1();
    const auto day = timestamp.left(8);
    const auto region = profile.database.isEmpty() ? QByteArray("us-east-1") : profile.database.toLatin1();
    const auto hostUrl = QUrl::fromEncoded((profile.tls ? "https://" : "http://") + profile.host.toUtf8());
    QByteArray host = hostUrl.authority(QUrl::FullyEncoded).toLatin1().toLower();
    if (profile.port != (profile.tls ? 443 : 80)) host += ':' + QByteArray::number(profile.port);
    const QByteArray type = "application/x-amz-json-1.0";
    const QByteArray signedHeaders = "content-type;host;x-amz-date;x-amz-target";
    const auto sha = [](const QByteArray &value) {
        return QCryptographicHash::hash(value,QCryptographicHash::Sha256).toHex();
    };
    const auto hmac = [](const QByteArray &value,const QByteArray &key) {
        return QMessageAuthenticationCode::hash(value,key,QCryptographicHash::Sha256);
    };
    const QByteArray canonical = "POST\n/\n\ncontent-type:" + type + "\nhost:" + host + "\nx-amz-date:" +
        timestamp + "\nx-amz-target:" + target + "\n\n" + signedHeaders + '\n' + sha(payload);
    const QByteArray scope = day + '/' + region + '/' + service + "/aws4_request";
    const QByteArray toSign = "AWS4-HMAC-SHA256\n" + timestamp + '\n' + scope + '\n' + sha(canonical);
    const auto dateKey = hmac(day,"AWS4" + profile.password.toUtf8());
    const auto regionKey = hmac(region,dateKey);
    const auto serviceKey = hmac(service,regionKey);
    const auto signingKey = hmac("aws4_request",serviceKey);
    const auto signature = hmac(toSign,signingKey).toHex();
    return {{"Content-Type",type},{"Host",host},{"X-Amz-Date",timestamp},{"X-Amz-Target",target},
            {"Authorization","AWS4-HMAC-SHA256 Credential=" + profile.user.toUtf8() + '/' + scope +
             ", SignedHeaders=" + signedHeaders + ", Signature=" + signature}};
}
inline HttpHeaders dynamoListTablesHeaders(const ConnectionProfile &profile, const QByteArray &payload) {
    return awsJsonHeaders(profile, payload, "dynamodb", "DynamoDB_20120810.ListTables");
}
}
