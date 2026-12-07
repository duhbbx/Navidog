#pragma once
#include "quesail/database_types.hpp"
#include <QByteArray>
#include <QStringList>
#include <QVector>

namespace quesail {
struct RedisCommand {
    QVector<QByteArray> arguments;
    QString error;
};
enum class RedisConsoleCommand { Ordinary, SwitchDatabase, FlushDatabase, FlushInstance };
RedisCommand parseRedisCommand(const QString&);
RedisConsoleCommand classifyRedisConsoleCommand(const RedisCommand &);
bool isRedisReadCommand(const QVector<QByteArray>&);
bool supportsClusterLogicalDatabases(DatabaseKind,const QString& version);
QStringList redisCommandNames();
QString quoteRedisArgument(const QByteArray&);
}
