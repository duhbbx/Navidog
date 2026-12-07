#pragma once

#include "http_json.hpp"
#include "quesail/rabbitmq_commands.hpp"

#include <QMap>
#include <optional>

namespace quesail { struct ArtemisCommand; }

namespace quesail::native {

struct StompFrame {
    QByteArray command;
    QMap<QByteArray,QByteArray> headers;
    QByteArray body;
};

// STOMP frame boundaries are independent of WebSocket message boundaries.
std::optional<StompFrame> takeStompFrame(QByteArray& buffer);
QByteArray escapeStompHeader(QByteArray value);
QByteArray rabbitMqStreamDestination(const QString& queue);
QueryResult rabbitMqStream(HttpJsonTransport&,const QByteArray& authorization,
                           const QString& user,const QString& password,
                           const RabbitMqMessageCommand&,QueryLimits,int timeoutMs,const Cancellation&);
QueryResult artemisSubscribe(HttpJsonTransport&,const ConnectionProfile&,const ArtemisCommand&,
                             QueryLimits,int timeoutMs,const Cancellation&);

}
