#pragma once

#include "navidog/types.hpp"
#include "workspace_pane.hpp"
#include <functional>

class SshPane final : public WorkspacePane {
public:
    using TrustHostKey = std::function<bool(const QString&)>;
    SshPane(navidog::ConnectionProfile, TrustHostKey, std::function<void(bool)>, QWidget *parent = nullptr);
    ~SshPane() override;
    QJsonObject sessionState() const override { return {}; }
    void connectHost(navidog::ConnectionProfile);
    void disconnectHost();
    bool active() const;

private:
    class State;
    std::unique_ptr<State> state_;
};
