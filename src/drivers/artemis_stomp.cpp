#include "rabbitmq_stomp.hpp"
#include "quesail/artemis_commands.hpp"

#include "collector.hpp"

#ifdef QUESAIL_HAS_RABBITMQ_STOMP
#include <QEventLoop>
#include <QNetworkProxy>
#include <QTimer>
#include <QWebSocket>
#include <QWebSocketHandshakeOptions>
#endif

namespace quesail {

bool artemisSubscriptionAvailable() {
#ifdef QUESAIL_HAS_RABBITMQ_STOMP
    return true;
#else
    return false;
#endif
}

namespace native {

QueryResult artemisSubscribe(HttpJsonTransport& transport,const ConnectionProfile& profile,
                             const ArtemisCommand& command,QueryLimits limits,int timeoutMs,const Cancellation& cancel) {
#ifndef QUESAIL_HAS_RABBITMQ_STOMP
    Q_UNUSED(transport);
    Q_UNUSED(profile);
    Q_UNUSED(command);
    Q_UNUSED(limits);
    Q_UNUSED(timeoutMs);
    Q_UNUSED(cancel);
    QueryResult result;
    result.error="此版本缺少 Qt WebSockets。";
    return result;
#else
    Collector collector(limits);
    auto& result=collector.result;
    result.columns=QStringList{"消息 ID","目的地","消息大小","消息体"};
    for (const auto& field:{profile.user,profile.password})
        if (field.contains('\n') || field.contains('\r') || field.contains(QChar(0)))
            fail("Artemis STOMP 登录字段包含换行或空字符。");

    const auto request=transport.webSocketRequest("/ws",{});
    QWebSocket socket;
    socket.setProxy(QNetworkProxy::NoProxy);
    socket.setSslConfiguration(request.sslConfiguration());
    constexpr int frameLimit=4*1024*1024;
    socket.setMaxAllowedIncomingFrameSize(frameLimit);
    socket.setMaxAllowedIncomingMessageSize(frameLimit);
    QEventLoop loop;
    QTimer deadline,stop;
    deadline.setSingleShot(true);
    stop.setInterval(30);
    QByteArray buffer;
    bool connected=false, subscribed=false, done=false;
    const auto end=[&](const QString& error=QString{}) {
        if (done) return;
        done=true;
        result.error=error;
        result.cancelled=cancel->load();
        loop.quit();
    };
    const auto send=[&](QByteArray frame) {
        frame.append('\0');
        if (socket.sendBinaryMessage(frame)<=0) end("Artemis STOMP 请求发送失败。");
        frame.fill('\0');
    };
    QObject::connect(&deadline,&QTimer::timeout,&loop,[&] {
        end(subscribed?QString{}:QString("Artemis STOMP 连接或订阅超时。"));
    });
    QObject::connect(&stop,&QTimer::timeout,&loop,[&] { if (cancel->load()) end(); });
    QObject::connect(&socket,&QWebSocket::disconnected,&loop,[&] { end("Artemis WebSocket 已断开。"); });
#if QT_VERSION >= QT_VERSION_CHECK(6,5,0)
    QObject::connect(&socket,&QWebSocket::errorOccurred,&loop,[&] {
#else
    QObject::connect(&socket,qOverload<QAbstractSocket::SocketError>(&QWebSocket::error),&loop,[&] {
#endif
        end("Artemis WebSocket 失败，请检查同源 /ws 路由。");
    });
    QObject::connect(&socket,&QWebSocket::connected,&loop,[&] {
        if (cancel->load()) { end(); return; }
        send("STOMP\naccept-version:1.2\nheart-beat:0,0\nhost:"+profile.host.toUtf8()+
             "\nlogin:"+profile.user.toUtf8()+"\npasscode:"+profile.password.toUtf8()+"\n\n");
    });
    const auto accept=[&](const QByteArray& chunk) {
        if (done) return;
        if (cancel->load()) { end(); return; }
        try {
            if (chunk.size()>frameLimit-buffer.size()) fail("Artemis STOMP 响应超限。");
            buffer+=chunk;
            while (auto frame=takeStompFrame(buffer)) {
                const auto& headers=frame->headers;
                if (frame->command=="ERROR") fail("Artemis 拒绝订阅，请检查组播地址和权限。");
                if (!connected && frame->command=="CONNECTED" && headers.value("version")=="1.2") {
                    connected=true;
                    QByteArray subscribe="SUBSCRIBE\nid:quesail\nreceipt:subscribe\nsubscription-type:MULTICAST"
                        "\nack:client-individual\nconsumer-window-size:0\ndestination:"+escapeStompHeader(command.address.toUtf8());
                    if (!command.filter.isEmpty()) subscribe+="\nselector:"+escapeStompHeader(command.filter.toUtf8());
                    send(subscribe+"\n\n");
                } else if (connected && frame->command=="RECEIPT" && headers.value("receipt-id")=="subscribe") {
                    if (!subscribed) deadline.start(command.seconds*1000);
                    subscribed=true;
                } else if (connected && frame->command=="MESSAGE" && headers.value("subscription")=="quesail") {
                    if (!subscribed) deadline.start(command.seconds*1000);
                    subscribed=true;
                    if (headers.value("destination")!=command.address.toUtf8() || headers.value("ack").isEmpty())
                        fail("Artemis 投递与临时订阅不一致。");
                    const auto cap=collector.limits.maxCellBytes;
                    const auto id=headers.value("message-id");
                    result.cellTruncated|=id.size()>cap || frame->body.size()>cap;
                    if (!collector.add({QString::fromUtf8(id.left(cap)),command.address,qint64(frame->body.size()),
                                        frame->body.left(cap)})) { end(); return; }
                    if (collector.result.rows.size()>=command.count) {
                        result.truncated=true;
                        end();
                        return;
                    }
                    // Only our temporary multicast queue is acknowledged.
                    send("ACK\nid:"+escapeStompHeader(headers.value("ack"))+"\n\n");
                } else fail("Artemis 返回了意外的 STOMP 帧。");
                if (done) return;
            }
        } catch (const std::exception& error) {
            end(QString::fromUtf8(error.what()));
        }
    };
    QObject::connect(&socket,&QWebSocket::textMessageReceived,&loop,[&](const QString& value) { accept(value.toUtf8()); });
    QObject::connect(&socket,&QWebSocket::binaryMessageReceived,&loop,accept);
    deadline.start(timeoutMs);
    stop.start();
#if QT_VERSION >= QT_VERSION_CHECK(6,4,0)
    QWebSocketHandshakeOptions options;
    options.setSubprotocols({"v12.stomp"});
    socket.open(request,options);
#else
    socket.open(request);
#endif
    if (!done) loop.exec();
    socket.abort();
    return result;
#endif
}

}
}
