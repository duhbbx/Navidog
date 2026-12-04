#include "navidog/database.hpp"
#include "collector.hpp"
#include <zookeeper/zookeeper.h>
#include <QDeadlineTimer>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSemaphore>
#include <algorithm>

namespace navidog {
namespace {
using native::fail;
using Session = std::unique_ptr<zhandle_t, decltype(&zookeeper_close)>;

void zkCheck(int code) {
    if (code != ZOK) fail(QString("ZooKeeper：%1").arg(QString::fromUtf8(zerror(code))));
}

bool wait(QSemaphore &signal, QDeadlineTimer &deadline, const Cancellation &cancel) {
    while (!cancel->load() && !deadline.hasExpired()) {
        if (signal.tryAcquire(1,int(qMin<qint64>(50,deadline.remainingTime())))) return true;
    }
    if (!cancel->load()) fail("ZooKeeper 请求超时");
    return false;
}

struct Reply {
    QSemaphore ready;
    QSemaphore watchReady;
    int code = ZSYSTEMERROR;
    std::atomic_int event{0};
    QByteArray data;
    QStringList children;
    QVector<QVector<QVariant>> acl;
    Stat stat{};
    bool clipped = false;
    int maxCell = 0;
    int maxRows = 0;

    void complete(int result) {
        code = result;
        ready.release();
    }
};

void watchEvent(zhandle_t *, int type, int state, const char *, void *context) {
    if (type == ZOO_SESSION_EVENT && state != ZOO_EXPIRED_SESSION_STATE &&
        state != ZOO_AUTH_FAILED_STATE && state != ZOO_CONNECTING_STATE) return;
    auto &reply = *static_cast<Reply *>(context);
    int unset = 0;
    if (reply.event.compare_exchange_strong(unset,type)) reply.watchReady.release();
}

QString eventName(int event) {
    if (event == ZOO_CREATED_EVENT) return "CREATED";
    if (event == ZOO_CHANGED_EVENT) return "CHANGED";
    if (event == ZOO_DELETED_EVENT) return "DELETED";
    if (event == ZOO_CHILD_EVENT) return "CHILDREN";
    return "DISCONNECTED";
}

bool validPath(const QString &path) {
    if (!path.startsWith('/') || path.contains(QChar(0)) || path.toUtf8().size() > 4096) return false;
    if (path == "/") return true;
    const auto segments = path.mid(1).split('/');
    return std::none_of(segments.cbegin(), segments.cend(), [](const auto &segment) {
        return segment.isEmpty() || segment == "." || segment == ".." ||
            std::any_of(segment.cbegin(), segment.cend(), [](QChar c) { return c.unicode() < 32; });
    });
}

class ZooKeeperDatabase final : public Database {
    ConnectionProfile profile_;

    Session open(Reply &authentication, QDeadlineTimer &deadline, const Cancellation &cancel) const {
        auto host = profile_.transportHost.isEmpty() ? profile_.host : profile_.transportHost;
        if (host.contains(':') && !host.startsWith('[')) host = '[' + host + ']';
        const auto endpoint = (host + ':' + QString::number(profile_.transportPort ? profile_.transportPort : profile_.port)).toUtf8();
        Session session(zookeeper_init2(endpoint.constData(),nullptr,
                        qBound(3000,profile_.advanced.connectTimeout*1000,30000),nullptr,nullptr,0,
                        [](const char *) {}),
                        &zookeeper_close);
        if (!session) fail("无法初始化 ZooKeeper 客户端");
        if (!profile_.user.isEmpty()) {
            auto digest = (profile_.user + ':' + profile_.password).toUtf8();
            const auto rc = zoo_add_auth(session.get(),"digest",digest.constData(),digest.size(),
                [](int result,const void *context) { const_cast<Reply *>(static_cast<const Reply *>(context))->complete(result); },
                &authentication);
            digest.fill('\0');
            zkCheck(rc);
            if (!wait(authentication.ready,deadline,cancel)) return Session(nullptr,&zookeeper_close);
            zkCheck(authentication.code);
        }
        return session;
    }

public:
    explicit ZooKeeperDatabase(const ConnectionProfile &profile) : profile_(profile) {
        const auto path = profile.database.isEmpty() ? QString("/") : profile.database;
        const auto request = QJsonDocument(QJsonObject{{"operation","stat"},{"path",path}});
        const auto result = execute(QString::fromUtf8(request.toJson(QJsonDocument::Compact)),{},cancellation());
        if (!result.error.isEmpty()) fail(result.error);
    }
    ~ZooKeeperDatabase() override { profile_.password.fill(QChar(0)); }
    QString serverVersion() override { return {}; }
    TransactionState transactionState() const override { return TransactionState::Unavailable; }
    QStringList tables() override { return {}; }

