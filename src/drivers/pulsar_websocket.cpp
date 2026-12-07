#include "pulsar_websocket.hpp"

#include "collector.hpp"

#ifdef NAVIDOG_HAS_PULSAR_WEBSOCKET
#include <QEventLoop>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QTimer>
#include <QUuid>
#include <QUrlQuery>
#include <QWebSocket>
#endif

namespace navidog::native {

QueryResult pulsarExchange(HttpJsonTransport& transport, const HttpHeaders& headers, const PulsarCommand& command,
                           QueryLimits limits, int connectionTimeout, const Cancellation& cancel,
                           const std::function<void(const QueryResult&)>& progress) {
#ifndef NAVIDOG_HAS_PULSAR_WEBSOCKET
    Q_UNUSED(transport);
    Q_UNUSED(headers);
    Q_UNUSED(command);
    Q_UNUSED(limits);
    Q_UNUSED(connectionTimeout);
    Q_UNUSED(cancel);
    Q_UNUSED(progress);
    QueryResult result;
    result.error="此版本缺少 Qt WebSockets，仍可浏览 Pulsar 目录和订阅状态。";
    return result;
#else
    Collector collector(limits);
    auto& result=collector.result;
    const bool publish=command.operation==PulsarCommand::Operation::Publish;
    if (cancel->load()) {
        result.cancelled=true;
        return result;
    }
    const auto context=QUuid::createUuid().toString(QUuid::Id128);
    QUrlQuery query;
    if (publish) {
        query.addQueryItem("sendTimeoutMillis",QString::number(connectionTimeout));
    } else {
        query.addQueryItem("receiverQueueSize","8");
        query.addQueryItem("readerName","navidog-"+context);
        query.addQueryItem("messageId",QString::fromLatin1(QUrl::toPercentEncoding(command.start)));
    }
    auto request=transport.webSocketRequest(command.socketPath,headers);
    auto url=request.url();
    url.setQuery(query);
    request.setUrl(url);

    QWebSocket socket;
    socket.setProxy(QNetworkProxy::NoProxy);
    socket.setSslConfiguration(request.sslConfiguration());
    socket.setMaxAllowedIncomingFrameSize(4*1024*1024);
    socket.setMaxAllowedIncomingMessageSize(4*1024*1024);
    QEventLoop loop;
    QTimer timeout, stop;
    timeout.setSingleShot(true);
    stop.setInterval(30);
    bool finished=false;
    bool connected=false;
    bool submitted=false;
    result.columns=publish ? QStringList{"Topic","消息 ID"} : QStringList{"消息 ID","发布时间","键","值","属性"};
    const auto clipText=[&](QString value) {
        const auto maxCharacters=collector.limits.maxCellBytes/int(sizeof(QChar));
        if (value.size()>maxCharacters) {
            value.truncate(maxCharacters);
            result.cellTruncated=true;
        }
        return value;
    };
    const auto end=[&](const QString& failure={}) {
        if (finished) return;
        finished=true;
        result.error=failure;
        result.executionUnknown=submitted && !result.affectedRows;
        if (result.executionUnknown)
            result.error="Pulsar 投递结果未知，请核对后再尝试。"+failure;
        result.cancelled=cancel->load() && !result.executionUnknown && !result.affectedRows;
        loop.quit();
    };
    QObject::connect(&timeout,&QTimer::timeout,&loop,[&] {
        if (!connected) end("Pulsar WebSocket 连接超时。");
        else if (publish) end("等待 Broker 确认超时。");
        else end();
    });
    QObject::connect(&stop,&QTimer::timeout,&loop,[&] { if (cancel->load()) end(); });
    QObject::connect(&socket,&QWebSocket::disconnected,&loop,[&] { end("Pulsar WebSocket 已断开。"); });
#if QT_VERSION >= QT_VERSION_CHECK(6,5,0)
    QObject::connect(&socket,&QWebSocket::errorOccurred,&loop,[&] { end("Pulsar WebSocket 失败。请检查连接和服务端 WebSocket 配置。"); });
#else
    QObject::connect(&socket,qOverload<QAbstractSocket::SocketError>(&QWebSocket::error),&loop,
                     [&] { end("Pulsar WebSocket 失败。请检查连接和服务端 WebSocket 配置。"); });
#endif
    QObject::connect(&socket,&QWebSocket::connected,&loop,[&] {
        connected=true;
        if (cancel->load()) { end(); return; }
        timeout.start(publish ? connectionTimeout : command.seconds*1000);
        if (!publish) return;
        QJsonObject message{{"payload",QString::fromLatin1(command.payload.toBase64())},{"context",context}};
        if (command.keySpecified) message["key"]=command.key;
        submitted=socket.sendTextMessage(QString::fromUtf8(QJsonDocument(message).toJson(QJsonDocument::Compact)))>0;
        if (!submitted) end("Pulsar 客户端未能发送消息。");
    });
    QObject::connect(&socket,&QWebSocket::textMessageReceived,&loop,[&](const QString& wire) {
        if (finished) return;
        if (cancel->load() && !publish) { end(); return; }
        const auto doc=QJsonDocument::fromJson(wire.toUtf8());
        const auto object=doc.object();
        const auto messageId=object.value("messageId").toString();
        if (publish) {
            if (!doc.isObject() || object.value("context").toString()!=context ||
                object.value("result")!="ok" || messageId.isEmpty()) {
                end("Pulsar 未确认消息已写入。");
                return;
            }
            result.affectedRows=1;
            collector.add({clipText(command.topic),clipText(messageId)});
            end();
            return;
        }
        const auto encoded=object.value("payload");
        const auto payload=QByteArray::fromBase64Encoding(encoded.toString().toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
        if (!doc.isObject() || messageId.isEmpty() || messageId.size()>4096 || !encoded.isString() || !payload) {
            end("Pulsar 返回了无效的消息。");
            return;
        }
        const auto key=object.value("key");
        if (!command.keySpecified || (key.isString() && key.toString()==command.key)) {
            const auto take=qMin<qsizetype>(collector.limits.maxCellBytes,payload.decoded.size());
            result.cellTruncated|=take<payload.decoded.size();
            const auto properties=QString::fromUtf8(QJsonDocument(object.value("properties").toObject()).toJson(QJsonDocument::Compact));
            if (!collector.add({clipText(messageId),clipText(object.value("publishTime").toString()),
                    key.isString()?QVariant(clipText(key.toString())):QVariant{},payload.decoded.left(take),clipText(properties)})) {
                end();
                return;
            }
            if (progress) progress(result);
            if (result.rows.size()>=collector.limits.maxRows) {
                result.truncated=true;
                end();
                return;
            }
        }
        // Reader acknowledgements are flow control for this temporary reader.
        const QJsonObject received{{"messageId",messageId}};
        if (socket.sendTextMessage(QString::fromUtf8(QJsonDocument(received).toJson(QJsonDocument::Compact)))<=0)
            end("Pulsar 读取确认发送失败。");
    });
    timeout.start(connectionTimeout);
    stop.start();
    socket.open(request);
    if (!finished) loop.exec();
    socket.abort();
    return result;
#endif
}

}
