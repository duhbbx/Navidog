#include "http_json.hpp"
#include "collector.hpp"
#include <QEventLoop>
#include <QFile>
#include <QSslKey>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QRegularExpression>
#include <QTimer>

namespace navidog::native {
namespace {
constexpr int responseLimit = 8 * 1024 * 1024;
}

QByteArray HttpResponse::header(const QByteArray &name) const {
    for (const auto &header : headers)
        if (header.first.compare(name, Qt::CaseInsensitive) == 0) return header.second;
    return {};
}

HttpJsonTransport::HttpJsonTransport(const ConnectionProfile &profile) {
    network_.setProxy(QNetworkProxy::NoProxy);
    origin_.setScheme(profile.tls ? "https" : "http");
    auto host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
    if (host.startsWith('[') && host.endsWith(']')) host = host.mid(1, host.size() - 2);
    origin_.setHost(host);
    origin_.setPort(profile.transportPort ? profile.transportPort : profile.port);
    if (!origin_.isValid() || origin_.host().isEmpty()) fail("服务端地址无效");
    if (profile.tls) {
        peerName_ = profile.ssl.serverName.isEmpty() ? origin_.host() : profile.ssl.serverName;
        if (profile.ssh.enabled && profile.ssl.serverName.isEmpty()) peerName_ = profile.host;
        if (peerName_.startsWith('[') && peerName_.endsWith(']')) peerName_ = peerName_.mid(1, peerName_.size() - 2);
        tls_ = QSslConfiguration::defaultConfiguration();
        tls_.setPeerVerifyMode(QSslSocket::VerifyPeer);
        tls_.setProtocol(QSsl::TlsV1_2OrLater);
        if (!profile.ssl.certificateFile.isEmpty()) {
            const auto certificates = QSslCertificate::fromPath(profile.ssl.certificateFile, QSsl::Pem);
            QFile input(profile.ssl.keyFile);
            if (certificates.isEmpty() || !input.open(QIODevice::ReadOnly) || input.size() > 1024 * 1024)
                fail("无法读取客户端证书或私钥");
            auto bytes = input.readAll();
            QSslKey key(bytes, QSsl::Rsa, QSsl::Pem);
            if (key.isNull()) key = QSslKey(bytes, QSsl::Ec, QSsl::Pem);
            bytes.fill('\0');
            if (key.isNull()) fail("请选择 PEM 格式的 RSA 或 EC 客户端私钥");
            tls_.setLocalCertificateChain(certificates);
            tls_.setPrivateKey(key);
        }
        if (!profile.ssl.caFile.isEmpty()) {
            const auto certificates = QSslCertificate::fromPath(profile.ssl.caFile, QSsl::Pem);
            if (certificates.isEmpty()) fail("无法读取 CA 证书");
            tls_.setCaCertificates(certificates);
        }
    }
}

QNetworkRequest HttpJsonTransport::webSocketRequest(const QByteArray &target,const HttpHeaders &headers) const {
    static const QRegularExpression atelierDebug(R"(\A/api/atelier/v[1-9][0-9]{0,2}/%25SYS/debug\z)");
    const bool debugger=atelierDebug.match(QString::fromLatin1(target)).hasMatch();
    if ((!debugger && target!="/ws" && !target.startsWith("/ws/v2/")) ||
        target.contains('#') || target.contains('?') || target.size()>16384)
        fail("WebSocket 路径无效。");
    auto origin=origin_;
    const bool tls=origin.scheme()=="https";
    if (tls && origin.host().compare(peerName_,Qt::CaseInsensitive)!=0)
        fail(debugger ? "Atelier WebSocket 需要连接主机与 TLS 验证名称一致。经 SSH 可使用 Web Gateway 的内网 HTTP 端口。"
                      : "WebSocket 需要连接主机与 TLS 验证名称一致。");
    origin.setScheme(tls?"wss":"ws");
    const auto url=QUrl::fromEncoded(origin.toEncoded()+target,QUrl::StrictMode);
    if (!url.isValid()) fail("WebSocket 地址无效。");
    QNetworkRequest request(url);
    request.setHeader(QNetworkRequest::UserAgentHeader,"Navidog");
    for (const auto &header:headers) request.setRawHeader(header.first,header.second);
    if (tls) request.setSslConfiguration(tls_);
    return request;
}

QByteArray HttpJsonTransport::basicAuth(const QString &user, const QString &password) {
    auto clear = (user + ':' + password).toUtf8();
    const auto encoded = "Basic " + clear.toBase64();
    clear.fill('\0');
    return encoded;
}

HttpResponse HttpJsonTransport::request(const QByteArray &method, const QByteArray &target, const QByteArray &body,
                                        const HttpHeaders &headers, const Cancellation &cancel, int timeoutMs,
                                        const Consume &consume) {
    HttpResponse out;
    if (cancel->load()) { out.cancelled = true; return out; }
    if (!target.startsWith('/') || target.startsWith("//") || target.contains('\\') || target.contains('#') ||
        target.contains('\r') || target.contains('\n') || target.size() > 16384)
        fail("服务端返回了无效的请求路径");
    if (body.size() > responseLimit || timeoutMs <= 0) fail("HTTP 请求超过大小或时间限制");
    auto url = QUrl::fromEncoded(origin_.toEncoded() + target, QUrl::StrictMode);
    if (!url.isValid()) fail("HTTP 请求路径无效");
    QNetworkRequest request(url);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::ManualRedirectPolicy);
    request.setHeader(QNetworkRequest::UserAgentHeader, "Navidog");
    request.setRawHeader("Accept", "application/json");
    for (const auto &header : headers) request.setRawHeader(header.first, header.second);
    if (origin_.scheme() == "https") {
        request.setSslConfiguration(tls_);
        request.setPeerVerifyName(peerName_);
    }
    std::unique_ptr<QNetworkReply> reply(method == "GET" ? network_.get(request) :
        method == "POST" ? network_.post(request, body) : network_.sendCustomRequest(request, method, body));
    reply->setReadBufferSize(64 * 1024);
    QEventLoop loop;
    QTimer poll, deadline;
    deadline.setSingleShot(true);
    bool oversized = false, stopped = false;
    std::exception_ptr callbackError;
    const auto read = [&] {
        if (oversized || stopped || callbackError || !reply->isOpen()) return;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (consume && status >= 200 && status < 300) {
            try { stopped = !consume(reply->readAll()); }
            catch (...) { callbackError = std::current_exception(); }
            if (stopped || callbackError) reply->abort();
        } else {
            out.body += reply->read(responseLimit + 1 - out.body.size());
            if (out.body.size() > responseLimit) {
                oversized = true;
                reply->abort();
            }
        }
    };
    QObject::connect(reply.get(), &QIODevice::readyRead, &loop, read);
    QObject::connect(reply.get(), &QNetworkReply::finished, &loop, &QEventLoop::quit);
    QObject::connect(&poll, &QTimer::timeout, &loop, [&] { if (cancel->load()) reply->abort(); });
    QObject::connect(&deadline, &QTimer::timeout, reply.get(), &QNetworkReply::abort);
    poll.start(20);
    deadline.start(timeoutMs);
    if (!reply->isFinished()) loop.exec();
    read();
    out.status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    out.headers = reply->rawHeaderPairs().toVector();
    out.cancelled = cancel->load();
    if (out.cancelled) return out;
    if (callbackError) std::rethrow_exception(callbackError);
    if (oversized) fail("HTTP 响应超过 8 MiB");
    if (!deadline.isActive()) fail("HTTP 请求超时");
    if (out.status >= 300 && out.status < 400) fail("服务端返回重定向，请直接填写服务端点");
    if (!stopped && reply->error() != QNetworkReply::NoError && out.status < 400)
        fail("HTTP 请求失败：" + reply->errorString());
    return out;
}
}
