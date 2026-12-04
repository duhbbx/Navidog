#pragma once

#include "ssh_tunnel.hpp"
#include <QDateTime>
#include <functional>

namespace navidog {

struct SftpEntry {
    QString name;
    bool directory = false;
    bool symlink = false;
    qint64 size = -1;
    QDateTime modified;
};

struct SftpDirectory {
    QString path;
    QVector<SftpEntry> entries;
    bool truncated = false;
};

struct SshShellOutput {
    QByteArray bytes;
    bool finished = false;
    int exitStatus = 0;
};

using SftpProgress = std::function<void(qint64)>;

class SshSession {
public:
    virtual ~SshSession() = default;
    virtual QString serverBanner() const = 0;
    virtual void openShell(int columns, int rows, const QString &startupCommand = {}) = 0;
    virtual void keepAlive() = 0;
    virtual void resizeShell(int columns, int rows) = 0;
    virtual void sendShell(QByteArray bytes) = 0;
    virtual SshShellOutput pollShell() = 0;
    virtual SftpDirectory list(const QString &path) = 0;
    virtual void mkdir(const QString &path) = 0;
    virtual void rename(const QString &path, const QString &destination) = 0;
    virtual void remove(const QString &path, bool directory) = 0;
    virtual void download(const QString &remote, const QString &local, const Cancellation &,
                          const SftpProgress & = {}, bool overwrite = true) = 0;
    virtual void upload(const QString &local, const QString &remote, const Cancellation &,
                        const SftpProgress & = {}) = 0;
};

std::unique_ptr<SshSession> openSshSession(const ConnectionProfile &, const Cancellation &cancel = {},
                                          const std::function<void(int)> &connecting = {});

}
