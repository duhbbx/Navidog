#include "quesail/redis_commands.hpp"
#include <QSet>
#include <QVersionNumber>

namespace quesail {
RedisCommand parseRedisCommand(const QString& line) {
    RedisCommand command;
    const auto text = line.toUtf8();
    const auto hex = [](char value) {
        if (value >= '0' && value <= '9') return value - '0';
        if (value >= 'a' && value <= 'f') return value - 'a' + 10;
        if (value >= 'A' && value <= 'F') return value - 'A' + 10;
        return -1;
    };
    const auto space = [](char value) { return value == ' ' || value == '\t' || value == '\r'; };
    for (int i = 0; i < text.size();) {
        if (space(text[i])) { ++i; continue; }
        if (command.arguments.isEmpty() && text[i] == '#') break;
        QByteArray argument;
        char quote = 0;
        while (i < text.size()) {
            const char value = text[i++];
            if (!quote && space(value)) break;
            if (value == quote) {
                quote = 0;
                if (i < text.size() && !space(text[i])) command.error = "引号结束后需要空格";
                break;
            }
            if (!quote && (value == '"' || value == '\'')) { quote = value; continue; }
            if (value != '\\' || !quote) { argument += value; continue; }
            if (i == text.size()) break;
            const char escaped = text[i++];
            if (quote == '\'') {
                if (escaped != '\'') argument += '\\';
                argument += escaped;
            } else if (escaped == 'x' && i + 1 < text.size() && hex(text[i]) >= 0 && hex(text[i + 1]) >= 0) {
                argument += char(hex(text[i]) * 16 + hex(text[i + 1]));
                i += 2;
            } else {
                switch (escaped) {
                case 'n': argument += '\n'; break;
                case 'r': argument += '\r'; break;
                case 't': argument += '\t'; break;
                case 'b': argument += '\b'; break;
                case 'a': argument += '\a'; break;
                default: argument += escaped; break;
                }
            }
        }
        if (quote) command.error = "命令参数的引号未闭合";
        if (!command.error.isEmpty()) break;
        command.arguments << argument;
    }
    if (command.error.isEmpty() && !command.arguments.isEmpty()) {
        struct Arity { const char* name; int min; int max; };
        static constexpr Arity common[] = {
            {"PING", 0, 1}, {"GET", 1, 1}, {"TYPE", 1, 1}, {"TTL", 1, 1},
            {"SET", 2, -1}, {"DEL", 1, -1}, {"EXISTS", 1, -1}, {"HGET", 2, 2},
            {"LRANGE", 3, 3}, {"SADD", 2, -1}, {"DBSIZE", 0, 0},
        };
        const auto name = command.arguments.first().toUpper();
        const auto count = command.arguments.size() - 1;
        if (name == "FLUSHDB" || name == "FLUSHALL") {
            const auto mode = command.arguments.value(1).toUpper();
            if (count > 1 || (count == 1 && mode != "SYNC" && mode != "ASYNC"))
                command.error = "清库命令只接受可选参数 SYNC 或 ASYNC";
        }
        for (const auto& arity : common)
            if (name == arity.name && (count < arity.min || (arity.max >= 0 && count > arity.max))) {
                command.error = "Redis 命令参数数量不正确";
                break;
            }
    }
    return command;
}

RedisConsoleCommand classifyRedisConsoleCommand(const RedisCommand &command) {
    const auto verb = command.arguments.value(0).toUpper();
    if (verb == "SELECT" || verb == "RESET") return RedisConsoleCommand::SwitchDatabase;
    if (verb == "FLUSHDB") return RedisConsoleCommand::FlushDatabase;
    if (verb == "FLUSHALL") return RedisConsoleCommand::FlushInstance;
    return RedisConsoleCommand::Ordinary;
}

bool isRedisReadCommand(const QVector<QByteArray>& arguments) {
    static const QSet<QByteArray> reads{
        "PING", "ECHO", "INFO", "DBSIZE", "SCAN", "TYPE", "EXISTS", "TTL", "PTTL",
        "GET", "MGET", "GETRANGE", "STRLEN", "HGET", "HMGET", "HEXISTS", "HLEN", "HSCAN",
        "LINDEX", "LLEN", "LRANGE", "SCARD", "SISMEMBER", "SMISMEMBER", "SSCAN",
        "ZCARD", "ZCOUNT", "ZLEXCOUNT", "ZRANGE", "ZREVRANGE", "ZRANGEBYSCORE",
        "ZSCORE", "ZMSCORE", "ZRANK", "ZREVRANK", "ZSCAN", "XRANGE", "XREVRANGE", "XLEN",
        "XPENDING", "SELECT"
    };
    if (arguments.isEmpty()) return false;
    const auto verb = arguments.front().toUpper();
    if (reads.contains(verb)) return true;
    if (arguments.size() < 2) return false;
    const auto subcommand = arguments.at(1).toUpper();
    if (verb == "CLIENT") return subcommand == "LIST" || subcommand == "INFO" || subcommand == "ID";
    if (verb == "SLOWLOG") return subcommand == "GET" || subcommand == "LEN";
    if (verb == "MEMORY") return subcommand == "USAGE" || subcommand == "STATS";
    if (verb == "OBJECT") return subcommand == "ENCODING" || subcommand == "FREQ" ||
                                 subcommand == "IDLETIME" || subcommand == "REFCOUNT";
    if (verb == "XINFO") return subcommand == "STREAM" || subcommand == "GROUPS" ||
                                subcommand == "CONSUMERS";
    return false;
}

bool supportsClusterLogicalDatabases(DatabaseKind kind,const QString& version) {
    return kind==DatabaseKind::Valkey && QVersionNumber::fromString(version)>=QVersionNumber(9,0);
}

QStringList redisCommandNames() {
    return {"APPEND", "DBSIZE", "DECR", "DEL", "EXISTS", "EXPIRE", "GET", "GETDEL",
            "HDEL", "HEXISTS", "HGET", "HGETALL", "HKEYS", "HLEN", "HSCAN", "HSET",
            "INCR", "INFO", "LINDEX", "LLEN", "LPOP", "LPUSH", "LRANGE", "MGET",
            "MSET", "PERSIST", "PING", "PTTL", "PUBLISH", "RENAME", "RPOP", "RPUSH", "SADD",
            "SCAN", "SCARD", "SELECT", "SET", "SISMEMBER", "SMEMBERS", "SLOWLOG", "SREM", "SSCAN", "STRLEN",
            "TTL", "TYPE", "UNLINK", "XADD", "XLEN", "XRANGE", "ZADD", "ZCARD", "ZRANGE",
            "ZREM", "ZSCAN", "ZSCORE"};
}

QString quoteRedisArgument(const QByteArray& value) {
    QByteArray quoted(1, '"');
    for (const unsigned char byte : value) {
        if (byte < 32 || byte > 126) quoted += "\\x" + QByteArray(1, char(byte)).toHex();
        else {
            if (byte == '"' || byte == '\\') quoted += '\\';
            quoted += char(byte);
        }
    }
    return QString::fromLatin1(quoted + '"');
}
}
