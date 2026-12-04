#include "navidog/database.hpp"
#include "navidog/redis_commands.hpp"
#include "navidog/driver_packages.hpp"
#include <QCoreApplication>
#include <QDeadlineTimer>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QLibrary>
#include <QSslCertificate>
#include <QSslConfiguration>
#include <QSslSocket>
#include <QTcpSocket>
#if __has_include(<hiredis.h>)
#include <hiredis.h>
#else
#include <hiredis/hiredis.h>
#endif
#include <QSet>
#include <algorithm>
#include <limits>

namespace navidog {
namespace {
using Reply = std::unique_ptr<redisReply, decltype(&freeReplyObject)>;

#ifdef NAVIDOG_MANAGED_REDIS
QString redisLibraryPath() {
    const auto name = redisPackageLibraryName();
    const auto installed = QDir(driverPackageDirectory(DriverPackage::Redis)).filePath(name);
    if (QFileInfo(installed).isFile()) return installed;
    const auto app = QDir(QCoreApplication::applicationDirPath());
    const auto adjacent = app.filePath("driver-runtime/redis/" + name);
    if (QFileInfo(adjacent).isFile()) return adjacent;
#ifdef Q_OS_MACOS
    const auto buildTree = app.filePath("../../../driver-runtime/redis/" + name);
    if (QFileInfo(buildTree).isFile()) return buildTree;
#endif
    return {};
}
#endif


[[noreturn]] void fail(const QString& message) {
    throw std::runtime_error(message.toStdString());
}

struct RedisApi {
#ifdef NAVIDOG_MANAGED_REDIS
    QLibrary library{redisLibraryPath()};
    template<class F> F symbol(const char* name) {
        if (library.fileName().isEmpty()) fail("请在「工具 → 驱动与运行时」安装 Redis 原生驱动");
        auto address = library.resolve(name);
        if (!address) fail("无法加载 Redis 原生驱动：" + library.errorString());
        return reinterpret_cast<F>(address);
    }
#define REDIS_FUNCTION(name) decltype(&::name) name = symbol<decltype(&::name)>(#name)
#else
#define REDIS_FUNCTION(name) decltype(&::name) name = &::name
#endif
    REDIS_FUNCTION(redisReaderCreate);
    REDIS_FUNCTION(redisReaderFree);
    REDIS_FUNCTION(redisReaderFeed);
    REDIS_FUNCTION(redisReaderGetReply);
    REDIS_FUNCTION(freeReplyObject);
#undef REDIS_FUNCTION
};

RedisApi& redisApi() {
    static RedisApi api;
    return api;
}

QByteArray replyBytes(const redisReply& reply) {
    return reply.str ? QByteArray(reply.str, qsizetype(reply.len)) : QByteArray{};
}

class RedisDatabase final : public Database {
    RedisApi& api_ = redisApi();
    std::unique_ptr<QTcpSocket> socket_;
    std::unique_ptr<redisReader, decltype(&redisReaderFree)> reader_{nullptr, api_.redisReaderFree};
    int readTimeoutMs_ = 5000, writeTimeoutMs_ = 5000;
    QString version_;
    bool readOnly_ = false;

