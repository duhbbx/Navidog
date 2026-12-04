#pragma once

#include "navidog/types.hpp"
#include "workspace_pane.hpp"
#include <functional>

class QSplitter;
enum class SshCursorStyle;

class SshPane final : public WorkspacePane {
public:
    using TrustHostKey = std::function<bool(const QString&, const QString&)>;
    using RequestSplit = std::function<void(SshPane*, Qt::Orientation)>;
    using ResolveProfile = std::function<std::optional<navidog::ConnectionProfile>()>;
    SshPane(navidog::ConnectionProfile, int sessionNumber, TrustHostKey, std::function<void()>,
            RequestSplit = {}, bool split = false,
            QWidget *parent = nullptr, bool connectNow = true, ResolveProfile = {});
    ~SshPane() override;
    QJsonObject sessionState() const override;
    void restoreView(const QJsonObject &);
    void disconnectHost();
    void disconnectSession();
    void reconnectHost();
    void setCursorAppearance(SshCursorStyle, bool blinking);
    bool connected() const;
    bool active() const;
    int sessionNumber() const { return sessionNumber_; }
    QString tabTitle(const QString &profileName) const;
    QList<SshPane*> sessions();
    void addSplit(SshPane*, Qt::Orientation);
    void closeSplit();
    bool usesProfile(const QString &id) const;

private:
    class State;
    int sessionNumber_;
    QSplitter *splitter_;
    bool split_;
    std::unique_ptr<State> state_;
};