    QueryResult execute(const QString &text, QueryLimits limits, const Cancellation &cancel) override {
        native::Collector c(limits);
        try {
            if (text.size() > 8192) fail("ZooKeeper 查询超过长度上限");
            const auto json = QJsonDocument::fromJson(text.toUtf8());
            if (!json.isObject()) fail("请输入 ZooKeeper 查询 JSON");
            const auto request = json.object();
            const auto operation = request.value("operation").toString();
            const auto path = request.value("path").toString(profile_.database.isEmpty() ? "/" : profile_.database);
            const auto encoded = path.toUtf8();
            if (!validPath(path) || (request.size()!=1 && (request.size()!=2 || !request.value("path").isString())))
                fail("ZooKeeper 路径或查询参数无效");
            if (operation!="stat" && operation!="get" && operation!="children" && operation!="acl" && operation!="watch")
                fail("ZooKeeper 查询支持 stat、get、children、acl 和 watch");
            if (cancel->load()) { c.result.cancelled = true; return c.result; }

            const auto timeout = profile_.advanced.readTimeout > 0 ? profile_.advanced.readTimeout :
                                 operation == "watch" ? 120 : profile_.advanced.connectTimeout;
            QDeadlineTimer deadline(1000*qBound(1,timeout,600));
            Reply authentication, reply;
            reply.maxCell = c.limits.maxCellBytes;
            reply.maxRows = c.limits.maxRows + 1;
            const auto session = open(authentication,deadline,cancel);
            if (!session) { c.result.cancelled = true; return c.result; }
            const auto stat = [](int rc, const Stat *data, const void *arg) {
                auto &reply = *const_cast<Reply *>(static_cast<const Reply *>(arg));
                if (rc == ZOK && data) reply.stat = *data;
                reply.complete(rc);
            };
            if (operation == "watch") {
                zkCheck(zoo_awexists(session.get(),encoded.constData(),watchEvent,&reply,stat,&reply));
                c.result.columns = QStringList{"路径","事件"};
                if (wait(reply.ready,deadline,cancel)) {
                    if (reply.code != ZNONODE) zkCheck(reply.code);
                    if (wait(reply.watchReady,deadline,cancel)) c.add({path,eventName(reply.event.load())});
                }
            } else if (operation == "children") {
                zkCheck(zoo_aget_children(session.get(),encoded.constData(),0,
                    [](int rc,const String_vector *children,const void *arg) {
                        auto &reply = *const_cast<Reply *>(static_cast<const Reply *>(arg));
                        if (rc==ZOK && children)
                            for (int i=0; i<qMin(children->count,reply.maxRows); ++i)
                                reply.children << QString::fromUtf8(children->data[i]);
                        reply.complete(rc);
                    }, &reply));
                if (wait(reply.ready,deadline,cancel)) {
                    zkCheck(reply.code);
                    c.result.columns = QStringList{"节点"};
                    for (const auto &child : reply.children) if (!c.add({child})) break;
                }
            } else if (operation == "acl") {
                zkCheck(zoo_aget_acl(session.get(),encoded.constData(),
                    [](int rc,ACL_vector *acl,Stat *,const void *arg) {
                        auto &reply = *const_cast<Reply *>(static_cast<const Reply *>(arg));
                        if (rc==ZOK && acl)
                            for (int i=0; i<qMin(acl->count,reply.maxRows); ++i) {
                                const auto &entry = acl->data[i];
                                reply.acl << QVector<QVariant>{QString::fromUtf8(entry.id.scheme),
                                    QString::fromUtf8(entry.id.id),entry.perms};
                            }
                        reply.complete(rc);
                    }, &reply));
                if (wait(reply.ready,deadline,cancel)) {
                    zkCheck(reply.code);
                    c.result.columns = QStringList{"方案","主体","权限位"};
                    for (const auto &entry : reply.acl) if (!c.add(entry)) break;
                }
            } else if (operation == "get") {
                zkCheck(zoo_aget(session.get(),encoded.constData(),0,
                    [](int rc,const char *data,int size,const Stat *stat,const void *arg) {
                        auto &reply = *const_cast<Reply *>(static_cast<const Reply *>(arg));
                        if (rc==ZOK && stat) reply.stat = *stat;
                        if (rc==ZOK && data && size>=0) {
                            reply.data = QByteArray(data,qMin(size,reply.maxCell));
                            reply.clipped = size > reply.maxCell;
                        }
                        reply.complete(rc);
                    }, &reply));
                if (wait(reply.ready,deadline,cancel)) {
                    zkCheck(reply.code);
                    c.result.columns = QStringList{"路径","数据","版本","子节点数"};
                    c.result.cellTruncated = reply.clipped;
                    c.add({path,reply.data.isNull() ? QVariant{} : QVariant(reply.data),
                           reply.stat.version,reply.stat.numChildren});
                }
            } else {
                zkCheck(zoo_aexists(session.get(),encoded.constData(),0,stat,&reply));
                if (wait(reply.ready,deadline,cancel)) {
                    zkCheck(reply.code);
                    c.result.columns = QStringList{"路径","版本","子节点数","数据长度","最后修改事务"};
                    c.add({path,reply.stat.version,reply.stat.numChildren,reply.stat.dataLength,
                           QVariant::fromValue<qlonglong>(reply.stat.mzxid)});
                }
            }
        } catch (const std::exception &error) {
            if (!cancel->load()) c.result.error = QString::fromUtf8(error.what());
        }
        c.result.cancelled = cancel->load();
        return c.result;
    }
};
}

std::unique_ptr<Database> connectZooKeeper(const ConnectionProfile &profile) {
    return std::make_unique<ZooKeeperDatabase>(profile);
}
}
