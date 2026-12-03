#include "debug_controller.hpp"
#include "navidog/sql.hpp"
#include <QTimer>
DebugController::DebugController(QObject *parent)
    : QObject(parent), worker_(new QObject) {
    worker_->moveToThread(&thread_);
    connect(&thread_, &QThread::finished, worker_, &QObject::deleteLater);
    thread_.start();
    auto *timer = new QTimer(this);
    timer->setInterval(15000);
    connect(timer, &QTimer::timeout, this, [this] {
        if (!busy_ && active_)
            task([this] {
                if (auto snapshot = session_->heartbeat())
                    deliver(std::move(*snapshot));
            });
    });
    timer->start();
}
DebugController::~DebugController() {
    cancel_->store(true);
    targetCancel_->store(true);
    QMetaObject::invokeMethod(
        worker_, [this] { session_.reset(); }, Qt::BlockingQueuedConnection);
    thread_.quit();
    thread_.wait();
}
void DebugController::task(std::function<void()> work) {
    if (busy_)
        return;
    busy_ = true;
    cancel_ = navidog::cancellation();
    emit operationChanged(true);
    QMetaObject::invokeMethod(
        worker_,
        [this, work = std::move(work)] {
            try {
                work();
            } catch (const std::exception &e) {
                auto error = QString::fromUtf8(e.what());
                QMetaObject::invokeMethod(
                    this, [this, error] { emit failed(error); },
                    Qt::QueuedConnection);
            }
            QMetaObject::invokeMethod(
                this,
                [this] {
                    busy_ = false;
                    emit operationChanged(false);
                    if (stopping_) {
                        stopping_ = false;
                        stop();
                    }
                },
                Qt::QueuedConnection);
        },
        Qt::QueuedConnection);
}
void DebugController::inspect(navidog::ConnectionProfile p,
                              const navidog::CatalogNode &node,
                              bool mysqlTestCopy) {
    if (busy_ || active_)
        return;
    task([this, p = std::move(p), node, mysqlTestCopy] {
        session_ = std::make_unique<navidog::DebugSession>(p);
        auto capabilities = session_->inspect(node, cancel_, mysqlTestCopy);
        QMetaObject::invokeMethod(
            this,
            [this, capabilities] { emit capabilitiesReady(capabilities); },
            Qt::QueuedConnection);
    });
}
void DebugController::deliver(navidog::DebugSnapshot snapshot) {
    QMetaObject::invokeMethod(
        this,
        [this, snapshot = std::move(snapshot)] {
            active_ = snapshot.state == navidog::DebugState::Paused;
            emit snapshotReady(snapshot);
        },
        Qt::QueuedConnection);
}
void DebugController::start(navidog::DebugStart start,
                            QVector<navidog::DebugBreakpoint> b,
                            QStringList watches) {
    if (busy_ || active_)
        return;
    targetCancel_ = navidog::cancellation();
    active_ = true;
    emit executionStarted();
    task([this, start = std::move(start), b = std::move(b),
          watches = std::move(watches)] {
        deliver(session_->start(start, b, watches, cancel_, targetCancel_));
    });
}
void DebugController::advance(navidog::DebugCommand command) {
    if (!active_ || busy_)
        return;
    emit executionStarted();
    task([this, command] { deliver(session_->advance(command, cancel_)); });
}
void DebugController::refresh(int frame, QVector<navidog::DebugBreakpoint> b,
                              QStringList watches) {
    if (!active_)
        return;
    task([this, frame, b = std::move(b), watches = std::move(watches)] {
        deliver(session_->refresh(frame, b, watches, cancel_));
    });
}
void DebugController::stop() {
    if (busy_) {
        cancel_->store(true);
        targetCancel_->store(true);
        stopping_ = true;
        return;
    }
    task([this] {
        if (session_)
            deliver(session_->stop());
    });
}
void DebugController::execute(navidog::ConnectionProfile profile, QString sql) {
    if (active_ || busy_)
        return;
    task([this, profile = std::move(profile), sql = std::move(sql)] {
        auto db = navidog::connectDatabase(profile);
        auto bytes = sql.toUtf8();
        auto dialect = navidog::isMySqlFamily(profile.driver)
                           ? navidog::sql::Dialect::MySQL
                       : navidog::usesPostgresCompatibleSql(profile.driver)
                           ? navidog::sql::Dialect::PostgreSQL
                       : profile.driver == navidog::DatabaseKind::Oracle
                           ? navidog::sql::Dialect::Oracle
                       : profile.driver == navidog::DatabaseKind::SQLServer
                           ? navidog::sql::Dialect::SQLServer
                           : navidog::sql::Dialect::SQLite;
        auto spans =
            navidog::sql::splitStatements(bytes.toStdString(), dialect);
        navidog::QueryResult result;
        for (const auto &span : spans) {
            if (cancel_->load())
                break;
            auto statement = navidog::sql::statementSource(bytes.toStdString(),
                                                           span, dialect);
            result = db->executeDefinition(
                QString::fromUtf8(statement.data(), int(statement.size())),
                {1000, 4 * 1024 * 1024, 32768}, cancel_);
            if (!result.error.isEmpty() || result.cancelled)
                break;
        }
        QMetaObject::invokeMethod(
            this, [this, result] { emit executionReady(result); },
            Qt::QueuedConnection);
    });
}
