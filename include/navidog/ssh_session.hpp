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
    int permissions = -1;
};

struct SftpFileSnapshot {
    QByteArray content;
    qint64 modified = -1;
    int permissions = -1;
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
    virtual void setPermissions(const QString &remote, int expected, int permissions) = 0;
    virtual SftpFileSnapshot readFile(const QString &remote) = 0;
    // Returns the current remote version when a concurrent edit prevents saving.
    virtual std::optional<SftpFileSnapshot> saveFile(const QString &remote, const QByteArray &content,
                                                     const std::optional<SftpFileSnapshot> &expected,
                                                     SftpFileSnapshot *savedVersion = nullptr) = 0;
    virtual bool authorizePublicKey(const QByteArray &publicKey) = 0;
    virtual void transferFile(bool upload, const QString &local, const QString &remote, bool overwrite,
                              const QString &checkpointDirectory, bool restart,
                              const Cancellation &, const SftpProgress &) = 0;
};

QString sshPublicKeyFingerprint(const QByteArray &publicKey);
bool hasSshKeychainPassphrase(const QString &privateKey);
void setSshKeychainPassphrase(const QString &privateKey, const QString &passphrase);

std::unique_ptr<SshSession> openSshSession(const ConnectionProfile &, const Cancellation &cancel = {},
                                          const std::function<void(int)> &connecting = {});

}
