#pragma once

#include "navidog/types.hpp"
#include "workspace_pane.hpp"
#include <functional>

class SshPane final : public WorkspacePane {
public:
    using TrustHostKey = std::function<bool(const QString&)>;
    SshPane(navidog::ConnectionProfile, int sessionNumber, TrustHostKey, std::function<void()>,
            QWidget *parent = nullptr);
    ~SshPane() override;
    QJsonObject sessionState() const override { return {}; }
    void disconnectHost();
    void reconnectHost();
    bool connected() const;
    bool active() const;
    int sessionNumber() const { return sessionNumber_; }
    QString tabTitle(const QString &profileName) const;

private:
    class State;
    int sessionNumber_;
    std::unique_ptr<State> state_;
};
