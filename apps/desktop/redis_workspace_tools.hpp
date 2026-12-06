#pragma once

#include "navidog/query_service.hpp"
#include "workspace_pane.hpp"

#include <QColor>
#include <QPointer>
#include <QTabWidget>
#include <QTimer>
#include <array>
#include <functional>

class QLabel;
class QPlainTextEdit;
class ResultModel;
class RedisConsoleInput;
namespace navidog::ui { class Button; class NumberInput; class Select; class TextInput; }

class RedisWorkspaceTools final : public QTabWidget {
public:
    using Resolve = std::function<std::optional<navidog::ConnectionProfile>()>;
    RedisWorkspaceTools(QWidget *details, const navidog::ConnectionProfile &, navidog::QueryService &,
                        Resolve, std::function<void(QVector<QByteArray>)> openConsole, QWidget *parent);
    ~RedisWorkspaceTools() override;

    void openConsole();
    void runConsole();
    void setCommandDraft(const QString &);
    QString commandDraft() const;
    void setKeys(QVector<QByteArray>);
    void disconnectSessions();

private:
    using Operation = navidog::RedisOperation;
    using Request = navidog::RedisOperationRequest;
    enum Lane { Console, PubSub, SlowLog, LaneCount };

    bool submit(Lane, const QString & = {}, std::optional<Request> = {});
    bool submitResolved(Lane, navidog::ConnectionProfile, const QString &, std::optional<Request>, bool confirmedFlush = false);
    void completed(const navidog::QueryOutcome &);
    void createConsole(const navidog::ConnectionProfile &, std::function<void(QVector<QByteArray>)>);
    void sendConsole();
    void executeCommands(const QString &);
    void appendConsole(const QString &, const QColor & = {});
    void createPubSub();
    void requestPubSub(Operation, QByteArray channel = {}, QByteArray payload = {}, bool pattern = false);
    void disconnectPubSub();
    void updatePubSubControls();
    void createSlowLog();

    QPointer<navidog::QueryService> service_;
    const Resolve resolve_;
    const QString profileId_, database_;
    const bool readOnly_;
    const bool standalone_;
    std::array<QString, LaneCount> sessions_;
    std::array<bool, LaneCount> busy_{};
    QVector<QByteArray> keys_;
    RedisConsoleInput *input_;
    QPlainTextEdit *console_;
    QTabWidget *outputTabs_;
    navidog::ui::Select *consoleResults_;
    ResultModel *consoleResultModel_;
    QLabel *consoleResultStatus_;
    navidog::ui::NumberInput *consoleLimit_;
    navidog::ui::Button *consoleReplay_;
    QVector<navidog::QueryResult> resultPages_;
    QString replayCommand_;
    QLabel *pubStatus_, *slowStatus_;
    navidog::ui::Button *consoleRun_, *consoleStop_, *pubConnect_, *subscribe_, *subscribePattern_, *publish_, *slowRun_;
    navidog::ui::TextInput *channel_, *pattern_, *publishChannel_, *message_;
    navidog::ui::NumberInput *slowCount_;
    ResultModel *messages_, *slowLog_;
    navidog::QueryResult messageBuffer_;
    QTimer pubTimer_;
    std::optional<Request> queuedPubSub_;
    Operation currentPubOp_ = Operation::PubSubRead;
    bool pubConnected_ = false;
};

class RedisConsolePane final : public WorkspacePane {
public:
    RedisConsolePane(const navidog::ConnectionProfile &, navidog::QueryService &,
                     RedisWorkspaceTools::Resolve, QWidget *parent);
    QJsonObject sessionState() const override;
    void focusCommand();
    void runCommand();
    void setDraft(const QString &);
    void setKeys(QVector<QByteArray>);
    void disconnect();
private:
    RedisWorkspaceTools *tools_;
};
