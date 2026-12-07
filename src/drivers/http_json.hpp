#pragma once
#include "quesail/types.hpp"
#include <QNetworkAccessManager>
#include <QSslConfiguration>
#include <QUrl>
#include <functional>

namespace quesail::native {
using HttpHeaders = QVector<QPair<QByteArray, QByteArray>>;
struct HttpResponse {
    int status = 0;
    QByteArray body;
    HttpHeaders headers;
    bool cancelled = false;
    QByteArray header(const QByteArray &name) const;
};

class HttpJsonTransport {
public:
    using Consume = std::function<bool(const QByteArray &)>;
    explicit HttpJsonTransport(const ConnectionProfile &);
    HttpResponse request(const QByteArray &method, const QByteArray &target, const QByteArray &body,
                         const HttpHeaders &, const Cancellation &, int timeoutMs,
                         const Consume &consume = {});
    QNetworkRequest webSocketRequest(const QByteArray &target, const HttpHeaders &) const;
    static QByteArray basicAuth(const QString &user, const QString &password);
private:
    QNetworkAccessManager network_;
    QUrl origin_;
    QSslConfiguration tls_;
    QString peerName_;
};
}
