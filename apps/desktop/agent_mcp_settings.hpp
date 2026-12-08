#pragma once
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <functional>
#include "quesail/agent_access.hpp"

class QWidget;
class QProcess;

class AgentMcpRuntime final : public QObject {
    Q_OBJECT
public:
    explicit AgentMcpRuntime(QString directory, QObject *parent = nullptr);
    ~AgentMcpRuntime() override;
    void toggleHttp(int port);
    void rotateToken();
    bool active() const;
    int port() const { return actualPort_; }
    const QString &directory() const { return directory_; }
    const QString &status() const { return status_; }

signals:
    void changed();

private:
    void setStatus(const QString &text);
    QString directory_, workspace_, status_;
    QProcess *process_;
    int actualPort_ = 0;
};

QWidget *createAgentMcpSettings(AgentMcpRuntime &runtime, const QVector<quesail::ConnectionProfile> &profiles,
                               std::function<bool()> &save, QWidget *parent = nullptr);
bool editAgentDatabaseScopes(QWidget *parent, const QString &initial, quesail::AgentPermission permission, QJsonObject &scopes);
