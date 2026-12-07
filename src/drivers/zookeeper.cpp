#include "navidog/database.hpp"
#include "navidog/zookeeper_commands.hpp"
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
    int maxBytes = 0;

    void complete(int result) {
        code = result;
        ready.release();
    }
};

void watchEvent(zhandle_t *, int type, int state, const char *, void *context) {
    if (type == ZOO_SESSION_EVENT && state != ZOO_EXPIRED_SESSION_STATE &&
        state != ZOO_AUTH_FAILED_STATE && state != ZOO_CONNECTING_STATE) return;
    if (!context) return;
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
        bool writeQueued=false;
        try {
            const auto request=parseZooKeeperCommand(profile_,text);
            const auto& operation=request.operation;
            const auto& path=request.path;
            const auto encoded = path.toUtf8();
            if (cancel->load()) { c.result.cancelled = true; return c.result; }

            const bool watching=operation=="watch" || operation=="watchChildren";
            const auto timeout = profile_.advanced.readTimeout > 0 ? profile_.advanced.readTimeout :
                                 watching ? 120 : profile_.advanced.connectTimeout;
            QDeadlineTimer deadline(1000*qBound(1,timeout,600));
            Reply authentication, reply;
            Reply identityCheck;
            reply.maxCell = c.limits.maxCellBytes;
            reply.maxRows = c.limits.maxRows + 1;
            reply.maxBytes = int(qMin<qint64>(c.limits.maxBytes,8*1024*1024));
            QVector<QByteArray> schemes,identities;
            QVector<ACL> entries;
            for (const auto& acl : request.acl) {
                schemes << acl.scheme.toUtf8();
                identities << acl.identity.toUtf8();
            }
            for (qsizetype i=0; i<request.acl.size(); ++i)
                entries << ACL{request.acl.at(i).permissions,{schemes[i].data(),identities[i].data()}};
            ACL_vector access{int(entries.size()),entries.data()};
            const auto session = open(authentication,deadline,cancel);
            if (!session) { c.result.cancelled = true; return c.result; }
            const auto stat = [](int rc, const Stat *data, const void *arg) {
                auto &reply = *const_cast<Reply *>(static_cast<const Reply *>(arg));
                if (rc == ZOK && data) reply.stat = *data;
                reply.complete(rc);
            };
            const auto stringResult=[](int rc,const char* value,const void* arg) {
                auto& response=*const_cast<Reply*>(static_cast<const Reply*>(arg));
                if (rc==ZOK && value) response.data=QByteArray(value);
                response.complete(rc);
            };
            const auto voidResult=[](int rc,const void* arg) {
                const_cast<Reply*>(static_cast<const Reply*>(arg))->complete(rc);
            };
            const auto childrenResult=[](int rc,const String_vector *children,const void *arg) {
                auto &reply = *const_cast<Reply *>(static_cast<const Reply *>(arg));
                if (rc==ZOK && children) {
                    int used=0;
                    for (int i=0; i<qMin(children->count,reply.maxRows); ++i) {
                        const auto name=QString::fromUtf8(children->data[i]);
                        used+=int(name.size())*2+112;
                        if (used>reply.maxBytes) { reply.clipped=true; break; }
                        reply.children << name;
                    }
                    reply.clipped |= children->count>reply.children.size();
                }
                reply.complete(rc);
            };
            if (request.writes) {
                if (request.creationZxid) {
                    zkCheck(zoo_aexists(session.get(),encoded.constData(),0,stat,&identityCheck));
                    if (!wait(identityCheck.ready,deadline,cancel)) {
                        c.result.cancelled=true;
                        return c.result;
                    }
                    zkCheck(identityCheck.code);
                    if (identityCheck.stat.czxid!=*request.creationZxid) fail("节点已被重新创建，请重新读取后再提交。");
                }
                const auto data=request.nullData ? nullptr : (request.data.isEmpty() ? "" : request.data.constData());
                const int length=request.nullData ? -1 : int(request.data.size());
                int rc=ZSYSTEMERROR;
            if (operation=="create") {
                    const auto* acl=entries.isEmpty() ? (profile_.user.isEmpty() ? &ZOO_OPEN_ACL_UNSAFE : &ZOO_CREATOR_ALL_ACL) : &access;
                    const int flags=request.mode=="persistentSequential" ? ZOO_SEQUENCE : 0;
                    rc=zoo_acreate(session.get(),encoded.constData(),data,length,acl,flags,stringResult,&reply);
                } else if (operation=="set") {
                    rc=zoo_aset(session.get(),encoded.constData(),data,length,request.version,stat,&reply);
                } else if (operation=="delete") {
                    rc=zoo_adelete(session.get(),encoded.constData(),request.version,voidResult,&reply);
                } else {
                    rc=zoo_aset_acl(session.get(),encoded.constData(),request.version,&access,voidResult,&reply);
                }
                zkCheck(rc);
                writeQueued=true;
                if (wait(reply.ready,deadline,cancel)) {
                    if (reply.code!=ZCONNECTIONLOSS && reply.code!=ZOPERATIONTIMEOUT && reply.code!=ZSESSIONEXPIRED)
                        writeQueued=false;
                    zkCheck(reply.code);
                    c.result.columns={"路径","操作","版本"};
                    c.result.columnTypes={"TEXT","TEXT","INTEGER"};
                    c.result.affectedRows=1;
                    c.add({operation=="create" ? QString::fromUtf8(reply.data) : path,operation,
                        operation=="set" ? QVariant(reply.stat.version) : QVariant{}});
                }
            } else if (watching) {
                const auto rc=operation=="watchChildren" ?
                    zoo_awget_children(session.get(),encoded.constData(),watchEvent,&reply,childrenResult,&reply) :
                    zoo_awexists(session.get(),encoded.constData(),watchEvent,&reply,stat,&reply);
                zkCheck(rc);
                c.result.columns = QStringList{"路径","事件"};
                if (wait(reply.ready,deadline,cancel)) {
                    if (operation=="watchChildren" || reply.code!=ZNONODE) zkCheck(reply.code);
                    if (wait(reply.watchReady,deadline,cancel)) c.add({path,eventName(reply.event.load())});
                }
            } else if (operation=="service" || operation=="sync") {
                zkCheck(zoo_async(session.get(),encoded.constData(),stringResult,&reply));
                if (wait(reply.ready,deadline,cancel)) {
                    zkCheck(reply.code);
                    c.result.columns={"属性","值"};
                    c.result.columnTypes={"TEXT","TEXT"};
                    c.add({QString("同步路径"),QString::fromUtf8(reply.data)});
                    if (operation=="service") {
                        c.add({QString("服务器"),profile_.host+':'+QString::number(profile_.port)});
                        c.add({QString("会话状态"),zoo_state(session.get())==ZOO_CONNECTED_STATE ? "已连接" : "其他"});
                        c.add({QString("会话超时（毫秒）"),zoo_recv_timeout(session.get())});
                        if (const auto* client=zoo_client_id(session.get()))
                            c.add({QString("会话 ID"),QString("0x%1").arg(qulonglong(client->client_id),0,16)});
                    }
                }
            } else if (operation == "children") {
                zkCheck(zoo_aget_children(session.get(),encoded.constData(),0,childrenResult,&reply));
                if (wait(reply.ready,deadline,cancel)) {
                    zkCheck(reply.code);
                    c.result.columns = QStringList{"节点"};
                    for (const auto &child : reply.children) if (!c.add({child})) break;
                    c.result.truncated|=reply.clipped;
                }
            } else if (operation == "acl") {
                zkCheck(zoo_aget_acl(session.get(),encoded.constData(),
                    [](int rc,ACL_vector *acl,Stat *stat,const void *arg) {
                        auto &reply = *const_cast<Reply *>(static_cast<const Reply *>(arg));
                        if (rc==ZOK && stat) reply.stat=*stat;
                        if (rc==ZOK && acl)
                            for (int i=0; i<qMin(acl->count,reply.maxRows); ++i) {
                                const auto &entry = acl->data[i];
                                reply.acl << QVector<QVariant>{QString::fromUtf8(entry.id.scheme),
                                    QString::fromUtf8(entry.id.id),entry.perms};
                            }
                        if (rc==ZOK && acl) reply.clipped=acl->count>reply.acl.size();
                        reply.complete(rc);
                    }, &reply));
                if (wait(reply.ready,deadline,cancel)) {
                    zkCheck(reply.code);
                    c.result.columns = QStringList{"方案","主体","权限位","ACL 版本","创建事务"};
                    c.result.columnTypes={"TEXT","TEXT","INTEGER","INTEGER","BIGINT"};
                    for (auto entry : reply.acl) {
                        entry << reply.stat.aversion;
                        entry << QVariant::fromValue<qlonglong>(reply.stat.czxid);
                        if (!c.add(std::move(entry))) break;
                    }
                    c.result.truncated|=reply.clipped;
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
                    c.result.columns = QStringList{"路径","数据","版本","子节点数","创建事务"};
                    c.result.columnTypes={"TEXT","BLOB","INTEGER","INTEGER","BIGINT"};
                    c.result.cellTruncated = reply.clipped;
                    c.add({path,reply.data.isNull() ? QVariant{} : QVariant(reply.data),
                           reply.stat.version,reply.stat.numChildren,QVariant::fromValue<qlonglong>(reply.stat.czxid)});
                    if (!reply.clipped) c.result.cachedRecordKind=CachedRecordKind::ZooKeeperNode;
                }
            } else {
                zkCheck(zoo_aexists(session.get(),encoded.constData(),0,stat,&reply));
                if (wait(reply.ready,deadline,cancel)) {
                    zkCheck(reply.code);
                    c.result.columns = QStringList{"路径","版本","子节点数","数据长度","最后修改事务",
                                                    "创建事务","ACL 版本","子节点版本","临时节点所属会话"};
                    c.result.columnTypes={"TEXT","INTEGER","INTEGER","INTEGER","BIGINT","BIGINT","INTEGER","INTEGER","BIGINT"};
                    c.add({path,reply.stat.version,reply.stat.numChildren,reply.stat.dataLength,
                           QVariant::fromValue<qlonglong>(reply.stat.mzxid),QVariant::fromValue<qlonglong>(reply.stat.czxid),
                           reply.stat.aversion,reply.stat.cversion,QVariant::fromValue<qlonglong>(reply.stat.ephemeralOwner)});
                }
            }
        } catch (const std::exception &error) {
            if (!cancel->load()) c.result.error = QString::fromUtf8(error.what());
        }
        c.result.executionUnknown=writeQueued;
        c.result.cancelled = cancel->load();
        return c.result;
    }
};
}

std::unique_ptr<Database> connectZooKeeper(const ConnectionProfile &profile) {
    return std::make_unique<ZooKeeperDatabase>(profile);
}
}
