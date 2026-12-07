#include "rabbitmq_stomp.hpp"

#include "collector.hpp"

#ifdef NAVIDOG_HAS_RABBITMQ_STOMP
#include <QEventLoop>
#include <QNetworkProxy>
#include <QTimer>
#include <QWebSocket>
#endif

namespace navidog {

bool rabbitMqStreamAvailable() {
#ifdef NAVIDOG_HAS_RABBITMQ_STOMP
    return true;
#else
    return false;
#endif
}

namespace native {
namespace {
constexpr int maximumStompFrame=4*1024*1024;
constexpr int maximumStompHeaders=16*1024;

QByteArray unescape(const QByteArray& value) {
    QByteArray result;
    result.reserve(value.size());
    for (qsizetype i=0;i<value.size();++i) {
        const auto byte=value.at(i);
        if (byte!='\\') {
            result+=byte;
            continue;
        }
        if (++i==value.size()) fail("RabbitMQ STOMP 转义无效。");
        switch (value.at(i)) {
        case '\\': result+='\\'; break;
        case 'r': result+='\r'; break;
        case 'n': result+='\n'; break;
        case 'c': result+=':'; break;
        default: fail("RabbitMQ STOMP 转义无效。");
        }
    }
    return result;
}

}

QByteArray escapeStompHeader(QByteArray value) {
    value.replace("\\","\\\\");
    value.replace("\r","\\r");
    value.replace("\n","\\n");
    value.replace(":","\\c");
    return value;
}

QByteArray rabbitMqStreamDestination(const QString& queue) {
    auto name=queue.toUtf8();
    // RabbitMQ's STOMP destination parser decodes uppercase %2F only.
    if (name.contains("%2F")) fail("此队列名称无法在 RabbitMQ STOMP 中无歧义地表示。");
    name.replace("/","%2F");
    return "/amq/queue/"+escapeStompHeader(name);
}

std::optional<StompFrame> takeStompFrame(QByteArray& buffer) {
    auto begin=buffer.indexOf('\n');
    while (begin==0 || (begin==1 && buffer.startsWith('\r'))) {
        buffer.remove(0,begin+1);
        begin=buffer.indexOf('\n');
    }
    if (buffer.size()>maximumStompFrame) fail("RabbitMQ STOMP 响应超过读取上限。");
    if (begin<0) return {};
    StompFrame frame;
    frame.command=buffer.left(begin);
    if (frame.command.endsWith('\r')) frame.command.chop(1);
    if (frame.command.isEmpty() || frame.command.contains('\0')) fail("RabbitMQ STOMP 帧无效。");
    auto cursor=begin+1;
    for (;;) {
        const auto end=buffer.indexOf('\n',cursor);
        if (end>maximumStompHeaders || (end<0 && buffer.size()>maximumStompHeaders))
            fail("RabbitMQ STOMP 响应头超过读取上限。");
        if (end<0) return {};
        auto line=buffer.mid(cursor,end-cursor);
        cursor=end+1;
        if (line.endsWith('\r')) line.chop(1);
        if (line.isEmpty()) break;
        const auto colon=line.indexOf(':');
        if (colon<=0 || line.contains('\0')) fail("RabbitMQ STOMP 响应头无效。");
        const bool escaped=frame.command!="CONNECTED";
        const auto name=escaped?unescape(line.left(colon)):line.left(colon);
        if (!frame.headers.contains(name))
            frame.headers.insert(name,escaped?unescape(line.mid(colon+1)):line.mid(colon+1));
    }
    auto end=buffer.indexOf('\0',cursor);
    const auto length=frame.headers.constFind("content-length");
    if (length!=frame.headers.cend()) {
        bool valid=false;
        const auto size=length.value().toInt(&valid);
        if (!valid || size<0 || size>maximumStompFrame-cursor-1)
            fail("RabbitMQ STOMP 内容长度超限或无效。");
        end=cursor+size;
        if (end>=buffer.size()) return {};
        if (buffer.at(end)!='\0') fail("RabbitMQ STOMP 内容长度无效。");
    }
    if (end<0) return {};
    frame.body=buffer.mid(cursor,end-cursor);
    buffer.remove(0,end+1);
    return frame;
}

QueryResult rabbitMqStream(HttpJsonTransport& transport,const QByteArray& authorization,
                           const QString& user,const QString& password,
                           const RabbitMqMessageCommand& command,QueryLimits limits,int timeoutMs,
                           const Cancellation& cancel) {
#ifndef NAVIDOG_HAS_RABBITMQ_STOMP
    Q_UNUSED(transport);
    Q_UNUSED(authorization);
    Q_UNUSED(user);
    Q_UNUSED(password);
    Q_UNUSED(command);
    Q_UNUSED(limits);
    Q_UNUSED(timeoutMs);
    Q_UNUSED(cancel);
    QueryResult result;
    result.error="此版本缺少 Qt WebSockets，仍可浏览 RabbitMQ 目录。";
    return result;
#else
    Collector collector(limits);
    auto& result=collector.result;
    result.columns=QStringList{"Stream 位点","路由目的地","消息 ID","消息大小","消息体"};
    result.cancelled=cancel->load();
    if (result.cancelled) return result;
    for (const auto& field:{user,password,command.vhost})
        if (field.contains('\n') || field.contains('\r') || field.contains(QChar(0)))
            fail("RabbitMQ STOMP 登录字段包含换行或空字符。");

    const auto destinationPath=rabbitMqStreamDestination(command.name);
    auto request=transport.webSocketRequest("/ws",{{"Authorization",authorization}});
    QWebSocket socket;
    socket.setProxy(QNetworkProxy::NoProxy);
    socket.setSslConfiguration(request.sslConfiguration());
    socket.setMaxAllowedIncomingFrameSize(maximumStompFrame);
    socket.setMaxAllowedIncomingMessageSize(maximumStompFrame);
    QEventLoop loop;
    QTimer deadline,stop;
    deadline.setSingleShot(true);
    stop.setInterval(30);

    const auto count=qBound(1,qMin(command.count,collector.limits.maxRows),25);
    QByteArray buffer;
    bool connected=false, subscribed=false, finished=false;
    int received=0;
    const auto end=[&](const QString& error=QString{}) {
        if (finished) return;
        finished=true;
        result.error=error;
        result.cancelled=cancel->load();
        loop.quit();
    };
    const auto send=[&](QByteArray wire) {
        wire.append('\0');
        if (socket.sendTextMessage(QString::fromUtf8(wire))<=0) end("RabbitMQ STOMP 请求发送失败。");
        wire.fill('\0');
    };
    const auto clip=[&](const QByteArray& bytes) {
        result.cellTruncated|=bytes.size()>collector.limits.maxCellBytes;
        return bytes.left(collector.limits.maxCellBytes);
    };
    QObject::connect(&deadline,&QTimer::timeout,&loop,[&] {
        end(subscribed?QString{}:QString("RabbitMQ Web STOMP 连接或订阅超时。"));
    });
    QObject::connect(&stop,&QTimer::timeout,&loop,[&] {
        if (cancel->load()) end();
    });
    QObject::connect(&socket,&QWebSocket::disconnected,&loop,[&] {
        end("RabbitMQ Web STOMP 连接已断开。");
    });
#if QT_VERSION >= QT_VERSION_CHECK(6,5,0)
    QObject::connect(&socket,&QWebSocket::errorOccurred,&loop,[&] {
#else
    QObject::connect(&socket,qOverload<QAbstractSocket::SocketError>(&QWebSocket::error),&loop,[&] {
#endif
        end("RabbitMQ Web STOMP 请求失败，请检查同源 /ws 路由和 TLS 配置。");
    });
    QObject::connect(&socket,&QWebSocket::connected,&loop,[&] {
        if (cancel->load()) { end(); return; }
        send("STOMP\naccept-version:1.2\nheart-beat:0,0\nhost:"+command.vhost.toUtf8()+
             "\nlogin:"+user.toUtf8()+"\npasscode:"+password.toUtf8()+"\n\n");
    });
    const auto accept=[&](const QByteArray& chunk) {
        if (finished) return;
        if (cancel->load()) { end(); return; }
        try {
            if (chunk.size()>maximumStompFrame-buffer.size()) fail("RabbitMQ STOMP 响应超限。");
            buffer+=chunk;
            while (auto frame=takeStompFrame(buffer)) {
                const auto& headers=frame->headers;
                if (frame->command=="ERROR") fail("RabbitMQ 拒绝 Stream 订阅，请检查虚拟主机、队列和读取权限。");
                if (!connected && frame->command=="CONNECTED" && headers.value("version")=="1.2") {
                    connected=true;
                    // Use manual acknowledgements solely for bounded prefetch. This
                    // session never acknowledges messages or persists a reader offset.
                    send("SUBSCRIBE\nid:navidog\nreceipt:subscribe\nack:client-individual\nprefetch-count:"+
                         QByteArray::number(count)+"\ndestination:"+destinationPath+
                         "\nx-stream-offset:"+command.streamOffset+"\n\n");
                } else if (connected && frame->command=="RECEIPT" && headers.value("receipt-id")=="subscribe") {
                    if (!subscribed) deadline.start(command.seconds*1000);
                    subscribed=true;
                } else if (connected && frame->command=="MESSAGE" && headers.value("subscription")=="navidog") {
                    if (!subscribed) deadline.start(command.seconds*1000);
                    subscribed=true;
                    const auto offset=headers.value("x-stream-offset");
                    bool valid=false;
                    offset.toULongLong(&valid);
                    if (!valid) fail("服务端投递未携带 Stream 位点。");
                    const auto destination=headers.value("destination");
                    const auto routing=QByteArray::fromPercentEncoding(destination.mid(destination.lastIndexOf('/')+1));
                    if (command.key.isEmpty() || routing==command.key.toUtf8()) {
                        if (!collector.add({QString::fromLatin1(offset),QString::fromUtf8(clip(destination)),
                            QString::fromUtf8(clip(headers.value("amqp-message-id"))),qlonglong(frame->body.size()),
                            clip(frame->body)})) { end(); return; }
                    }
                    if (++received>=count) {
                        result.truncated=true;
                        end();
                        return;
                    }
                } else fail("RabbitMQ 返回了意外的 STOMP 帧。");
                if (finished) return;
            }
        } catch (const std::exception& error) {
            end(QString::fromUtf8(error.what()));
        }
    };
    QObject::connect(&socket,&QWebSocket::textMessageReceived,&loop,[&](const QString& data) { accept(data.toUtf8()); });
    QObject::connect(&socket,&QWebSocket::binaryMessageReceived,&loop,accept);
    deadline.start(timeoutMs);
    stop.start();
    socket.open(request);
    if (!finished) loop.exec();
    socket.abort();
    return result;
#endif
}

}
}
