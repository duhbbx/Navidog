#pragma once
#include <QByteArray>
#include <QStringList>
#include <QVector>

namespace navidog {
struct RedisCommand {
    QVector<QByteArray> arguments;
    QString error;
};
enum class RedisConsoleCommand { Ordinary, SwitchDatabase, FlushDatabase, FlushInstance };
RedisCommand parseRedisCommand(const QString&);
RedisConsoleCommand classifyRedisConsoleCommand(const RedisCommand &);
bool isRedisReadCommand(const QVector<QByteArray>&);
QStringList redisCommandNames();
QString quoteRedisArgument(const QByteArray&);
}
