#pragma once

#include "navidog/query_service.hpp"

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
namespace navidog::ui { class Button; class NumberInput; class TextInput; }

class RedisWorkspaceTools final : public QTabWidget {
public:
    using Resolve = std::function<std::optional<navidog::ConnectionProfile>()>;
    RedisWorkspaceTools(QWidget *details, const navidog::ConnectionProfile &, navidog::QueryService &,
                        Resolve, std::function<void(QVector<QByteArray>)> openConsole, QWidget *parent);
    ~RedisWorkspaceTools() override;

    void openConsole();
    void setKeys(QVector<QByteArray>);
    void disconnectSessions();

private:
    using Operation = navidog::RedisOperation;
    using Request = navidog::RedisOperationRequest;
    enum Lane { Console, PubSub, SlowLog, LaneCount };

    bool submit(Lane, const QString & = {}, std::optional<Request> = {});
    void completed(const navidog::QueryOutcome &);
    void createConsole(const navidog::ConnectionProfile &, std::function<void(QVector<QByteArray>)>);
    void sendConsole();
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
    std::array<QString, LaneCount> sessions_;
    std::array<bool, LaneCount> busy_{};
    QString consoleDatabase_;
    QVector<QByteArray> keys_;
    RedisConsoleInput *input_;
    QPlainTextEdit *console_;
    QLabel *prompt_, *pubStatus_, *slowStatus_;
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
