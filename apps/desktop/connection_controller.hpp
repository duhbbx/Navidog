#pragma once

#include "navidog/types.hpp"
#include <QObject>
#include <QPointer>
#include <functional>
#include <optional>

class QWidget;
class ConnectionDialog;

namespace navidog {
class ProfileStore;
class QueryService;
}

class ConnectionController final : public QObject {
    Q_OBJECT

public:
    struct WorkspaceAccess {
        std::function<QVector<navidog::ConnectionGroup>()> groups;
        std::function<bool()> closingTabs;
        std::function<bool(const QString &)> prepareEdit;
        std::function<void(navidog::DatabaseKind, std::function<void(QString)>)> openDrivers;
    };

    ConnectionController(navidog::QueryService &, const navidog::ProfileStore &,
                         QVector<navidog::ConnectionProfile> &, QString storePath,
                         WorkspaceAccess, QWidget *owner);

    void create(const QString &groupId);
    void edit(const QString &id);
    void duplicate(const QString &id);
    void importConnections();
    void importOpenSshConfig();
    void exportConnections(const QString& preferredId = {});
    bool promptPassword(navidog::ConnectionProfile &);
    std::optional<navidog::ConnectionProfile> authenticatedProfile(const QString &id);
    navidog::SshEnvironment sshEnvironment(const navidog::ConnectionProfile &) const;
    void setSshDefaults(const navidog::SshSessionOptions &defaults) { sshDefaults_ = defaults; }

signals:
    void connectionSaved(const QString &id, bool edited, bool endpointChanged);
    void connectionsImported(QVector<navidog::ConnectionGroup> groups);
    void statusChanged(const QString &message);

private:
    enum class Mode { Create, Edit, Duplicate };
    void open(Mode, const QString &id, const QString &groupId = {});
    void runDialog(const navidog::ConnectionProfile &original, bool editing, const QString &id);
    void prepareDuplicate(navidog::ConnectionProfile &) const;
    bool resolveSshRoute(navidog::ConnectionProfile &, bool credentials);
    bool trustSshHop(const QString &id, const QString &key);

    navidog::QueryService &service_;
    const navidog::ProfileStore &store_;
    QVector<navidog::ConnectionProfile> &profiles_;
    const QString storePath_;
    WorkspaceAccess workspace_;
    QWidget *owner_;
    QPointer<ConnectionDialog> dialog_;
    navidog::SshSessionOptions sshDefaults_;
};
