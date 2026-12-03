#pragma once
#include "navidog/debugger.hpp"
#include <QObject>
#include <QThread>
class DebugController final : public QObject {
    Q_OBJECT
  public:
    explicit DebugController(QObject *parent = nullptr);
    ~DebugController() override;
    bool busy() const { return busy_; }
    bool active() const { return active_; }
    void inspect(navidog::ConnectionProfile, const navidog::CatalogNode &,
                 bool mysqlTestCopy = false);
    void start(navidog::DebugStart, QVector<navidog::DebugBreakpoint>,
               QStringList);
    void advance(navidog::DebugCommand);
    void refresh(int, QVector<navidog::DebugBreakpoint>, QStringList);
    void stop();
    void execute(navidog::ConnectionProfile, QString);
  signals:
    void capabilitiesReady(const navidog::DebugCapabilities &);
    void snapshotReady(const navidog::DebugSnapshot &);
    void operationChanged(bool);
    void executionStarted();
    void executionReady(const navidog::QueryResult &);
    void failed(const QString &);

  private:
    QThread thread_;
    QObject *worker_;
    std::unique_ptr<navidog::DebugSession> session_; // Only accessed on worker.
    navidog::Cancellation cancel_ = navidog::cancellation(),
                          targetCancel_ = navidog::cancellation();
    bool busy_ = false, active_ = false, stopping_ = false;
    void task(std::function<void()>);
    void deliver(navidog::DebugSnapshot);
};
