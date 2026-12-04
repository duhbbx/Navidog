#pragma once
#include "types.hpp"
#include <stdexcept>
namespace navidog {
class SshHostKeyError final:public std::runtime_error {
public:
    QString publicKey,fingerprint;
    bool mismatch;
    int hop=-1;
    SshHostKeyError(QString key,QString fingerprint,bool mismatch);
};
class SshTunnel {
public:
    virtual ~SshTunnel()=default;
    virtual int port()const=0;
    virtual bool active() const = 0;
};
class SshWorkerChannel {
public:
    virtual ~SshWorkerChannel()=default;
    virtual QByteArray exchange(const QByteArray &request,const QByteArray &cancelRequest,
                                const Cancellation &,int timeoutMs)=0;
};
bool sshAvailable();
std::unique_ptr<SshWorkerChannel> openSshSqliteWorker(const ConnectionProfile &);
// A zero local port lets the OS pick a free loopback port.
std::unique_ptr<SshTunnel> openSshTunnel(const ConnectionProfile&, int localPort = 0);
}
