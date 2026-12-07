#pragma once

#include "quesail/types.hpp"
#include <QObject>
#include <QPointer>
#include <functional>
#include <optional>

class QWidget;
class ConnectionDialog;

namespace quesail {
class ProfileStore;
class QueryService;
}

class ConnectionController final : public QObject {
    Q_OBJECT

public:
    struct WorkspaceAccess {
        std::function<QVector<quesail::ConnectionGroup>()> groups;
        std::function<bool()> closingTabs;
        std::function<bool(const QString &)> prepareEdit;
        std::function<void(quesail::DatabaseKind, std::function<void(QString)>)> openDrivers;
    };

    ConnectionController(quesail::QueryService &, const quesail::ProfileStore &,
                         QVector<quesail::ConnectionProfile> &, QString storePath,
                         WorkspaceAccess, QWidget *owner);

    void create(const QString &groupId);
    void edit(const QString &id);
    void duplicate(const QString &id);
    void importConnections();
    void importOpenSshConfig();
    void exportConnections(const QString& preferredId = {});
    bool promptPassword(quesail::ConnectionProfile &);
    std::optional<quesail::ConnectionProfile> authenticatedProfile(const QString &id);
    quesail::SshEnvironment sshEnvironment(const quesail::ConnectionProfile &) const;
    void setSshDefaults(const quesail::SshSessionOptions &defaults) { sshDefaults_ = defaults; }

signals:
    void connectionSaved(const QString &id, bool edited, bool endpointChanged);
    void connectionsImported(QVector<quesail::ConnectionGroup> groups);
    void statusChanged(const QString &message);

private:
    enum class Mode { Create, Edit, Duplicate };
    void open(Mode, const QString &id, const QString &groupId = {});
    void runDialog(const quesail::ConnectionProfile &original, bool editing, const QString &id);
    void prepareDuplicate(quesail::ConnectionProfile &) const;
    bool resolveSshRoute(quesail::ConnectionProfile &, bool credentials);
    bool trustSshHop(const QString &id, const QString &key);

    quesail::QueryService &service_;
    const quesail::ProfileStore &store_;
    QVector<quesail::ConnectionProfile> &profiles_;
    const QString storePath_;
    WorkspaceAccess workspace_;
    QWidget *owner_;
    QPointer<ConnectionDialog> dialog_;
    quesail::SshSessionOptions sshDefaults_;
};
