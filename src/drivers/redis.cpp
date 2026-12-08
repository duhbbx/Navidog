#include "quesail/catalog.hpp"
#include "quesail/redis_commands.hpp"
#include "quesail/driver_packages.hpp"
#include "quesail/ssh_tunnel.hpp"
#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QHostAddress>
#include <QUrl>
#include <QDeadlineTimer>
#include <QElapsedTimer>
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
#include <map>

namespace quesail {
namespace {
using Reply = std::unique_ptr<redisReply, decltype(&freeReplyObject)>;

#ifdef QUESAIL_MANAGED_REDIS
QString redisLibraryPath() {
    const auto name = redisPackageLibraryName();
    const auto app = QDir(QCoreApplication::applicationDirPath());
#ifdef Q_OS_MACOS
    const auto bundled = app.filePath("../Frameworks/" + name);
    if (QFileInfo(bundled).isFile()) return bundled;
#endif
    const auto installed = QDir(driverPackageDirectory(DriverPackage::Redis)).filePath(name);
    if (QFileInfo(installed).isFile()) return installed;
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
#ifdef QUESAIL_MANAGED_REDIS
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

struct RedisEndpoint {
    QString host;
    int port = 0;
    bool operator==(const RedisEndpoint &other) const { return host == other.host && port == other.port; }
    bool operator<(const RedisEndpoint &other) const { return std::tie(host, port) < std::tie(other.host, other.port); }
    QString label() const { return host.contains(':') ? QString("[%1]:%2").arg(host).arg(port)
                                                      : QString("%1:%2").arg(host).arg(port); }
};

bool validEndpoint(const RedisEndpoint &value) {
    if (value.host.isEmpty() || value.host.size() > 253 || value.port < 1 || value.port > 65535) return false;
    QHostAddress address;
    if (address.setAddress(value.host)) return true;
    const auto ace = QUrl::toAce(value.host);
    return !ace.isEmpty() && std::all_of(ace.cbegin(), ace.cend(), [](char ch) {
        return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
               ch == '.' || ch == '-' || ch == '_';
    });
}

std::optional<RedisEndpoint> parseEndpoint(const QByteArray &text, const QString &fallback = {}) {
    const auto colon = text.lastIndexOf(':');
    if (colon < 0) return {};
    bool ok = false;
    const auto port = text.mid(colon + 1).toInt(&ok);
    auto host = QString::fromUtf8(text.left(colon));
    if (host.startsWith('[') && host.endsWith(']')) host = host.mid(1, host.size() - 2);
    RedisEndpoint endpoint{host.isEmpty() ? fallback : host, port};
    return ok && validEndpoint(endpoint) ? std::optional{endpoint} : std::nullopt;
}

int redisSlot(QByteArray key) {
    const auto open = key.indexOf('{');
    const auto close = open < 0 ? -1 : key.indexOf('}', open + 1);
    if (open >= 0 && close > open + 1) key = key.mid(open + 1, close - open - 1);
    quint16 crc = 0;
    for (unsigned char byte : key) {
        crc ^= quint16(byte) << 8;
        for (int bit = 0; bit < 8; ++bit)
            crc = quint16((crc << 1) ^ ((crc & 0x8000) ? 0x1021 : 0));
    }
    return crc & 16383;
}

class RedisWire {
    static constexpr qint64 wireLimit = 16 * 1024 * 1024;
    RedisApi& api_ = redisApi();
    std::unique_ptr<SshTunnel> tunnel_;
    std::unique_ptr<QTcpSocket> socket_;
    std::unique_ptr<redisReader, decltype(&redisReaderFree)> reader_{nullptr, api_.redisReaderFree};
    int readTimeoutMs_ = 5000, writeTimeoutMs_ = 5000;
    qint64 unparsedBytes_ = 0;

    [[noreturn]] void ioError(const QString &message) {
        const auto reason = socket_->errorString();
        socket_->abort();
        fail(message + "：" + reason);
    }

public:
    explicit RedisWire(const ConnectionProfile &profile) {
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
            if (command(credentials)->type == REDIS_REPLY_ERROR) fail("Redis 认证失败，请检查 ACL 用户和密码");
        }
    }

    bool healthy() const {
        return socket_ && socket_->state() == QAbstractSocket::ConnectedState && !reader_->err;
    }

    void send(const QVector<QByteArray>& arguments) {
        QByteArray wire = '*' + QByteArray::number(arguments.size()) + "\r\n";
        for (const auto& argument : arguments) {
            if (argument.size() + 32 > wireLimit - wire.size()) fail("Redis 请求超过大小限制");
            wire += '$' + QByteArray::number(argument.size()) + "\r\n" + argument + "\r\n";
        }
        if (socket_->write(wire) != wire.size()) ioError("Redis 写入失败");
        QDeadlineTimer writeDeadline(writeTimeoutMs_);
        while (socket_->bytesToWrite()) {
            if (writeDeadline.hasExpired() || !socket_->waitForBytesWritten(int(writeDeadline.remainingTime())))
                ioError("Redis 写入超时或连接已关闭");
        }
    }

    Reply command(const QVector<QByteArray>& arguments) {
        send(arguments);
        return readReply(QDeadlineTimer(readTimeoutMs_));
    }

    std::vector<Reply> pipeline(const QVector<QVector<QByteArray>> &commands) {
        for (const auto &arguments : commands) send(arguments);
        QDeadlineTimer deadline(readTimeoutMs_);
        std::vector<Reply> replies;
        replies.reserve(commands.size());
        for (qsizetype i = 0; i < commands.size(); ++i) replies.push_back(readReply(deadline));
        return replies;
    }

    Reply readReply(QDeadlineTimer readDeadline, const Cancellation &cancel = {}) {
        for (;;) {
            void *parsed = nullptr;
            if (api_.redisReaderGetReply(reader_.get(), &parsed) != REDIS_OK) {
                socket_->abort();
                fail("Redis 响应格式无效：" + QString::fromUtf8(reader_->errstr));
            }
            if (parsed) {
                unparsedBytes_ = 0;
                return Reply(static_cast<redisReply*>(parsed), api_.freeReplyObject);
            }
            if (cancel && (cancel->load() || readDeadline.hasExpired()))
                return Reply(nullptr, api_.freeReplyObject);
            if (readDeadline.hasExpired()) ioError("Redis 读取超时");
            if (!socket_->bytesAvailable()) {
                const int remaining = int(readDeadline.remainingTime());
                if (!socket_->waitForReadyRead(cancel ? qMin(100, remaining) : remaining)) {
                    if (cancel && socket_->state() == QAbstractSocket::ConnectedState) continue;
                    ioError("Redis 读取超时或连接已关闭");
                }
            }
            const auto bytes = socket_->read(65536);
            unparsedBytes_ += bytes.size();
            if (unparsedBytes_ > wireLimit) {
                socket_->abort();
                fail("Redis 单次响应超过 16 MiB，请缩小读取范围");
            }
            if (bytes.isEmpty() || api_.redisReaderFeed(reader_.get(), bytes.constData(), size_t(bytes.size())) != REDIS_OK)
                ioError("Redis 无法读取响应");
        }
    }

    void connectTransport(ConnectionProfile profile) {
        if (profile.ssh.enabled && profile.transportHost.isEmpty()) {
            tunnel_ = openSshTunnel(profile);
            profile.transportHost = "127.0.0.1";
            profile.transportPort = tunnel_->port();
        }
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

};

class RedisDatabase final : public Database {
    struct SlotRange { int first, last; RedisEndpoint endpoint; };
    struct Redirect { QByteArray kind; int slot; RedisEndpoint endpoint; };

    ConnectionProfile profile_;
    QVector<RedisEndpoint> seeds_;
    std::unique_ptr<RedisWire> primary_, subscription_;
    RedisEndpoint primaryEndpoint_, bootstrap_;
    std::map<RedisEndpoint, std::unique_ptr<RedisWire>> nodes_;
    QVector<SlotRange> slots_;
    QVector<RedisEndpoint> masters_;
    QByteArray topologyId_;
    QString version_;
    int database_ = 0;
    bool readOnly_ = false;
    bool inMulti_ = false;
    qlonglong subscriptionCount_ = 0;
    QElapsedTimer primaryCheck_;

    ConnectionProfile at(const RedisEndpoint &endpoint) const {
        auto target = profile_;
        target.host = endpoint.host;
        target.port = endpoint.port;
        if (!(endpoint == RedisEndpoint{profile_.host, profile_.port})) {
            target.transportHost.clear();
            target.transportPort = 0;
        }
        return target;
    }

    void selectDatabase(RedisWire& wire) const {
        if (database_==0) return;
        const auto reply=wire.command({"SELECT",QByteArray::number(database_)});
        if (reply->type!=REDIS_REPLY_STATUS || replyBytes(*reply)!="OK")
            fail(QString("无法选择逻辑库 db%1：").arg(database_)+QString::fromUtf8(replyBytes(*reply)));
    }

    QString identifyServer(RedisWire& wire,bool cluster) const {
        const auto info=wire.command({"INFO","SERVER"});
        QString redisVersion,valkeyVersion;
        QByteArray mode;
        if (info->type==REDIS_REPLY_STRING) {
            for (const auto& line:replyBytes(*info).split('\n')) {
                if (line.startsWith("redis_version:")) redisVersion=QString::fromLatin1(line.mid(14).trimmed());
                else if (line.startsWith("valkey_version:")) valkeyVersion=QString::fromLatin1(line.mid(15).trimmed());
                else if (line.startsWith("redis_mode:")) mode=line.mid(11).trimmed();
                else if (line.startsWith("server_mode:")) mode=line.mid(12).trimmed();
            }
        }
        if (profile_.driver==DatabaseKind::Valkey) {
            if (valkeyVersion.isEmpty()) fail("未识别到 Valkey，请确认服务类型及 INFO SERVER 权限");
            if (mode!=(cluster ? "cluster" : "standalone"))
                fail("Valkey 服务模式与连接配置不一致："+QString::fromLatin1(mode));
            if (cluster && database_!=0 && !supportsClusterLogicalDatabases(profile_.driver,valkeyVersion))
                fail("Valkey Cluster 的非零逻辑库需要 Valkey 9.0 或更高版本。");
            return valkeyVersion;
        }
        if (profile_.redis.mode==RedisMode::Standalone && (mode=="cluster" || mode=="sentinel"))
            fail("当前 Redis 连接类型要求单机实例，发现了 "+QString::fromLatin1(mode)+" 模式");
        return redisVersion;
    }

    RedisWire &node(const RedisEndpoint &endpoint) {
        auto it = nodes_.find(endpoint);
        if (it != nodes_.end() && it->second->healthy()) return *it->second;
        if (it == nodes_.end() && nodes_.size() >= 64) fail("Redis 节点会话达到 64 个上限");
        auto wire = std::make_unique<RedisWire>(at(endpoint));
        selectDatabase(*wire);
        auto &result = *wire;
        nodes_[endpoint] = std::move(wire);
        return result;
    }

    static bool primaryRole(RedisWire &wire) {
        auto role = wire.command({"ROLE"});
        if (role->type == REDIS_REPLY_ARRAY && role->elements)
            return replyBytes(*role->element[0]) == "master";
        const auto info = wire.command({"INFO", "REPLICATION"});
        return info->type == REDIS_REPLY_STRING && replyBytes(*info).split('\n').contains("role:master\r");
    }

    void openPrimary() {
        std::unique_ptr<RedisWire> selectedPrimary;
        RedisEndpoint selectedEndpoint;
        if (profile_.redis.mode == RedisMode::Standalone) {
            selectedEndpoint=seeds_.first();
            selectedPrimary=std::make_unique<RedisWire>(profile_);
        } else {
            if (profile_.redis.sentinelAuthentication && profile_.redis.sentinelPassword.isEmpty())
                fail("请先输入 Sentinel 密码");
            bool responded = false, discovered = false;
            QString last;
            for (const auto &seed : seeds_) {
                try {
                    auto sentinel = at(seed);
                    sentinel.user = profile_.redis.sentinelUser;
                    sentinel.password = profile_.redis.sentinelAuthentication ? profile_.redis.sentinelPassword : QString{};
                    RedisWire sensor(sentinel);
                    const auto reply = sensor.command({"SENTINEL", "get-master-addr-by-name",
                                                       profile_.redis.sentinelMaster.toUtf8()});
                    if (reply->type == REDIS_REPLY_ERROR) { last = QString::fromUtf8(replyBytes(*reply)); continue; }
                    responded = true;
                    if (reply->type == REDIS_REPLY_NIL) continue;
                    if (reply->type != REDIS_REPLY_ARRAY || reply->elements != 2) fail("Sentinel 返回的主节点地址无效");
                    const auto endpoint = parseEndpoint(replyBytes(*reply->element[0]) + ':' + replyBytes(*reply->element[1]));
                    if (!endpoint) fail("Sentinel 返回的主节点地址无效");
                    discovered = true;
                    auto candidate = std::make_unique<RedisWire>(at(*endpoint));
                    if (!primaryRole(*candidate)) { last = "发现的节点不是主节点"; continue; }
                    selectedEndpoint=*endpoint;
                    selectedPrimary=std::move(candidate);
                    break;
                } catch (const std::exception &e) {
                    last = QString::fromUtf8(e.what());
                }
            }
            if (!selectedPrimary) {
                if (responded && !discovered && last.isEmpty()) fail("Sentinel 未找到配置的主节点名称");
                fail((discovered ? QStringLiteral("Sentinel 主节点不可用") : QStringLiteral("Redis Sentinel 不可用")) +
                     (last.isEmpty() ? QString{} : " · " + last));
            }
        }
        const auto detected=identifyServer(*selectedPrimary,false);
        selectDatabase(*selectedPrimary);
        version_=detected;
        primaryEndpoint_=std::move(selectedEndpoint);
        primary_=std::move(selectedPrimary);
        primaryCheck_.start();
    }

    void ensureSentinelPrimary() {
        if (profile_.redis.mode != RedisMode::Sentinel || inMulti_) return;
        const bool connected = primary_ && primary_->healthy();
        if (connected && primaryCheck_.elapsed() < 1000) return;
        bool stillPrimary = false;
        try {
            stillPrimary = connected && primaryRole(*primary_);
        } catch (const std::exception &) {
            // A later call to the elected primary is safe because the user command has not been sent.
        }
        if (!stillPrimary) {
            primary_.reset();
            openPrimary();
        }
        primaryCheck_.restart();
    }

    void refreshSlots(const RedisEndpoint &source) {
        auto reply = node(source).command({"CLUSTER", "SLOTS"});
        if (reply->type != REDIS_REPLY_ARRAY || !reply->elements || reply->elements > 16384)
            fail("无法获取 Redis Cluster 槽位：" + QString::fromUtf8(replyBytes(*reply)));
        QVector<SlotRange> ranges;
        QVector<RedisEndpoint> masters;
        for (size_t index = 0; index < reply->elements; ++index) {
            const auto &range = *reply->element[index];
            if (range.type != REDIS_REPLY_ARRAY || range.elements < 3) fail("Redis Cluster 槽位格式无效");
            const auto &first = *range.element[0], &last = *range.element[1], &owner = *range.element[2];
            if (first.type != REDIS_REPLY_INTEGER || last.type != REDIS_REPLY_INTEGER || first.integer < 0 ||
                last.integer < first.integer || last.integer >= 16384 || owner.type != REDIS_REPLY_ARRAY ||
                owner.elements < 2 || owner.element[1]->type != REDIS_REPLY_INTEGER)
                fail("Redis Cluster 槽位范围无效");
            const auto host = QString::fromUtf8(replyBytes(*owner.element[0]));
            const auto port = owner.element[1]->integer;
            if (port < 1 || port > 65535 || host == "?") fail("Redis Cluster 节点地址无效");
            const RedisEndpoint endpoint{host.isEmpty() ? source.host : host, int(port)};
            if (!validEndpoint(endpoint)) fail("Redis Cluster 节点地址无效");
            ranges << SlotRange{int(first.integer), int(last.integer), endpoint};
            if (!masters.contains(endpoint)) masters << endpoint;
        }
        std::sort(ranges.begin(), ranges.end(), [](const auto &a, const auto &b) { return a.first < b.first; });
        if (ranges.first().first != 0 || ranges.last().last != 16383)
            fail("Redis Cluster 槽位没有完整分配");
        QByteArray topology;
        int expected = 0;
        for (const auto &range : std::as_const(ranges)) {
            if (range.first != expected) fail("Redis Cluster 槽位重叠或缺失");
            expected = range.last + 1;
            topology += QByteArray::number(range.first) + '-' + QByteArray::number(range.last) + ':' +
                        range.endpoint.label().toUtf8() + '\n';
        }
        std::sort(masters.begin(), masters.end());
        slots_ = std::move(ranges);
        masters_ = std::move(masters);
        topologyId_ = QCryptographicHash::hash(topology+"db="+QByteArray::number(database_), QCryptographicHash::Sha256).toHex().left(24);
    }

    void openCluster() {
        QString last;
        for (const auto &seed : seeds_) {
            try {
                auto wire=std::make_unique<RedisWire>(at(seed));
                const auto detected=identifyServer(*wire,true);
                selectDatabase(*wire);
                nodes_[seed]=std::move(wire);
                refreshSlots(seed);
                bootstrap_ = seed;
                version_=detected;
                return;
            } catch (const std::exception &e) {
                nodes_.erase(seed);
                last = QString::fromUtf8(e.what());
            }
        }
        fail("Redis Cluster 无可用种子节点 · " + last);
    }

    static constexpr int databaseListLimit = 1000;

    int databaseCount(const Cancellation &cancel) {
        const QByteArray setting=profile_.redis.mode==RedisMode::Cluster ? "cluster-databases" : "databases";
        const auto config = command({"CONFIG","GET",setting});
        if (config->type == REDIS_REPLY_ARRAY && config->elements == 2 &&
            replyBytes(*config->element[0])==setting) {
            bool ok = false;
            const auto count = replyBytes(*config->element[1]).toInt(&ok);
            if (ok && count > 0) return count;
        }
        if (cancel->load()) return 0;

        // ACLs and proxies may hide CONFIG. Probe only on a separate connection
        // so the catalog session keeps its selected database.
        try {
            RedisWire probe(at(profile_.redis.mode==RedisMode::Cluster ? bootstrap_ : primaryEndpoint_));
            int firstOutOfRange = databaseListLimit, firstUntested = 0;
            while (firstUntested <= firstOutOfRange && !cancel->load()) {
                const int index = firstUntested + (firstOutOfRange - firstUntested) / 2;
                const auto selected = probe.command({"SELECT", QByteArray::number(index)});
                if (selected->type == REDIS_REPLY_STATUS && replyBytes(*selected) == "OK")
                    firstUntested = index + 1;
                else if (selected->type == REDIS_REPLY_ERROR &&
                         replyBytes(*selected).endsWith("DB index is out of range"))
                    firstOutOfRange = index - 1;
                else
                    return 0;
            }
            return firstUntested;
        } catch (const std::exception &) {
            return 0;
        }
    }

    std::optional<QHash<int,qint64>> databaseKeyCounts(RedisWire& wire) {
        QHash<int, qint64> counts;
        const auto reply=wire.command({"INFO","KEYSPACE"});
        if (reply->type!=REDIS_REPLY_STRING) return std::nullopt;
        for (const auto &line : replyBytes(*reply).split('\n')) {
            if (!line.startsWith("db")) continue;
            const int separator = line.indexOf(":keys=");
            const int comma = line.indexOf(',', separator + 6);
            if (separator <= 2 || comma <= separator + 6) continue;
            bool indexOk = false, countOk = false;
            const int index = line.mid(2, separator - 2).toInt(&indexOk);
            const auto count = line.mid(separator + 6, comma - separator - 6).toLongLong(&countOk);
            if (indexOk && index >= 0 && countOk && count > 0) counts.insert(index, count);
        }
        return counts;
    }

    std::optional<QHash<int,qint64>> databaseKeyCounts(const Cancellation& cancel) {
        if (profile_.redis.mode!=RedisMode::Cluster) {
            ensureSentinelPrimary();
            return databaseKeyCounts(*primary_);
        }
        QHash<int,qint64> counts;
        for (const auto& endpoint:masters_) {
            if (cancel->load()) return std::nullopt;
            const auto shard=databaseKeyCounts(node(endpoint));
            if (!shard) return std::nullopt;
            for (auto it=shard->cbegin();it!=shard->cend();++it) {
                auto& count=counts[it.key()];
                if (it.value()>std::numeric_limits<qint64>::max()-count) return std::nullopt;
                count+=it.value();
            }
        }
        return counts;
    }

    static bool keyed(const QByteArray &verb) {
        static const QSet<QByteArray> verbs{
            "TYPE", "TTL", "PTTL", "PEXPIRETIME", "EXISTS", "DUMP", "RESTORE", "SET", "GET", "GETRANGE",
            "STRLEN", "APPEND", "INCR", "DECR", "INCRBY", "DECRBY", "GETSET", "GETDEL", "GETEX",
            "HGET", "HSET", "HMGET", "HSCAN", "HDEL", "HEXISTS", "HLEN",
            "LRANGE", "LINDEX", "LLEN", "LSET", "LPUSH", "RPUSH", "LPOP", "RPOP",
            "SADD", "SREM", "SSCAN", "SCARD", "SISMEMBER", "SMISMEMBER",
            "ZADD", "ZREM", "ZSCAN", "ZRANGE", "ZREVRANGE", "ZRANGEBYSCORE", "ZREVRANGEBYSCORE",
            "ZCOUNT", "ZLEXCOUNT", "ZCARD", "ZSCORE", "ZMSCORE", "ZRANK", "ZREVRANK",
            "XRANGE", "XREVRANGE", "XLEN", "XPENDING", "XADD", "XDEL", "DEL", "UNLINK", "MGET",
            "EXPIRE", "PEXPIRE", "EXPIREAT", "PEXPIREAT", "PERSIST"
        };
        return verbs.contains(verb);
    }

    static std::optional<Redirect> redirect(const redisReply &reply, const RedisEndpoint &source) {
        if (reply.type != REDIS_REPLY_ERROR) return {};
        const auto fields = replyBytes(reply).simplified().split(' ');
        if (fields.size() != 3 || (fields[0] != "MOVED" && fields[0] != "ASK")) return {};
        bool ok = false;
        const auto slot = fields[1].toInt(&ok);
        const auto endpoint = parseEndpoint(fields[2], source.host);
        if (!ok || slot < 0 || slot >= 16384 || !endpoint) return {};
        return Redirect{fields[0], slot, *endpoint};
    }

    RedisEndpoint owner(int slot) const {
        const auto range = std::lower_bound(slots_.cbegin(), slots_.cend(), slot,
            [](const SlotRange &range, int value) { return range.last < value; });
        if (range == slots_.cend() || range->first > slot) fail("Redis Cluster 槽位未分配");
        return range->endpoint;
    }

    Reply command(const QVector<QByteArray> &arguments, const std::optional<QByteArray> &routingKey = {}) {
        const auto verb = arguments.first().toUpper();
        const bool routed = routingKey.has_value() || (arguments.size() > 1 && keyed(verb));
        if (profile_.redis.mode != RedisMode::Cluster) {
            ensureSentinelPrimary();
            auto reply = primary_->command(arguments);
            if (profile_.redis.mode == RedisMode::Sentinel && routed && reply->type == REDIS_REPLY_ERROR &&
                replyBytes(*reply).startsWith("READONLY ")) {
                primary_.reset();
                openPrimary();
                return primary_->command(arguments);
            }
            return reply;
        }
        const int slot = routed ? redisSlot(routingKey ? *routingKey : arguments[1]) : -1;
        auto endpoint = routed ? owner(slot) : bootstrap_;
        auto reply = node(endpoint).command(arguments);
        for (int attempt = 0; attempt < 3 && routed; ++attempt) {
            const auto moved = redirect(*reply, endpoint);
            if (!moved || moved->slot != slot) return reply;
            if (moved->kind == "MOVED" || !masters_.contains(moved->endpoint)) refreshSlots(endpoint);
            if (!masters_.contains(moved->endpoint) && !seeds_.contains(moved->endpoint))
                fail("Redis Cluster 重定向到了拓扑之外的节点");
            endpoint = moved->endpoint;
            auto &connection = node(endpoint);
            if (moved->kind == "ASK" && connection.command({"ASKING"})->type != REDIS_REPLY_STATUS)
                fail("Redis Cluster 拒绝 ASKING");
            reply = connection.command(arguments);
        }
        return reply;
    }

    Reply checked(const QVector<QByteArray>& arguments) {
        auto reply = command(arguments);
        if (reply->type == REDIS_REPLY_ERROR) fail(QString::fromUtf8(replyBytes(*reply)));
        return reply;
    }

    static void append(QueryResult& result, const QueryLimits& limits,
                       const redisReply& reply, const QString& path = {}, int depth = 0) {
        if (result.rows.size() >= limits.maxRows || depth > 32) { result.truncated = true; return; }
        const bool collection=reply.type==REDIS_REPLY_ARRAY || reply.type==REDIS_REPLY_MAP ||
            reply.type==REDIS_REPLY_SET || reply.type==REDIS_REPLY_PUSH;
        if (collection && reply.elements) {
            for (size_t i = 0; i < reply.elements && !result.truncated; ++i)
                append(result, limits, *reply.element[i], path + "/" + QString::number(i + 1), depth + 1);
            return;
        }
        QVariant value;
        QString type="null";
        if (reply.type == REDIS_REPLY_INTEGER) { value = qlonglong(reply.integer); type="integer"; }
        else if (reply.type == REDIS_REPLY_BOOL) { value = reply.integer!=0; type="boolean"; }
        else if (reply.type == REDIS_REPLY_DOUBLE) { value = reply.dval; type="double"; }
        else if (collection) {
            value = reply.type==REDIS_REPLY_MAP ? "{}" : "[]";
            type=reply.type==REDIS_REPLY_MAP ? "map" : reply.type==REDIS_REPLY_SET ? "set" : "array";
        }
        else if (reply.type != REDIS_REPLY_NIL) {
            const auto limit = size_t(qMax(0, limits.maxCellBytes));
            result.cellTruncated |= reply.len > limit;
            const QByteArray bytes(reply.str ? reply.str : "", qsizetype(qMin(reply.len, limit)));
            const auto decoded = QString::fromUtf8(bytes);
            value = decoded.toUtf8() == bytes ? decoded : quoteRedisArgument(bytes);
            type=reply.type==REDIS_REPLY_ERROR ? QString("error") :
                reply.type==REDIS_REPLY_STATUS ? QString("status") :
                decoded.toUtf8()==bytes ? QString("string") : QString("binary");
        }
        const auto bytes = qint64(path.size() + value.toString().size()) * 2 + 64;
        if (result.cachedBytes + bytes > limits.maxBytes) { result.truncated = true; return; }
        result.cachedBytes += bytes;
        result.rows << QVector<QVariant>{path, value, type};
    }

public:
    explicit RedisDatabase(const ConnectionProfile& profile)
        : profile_(profile), database_(profile.database.toInt()), readOnly_(profile.readOnly) {
        seeds_ << RedisEndpoint{profile.host, profile.port};
        if (!validEndpoint(seeds_.first())) fail("Redis 主机或端口无效");
        if (profile.redis.extraSeeds.size() > 8) fail("Redis 最多支持 8 个备用节点");
        for (const auto &entry : profile.redis.extraSeeds) {
            const auto seed = parseEndpoint(entry.trimmed().toUtf8());
            if (!seed) fail("Redis 备用节点需要为主机:端口，IPv6 地址使用方括号");
            if (!seeds_.contains(*seed)) seeds_ << *seed;
        }
        if (profile.redis.mode == RedisMode::Cluster) {
            if (profile.driver==DatabaseKind::Redis && database_!=0) fail("Redis Cluster 仅支持 db0");
            openCluster();
        } else {
            openPrimary();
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
        if (readOnly_ && !isRedisReadCommand(parsed.arguments)) {
            result.error = "Redis 只读连接只允许受支持的读取命令";
            return result;
        }
        static const QSet<QByteArray> streaming{"MONITOR", "SUBSCRIBE", "PSUBSCRIBE", "SSUBSCRIBE",
                                                 "HELLO", "SYNC", "PSYNC", "AUTH"};
        if (verb=="RESET") {
            result.error="请重新打开命令台以重建会话。RESET 会重置认证和所选逻辑库。";
            return result;
        }
        if (streaming.contains(verb)) {
            result.error = verb == "AUTH" ? "请在连接设置中提供 Redis 凭据" : "命令控制台仅支持普通 Redis 请求和响应";
            return result;
        }
        if (profile_.redis.mode == RedisMode::Cluster &&
            (verb == "SELECT" || verb == "MULTI" || verb == "EXEC" || verb == "WATCH" || verb == "UNWATCH" || verb == "DISCARD")) {
            result.error = "Cluster 命令台固定在当前逻辑库，事务命令需要单节点会话。";
            return result;
        }
        if (inMulti_ && verb == "SELECT") {
            result.error = "请先结束 Redis 事务，再切换数据库";
            return result;
        }
        auto reply = command(parsed.arguments);
        if (verb == "EXEC" || verb == "DISCARD") inMulti_ = false;
        if (verb == "MULTI" && reply->type == REDIS_REPLY_STATUS) inMulti_ = true;
        result.cancelled = cancel->load();
        if (result.cancelled) return result;
        if (reply->type == REDIS_REPLY_ERROR) { result.error = QString::fromUtf8(replyBytes(*reply)); return result; }
        if (verb == "SELECT" && parsed.arguments.size() == 2 && reply->type == REDIS_REPLY_STATUS) {
            database_ = parsed.arguments[1].toInt();
            result.redisSelectedDatabase = database_;
        }
        result.columns = QStringList{"位置", "返回值", "类型"};
        append(result, limits, *reply);
        return result;
    }

    QueryResult redisScan(const RedisScanRequest& request, QueryLimits limits,
                          const Cancellation& cancel) override {
        QueryResult result;
        if (cancel->load()) { result.cancelled = true; return result; }
        if (request.pattern.size() > 4096 || request.valueContains.size() > 4096)
            fail("Redis 匹配模式超过 4096 字节");
        auto cursor = request.cursor;
        int shard = 0;
        QByteArray identity;
        if (profile_.redis.mode == RedisMode::Cluster) {
            refreshSlots(bootstrap_);
            identity = topologyId_;
        } else if (profile_.redis.mode == RedisMode::Sentinel) {
            ensureSentinelPrimary();
            identity = QCryptographicHash::hash(primaryEndpoint_.label().toUtf8(), QCryptographicHash::Sha256)
                           .toHex().left(24);
        }
        if (!identity.isEmpty() && cursor != "0") {
            const auto parts = cursor.split('/');
            bool ok = false;
            shard = parts.value(1).toInt(&ok);
            if (parts.size() != 3 || parts.first() != identity || !ok || shard < 0 ||
                (profile_.redis.mode == RedisMode::Cluster ? shard >= masters_.size() : shard != 0))
                fail("Redis 拓扑或主节点已变化，请重新扫描");
            cursor = parts.last();
        }
        if (cursor.isEmpty() || cursor.size() > 20 ||
            !std::all_of(cursor.cbegin(), cursor.cend(), [](char ch) { return ch >= '0' && ch <= '9'; }))
            fail("Redis 扫描游标无效");

        QVector<QByteArray> arguments{"SCAN", cursor, "COUNT", "64"};
        if (!request.pattern.isEmpty()) arguments << "MATCH" << request.pattern;
        const bool cluster = profile_.redis.mode == RedisMode::Cluster;
        auto &wire = cluster ? node(masters_.at(shard)) : *primary_;
        const bool searchValues = request.scope != RedisScanRequest::Scope::Key && !request.valueContains.isEmpty();
        const bool inspectKeys = request.includeMetadata || request.persistentOnly || !request.type.isEmpty() || searchValues;
        QVector<QVector<QByteArray>> commands{arguments};
        if (request.includeMetadata) commands << QVector<QByteArray>{"DBSIZE"};
        const auto initial = wire.pipeline(commands);
        const auto &reply = initial.front();
        if (initial.size() > 1 && !cluster && initial[1]->type == REDIS_REPLY_INTEGER)
            result.redisKeyCount = initial[1]->integer;
        if (reply->type == REDIS_REPLY_ERROR) fail(QString::fromUtf8(replyBytes(*reply)));
        if (cancel->load()) { result.cancelled = true; return result; }
        if (reply->type != REDIS_REPLY_ARRAY || reply->elements != 2 ||
            reply->element[0]->type != REDIS_REPLY_STRING || reply->element[1]->type != REDIS_REPLY_ARRAY)
            fail("Redis SCAN 返回了意外的结果");

        const auto& keys = *reply->element[1];
        constexpr size_t batch = 32;
        for (size_t offset = 0; offset < keys.elements; offset += batch) {
            if (cancel->load()) { result.cancelled = true; return result; }
            QVector<QByteArray> names;
            commands.clear();
            for (size_t index = offset; index < qMin(keys.elements, offset + batch); ++index) {
                const auto &item = *keys.element[index];
                if (item.type != REDIS_REPLY_STRING) fail("Redis SCAN 返回了非字符串键");
                if (item.len > size_t(qMax(0, limits.maxCellBytes))) {
                    result.cellTruncated = true;
                    continue;
                }
                names << replyBytes(item);
                if (inspectKeys) {
                    const auto &key = names.last();
                    commands << QVector<QByteArray>{"TYPE", key} << QVector<QByteArray>{"PTTL", key};
                    if (searchValues) commands << QVector<QByteArray>{"GETRANGE", key, "0", "4095"};
                }
            }
            const auto details = wire.pipeline(commands);
            for (qsizetype index = 0; index < names.size(); ++index) {
                const auto &key = names[index];
                QVector<QVariant> fields{key};
                if (inspectKeys) {
                    const size_t base = size_t(index) * (searchValues ? 3 : 2);
                    const auto &typeReply = *details[base];
                    const auto &ttlReply = *details[base + 1];
                    const bool hasType = typeReply.type == REDIS_REPLY_STATUS || typeReply.type == REDIS_REPLY_STRING;
                    const auto type = hasType ? replyBytes(typeReply) : QByteArray{};
                    const auto ttl = ttlReply.type == REDIS_REPLY_INTEGER ? QVariant(qlonglong(ttlReply.integer)) : QVariant{};
                    if (type == "none" || (ttl.isValid() && ttl.toLongLong() == -2) ||
                        (!request.type.isEmpty() && type != request.type) ||
                        (request.persistentOnly && (!ttl.isValid() || ttl.toLongLong() != -1)))
                        continue;
                    if (searchValues) {
                        const auto &value = *details[base + 2];
                        const bool keyMatches = request.scope == RedisScanRequest::Scope::KeyOrValue &&
                                                key.contains(request.valueContains);
                        if (!keyMatches && (value.type != REDIS_REPLY_STRING ||
                                            !replyBytes(value).contains(request.valueContains)))
                            continue;
                    }
                    fields << QString::fromLatin1(type) << ttl;
                }
                const auto cost = qint64(key.size()) * 3 + 128;
                if (result.rows.size() >= limits.maxRows || cost > limits.maxBytes - result.cachedBytes)
                    fail("单次扫描结果超过浏览预算，请缩小匹配范围");
                result.rows << std::move(fields);
                result.cachedBytes += cost;
            }
        }
        auto next = replyBytes(*reply->element[0]);
        if (next == "0" && profile_.redis.mode == RedisMode::Cluster && shard + 1 < masters_.size())
            ++shard;
        else if (next == "0") {
            result.redisNextCursor = next;
            return result;
        }
        result.redisNextCursor = identity.isEmpty() ? next : identity + '/' + QByteArray::number(shard) + '/' + next;
        return result;
    }

    CatalogResult nativeCatalog(const CatalogNode &node, const Cancellation &cancel) override {
        CatalogResult result;
        if (node.kind != "connection") return result;
        if (cancel->load()) { result.cancelled = true; return result; }

        const bool cluster = profile_.redis.mode == RedisMode::Cluster;
        const bool multiple=!cluster || supportsClusterLogicalDatabases(profile_.driver,version_);
        const int total=multiple ? databaseCount(cancel) : 1;
        if (cancel->load()) { result.cancelled = true; return result; }
        std::optional<QHash<int,qint64>> counts;
        if (multiple) {
            try { counts=databaseKeyCounts(cancel); }
            catch (const std::exception&) {
                // Keep the namespace inventory usable if any primary cannot report counts.
            }
        }
        if (cancel->load()) { result.cancelled = true; return result; }

        const auto appendDatabase = [&](int index) {
            CatalogNode database;
            database.kind = "redisDatabase";
            database.database = QString::number(index);
            database.name = "db" + database.database;
            if (total == 0) database.detail = "当前连接无法枚举其他 Redis 逻辑库";
            if (counts) database.tableProperties.insert("REDIS_KEY_COUNT",counts->value(index));
            result.nodes.append(std::move(database));
        };
        if (total == 0) {
            appendDatabase(database_);
        } else {
            for (int index = 0; index < qMin(total, databaseListLimit); ++index)
                appendDatabase(index);
            result.truncated = total > databaseListLimit;
        }
        return result;
    }

    QueryResult redisKeys(QueryLimits limits, const Cancellation& cancel) override {
        QueryResult result;
        RedisScanRequest cursor;
        QSet<QByteArray> seen;
        auto pageLimits = limits;
        pageLimits.maxRows = qMax(1024, limits.maxRows);
        for (int batch = 0; batch < 24 && !cancel->load(); ++batch) {
            const auto page = redisScan(cursor, pageLimits, cancel);
            if (page.cancelled) break;
            cursor.cursor = page.redisNextCursor;
            result.cellTruncated |= page.cellTruncated;
            for (const auto &row : page.rows) {
                const auto key = row.first().toByteArray();
                if (seen.contains(key)) continue;
                const auto cost = qint64(key.size()) * 3 + 64;
                if (result.rows.size() >= limits.maxRows || cost > limits.maxBytes - result.cachedBytes) {
                    result.truncated = true;
                    return result;
                }
                seen.insert(key);
                result.rows << row;
                result.cachedBytes += cost;
            }
            if (cursor.cursor == "0") break;
        }
        result.cancelled = cancel->load();
        result.truncated = cursor.cursor != "0" || result.cellTruncated;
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
        static const QHash<QByteArray, QByteArray> sizeCommands{
            {"string", "STRLEN"}, {"list", "LLEN"}, {"hash", "HLEN"}, {"set", "SCARD"},
            {"zset", "ZCARD"}, {"stream", "XLEN"}};
        if (const auto verb = sizeCommands.value(type); !verb.isEmpty()) {
            const auto size = command({verb, key}, key);
            if (size->type == REDIS_REPLY_INTEGER) result.redisValueLength = size->integer;
        }

        const int count = qBound(1, limits.maxRows, 100);
        const auto countArg = QByteArray::number(count);
        const auto cursor = page.cursor.isEmpty() ? QByteArray("0") : page.cursor;
        const auto separator = cursor.indexOf(':');
        const auto serverCursor = separator < 0 ? cursor : cursor.left(separator);
        if (page.streamGroups && type != "stream") { result.error = "此键已不是 Stream"; return result; }
        const int cellLimit = type == "string" && page.stringPreviewBytes > 0
            ? qBound(1, page.stringPreviewBytes, 256 * 1024)
            : qBound(1, limits.maxCellBytes, 1024 * 1024);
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
            result.redisRawValue = replyBytes(*value);
            const auto next = start + qint64(value->len);
            const auto more = result.redisValueLength ? *result.redisValueLength > next : value->len >= size_t(cellLimit);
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
                const auto &member = *entries->element[index];
                if (!page.memberContains.isEmpty() && !replyBytes(member).contains(page.memberContains)) continue;
                QVector<QVariant> fields;
                if (type == "list") fields << start + qlonglong(index);
                fields << cell(member);
                if (stride == 2) fields << cell(*entries->element[index + 1]);
                if (!row(std::move(fields))) break;
                result.redisMembers << (member.len <= size_t(cellLimit)
                    ? std::optional<QByteArray>{replyBytes(member)} : std::nullopt);
            }
            if (hasScanCursor) {
                if (index < entries->elements && !result.rows.isEmpty())
                    result.redisNextCursor = serverCursor + ':' + QByteArray::number(qulonglong(index));
                else if (next != "0") result.redisNextCursor = next;
            } else if (index && (result.truncated || entries->elements / stride >= size_t(count))) {
                result.redisNextCursor = QByteArray::number(start + qint64(index / stride));
            }
        }
        result.truncated |= !result.redisNextCursor.isEmpty();
        result.cancelled = cancel->load();
        return result;
    }

    QueryResult redisOperation(const RedisOperationRequest &request, QueryLimits limits, const Cancellation &cancel,
                               const std::function<void(const QueryResult&)> &preview) override {
        using Op = RedisOperation;
        QueryResult result;
        if (cancel->load()) { result.cancelled = true; return result; }
        if (request.operation == Op::Info) return inspectInfo(false, limits, cancel);
        if (request.operation == Op::DatabaseProperties) return databaseProperties(limits,cancel);
        if (request.operation == Op::Topology) return inspectInfo(true, limits, cancel);
        if (request.operation == Op::Analyze)
            return inspectKeys(request, limits, cancel);
        if (request.operation == Op::Monitor) return monitor(request, limits, cancel, preview);
        if (request.operation == Op::SlowLog) return slowLog(request, limits, cancel);
        if (request.operation == Op::PubSubOpen || request.operation == Op::PubSubSubscribe ||
            request.operation == Op::PubSubRead || request.operation == Op::PubSubPublish)
            return pubSub(request, limits, cancel);
        if (request.operation == Op::Snapshot) return snapshot(request, limits, cancel);
        if (readOnly_) { result.error = "Redis 只读连接不能修改数据"; return result; }
        if (request.operation == Op::FlushDatabase || request.operation == Op::FlushInstance) {
            if (inMulti_) { result.error = "请先结束当前 Redis 事务，再执行清库"; return result; }
            QVector<QByteArray> arguments{request.operation == Op::FlushDatabase ? "FLUSHDB" : "FLUSHALL"};
            if (!request.value.isEmpty()) {
                const auto mode = request.value.toUpper();
                if (mode != "SYNC" && mode != "ASYNC") {
                    result.error = "清库命令只接受可选参数 SYNC 或 ASYNC";
                    return result;
                }
                arguments << mode;
            }
            const auto reply = command(arguments);
            if (reply->type == REDIS_REPLY_ERROR) result.error = QString::fromUtf8(replyBytes(*reply));
            else {
                result.columns = QStringList{"位置", "返回值", "类型"};
                append(result, limits, *reply);
            }
            return result;
        }
        return applyChanges(request, limits, cancel);
    }

private:
    QueryResult databaseProperties(QueryLimits limits,const Cancellation& cancel) {
        QueryResult result;
        result.columns={"属性","值"};
        const bool cluster=profile_.redis.mode==RedisMode::Cluster;
        if (cluster) refreshSlots(bootstrap_);
        else ensureSentinelPrimary();
        const auto endpoints=cluster ? masters_ : QVector<RedisEndpoint>{primaryEndpoint_};
        qint64 total=0;
        for (const auto& endpoint:endpoints) {
            if (cancel->load()) { result.cancelled=true; return result; }
            auto& wire=cluster ? node(endpoint) : *primary_;
            const auto reply=wire.command({"DBSIZE"});
            if (reply->type==REDIS_REPLY_ERROR) fail(QString::fromUtf8(replyBytes(*reply)));
            if (reply->type!=REDIS_REPLY_INTEGER || reply->integer<0 ||
                reply->integer>std::numeric_limits<qint64>::max()-total)
                fail("Redis 返回了无效的逻辑库键数。");
            total+=reply->integer;
        }
        if (cancel->load()) { result.cancelled=true; return result; }
        addRow(result,limits,{"逻辑库","db"+QString::number(database_)});
        addRow(result,limits,{"连接模式",cluster ? "Cluster" :
            profile_.redis.mode==RedisMode::Sentinel ? "Sentinel" : "单机"});
        addRow(result,limits,{"主节点数",endpoints.size()});
        addRow(result,limits,{"键数",total});
        result.redisKeyCount=total;
        return result;
    }

    static QString displayKey(const QByteArray &key) {
        const auto text = QString::fromUtf8(key);
        return text.toUtf8() == key && !text.contains(QChar(0)) ? text : quoteRedisArgument(key);
    }

    static bool addRow(QueryResult &result, QueryLimits limits, QVector<QVariant> row) {
        qint64 size = 64;
        for (auto &value : row) {
            if (value.userType() == QMetaType::QString && value.toString().size() > limits.maxCellBytes / 2) {
                value = value.toString().left(qMax(0, limits.maxCellBytes / 2));
                result.cellTruncated = true;
            }
            size += qint64(value.toString().size()) * 2 + 32;
        }
        if (result.rows.size() >= limits.maxRows || size > limits.maxBytes - result.cachedBytes) {
            result.truncated = true;
            return false;
        }
        result.cachedBytes += size;
        result.rows.append(std::move(row));
        return true;
    }

    QueryResult snapshot(const RedisOperationRequest &request, QueryLimits limits, const Cancellation &cancel) {
        QueryResult result;
        result.columns = QStringList{"键", "状态", "序列化字节"};
        QVector<QByteArray> keys = request.keys;
        if (keys.isEmpty() && request.number == 1) {
            RedisScanRequest scan{"0", {}};
            QSet<QByteArray> unique;
            for (int page = 0; page < 16 && !cancel->load(); ++page) {
                const auto batch = redisScan(scan, QueryLimits{1024, 2 * 1024 * 1024, 4096}, cancel);
                if (batch.cancelled) break;
                if (batch.cellTruncated || batch.truncated) fail("Redis 键扫描超过快照预算。");
                for (const auto &row : batch.rows) {
                    const auto key = row.first().toByteArray();
                    if (unique.contains(key)) continue;
                    if (keys.size() == 200) fail("当前范围超过 200 个键的快照预算。");
                    unique.insert(key);
                    keys.append(key);
                }
                scan.cursor = batch.redisNextCursor;
                if (scan.cursor == "0") break;
            }
            if (scan.cursor != "0" && !cancel->load()) fail("快照的键扫描未能完整返回。");
        }
        if (keys.size() > 200) fail("一次最多读取 200 个 Redis 键快照");
        qint64 bytes = 0;
        QSet<QByteArray> seen;
        for (const auto &key : keys) {
            if (cancel->load()) break;
            if (seen.contains(key)) continue;
            seen.insert(key);
            static const QByteArray readSnapshot =
                "local value = redis.call('DUMP',KEYS[1]); if not value then return false end; "
                "return {value,redis.call('PEXPIRETIME',KEYS[1])}";
            const auto reply = command({"EVAL_RO", readSnapshot, "1", key}, key);
            if (reply->type == REDIS_REPLY_ERROR)
                fail("读取 Redis 快照失败：" + QString::fromUtf8(replyBytes(*reply)));
            if (reply->type == REDIS_REPLY_NIL) {
                if (!addRow(result, limits, {displayKey(key), "键已不存在或已过期", {}})) break;
                continue;
            }
            if (reply->type != REDIS_REPLY_ARRAY || reply->elements != 2 ||
                reply->element[0]->type != REDIS_REPLY_STRING || reply->element[1]->type != REDIS_REPLY_INTEGER)
                fail("Redis 返回了无效的键快照");
            const auto &value = *reply->element[0];
            const auto expiry = reply->element[1]->integer;
            const auto cost = qint64(value.len) + key.size();
            if (cost > qMin(qint64(8 * 1024 * 1024), limits.maxBytes / 2) - bytes) {
                result.truncated = true;
                break;
            }
            if (!addRow(result, limits, {displayKey(key), "已预览", qlonglong(value.len)})) break;
            bytes += cost;
            result.redisSnapshots.append({key, replyBytes(value), qint64(expiry)});
        }
        result.cancelled = cancel->load();
        return result;
    }

    QueryResult applyChanges(const RedisOperationRequest &request, QueryLimits limits, const Cancellation &cancel) {
        using Op = RedisOperation;
        QueryResult result;
        result.columns = QStringList{"键", "结果", "详情"};
        if (request.field.size() > 65536 || request.value.size() > 1024 * 1024 || request.score.size() > 64)
            fail("Redis 编辑值超过大小限制");
        if (request.operation == Op::Create) {
            if (request.keys.size() != 1 || request.keys.first().isEmpty() || request.keys.first().size() > 4096)
                fail("请输入 1–4096 字节的 Redis 键名");
            static const QByteArray create =
                "if redis.call('EXISTS',KEYS[1]) ~= 0 then return 0 end; "
                "local kind=ARGV[1]; local key=KEYS[1]; "
                "if kind=='0' then redis.call('SET',key,ARGV[3]); "
                "elseif kind=='1' then redis.call('HSET',key,ARGV[2],ARGV[3]); "
                "elseif kind=='2' then redis.call('RPUSH',key,ARGV[3]); "
                "elseif kind=='3' then redis.call('SADD',key,ARGV[3]); "
                "elseif kind=='4' then redis.call('ZADD',key,ARGV[4],ARGV[3]); "
                "elseif kind=='5' then redis.call('XADD',key,'*',ARGV[2],ARGV[3]); "
                "else return redis.error_reply('Unknown key type') end; return 1";
            const auto &key = request.keys.first();
            const auto reply = command({"EVAL", create, "1", key, QByteArray::number(int(request.editKind)),
                                        request.field, request.value, request.score}, key);
            if (reply->type == REDIS_REPLY_ERROR) fail(QString::fromUtf8(replyBytes(*reply)));
            result.affectedRows = reply->type == REDIS_REPLY_INTEGER && reply->integer == 1 ? 1 : 0;
            addRow(result, limits, {displayKey(key), result.affectedRows ? "已创建" : "已跳过",
                                    result.affectedRows ? "" : "同名键已存在"});
            return result;
        }
        if (request.operation != Op::Edit && request.operation != Op::Expire &&
            request.operation != Op::Remove && request.operation != Op::Restore && request.operation != Op::RemoveMember) {
            result.error = "不支持的 Redis 修改操作";
            return result;
        }
        if (request.entries.isEmpty() || request.entries.size() > 200)
            fail("请选择 1–200 个经过预览的 Redis 键");
        if ((request.operation == Op::Edit || request.operation == Op::RemoveMember) && request.entries.size() != 1)
            fail("每次只能编辑一个键");
        if (request.operation == Op::Expire && request.number != -1 &&
            (request.number < 1 || request.number > 365LL * 24 * 60 * 60 * 1000))
            fail("TTL 应为 1 毫秒至 365 天，或选择保留永久");
        qint64 bytes = 0;
        QSet<QByteArray> seen;
        for (const auto &entry : request.entries) {
            bytes += entry.key.size() + entry.dump.size();
            if (entry.key.size() > 4096 || entry.dump.isEmpty() || entry.expiresAtMs < -1 ||
                seen.contains(entry.key) || bytes > 8 * 1024 * 1024)
                fail("Redis 变更清单包含重复键、无效数据或超过 8 MiB");
            seen.insert(entry.key);
        }

        static const QByteArray compare =
            "local current = redis.call('DUMP', KEYS[1]); "
            "if not current or current ~= ARGV[1] or tostring(redis.call('PEXPIRETIME',KEYS[1])) ~= ARGV[2] then return 0 end; ";
        QByteArray mutation;
        if (request.operation == Op::Edit) {
            switch (request.editKind) {
            case RedisEditKind::String:
                mutation = "if redis.call('TYPE',KEYS[1]).ok ~= 'string' then return 0 end; "
                           "redis.call('SET',KEYS[1],ARGV[4],'KEEPTTL'); "; break;
            case RedisEditKind::HashField:
                mutation = "redis.call('HSET',KEYS[1],ARGV[3],ARGV[4]); "; break;
            case RedisEditKind::ListItem:
                mutation = "redis.call('LSET',KEYS[1],ARGV[3],ARGV[4]); "; break;
            case RedisEditKind::SetMember:
                mutation = "redis.call('SADD',KEYS[1],ARGV[4]); "; break;
            case RedisEditKind::SortedMember:
                mutation = "redis.call('ZADD',KEYS[1],ARGV[5],ARGV[4]); "; break;
            case RedisEditKind::StreamEntry:
                mutation = "redis.call('XADD',KEYS[1],'*',ARGV[3],ARGV[4]); "; break;
            }
        } else if (request.operation == Op::Expire) {
            mutation = request.number == -1 ? "redis.call('PERSIST',KEYS[1]); "
                                            : "redis.call('PEXPIRE',KEYS[1],ARGV[3]); ";
        } else if (request.operation == Op::Remove) {
            mutation = "redis.call('UNLINK',KEYS[1]); ";
        } else if (request.operation == Op::RemoveMember) {
            switch (request.editKind) {
            case RedisEditKind::HashField: mutation = "return redis.call('HDEL',KEYS[1],ARGV[3]); "; break;
            case RedisEditKind::SetMember: mutation = "return redis.call('SREM',KEYS[1],ARGV[3]); "; break;
            case RedisEditKind::SortedMember: mutation = "return redis.call('ZREM',KEYS[1],ARGV[3]); "; break;
            default: fail("此 Redis 类型不支持按成员删除");
            }
        }
        const auto script = compare + mutation + (request.operation == Op::RemoveMember ? "" : "return 1");
        bool connectionLost = false;
        for (const auto &entry : request.entries) {
            if (cancel->load()) break;
            if (result.rows.size() >= limits.maxRows) { result.truncated = true; break; }
            QString status, detail;
            if (connectionLost) {
                status = "未执行";
                detail = "连接中断";
            } else {
                try {
                    QVector<QByteArray> arguments;
                    if (request.operation == Op::Restore) {
                        if (entry.expiresAtMs >= 0 && entry.expiresAtMs <= QDateTime::currentMSecsSinceEpoch()) {
                            if (!addRow(result, limits, {displayKey(entry.key), "已跳过", "备份中的过期时间已到"})) break;
                            continue;
                        }
                        arguments = {"RESTORE", entry.key, QByteArray::number(qMax(qint64(0), entry.expiresAtMs)), entry.dump};
                        if (entry.expiresAtMs >= 0) arguments << "ABSTTL";
                    } else {
                        arguments = {"EVAL", script, "1", entry.key, entry.dump, QByteArray::number(entry.expiresAtMs),
                                     request.operation == Op::Expire ? QByteArray::number(request.number) : request.field,
                                     request.value, request.score};
                    }
                    auto reply = command(arguments, entry.key);
                    if (reply->type == REDIS_REPLY_ERROR) {
                        const auto error = replyBytes(*reply);
                        status = error.startsWith("BUSYKEY ") ? "已跳过" : "失败";
                        detail = error.startsWith("BUSYKEY ") ? QStringLiteral("目标键已存在") : QString::fromUtf8(error);
                    } else if (request.operation != Op::Restore &&
                               (reply->type != REDIS_REPLY_INTEGER || reply->integer != 1)) {
                        status = "已跳过";
                        detail = "内容、过期时间或键状态已变化";
                    } else {
                        status = "已应用";
                        ++result.affectedRows;
                    }
                } catch (const std::exception &e) {
                    connectionLost = true;
                    status = "结果未知";
                    detail = QString::fromUtf8(e.what());
                }
            }
            if (!addRow(result, limits, {displayKey(entry.key), status, detail})) break;
        }
        result.cancelled = cancel->load();
        return result;
    }

    QueryResult inspectInfo(bool topology, QueryLimits limits, const Cancellation &cancel) {
        ensureSentinelPrimary();
        QueryResult result;
        if (topology) {
            result.columns = QStringList{"节点", "槽位", "角色", "状态", "复制来源"};
            if (profile_.redis.mode == RedisMode::Cluster) {
                refreshSlots(bootstrap_);
                const auto reply = node(bootstrap_).command({"CLUSTER", "NODES"});
                const auto nodeLines = reply->type == REDIS_REPLY_STRING ? replyBytes(*reply).split('\n')
                                                                         : QList<QByteArray>{};
                QHash<QByteArray, QString> names;
                QHash<QString, QString> states;
                for (const auto &line : nodeLines) {
                    const auto fields = line.simplified().split(' ');
                    if (fields.size() < 8) continue;
                    const auto address = QString::fromUtf8(fields[1].split('@').first());
                    names.insert(fields[0], address);
                    auto flags = fields[2].split(',');
                    flags.removeAll("myself");
                    const auto state = QString::fromUtf8(fields[7] + " · " + flags.join(','));
                    states.insert(address, state);
                }
                for (const auto &range : slots_) {
                    const auto name = range.endpoint.label();
                    if (cancel->load() || !addRow(result, limits, {name,
                        QString("%1–%2").arg(range.first).arg(range.last), "主分片", states.value(name), {}})) break;
                }
                for (const auto &line : nodeLines) {
                    const auto fields = line.simplified().split(' ');
                    if (cancel->load() || result.truncated) break;
                    if (fields.size() < 8 || fields[3] == "-") continue;
                    const auto name = names.value(fields[0]);
                    if (!addRow(result, limits, {name, {}, "副本", states.value(name), names.value(fields[3])})) break;
                }
            } else addRow(result, limits, {primaryEndpoint_.label(), {},
                          profile_.redis.mode == RedisMode::Sentinel ? QStringLiteral("Sentinel 主节点") : QStringLiteral("单机"),
                          primary_->healthy() ? QStringLiteral("已连接") : QStringLiteral("连接中断"), {}});
        } else {
            result.columns = QStringList{"节点", "指标", "数值"};
            const auto endpoints = profile_.redis.mode == RedisMode::Cluster ? masters_ : QVector<RedisEndpoint>{primaryEndpoint_};
            static const QSet<QByteArray> metrics{"connected_clients", "used_memory", "used_memory_rss", "maxmemory",
                "mem_fragmentation_ratio", "instantaneous_ops_per_sec", "keyspace_hits", "keyspace_misses",
                "instantaneous_input_kbps", "instantaneous_output_kbps", "cluster_enabled",
                "total_commands_processed", "total_net_input_bytes", "total_net_output_bytes"};
            for (const auto &endpoint : endpoints) {
                if (cancel->load() || result.truncated) break;
                auto &wire = profile_.redis.mode == RedisMode::Cluster ? node(endpoint) : *primary_;
                const auto reply = wire.command({"INFO"});
                if (reply->type != REDIS_REPLY_STRING) fail("无法读取 Redis INFO：" + QString::fromUtf8(replyBytes(*reply)));
                QHash<QByteArray, QByteArray> info;
                for (const auto &line : replyBytes(*reply).split('\n')) {
                    const int split = line.indexOf(':');
                    if (split <= 0 || !metrics.contains(line.left(split))) continue;
                    const auto metric = line.left(split);
                    const auto value = line.mid(split + 1).trimmed();
                    info.insert(metric, value);
                    if (!addRow(result, limits, {endpoint.label(), QString::fromLatin1(metric), QString::fromLatin1(value)}))
                        break;
                }
                const double hits = info.value("keyspace_hits").toDouble(), misses = info.value("keyspace_misses").toDouble();
                const double maxMemory = info.value("maxmemory").toDouble();
                if (hits + misses > 0)
                    addRow(result, limits, {endpoint.label(), "keyspace_hit_rate", QString::number(hits * 100 / (hits + misses), 'f', 2) + '%'});
                if (maxMemory > 0)
                    addRow(result, limits, {endpoint.label(), "maxmemory_utilization",
                                            QString::number(info.value("used_memory").toDouble() * 100 / maxMemory, 'f', 2) + '%'});
            }
        }
        result.cancelled = cancel->load();
        return result;
    }

    QueryResult inspectKeys(const RedisOperationRequest &request, QueryLimits limits, const Cancellation &cancel) {
        QueryResult result;
        result.columns = QStringList{"键", "采样内存字节", "LFU 计数", "类型"};
        const auto budget = int(qBound(qint64(1), request.number ? request.number : 200, qint64(500)));
        RedisScanRequest cursor{"0", request.pattern};
        QSet<QByteArray> seen;
        for (int page = 0; page < 16 && !cancel->load() && seen.size() < budget; ++page) {
            const auto batch = redisScan(cursor, QueryLimits{1024, 2 * 1024 * 1024, 4096}, cancel);
            if (batch.cancelled) break;
            cursor.cursor = batch.redisNextCursor;
            result.cellTruncated |= batch.cellTruncated;
            for (const auto &entry : batch.rows) {
                if (cancel->load() || seen.size() >= budget) break;
                const auto key = entry.first().toByteArray();
                if (seen.contains(key)) continue;
                seen.insert(key);
                const auto memory = command({"MEMORY", "USAGE", key, "SAMPLES", "5"}, key);
                if (memory->type == REDIS_REPLY_ERROR) fail("无法采样 Redis 内存：" + QString::fromUtf8(replyBytes(*memory)));
                if (memory->type != REDIS_REPLY_INTEGER) continue;
                const auto frequency = command({"OBJECT", "FREQ", key}, key);
                const auto type = checked({"TYPE", key});
                const QVariant heat = frequency->type == REDIS_REPLY_INTEGER
                    ? QVariant(qlonglong(frequency->integer)) : QVariant{};
                if (!addRow(result, limits, {displayKey(key), qlonglong(memory->integer), heat,
                                            QString::fromLatin1(replyBytes(*type))})) break;
            }
            if (cursor.cursor == "0" || result.truncated) break;
        }
        std::sort(result.rows.begin(), result.rows.end(), [](const auto &a, const auto &b) {
            return a[1].toLongLong() > b[1].toLongLong();
        });
        result.affectedRows = seen.size();
        result.truncated |= cursor.cursor != "0" || seen.size() >= budget || result.cellTruncated;
        result.cancelled = cancel->load();
        return result;
    }

    QueryResult slowLog(const RedisOperationRequest &request, QueryLimits limits, const Cancellation &cancel) {
        QueryResult result;
        result.columns = QStringList{"ID", "时间", "耗时（μs）", "命令", "来源", "客户端"};
        const auto count = qBound(qint64(1), request.number, qint64(500));
        const auto reply = command({"SLOWLOG", "GET", QByteArray::number(count)});
        if (reply->type != REDIS_REPLY_ARRAY) {
            result.error = "无法读取 Redis 慢日志：" + QString::fromUtf8(replyBytes(*reply));
            return result;
        }
        for (size_t i = 0; i < reply->elements && !cancel->load(); ++i) {
            const auto &entry = *reply->element[i];
            if (entry.type != REDIS_REPLY_ARRAY || entry.elements < 4) continue;
            const auto &args = *entry.element[3];
            if (args.type != REDIS_REPLY_ARRAY || entry.element[0]->type != REDIS_REPLY_INTEGER ||
                entry.element[1]->type != REDIS_REPLY_INTEGER || entry.element[2]->type != REDIS_REPLY_INTEGER)
                continue;
            QStringList commandText;
            for (size_t j = 0; j < qMin(size_t(32), args.elements); ++j) {
                const auto argument = replyBytes(*args.element[j]);
                const auto bounded = argument.left(256);
                commandText << (bounded.contains(' ') ? quoteRedisArgument(bounded) : displayKey(bounded));
                if (argument.size() > bounded.size()) commandText << "…";
            }
            if (args.elements > 32) commandText << "…";
            const auto extra = [&entry](size_t index) {
                return index < entry.elements ? displayKey(replyBytes(*entry.element[index]).left(256)) : QString{};
            };
            if (!addRow(result, limits, {qlonglong(entry.element[0]->integer),
                    QDateTime::fromSecsSinceEpoch(entry.element[1]->integer).toString("yyyy-MM-dd HH:mm:ss"),
                    qlonglong(entry.element[2]->integer), commandText.join(' '), extra(4), extra(5)}))
                break;
        }
        result.cancelled = cancel->load();
        return result;
    }

    QueryResult pubSub(const RedisOperationRequest &request, QueryLimits limits, const Cancellation &cancel) {
        using Op = RedisOperation;
        QueryResult result;
        const auto operation = request.operation;
        if (operation == Op::PubSubOpen) {
            ensureSentinelPrimary();
            const auto endpoint = profile_.redis.mode == RedisMode::Cluster ? bootstrap_ : primaryEndpoint_;
            subscription_ = std::make_unique<RedisWire>(at(endpoint));
            subscriptionCount_ = 0;
            return result;
        }
        if (operation == Op::PubSubPublish) {
            if (readOnly_) { result.error = "Redis 只读连接不能发布消息"; return result; }
            if (request.field.isEmpty() || request.field.size() > 1024 || request.value.size() > 65536) {
                result.error = "频道或消息超过发布限制";
                return result;
            }
            const auto reply = command({"PUBLISH", request.field, request.value});
            if (reply->type == REDIS_REPLY_INTEGER) result.affectedRows = qint64(reply->integer);
            else result.error = "Redis 发布失败：" + QString::fromUtf8(replyBytes(*reply));
            return result;
        }
        result.columns = QStringList{"接收时间", "频道", "模式", "消息"};
        if (!subscription_) { result.error = "请先连接发布／订阅"; return result; }
        const bool subscribe = operation == Op::PubSubSubscribe;
        const QByteArray subscribeVerb = request.number == 1 ? QByteArray("psubscribe") : QByteArray("subscribe");
        if (subscribe) {
            if (request.field.isEmpty() || request.field.size() > 1024) {
                result.error = "频道或模式长度无效";
                return result;
            }
            if (subscriptionCount_ >= 128) {
                result.error = "已达到 128 个订阅的上限";
                return result;
            }
            subscription_->send({subscribeVerb.toUpper(), request.field});
        }
        QDeadlineTimer deadline(subscribe ? 3000 : 80);
        bool acknowledged = !subscribe;
        for (int frame = 0; frame < 128 && !cancel->load() && !deadline.hasExpired(); ++frame) {
            const auto reply = subscription_->readReply(deadline, cancel);
            if (!reply) break;
            if (reply->type == REDIS_REPLY_ERROR) {
                result.error = "Redis 订阅请求失败：" + QString::fromUtf8(replyBytes(*reply));
                return result;
            }
            if (reply->type != REDIS_REPLY_ARRAY || reply->elements < 3) continue;
            const auto verb = replyBytes(*reply->element[0]);
            if (subscribe && verb == subscribeVerb && replyBytes(*reply->element[1]) == request.field) {
                acknowledged = true;
                if (reply->element[2]->type == REDIS_REPLY_INTEGER)
                    subscriptionCount_ = reply->element[2]->integer;
                break;
            }
            const bool pattern = verb == "pmessage" && reply->elements == 4;
            if (!pattern && !(verb == "message" && reply->elements == 3)) continue;
            const auto value = [&reply](size_t index) {
                const auto bytes = replyBytes(*reply->element[index]);
                const auto display = displayKey(bytes.left(4096));
                return bytes.size() > 4096 ? display + "…" : display;
            };
            if (!addRow(result, limits, {QDateTime::currentDateTime().toString("HH:mm:ss.zzz"),
                        value(pattern ? 2 : 1), pattern ? value(1) : QString{}, value(pattern ? 3 : 2)}) &&
                acknowledged) break;
        }
        result.cancelled = cancel->load();
        if (!acknowledged && !result.cancelled) result.error = "Redis 未确认订阅，已断开此订阅会话";
        if (!acknowledged || result.cancelled) subscription_.reset();
        return result;
    }

    QueryResult monitor(const RedisOperationRequest &request, QueryLimits limits, const Cancellation &cancel,
                        const std::function<void(const QueryResult&)> &preview) {
        QueryResult result;
        result.columns = QStringList{"时间戳", "来源", "命令"};
        if (readOnly_) { result.error = "只读与生产连接不开放 MONITOR"; return result; }
        ensureSentinelPrimary();
        const auto endpoint = profile_.redis.mode == RedisMode::Cluster ? bootstrap_ : primaryEndpoint_;
        RedisWire stream(at(endpoint));
        const auto ready = stream.command({"MONITOR"});
        if (ready->type != REDIS_REPLY_STATUS) fail("Redis MONITOR 无法开启：" + QString::fromUtf8(replyBytes(*ready)));
        QDeadlineTimer deadline(qBound(qint64(1), request.number ? request.number : 5, qint64(15)) * 1000);
        limits.maxRows = qMin(500, limits.maxRows);
        while (!cancel->load() && !deadline.hasExpired()) {
            auto reply = stream.readReply(deadline, cancel);
            if (!reply) break;
            const auto line = replyBytes(*reply);
            const int space = line.indexOf(' '), begin = line.indexOf('"');
            const int end = begin < 0 ? -1 : line.indexOf('"', begin + 1);
            if (space <= 0 || begin < 0 || end < 0) continue;
            const auto verb = line.mid(begin + 1, end - begin - 1);
            if (verb.isEmpty() || verb.size() > 40 || !std::all_of(verb.cbegin(), verb.cend(), [](char ch) {
                    return (ch >= 'A' && ch <= 'Z') || (ch >= 'a' && ch <= 'z') || ch == '_' || ch == '.';
                })) continue;
            if (!addRow(result, limits, {QString::fromLatin1(line.left(space)), endpoint.label(),
                                        QString::fromLatin1(verb.toUpper())})) break;
            if (preview && (result.rows.size() == 1 || result.rows.size() % 10 == 0)) preview(result);
        }
        result.cancelled = cancel->load();
        return result;
    }

public:
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    bool healthy() const override {
        if (profile_.redis.mode != RedisMode::Cluster) return primary_ && primary_->healthy();
        const auto connection = nodes_.find(bootstrap_);
        return connection != nodes_.end() && connection->second->healthy();
    }
    QStringList tables() override { return {}; }
    QString serverVersion() override { return version_; }
};
}

bool redisDriverAvailable() {
#ifdef QUESAIL_MANAGED_REDIS
    return !redisLibraryPath().isEmpty();
#else
    return true;
#endif
}

std::unique_ptr<Database> connectRedis(const ConnectionProfile& profile) {
    return std::make_unique<RedisDatabase>(profile);
}
}
