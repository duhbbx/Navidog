#include "debug_controller.hpp"
#include "quesail/sql.hpp"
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
    cancel_ = quesail::cancellation();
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
void DebugController::inspect(quesail::ConnectionProfile p,
                              const quesail::CatalogNode &node,
                              bool mysqlTestCopy) {
    if (busy_ || active_)
        return;
    task([this, p = std::move(p), node, mysqlTestCopy] {
        session_ = std::make_unique<quesail::DebugSession>(p);
        auto capabilities = session_->inspect(node, cancel_, mysqlTestCopy);
        QMetaObject::invokeMethod(
            this,
            [this, capabilities] { emit capabilitiesReady(capabilities); },
            Qt::QueuedConnection);
    });
}
void DebugController::deliver(quesail::DebugSnapshot snapshot) {
    QMetaObject::invokeMethod(
        this,
        [this, snapshot = std::move(snapshot)] {
            active_ = snapshot.state == quesail::DebugState::Paused;
            emit snapshotReady(snapshot);
        },
        Qt::QueuedConnection);
}
void DebugController::start(quesail::DebugStart start,
                            QVector<quesail::DebugBreakpoint> b,
                            QStringList watches) {
    if (busy_ || active_)
        return;
    targetCancel_ = quesail::cancellation();
    active_ = true;
    emit executionStarted();
    task([this, start = std::move(start), b = std::move(b),
          watches = std::move(watches)] {
        deliver(session_->start(start, b, watches, cancel_, targetCancel_));
    });
}
void DebugController::advance(quesail::DebugCommand command) {
    if (!active_ || busy_)
        return;
    emit executionStarted();
    task([this, command] { deliver(session_->advance(command, cancel_)); });
}
void DebugController::refresh(int frame, QVector<quesail::DebugBreakpoint> b,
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
void DebugController::execute(quesail::ConnectionProfile profile, QString sql) {
    if (active_ || busy_)
        return;
    task([this, profile = std::move(profile), sql = std::move(sql)] {
        auto db = quesail::connectDatabase(profile);
        auto bytes = sql.toUtf8();
        auto dialect = quesail::isMySqlFamily(profile.driver)
                           ? quesail::sql::Dialect::MySQL
                       : quesail::usesPostgresCompatibleSql(profile.driver)
                           ? quesail::sql::Dialect::PostgreSQL
                       : profile.driver == quesail::DatabaseKind::Oracle
                           ? quesail::sql::Dialect::Oracle
                       : profile.driver == quesail::DatabaseKind::SQLServer
                           ? quesail::sql::Dialect::SQLServer
                           : quesail::sql::Dialect::SQLite;
        auto spans =
            quesail::sql::splitStatements(bytes.toStdString(), dialect);
        quesail::QueryResult result;
        for (const auto &span : spans) {
            if (cancel_->load())
                break;
            auto statement = quesail::sql::statementSource(bytes.toStdString(),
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
