#pragma once
#include "quesail/agent_access.hpp"
#include <QJsonObject>
#include <QObject>
#include <QString>
#include <functional>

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
                                std::function<bool()> &save, const QString &connection = {},
                                const QString &database = {}, QWidget *parent = nullptr);
bool reuseAgentMcpSettings(QWidget *page, const QVector<quesail::ConnectionProfile> &profiles, bool checkStore,
                           const QString &connection, const QString &database);

QString agentAccessLimitText(quesail::AgentAccessLimit limit);