    static bool permittedRead(const QVector<QByteArray>& arguments) {
        static const QSet<QByteArray> reads{
            "PING", "ECHO", "INFO", "DBSIZE", "SCAN", "TYPE", "EXISTS", "TTL", "PTTL",
            "GET", "MGET", "GETRANGE", "STRLEN", "HGET", "HMGET", "HEXISTS", "HLEN", "HSCAN",
            "LINDEX", "LLEN", "LRANGE", "SCARD", "SISMEMBER", "SMISMEMBER", "SSCAN",
            "ZCARD", "ZCOUNT", "ZLEXCOUNT", "ZRANGE", "ZREVRANGE", "ZRANGEBYSCORE",
            "ZSCORE", "ZMSCORE", "ZRANK", "ZREVRANK", "ZSCAN", "XRANGE", "XREVRANGE", "XLEN",
            "XPENDING", "SELECT"
        };
        const auto verb = arguments.first().toUpper();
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

    Reply command(const QVector<QByteArray>& arguments) {
        constexpr qint64 wireLimit = 16 * 1024 * 1024;
        QByteArray wire = '*' + QByteArray::number(arguments.size()) + "\r\n";
        for (const auto& argument : arguments) {
            if (argument.size() + 32 > wireLimit - wire.size()) fail("Redis 请求超过大小限制");
            wire += '$' + QByteArray::number(argument.size()) + "\r\n" + argument + "\r\n";
        }
        const auto ioError = [this](const QString& message) {
            const auto reason = socket_->errorString();
            socket_->abort();
            fail(message + "：" + reason);
        };
        if (socket_->write(wire) != wire.size()) ioError("Redis 写入失败");
        QDeadlineTimer writeDeadline(writeTimeoutMs_);
        while (socket_->bytesToWrite()) {
            if (writeDeadline.hasExpired() || !socket_->waitForBytesWritten(int(writeDeadline.remainingTime())))
                ioError("Redis 写入超时或连接已关闭");
        }
        QDeadlineTimer readDeadline(readTimeoutMs_);
        qint64 received = 0;
        for (;;) {
            void *parsed = nullptr;
            if (api_.redisReaderGetReply(reader_.get(), &parsed) != REDIS_OK) {
                socket_->abort();
                fail("Redis 响应格式无效：" + QString::fromUtf8(reader_->errstr));
            }
            if (parsed) return Reply(static_cast<redisReply*>(parsed), api_.freeReplyObject);
            if (readDeadline.hasExpired() ||
                (!socket_->bytesAvailable() && !socket_->waitForReadyRead(int(readDeadline.remainingTime()))))
                ioError("Redis 读取超时或连接已关闭");

            const auto bytes = socket_->read(65536);
            received += bytes.size();
            if (received > wireLimit) {
                socket_->abort();
                fail("Redis 单次响应超过 16 MiB，请缩小读取范围");
            }
            if (bytes.isEmpty() || api_.redisReaderFeed(reader_.get(), bytes.constData(), size_t(bytes.size())) != REDIS_OK)
                ioError("Redis 无法读取响应");
        }
    }

    void connectTransport(const ConnectionProfile& profile) {
        const auto host = profile.transportHost.isEmpty() ? profile.host : profile.transportHost;
        const auto port = quint16(profile.transportPort ? profile.transportPort : profile.port);
        const auto timeout = qBound(1, profile.advanced.connectTimeout, 300) * 1000;
        if (!profile.tls) {
            socket_ = std::make_unique<QTcpSocket>();
            socket_->setReadBufferSize(128 * 1024);
            socket_->connectToHost(host, port);
            if (socket_->state() != QAbstractSocket::ConnectedState && !socket_->waitForConnected(timeout))
                fail("Redis TCP 连接失败：" + socket_->errorString());
            return;
        }

        if (!QSslSocket::supportsSsl()) fail("此构建未加载 TLS 后端");
        auto tls = std::make_unique<QSslSocket>();
        tls->setReadBufferSize(128 * 1024);
        if (!profile.ssl.caFile.isEmpty()) {
            QFile bundle(profile.ssl.caFile);
            if (!bundle.open(QIODevice::ReadOnly) || bundle.size() > 1024 * 1024)
                fail("无法读取 Redis CA 证书或文件超过 1 MiB");
            const auto certificates = QSslCertificate::fromData(bundle.read(1024 * 1024 + 1));
            if (certificates.isEmpty()) fail("Redis CA 文件中没有 PEM 证书");
            auto configuration = tls->sslConfiguration();
            configuration.addCaCertificates(certificates);
            tls->setSslConfiguration(configuration);
        }
        tls->setPeerVerifyMode(QSslSocket::VerifyPeer);
        const auto peer = profile.ssl.serverName.isEmpty() ? profile.host : profile.ssl.serverName;
        tls->connectToHostEncrypted(host, port, peer);
        if (!tls->waitForEncrypted(timeout)) {
            const auto errors = tls->sslHandshakeErrors();
            fail("Redis TLS 连接失败：" + (errors.isEmpty() ? tls->errorString() : errors.first().errorString()));
        }
        socket_ = std::move(tls);
    }

    Reply checked(const QVector<QByteArray>& arguments) {
        auto reply = command(arguments);
        if (reply->type == REDIS_REPLY_ERROR) fail(QString::fromUtf8(replyBytes(*reply)));
        return reply;
    }

    static void append(QueryResult& result, const QueryLimits& limits,
                       const redisReply& reply, const QString& path = {}, int depth = 0) {
        if (result.rows.size() >= limits.maxRows || depth > 32) { result.truncated = true; return; }
        if (reply.type == REDIS_REPLY_ARRAY && reply.elements) {
            for (size_t i = 0; i < reply.elements && !result.truncated; ++i)
                append(result, limits, *reply.element[i], path + "/" + QString::number(i + 1), depth + 1);
            return;
        }
        QVariant value;
        if (reply.type == REDIS_REPLY_INTEGER) value = qlonglong(reply.integer);
        else if (reply.type == REDIS_REPLY_ARRAY) value = "[]";
        else if (reply.type != REDIS_REPLY_NIL) {
            const auto limit = size_t(qMax(0, limits.maxCellBytes));
            result.cellTruncated |= reply.len > limit;
            const QByteArray bytes(reply.str ? reply.str : "", qsizetype(qMin(reply.len, limit)));
            const auto decoded = QString::fromUtf8(bytes);
            value = decoded.toUtf8() == bytes ? decoded : quoteRedisArgument(bytes);
        }
        const auto bytes = qint64(path.size() + value.toString().size()) * 2 + 64;
        if (result.cachedBytes + bytes > limits.maxBytes) { result.truncated = true; return; }
        result.cachedBytes += bytes;
        result.rows << QVector<QVariant>{path, value};
    }

public:
    explicit RedisDatabase(const ConnectionProfile& profile) : readOnly_(profile.readOnly) {
        reader_.reset(api_.redisReaderCreate());
        if (!reader_) fail("无法分配 Redis 响应解析器");
        reader_->maxelements = 65536;
        readTimeoutMs_ = qBound(1, profile.advanced.readTimeout ? profile.advanced.readTimeout : 5, 300) * 1000;
        writeTimeoutMs_ = qBound(1, profile.advanced.writeTimeout ? profile.advanced.writeTimeout : 5, 300) * 1000;
        connectTransport(profile);
        if (!profile.password.isEmpty()) {
            QVector<QByteArray> credentials{"AUTH"};
            if (!profile.user.isEmpty()) credentials << profile.user.toUtf8();
            credentials << profile.password.toUtf8();
            auto reply = command(credentials);
            if (reply->type == REDIS_REPLY_ERROR) fail("Redis 认证失败，请检查 ACL 用户和密码");
        }
        if (!profile.database.isEmpty() && profile.database.toInt() != 0)
            checked({"SELECT", profile.database.toUtf8()});
        auto info = command({"INFO", "SERVER"});
        QString valkeyVersion;
        QByteArray mode;
        if (info->type == REDIS_REPLY_STRING) {
            for (const auto& line : replyBytes(*info).split('\n')) {
                if (line.startsWith("redis_version:")) version_ = QString::fromLatin1(line.mid(14).trimmed());
                else if (line.startsWith("valkey_version:")) valkeyVersion = QString::fromLatin1(line.mid(15).trimmed());
                else if (line.startsWith("redis_mode:")) mode = line.mid(11).trimmed();
                else if (line.startsWith("server_mode:")) mode = line.mid(12).trimmed();
            }
        }
        if (profile.driver == DatabaseKind::Valkey) {
            if (valkeyVersion.isEmpty()) fail("未识别到 Valkey，请确认服务类型及 INFO SERVER 权限");
            if (mode != "standalone") fail("此 Valkey 适配器支持单节点服务");
            version_ = valkeyVersion;
        } else if (mode == "cluster" || mode == "sentinel") {
            fail("当前 Redis 连接类型要求单机实例，发现了 " + QString::fromLatin1(mode) + " 模式");
        }
    }

    QueryResult execute(const QString& text, QueryLimits limits, const Cancellation& cancel) override {
        QueryResult result;
        const auto parsed = parseRedisCommand(text);
        if (cancel->load()) { result.cancelled = true; return result; }
        if (!parsed.error.isEmpty()) { result.error = parsed.error; return result; }
        if (parsed.arguments.isEmpty()) return result;
        const auto verb = parsed.arguments.first().toUpper();
        if (verb == "KEYS" || verb == "FLUSHDB" || verb == "FLUSHALL") {
            result.error = verb == "KEYS" ? "请使用 SCAN 或 Redis 键浏览器检索键"
                                          : "Redis 工作台已禁用清库命令";
            return result;
        }
        if (readOnly_ && !permittedRead(parsed.arguments)) {
            result.error = "Redis 只读连接只允许受支持的读取命令";
            return result;
        }
        static const QSet<QByteArray> streaming{"MONITOR", "SUBSCRIBE", "PSUBSCRIBE", "SSUBSCRIBE",
                                                 "HELLO", "SYNC", "PSYNC", "AUTH"};
        if (streaming.contains(verb)) {
            result.error = verb == "AUTH" ? "请在连接设置中提供 Redis 凭据" : "命令控制台仅支持普通 Redis 请求和响应";
            return result;
        }
        auto reply = command(parsed.arguments);
        result.cancelled = cancel->load();
        if (result.cancelled) return result;
        if (reply->type == REDIS_REPLY_ERROR) { result.error = QString::fromUtf8(replyBytes(*reply)); return result; }
        result.columns = QStringList{"位置", "返回值"};
        append(result, limits, *reply);
        return result;
    }

    QueryResult redisScan(const RedisScanRequest& request, QueryLimits limits,
                          const Cancellation& cancel) override {
        QueryResult result;
        if (cancel->load()) { result.cancelled = true; return result; }
        if (request.cursor.isEmpty() || request.cursor.size() > 20 ||
            !std::all_of(request.cursor.cbegin(), request.cursor.cend(), [](char ch) { return ch >= '0' && ch <= '9'; }) ||
            request.pattern.size() > 4096)
            fail("Redis 扫描游标或匹配模式无效");

        QVector<QByteArray> arguments{"SCAN", request.cursor, "COUNT", "64"};
        if (!request.pattern.isEmpty()) arguments << "MATCH" << request.pattern;
        auto reply = checked(arguments);
        if (cancel->load()) { result.cancelled = true; return result; }
        if (reply->type != REDIS_REPLY_ARRAY || reply->elements != 2 ||
            reply->element[0]->type != REDIS_REPLY_STRING || reply->element[1]->type != REDIS_REPLY_ARRAY)
            fail("Redis SCAN 返回了意外的结果");

        const auto& keys = *reply->element[1];
        for (size_t index = 0; index < keys.elements; ++index) {
            const auto& item = *keys.element[index];
            if (item.type != REDIS_REPLY_STRING) fail("Redis SCAN 返回了非字符串键");
            if (item.len > size_t(qMax(0, limits.maxCellBytes))) {
                result.cellTruncated = true;
                continue;
            }
            const auto cost = qint64(item.len) * 3 + 64;
            if (result.rows.size() >= limits.maxRows || cost > limits.maxBytes - result.cachedBytes)
                fail("单次扫描结果超过浏览预算，请缩小匹配范围");
            result.rows << QVector<QVariant>{replyBytes(item)};
            result.cachedBytes += cost;
        }
        result.redisNextCursor = replyBytes(*reply->element[0]);
        return result;
    }

    QueryResult redisKeys(QueryLimits limits, const Cancellation& cancel) override {
        QueryResult result;
        QByteArray cursor = "0";
        QSet<QByteArray> seen;
        for (int batch = 0; batch < 24 && !cancel->load(); ++batch) {
            auto reply = checked({"SCAN", cursor, "COUNT", "128"});
            if (reply->type != REDIS_REPLY_ARRAY || reply->elements != 2 ||
                reply->element[0]->type != REDIS_REPLY_STRING || reply->element[1]->type != REDIS_REPLY_ARRAY)
                fail("Redis SCAN 返回了意外的结果");
            cursor = replyBytes(*reply->element[0]);
            const auto& keys = *reply->element[1];
            for (size_t i = 0; i < keys.elements; ++i) {
                const auto& item = *keys.element[i];
                if (item.type != REDIS_REPLY_STRING) continue;
                const auto cost = qint64(item.len) * 3 + 64;
                if (size_t(qMax(0, limits.maxCellBytes)) < item.len) {
                    result.cellTruncated = true;
                    continue;
                }
                const auto key = replyBytes(item);
                if (seen.contains(key)) continue;
                if (result.rows.size() >= limits.maxRows || result.cachedBytes + cost > limits.maxBytes) {
                    result.truncated = true;
                    return result;
                }
                seen.insert(key);
                result.rows << QVector<QVariant>{key};
                result.cachedBytes += cost;
            }
            if (cursor == "0") break;
        }
        result.cancelled = cancel->load();
        result.truncated = cursor != "0" || result.cellTruncated;
        return result;
    }

    QueryResult redisPreview(const QByteArray& key, QueryLimits limits, const Cancellation& cancel,
                             const RedisValuePage& page) override {
        QueryResult result;
        if (cancel->load()) { result.cancelled = true; return result; }
        const auto type = replyBytes(*checked({"TYPE", key}));
        if (type == "none") { result.error = "此键已不存在，请刷新键列表"; return result; }
        result.redisType = QString::fromLatin1(type);
        const auto ttl = command({"PTTL", key});
        if (ttl->type == REDIS_REPLY_INTEGER) result.redisTtlMs = ttl->integer;
        if (result.redisTtlMs == -2) { result.error = "此键已不存在，请刷新键列表"; return result; }

        const int count = qBound(1, limits.maxRows, 100);
        const auto countArg = QByteArray::number(count);
        const auto cursor = page.cursor.isEmpty() ? QByteArray("0") : page.cursor;
        const auto separator = cursor.indexOf(':');
        const auto serverCursor = separator < 0 ? cursor : cursor.left(separator);
        if (page.streamGroups && type != "stream") { result.error = "此键已不是 Stream"; return result; }
        const int cellLimit = qBound(1, limits.maxCellBytes, 1024 * 1024);
        const auto offset = [&] {
            bool numeric = false;
            const auto index = cursor.toLongLong(&numeric);
            if (!numeric || index < 0 || index > std::numeric_limits<qint64>::max() - cellLimit - count)
                fail("Redis 预览位置无效");
            return index;
        };

        QVector<QByteArray> arguments;
        qint64 start = 0;
        if (page.streamGroups && type == "stream") {
            result.columns = QStringList{"消费者组", "消费者", "待确认", "最后投递 ID", "滞后"};
            arguments = {"XINFO", "GROUPS", key};
        } else if (type == "string") {
            result.columns = QStringList{"值"};
            start = offset();
            arguments = {"GETRANGE", key, QByteArray::number(start), QByteArray::number(start + cellLimit - 1)};
        } else if (type == "list") {
            result.columns = QStringList{"索引", "值"};
            start = offset();
            arguments = {"LRANGE", key, QByteArray::number(start), QByteArray::number(start + count - 1)};
        } else if (type == "hash" || type == "set") {
            result.columns = type == "hash" ? QStringList{"字段", "值"} : QStringList{"成员"};
            arguments = {type == "hash" ? "HSCAN" : "SSCAN", key, serverCursor, "COUNT", countArg};
        } else if (type == "zset") {
            result.columns = QStringList{"成员", "Score"};
            start = offset();
            if (page.minimumScore.isEmpty() && page.maximumScore.isEmpty()) {
                arguments = {page.descending ? "ZREVRANGE" : "ZRANGE", key,
                    QByteArray::number(start), QByteArray::number(start + count - 1), "WITHSCORES"};
            } else {
                const auto min = page.minimumScore.isEmpty() ? QByteArray("-inf") : page.minimumScore;
                const auto max = page.maximumScore.isEmpty() ? QByteArray("+inf") : page.maximumScore;
                arguments = {page.descending ? "ZREVRANGEBYSCORE" : "ZRANGEBYSCORE", key,
                    page.descending ? max : min, page.descending ? min : max, "WITHSCORES",
                    "LIMIT", QByteArray::number(start), countArg};
            }
        } else if (type == "stream") {
            result.columns = QStringList{"消息 ID", "字段与值"};
            arguments = {"XRANGE", key, page.cursor.isEmpty() ? QByteArray("-") : cursor, "+", "COUNT", countArg};
        } else {
            result.error = "此类型暂无结构化预览";
            return result;
        }

        if (cancel->load()) { result.cancelled = true; return result; }
        const auto value = checked(arguments);
        const auto cell = [&](const redisReply& reply) -> QVariant {
            if (reply.type == REDIS_REPLY_INTEGER) return qlonglong(reply.integer);
            if (reply.type == REDIS_REPLY_NIL) return {};
            const auto size = qMin(reply.len, size_t(cellLimit));
            result.cellTruncated |= size < reply.len;
            const QByteArray bytes(reply.str ? reply.str : "", qsizetype(size));
            const auto decoded = QString::fromUtf8(bytes);
            return decoded.toUtf8() == bytes && !bytes.contains('\0') ? decoded : quoteRedisArgument(bytes);
        };
        const auto row = [&](QVector<QVariant> fields) {
            qint64 bytes = 64;
            for (const auto& field : fields) bytes += qint64(field.toString().size()) * 2 + 32;
            if (result.rows.size() >= limits.maxRows || bytes > limits.maxBytes - result.cachedBytes) {
                result.truncated = true;
                return false;
            }
            result.cachedBytes += bytes;
            result.rows << std::move(fields);
            return true;
        };
        if (type == "string") {
            if (value->type != REDIS_REPLY_STRING) fail("Redis 字符串预览结果无效");
            const auto length = command({"STRLEN", key});
            const auto next = start + qint64(value->len);
            const auto more = length->type == REDIS_REPLY_INTEGER ? length->integer > next
                                                                 : value->len >= size_t(cellLimit);
            if (row({cell(*value)}) && more) {
                result.redisNextCursor = QByteArray::number(next);
                result.truncated = true;
            }
        } else if (type == "stream") {
            if (value->type != REDIS_REPLY_ARRAY) fail("Redis Stream 结果无效");
            if (page.streamGroups) {
                static const QList<QByteArray> columns{"name", "consumers", "pending", "last-delivered-id", "lag"};
                for (size_t index = 0; index < value->elements; ++index) {
                    const auto &group = *value->element[index];
                    if (group.type != REDIS_REPLY_ARRAY || group.elements % 2) fail("Redis Stream 消费者组格式无效");
                    QVector<QVariant> fields(columns.size());
                    for (size_t field = 0; field < group.elements; field += 2) {
                        const auto column = columns.indexOf(replyBytes(*group.element[field]));
                        if (column >= 0) fields[column] = cell(*group.element[field + 1]);
                    }
                    if (!row(std::move(fields))) break;
                }
            } else {
                QByteArray lastId;
                for (size_t index = 0; index < value->elements; ++index) {
                    const auto& item = *value->element[index];
                    if (item.type != REDIS_REPLY_ARRAY || item.elements != 2 ||
                        item.element[1]->type != REDIS_REPLY_ARRAY || item.element[1]->elements % 2)
                        fail("Redis Stream 消息格式无效");
                    const auto id = cell(*item.element[0]);
                    const auto& fields = *item.element[1];
                    QString values;
                    for (size_t position = 0; position < fields.elements; position += 2) {
                        const auto pair = cell(*fields.element[position]).toString() + " = " +
                                          cell(*fields.element[position + 1]).toString();
                        if (pair.size() + 1 > cellLimit - values.size()) {
                            result.cellTruncated = true;
                            break;
                        }
                        if (!values.isEmpty()) values += '\n';
                        values += pair;
                    }
                    if (!row({id, values})) break;
                    lastId = replyBytes(*item.element[0]);
                }
                if (!lastId.isEmpty() && (result.truncated || value->elements >= size_t(count))) {
                    const auto parts = lastId.split('-');
                    bool validTime = false, validSequence = false;
                    auto time = parts.value(0).toULongLong(&validTime);
                    auto sequence = parts.value(1).toULongLong(&validSequence);
                    if (!validTime || !validSequence) fail("Redis Stream 消息 ID 无效");
                    if (sequence != std::numeric_limits<quint64>::max()) ++sequence;
                    else if (time != std::numeric_limits<quint64>::max()) { ++time; sequence = 0; }
                    if (QByteArray::number(time) + '-' + QByteArray::number(sequence) != lastId)
                        result.redisNextCursor = QByteArray::number(time) + '-' + QByteArray::number(sequence);
                }
            }
        } else {
            const bool hasScanCursor = type == "hash" || type == "set";
            const redisReply* entries = value.get();
            QByteArray next;
            if (hasScanCursor) {
                if (value->type != REDIS_REPLY_ARRAY || value->elements != 2) fail("Redis 集合游标预览结果无效");
                next = replyBytes(*value->element[0]);
                entries = value->element[1];
            }
            const size_t stride = type == "hash" || type == "zset" ? 2 : 1;
            if (entries->type != REDIS_REPLY_ARRAY || entries->elements % stride)
                fail("Redis 集合预览字段数无效");
            size_t index = 0;
            if (hasScanCursor && cursor.contains(':')) {
                bool ok = false;
                index = size_t(cursor.mid(cursor.indexOf(':') + 1).toULongLong(&ok));
                if (!ok || index % stride) fail("Redis 集合预览位置无效");
            }
            for (; index < entries->elements; index += stride) {
                QVector<QVariant> fields;
                if (type == "list") fields << start + qlonglong(index);
                fields << cell(*entries->element[index]);
                if (stride == 2) fields << cell(*entries->element[index + 1]);
                if (!row(std::move(fields))) break;
            }
            if (hasScanCursor) {
                if (index < entries->elements && !result.rows.isEmpty())
                    result.redisNextCursor = serverCursor + ':' + QByteArray::number(qulonglong(index));
                else if (next != "0") result.redisNextCursor = next;
            } else if (!result.rows.isEmpty() && (result.truncated || entries->elements / stride >= size_t(count))) {
                result.redisNextCursor = QByteArray::number(start + result.rows.size());
            }
        }
        result.truncated |= !result.redisNextCursor.isEmpty();
        result.cancelled = cancel->load();
        return result;
    }

    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    bool healthy() const override { return socket_ && socket_->state() == QAbstractSocket::ConnectedState && !reader_->err; }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return version_; }
};
}

bool redisDriverAvailable() {
#ifdef NAVIDOG_MANAGED_REDIS
    return !redisLibraryPath().isEmpty();
#else
    return true;
#endif
}

std::unique_ptr<Database> connectRedis(const ConnectionProfile& profile) {
    return std::make_unique<RedisDatabase>(profile);
}
}
