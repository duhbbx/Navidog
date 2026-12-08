#pragma once

#include <QElapsedTimer>
#include "quesail/types.hpp"
#include "quesail/metadata_cache.hpp"
#include "query_safety_controller.hpp"
#include "query_messages.hpp"
#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QThreadPool>
#include <QTimer>
#include <functional>
#include <memory>

class ConnectionController;
class QTabWidget;
class QueryPane;
class QWidget;
namespace quesail { class QueryService; }

class QuerySessionController final : public QObject {
    Q_OBJECT
public:
    struct WorkspaceAccess {
        std::function<bool()> closingTabs;
        std::function<bool(QueryPane &)> prepareContext;
        std::function<quesail::MetadataSnapshotPtr(const quesail::ConnectionProfile&, const QueryPane&)> metadata;
        std::function<QString(const QString &, const QString &, const QString &)> expandSnippets;
    };

    QuerySessionController(quesail::QueryService &, ConnectionController &,
                           const QVector<quesail::ConnectionProfile> &,
                           QTabWidget &, WorkspaceAccess, const quesail::QuerySafetyPolicy&,
                           const int &queryStatementLimit, QWidget *owner);
    ~QuerySessionController() override;
    static QString createLocalResultSessionId();
    void bind(QueryPane &);
    void run(QueryPane &, const QString &sql, int documentStart = -1);
    using SqlPermission = std::function<bool(const quesail::ConnectionProfile &, const QString &, const QString &)>;
    using SqlFinished = std::function<void(const QString &state, const QString &detail, const QJsonObject &receipt)>;
    void runAuthorizedSql(QueryPane &, const QString &sql, SqlPermission, SqlFinished, bool atomicScript = false);
    bool runWithInlineErrors(const quesail::ConnectionProfile&, const QString&, quesail::QueryLimits,
                             const quesail::QueryExecutionOptions&);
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
                            quesail::DatabaseVersion);
    void catalogChanged(const QString &profileId);

private:
    enum class Mode { Run, Analyze, Explain };
    struct AuthorizedSql {
        SqlPermission allowed;
        SqlFinished finished;
        bool atomicScript = false;
        void finish(const QString &state, const QString &detail = {}, const QJsonObject &receipt = {});
    };
    using Authorization = std::shared_ptr<AuthorizedSql>;
    struct Request {
        QPointer<QueryPane> pane;
        QString profileId, database;
        QueryMessageSource source;
        QElapsedTimer submitted;
        Authorization authorization;
    };
    const quesail::ConnectionProfile *profileFor(const QString &id) const;
    void submit(QueryPane &, const QString &, Mode, int documentStart = -1,
                quesail::TransactionAction = quesail::TransactionAction::None);
    void dispatch(QueryPane&, const QString&, Mode, quesail::TransactionAction, const QueryMessageSource&,
                  QVector<quesail::BoundQueryStatement> = {}, Authorization = {});
    void execute(QueryPane&, const quesail::ConnectionProfile&, const QString&, quesail::QueryLimits,
                 const quesail::QueryExecutionOptions&, const QueryMessageSource&, Authorization = {});
    bool authorized(const Authorization &, const QueryPane &, const QString &) const;
    void cancelSafety(QueryPane *);
    void checkLiveSafety();
    void complete(const quesail::QueryOutcome &);
    void resetScope(const QString &id, const QString *database);

    quesail::QueryService &service_;
    ConnectionController &connections_;
    const QVector<quesail::ConnectionProfile> &profiles_;
    QTabWidget &tabs_;
    WorkspaceAccess workspace_;
    QWidget *owner_;
    const quesail::QuerySafetyPolicy& safetyPolicy_;
    const int &queryStatementLimit_;
    QuerySafetyController safety_;
    QTimer liveSafetyTimer_;
    quesail::Cancellation liveSafetyCancel_;
    QPointer<QueryPane> liveSafetyPane_;
    QHash<QueryPane*, quesail::Cancellation> safetyReviews_;
    QHash<QueryPane*, Authorization> safetySql_;
    QHash<QString, Request> pending_;
    QSet<QString> inlineErrorSessions_;
    QThreadPool parameterChecks_;
};
