#pragma once

#include <QElapsedTimer>
#include "navidog/types.hpp"
#include "navidog/metadata_cache.hpp"
#include "query_safety_controller.hpp"
#include "query_messages.hpp"
#include <QHash>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QThreadPool>
#include <QTimer>
#include <functional>

class ConnectionController;
class QTabWidget;
class QueryPane;
class QWidget;
namespace navidog { class QueryService; }

class QuerySessionController final : public QObject {
    Q_OBJECT
public:
    struct WorkspaceAccess {
        std::function<bool()> closingTabs;
        std::function<bool(QueryPane &)> prepareContext;
        std::function<navidog::MetadataSnapshotPtr(const navidog::ConnectionProfile&, const QueryPane&)> metadata;
        std::function<QString(const QString &, const QString &, const QString &)> expandSnippets;
    };

    QuerySessionController(navidog::QueryService &, ConnectionController &,
                           const QVector<navidog::ConnectionProfile> &,
                           QTabWidget &, WorkspaceAccess, const navidog::QuerySafetyPolicy&, QWidget *owner);
    ~QuerySessionController() override;
    static QString createLocalResultSessionId();
    void bind(QueryPane &);
    void run(QueryPane &, const QString &sql, int documentStart = -1);
    bool runWithInlineErrors(const navidog::ConnectionProfile&, const QString&, navidog::QueryLimits,
                             const navidog::QueryExecutionOptions&);
    void runEditor(QueryPane &);
    void analyzeEditor(QueryPane &);
    void cancel(QueryPane &);
    bool release(QueryPane &, bool confirm = true);
    void disconnectProfile(const QString &id);
    void disconnectDatabase(const QString &id, const QString &database);
    bool hasActiveTransaction(const QString &id = {}, const QString *database = nullptr) const;
    QuerySafetyController& safetyController() { return safety_; }
    void refreshLiveSafety();

signals:
    void activityChanged();
    void operationFinished();
    void statusChanged(const QString &);
    void errorOccurred(const QString &title, const QString &detail);
    void serverInfoReceived(const QString &profileId, const QString &version,
                            navidog::DatabaseVersion);
    void catalogChanged(const QString &profileId);

private:
    enum class Mode { Run, Analyze, Explain };
    struct Request {
        QPointer<QueryPane> pane;
        QString profileId, database;
        QueryMessageSource source;
        QElapsedTimer submitted;
    };
    const navidog::ConnectionProfile *profileFor(const QString &id) const;
    void submit(QueryPane &, const QString &, Mode, int documentStart = -1,
                navidog::TransactionAction = navidog::TransactionAction::None);
    void dispatch(QueryPane&, const QString&, Mode, navidog::TransactionAction, const QueryMessageSource&,
                  QVector<navidog::BoundQueryStatement> = {});
    void execute(QueryPane&, const navidog::ConnectionProfile&, const QString&, navidog::QueryLimits,
                 const navidog::QueryExecutionOptions&, const QueryMessageSource&);
    void checkLiveSafety();
    void complete(const navidog::QueryOutcome &);
    void resetScope(const QString &id, const QString *database);

    navidog::QueryService &service_;
    ConnectionController &connections_;
    const QVector<navidog::ConnectionProfile> &profiles_;
    QTabWidget &tabs_;
    WorkspaceAccess workspace_;
    QWidget *owner_;
    const navidog::QuerySafetyPolicy& safetyPolicy_;
    QuerySafetyController safety_;
    QTimer liveSafetyTimer_;
    navidog::Cancellation liveSafetyCancel_;
    QPointer<QueryPane> liveSafetyPane_;
    QHash<QueryPane*, navidog::Cancellation> safetyReviews_;
    QHash<QString, Request> pending_;
    QSet<QString> inlineErrorSessions_;
    QThreadPool parameterChecks_;
};
