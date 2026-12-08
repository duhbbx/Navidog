#include "quesail/database_sql.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/kylin_catalog.hpp"
#include "quesail/kyuubi_backend.hpp"
#include "quesail/spark_catalog.hpp"
#include "query_session_controller.hpp"
#include "connection_controller.hpp"
#include "query_pane.hpp"
#include "query_parameter_dialog.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/query_service.hpp"

#include "message_dialog.hpp"
#include <QRunnable>
#include <QScopeGuard>
#include <QTabWidget>
#include <QUuid>
#include <algorithm>
#include <utility>

namespace {
const auto localResultSessionPrefix = QStringLiteral("local-result:");

quesail::ImpactQueryTrace previewMessages(QPointer<QueryPane> pane, bool live) {
    return [pane, live](int index, quesail::ImpactQueryKind kind, const QString& sql) {
        if (!pane) return;
        pane->messages->appendSql(QString("%1 · 第 %2 条 · %3")
            .arg(live ? "编辑时预查" : "执行前预查").arg(index + 1)
            .arg(kind == quesail::ImpactQueryKind::MatchingRows ? "匹配行数" : "目标总行数"), sql);
    };
}
}

QuerySessionController::QuerySessionController(
    quesail::QueryService &service, ConnectionController &connections,
    const QVector<quesail::ConnectionProfile> &profiles, QTabWidget &tabs,
    WorkspaceAccess workspace, const quesail::QuerySafetyPolicy& safetyPolicy,
    const int &queryStatementLimit, QWidget *owner)
    : QObject(owner), service_(service), connections_(connections), profiles_(profiles),
      tabs_(tabs), workspace_(std::move(workspace)), owner_(owner), safetyPolicy_(safetyPolicy),
      queryStatementLimit_(queryStatementLimit), safety_(this) {
    parameterChecks_.setMaxThreadCount(2);
    liveSafetyTimer_.setSingleShot(true);
    connect(&liveSafetyTimer_, &QTimer::timeout, this, &QuerySessionController::checkLiveSafety);
    connect(&tabs_, &QTabWidget::currentChanged, this, &QuerySessionController::refreshLiveSafety);
    connect(&service_, &quesail::QueryService::previewReady, this,
            [this](const QString &sessionId, const quesail::QueryResult &batch) {
        const auto request = pending_.constFind(sessionId);
        if (request == pending_.cend() || !request->pane || request->pane->sessionId != sessionId)
            return;
        const bool first = !request->pane->hasQueryPreview();
        request->pane->showQueryPreview(batch);
        if (first)
            quesail::recordOperationTiming(quesail::TimedOperation::QueryFirstRows, request->submitted.elapsed());
    });
    connect(&service_, &quesail::QueryService::completed,
            this, &QuerySessionController::complete);
}

QuerySessionController::~QuerySessionController() {
    if (liveSafetyCancel_) liveSafetyCancel_->store(true);
    for (const auto& stop : safetyReviews_) stop->store(true);
}

const quesail::ConnectionProfile *QuerySessionController::profileFor(const QString &id) const {
    const auto found = std::find_if(profiles_.cbegin(), profiles_.cend(),
        [&](const auto &profile) { return profile.id == id; });
    return found == profiles_.cend() ? nullptr : &*found;
}

void QuerySessionController::bind(QueryPane &pane) {
    connect(pane.editor, &SqlEditor::textChanged, this, [this, &pane] {
        if (tabs_.currentWidget() == &pane) refreshLiveSafety();
    });
    connect(&pane, &QueryPane::contextChangeRequested, this, &QuerySessionController::refreshLiveSafety);
    connect(&pane, &QObject::destroyed, this, [this, key = &pane] {
        cancelSafety(key);
    });
    connect(&pane, &QueryPane::runRequested, this, [this, &pane] { runEditor(pane); });
    connect(&pane, &QueryPane::analyzeRequested, this, [this, &pane] { analyzeEditor(pane); });
    connect(&pane, &QueryPane::runStatementRequested, this, [this, &pane] {
        if (!profileFor(pane.profileId))
            return;
        try {
            int begin = 0;
            const auto statement = pane.statementAtCursor(&begin);
            if (statement.isEmpty())
                emit statusChanged("当前位置没有可运行的 SQL");
            else
                run(pane, statement, begin);
        } catch (const std::exception &error) {
            emit errorOccurred("SQL 无法执行", QString::fromUtf8(error.what()));
        }
    });
    connect(&pane, &QueryPane::transactionRequested, this,
            [this, &pane](quesail::TransactionAction action) { submit(pane, {}, Mode::Run, -1, action); });
    connect(&pane, &QueryPane::explainRequested, this,
            [this, &pane](const QString &sql, int begin) { submit(pane, sql, Mode::Explain, begin); });
    connect(&pane, &QueryPane::stopRequested, this, [this, &pane] {
        cancel(pane);
        emit statusChanged("正在停止…");
    });
    connect(&pane, &QueryPane::autoCommitChanged, this, &QuerySessionController::activityChanged);
}

void QuerySessionController::run(QueryPane &pane, const QString &sql, int documentStart) {
    submit(pane, sql, Mode::Run, documentStart);
}

void QuerySessionController::AuthorizedSql::finish(const QString &state, const QString &detail,
                                                   const QJsonObject &receipt) {
    if (auto notify = std::exchange(finished, {}))
        notify(state, detail, receipt);
}

bool QuerySessionController::authorized(const Authorization &authorization, const QueryPane &pane,
                                        const QString &sql) const {
    const auto *profile = profileFor(pane.profileId);
    try {
        return profile && !profile->readOnly && pane.editor->toPlainText() == sql &&
            connections_.sshEnvironment(*profile) != quesail::SshEnvironment::Production &&
            authorization->allowed(*profile, quesail::metadataDatabase(*profile, pane.database), pane.schema);
    } catch (const std::exception &) {
        return false;
    }
}

void QuerySessionController::runAuthorizedSql(QueryPane &pane, const QString &sql, SqlPermission allowed,
                                             SqlFinished finished, bool atomicScript) {
    // Pass the exact displayed SQL. Editor snippets and parameter expansion can change the approved text.
    auto *document = pane.editor->document();
    dispatch(pane, sql, Mode::Run, quesail::TransactionAction::None,
             {document, document->revision(), 0, int(sql.size())}, {},
             std::make_shared<AuthorizedSql>(AuthorizedSql{std::move(allowed), std::move(finished), atomicScript}));
}

void QuerySessionController::runEditor(QueryPane &pane) {
    if (pane.allowSqlAction()) {
        const auto cursor = pane.editor->textCursor();
        run(pane, pane.editor->selectedSqlOrAll(), cursor.hasSelection() ? cursor.selectionStart() : 0);
    }
}

void QuerySessionController::analyzeEditor(QueryPane &pane) {
    if (pane.kind == quesail::WorkspaceTabKind::Query && pane.allowSqlAction())
        submit(pane, pane.editor->selectedSqlOrAll(), Mode::Analyze);
}

void QuerySessionController::submit(QueryPane &pane, const QString &sql, Mode mode, int documentStart,
                                    quesail::TransactionAction action) {
    if (pane.editingResultRows()) {
        emit statusChanged("请先结束查询结果编辑再运行 SQL。");
        return;
    }
    if (pane.executing || safetyReviews_.contains(&pane) || pane.property("bindingQueryParameters").toBool()) {
        emit statusChanged("此标签正在准备或执行查询");
        return;
    }
    QueryMessageSource source;
    if (documentStart >= 0) {
        auto* document = pane.editor->document();
        source = {document, document->revision(), documentStart, int(sql.size())};
    }
    const auto* profile = profileFor(pane.profileId);
    const bool templates = profile && quesail::isMySqlFamily(profile->driver) && sql.contains("{{");
    if (!profile || (mode == Mode::Analyze && !templates) || action != quesail::TransactionAction::None ||
        (!templates && !quesail::mayHaveQueryParameters(profile->driver, sql)) || workspace_.closingTabs() ||
        pane.property("closingWorkspace").toBool() || service_.operationBusy()) {
        dispatch(pane, sql, mode, action, source);
        return;
    }
    const auto id = pane.profileId;
    const auto session = pane.sessionId;
    const auto database = pane.database;
    const auto schema = pane.schema;
    const auto kind = profile->driver;
    const auto catalogDatabase = database.isEmpty() ? profile->database : database;
    const auto lexicalDialect = quesail::connectionScriptDialect(*profile);
    auto metadata = workspace_.metadata ? workspace_.metadata(*profile, pane) : quesail::MetadataSnapshotPtr{};
    const QPointer<QueryPane> guarded(&pane);
    pane.setProperty("bindingQueryParameters", true);
    emit statusChanged(templates ? "正在展开片段并检查 SQL 参数…" : "正在检查 SQL 参数…");
    const auto expand = workspace_.expandSnippets;
    parameterChecks_.start(QRunnable::create([this, guarded, inputSql = sql, expand, templates, id, session, database, schema,
                                              kind, catalogDatabase, metadata, lexicalDialect, mode, action, source] {
        quesail::QueryParameterPlan plan;
        QString sql = inputSql;
        auto resolvedSource = source;
        QString error;
        try {
            if (templates && expand) sql = expand(id,catalogDatabase,inputSql);
            plan = quesail::inspectQueryParameters(kind, sql, catalogDatabase, schema, metadata, lexicalDialect);
            if (templates) sql = quesail::nativeQueryParameterSql(kind,sql,plan);
            if (sql != inputSql) resolvedSource = {}; // Expanded offsets do not map directly to the editor.
        } catch (const std::exception& failure) {
            error = QString::fromUtf8(failure.what());
        }
        QMetaObject::invokeMethod(this, [this, guarded, sql, id, session, database, schema, kind, mode, action,
                                        plan = std::move(plan), error, source = resolvedSource] {
            if (!guarded) return;
            const auto reset = qScopeGuard([guarded] {
                if (guarded) guarded->setProperty("bindingQueryParameters", false);
            });
            const auto valid = [&] {
                if (!guarded || workspace_.closingTabs() || guarded->property("closingWorkspace").toBool())
                    return false;
                const auto* activeProfile = profileFor(id);
                return activeProfile && activeProfile->driver == kind && guarded->profileId == id &&
                    guarded->sessionId == session && guarded->database == database && guarded->schema == schema;
            };
            if (!valid()) {
                emit statusChanged("查询上下文已变化，请重新运行");
                return;
            }
            if (!error.isEmpty()) {
                emit statusChanged("SQL 模板与参数检查失败");
                emit errorOccurred("无法准备 SQL 模板与参数", error);
                return;
            }
            QVector<quesail::BoundQueryStatement> bindings;
            if (!plan.parameters.isEmpty()) {
                if (mode == Mode::Explain && plan.statements.size() != 1) {
                    emit errorOccurred("无法查看执行计划", "请选择一条语句再查看执行计划");
                    return;
                }
                const auto values = quesail::ui::promptQueryParameters(owner_, plan.parameters);
                if (!values) {
                    emit statusChanged("已取消 SQL 执行");
                    return;
                }
                if (!valid()) {
                    emit statusChanged("查询上下文已变化，请重新运行");
                    return;
                }
                try {
                    bindings = quesail::bindQueryParameters(plan, *values);
                } catch (const std::exception& failure) {
                    emit errorOccurred("无法绑定 SQL 参数", QString::fromUtf8(failure.what()));
                    return;
                }
            }
            dispatch(*guarded, sql, mode, action, source, std::move(bindings));
        }, Qt::QueuedConnection);
    }));
}

void QuerySessionController::dispatch(QueryPane &pane, const QString &sql, Mode mode,
                                      quesail::TransactionAction action,
                                      const QueryMessageSource& source,
                                      QVector<quesail::BoundQueryStatement> bindings, Authorization authorization) {
    const auto finishIfUnsent = qScopeGuard([&authorization] {
        if (authorization)
            authorization->finish("cancelled");
    });
    if (workspace_.closingTabs() || pane.property("closingWorkspace").toBool()) {
        emit statusChanged("正在处理标签关闭，请稍后执行");
        return;
    }
    if (pane.editingResultRows()) {
        emit statusChanged("请先结束查询结果编辑再运行 SQL。");
        return;
    }
    if (pane.executing) {
        emit statusChanged("此标签正在执行，请等待完成或点击停止");
        return;
    }
    if (service_.operationBusy()) {
        emit statusChanged("正在读取或保存数据库对象，请等待完成后执行");
        return;
    }
    const auto id = pane.profileId;
    const auto *profile = profileFor(id);
    if (!profile) {
        emit statusChanged("请先选择或新建数据库连接");
        return;
    }
    if (authorization && !authorized(authorization, pane, sql)) {
        emit statusChanged("SQL 或连接授权已变化，请重新检查执行范围。");
        authorization->finish("blocked");
        return;
    }
    const bool analyzeOnly = mode == Mode::Analyze;
    const QPointer<QueryPane> alive(&pane);
    auto target = *profile;
    const auto originalDriver = target.driver;
    const auto originalDatabase = pane.database;
    const auto originalSchema = pane.schema;
    if (!analyzeOnly) {
        const auto authenticated = connections_.authenticatedProfile(id);
        if (!authenticated || !alive || !workspace_.prepareContext(pane) ||
            !alive || pane.profileId != id || pane.property("closingWorkspace").toBool())
            return;
        if (authorization && (!authorized(authorization, pane, sql) ||
            quesail::agentProfileIdentity(*authenticated) != quesail::agentProfileIdentity(target) ||
            authenticated->readOnly)) {
            emit statusChanged("原连接或数据库已变化。");
            authorization->finish("blocked");
            return;
        }
        target = *authenticated;
        if (!bindings.isEmpty() && (target.driver != originalDriver ||
            pane.database != originalDatabase || pane.schema != originalSchema)) {
            emit statusChanged("查询上下文已变化，请重新确认参数");
            return;
        }
    }
    if (target.driver==quesail::DatabaseKind::SparkSql ||
        (quesail::canUseSparkObjectDialect(target) && !pane.database.isEmpty()))
        target=quesail::scopeSparkCatalog(std::move(target),pane.database);
    else if (target.driver==quesail::DatabaseKind::Kylin) {
        try { target=quesail::scopeKylinProject(target,pane.database); }
        catch (const std::exception& error) {
            emit statusChanged(QString::fromUtf8(error.what()));
            return;
        }
    } else if (target.driver!=quesail::DatabaseKind::Kyuubi && target.driver!=quesail::DatabaseKind::BigQuery && !pane.database.isEmpty() && !quesail::isFileDatabase(target.driver) &&
        !quesail::usesOracleSql(target.driver))
        target.database = pane.database;
    quesail::QueryLimits limits;
    limits.maxRows = pane.limit->currentData().toInt();
    quesail::QueryExecutionOptions options;
    options.sessionId = pane.sessionId;
    options.autoCommit = pane.autoCommit->isChecked();
    options.atomicScript = authorization && authorization->atomicScript && options.autoCommit &&
        (target.driver == quesail::DatabaseKind::SQLite || target.driver == quesail::DatabaseKind::PostgreSQL ||
         target.driver == quesail::DatabaseKind::HighGo);
    options.transaction = action;
    options.explain = mode == Mode::Explain;
    options.analyzeOnly = analyzeOnly;
    options.schema = pane.schema;
    options.bindings = std::move(bindings);
    options.statementLimit = authorization ? quesail::sql::maxQueryStatements : queryStatementLimit_;
    options.traceStatements = mode == Mode::Run;
    options.trackResultSource = pane.kind == quesail::WorkspaceTabKind::Query &&
        !pane.sessionContextChanged && !target.readOnly;
    if (const auto redisKey = pane.property("redisPreviewKey"); redisKey.isValid())
        options.redisKey = QByteArray::fromBase64(redisKey.toString().toLatin1());
    if (mode == Mode::Run && action == quesail::TransactionAction::None && safetyPolicy_.enabled &&
        quesail::mightNeedQuerySafety(target.driver, sql)) {
        if (liveSafetyCancel_) liveSafetyCancel_->store(true);
        const auto stop = quesail::cancellation();
        const auto policy = safetyPolicy_;
        const auto revision = pane.editor->document()->revision();
        const auto scopeDatabase = pane.database;
        const bool measure = policy.previewBeforeRun && !pane.hasActiveTransaction() &&
            !pane.sessionContextChanged && pane.transactionState != quesail::TransactionState::Unknown;
        safetyReviews_.insert(&pane, stop);
        if (authorization)
            safetySql_.insert(&pane, authorization);
        pane.setSafetyReviewPending(true);
        emit statusChanged("正在检查写入风险…");
        safety_.assess(target, options.schema, sql, options.bindings, policy, measure, false, stop,
            [this, alive, target, sql, limits, options, stop, policy, revision, scopeDatabase, source,
             authorization = std::exchange(authorization, {})]
            (QuerySafetyController::Findings findings) {
                const auto valid = [&] {
                    return alive && safetyReviews_.value(alive.data()) == stop &&
                        !workspace_.closingTabs() && !alive->property("closingWorkspace").toBool() &&
                        alive->profileId == target.id && profileFor(target.id) &&
                        alive->sessionId == options.sessionId && alive->database == scopeDatabase &&
                        alive->schema == options.schema && alive->editor->document()->revision() == revision;
                };
                const auto finish = [&] {
                    if (alive && safetyReviews_.value(alive.data()) == stop) {
                        safetyReviews_.remove(alive.data());
                        safetySql_.remove(alive.data());
                        alive->setSafetyReviewPending(false);
                    }
                };
                if (!valid()) {
                    finish();
                    if (authorization)
                        authorization->finish("cancelled");
                    emit statusChanged("SQL 或连接上下文已改变，请重新运行");
                    return;
                }
                if (!alive->editor->largeDocument() && !alive->editor->textCursor().hasSelection() &&
                    sql == alive->editor->toPlainText())
                    alive->editor->setLiveSafetyMarks(querySafetyMarks(findings, policy, true));
                const auto confirmed = QuerySafetyController::confirm(owner_, target, options.schema, policy, findings);
                const bool current = valid();
                finish();
                if (!confirmed || !current) {
                    if (!confirmed && alive) {
                        alive->messages->appendPlainText("已取消执行，原 SQL 未发送到驱动。");
                        alive->resultTabs->setCurrentWidget(alive->messages);
                    }
                    if (authorization)
                        authorization->finish("cancelled");
                    emit statusChanged(confirmed ? "SQL 或连接上下文已改变，请重新运行" : "已取消危险语句执行");
                    return;
                }
                alive->editor->setLiveSafetyMarks({});
                execute(*alive, target, sql, limits, options, source, authorization);
            }, previewMessages(alive, false));
        return;
    }
    execute(pane, target, sql, limits, options, source, std::exchange(authorization, {}));
}

void QuerySessionController::execute(QueryPane &pane, const quesail::ConnectionProfile& target,
        const QString& sql, quesail::QueryLimits limits, const quesail::QueryExecutionOptions& options,
        const QueryMessageSource& source, Authorization authorization) {
    if (authorization && !authorized(authorization, pane, sql)) {
        emit statusChanged("SQL 或连接授权已变化，请重新检查执行范围。");
        authorization->finish("blocked");
        return;
    }
    if (!service_.run(target, sql, limits, options)) {
        if (authorization)
            authorization->finish("cancelled");
        emit statusChanged("最多同时执行 4 个查询、保留 16 个查询会话；请等待执行完成或关闭不用的查询会话后重试");
        return;
    }
    QElapsedTimer submitted;
    submitted.start();
    pending_.insert(pane.sessionId, {&pane, target.id, target.database, source, submitted, std::move(authorization)});
    if (!options.analyzeOnly)
        pane.sessionDatabase = target.database;
    pane.startExecution(options.analyzeOnly, options.transaction);
    emit activityChanged();
    emit statusChanged(options.analyzeOnly ? "正在本地解析 · SQL 未执行" : "正在执行…");
}

void QuerySessionController::refreshLiveSafety() {
    if (liveSafetyCancel_) liveSafetyCancel_->store(true);
    if (liveSafetyPane_) liveSafetyPane_->editor->setLiveSafetyMarks({});
    liveSafetyPane_.clear();
    liveSafetyTimer_.stop();
    if (safetyPolicy_.enabled && safetyPolicy_.previewWhileEditing && safetyPolicy_.warnings)
        liveSafetyTimer_.start(1100);
}

void QuerySessionController::checkLiveSafety() {
    auto *pane = qobject_cast<QueryPane*>(tabs_.currentWidget());
    if (!pane || pane->kind != quesail::WorkspaceTabKind::Query ||
        pane->executing || safetyReviews_.contains(pane) || !pane->scriptReady() ||
        pane->hasActiveTransaction() || pane->sessionContextChanged ||
        pane->transactionState == quesail::TransactionState::Unknown || pane->editor->largeDocument() ||
        pane->editor->document()->characterCount() > 64 * 1024 || !service_.isConnected(pane->profileId)) return;
    const auto *profile = profileFor(pane->profileId);
    if (!profile) return;
    auto target = *profile; // Only reuse available credentials; never prompt during typing.
    if (target.driver != quesail::DatabaseKind::SQLite && target.password.isEmpty() &&
        target.credentialSource != quesail::CredentialSource::Passwordless &&
        !target.oracle.externalAuthentication) return;
    const auto database = pane->database;
    const auto schema = pane->schema;
    if (!database.isEmpty() && !quesail::isFileDatabase(target.driver) && !quesail::usesOracleSql(target.driver))
        target.database = database;
    int begin = 0;
    QString sql;
    try { sql = pane->statementAtCursor(&begin); }
    catch (const std::exception&) { return; }
    if (quesail::isMySqlFamily(target.driver) && sql.contains("{{")) return;
    if (!quesail::mightNeedQuerySafety(target.driver, sql)) return;
    const auto stop = liveSafetyCancel_ = quesail::cancellation();
    const auto session = pane->sessionId;
    const auto revision = pane->editor->document()->revision();
    const auto policy = safetyPolicy_;
    const QPointer<QueryPane> guarded(pane);
    liveSafetyPane_ = pane;
    safety_.assess(target, schema, sql, {}, policy, true, true, stop,
        [this, guarded, session, database, schema, revision, stop, policy, begin](QuerySafetyController::Findings findings) {
            if (!guarded || tabs_.currentWidget() != guarded || liveSafetyCancel_ != stop ||
                guarded->sessionId != session || guarded->database != database || guarded->schema != schema ||
                guarded->editor->document()->revision() != revision || guarded->hasActiveTransaction() ||
                guarded->sessionContextChanged || guarded->executing) return;
            for (auto& item : findings) {
                item.begin += begin;
                item.end += begin;
            }
            guarded->editor->setLiveSafetyMarks(querySafetyMarks(findings, policy, true));
        }, previewMessages(guarded, true));
}

bool QuerySessionController::runWithInlineErrors(const quesail::ConnectionProfile &profile, const QString &sql,
                                                 quesail::QueryLimits limits,
                                                 const quesail::QueryExecutionOptions &options) {
    if (!service_.run(profile, sql, limits, options))
        return false;
    inlineErrorSessions_.insert(options.sessionId);
    return true;
}

QString QuerySessionController::createLocalResultSessionId() {
    return localResultSessionPrefix + QUuid::createUuid().toString(QUuid::Id128);
}

void QuerySessionController::complete(const quesail::QueryOutcome &outcome) {
    if (outcome.sessionId.startsWith(localResultSessionPrefix)) {
        if (!outcome.serverVersion.isEmpty())
            emit serverInfoReceived(outcome.profileId, outcome.serverVersion, outcome.detectedVersion);
        return;
    }
    const quesail::OperationTimer timing(quesail::TimedOperation::ApplyQueryResults);
    const auto request = pending_.take(outcome.sessionId);
    const bool inlineError = inlineErrorSessions_.remove(outcome.sessionId);
    const auto &result = outcome.result;
    const auto message = outcome.analyzedOnly ? QString{} : QueryPane::resultSummary(result);
    if (!outcome.analyzedOnly)
        emit serverInfoReceived(outcome.profileId, outcome.serverVersion, outcome.detectedVersion);
    if (request.pane && request.pane->sessionId == outcome.sessionId) {
        const auto *profile = !outcome.analyzedOnly &&
                              outcome.transactionAction == quesail::TransactionAction::None
                                  ? profileFor(outcome.profileId) : nullptr;
        const bool hasPreview = request.pane->hasQueryPreview();
        request.pane->applyOutcome(outcome, message, profile, request.source);
        if (!hasPreview && request.submitted.isValid() && !result.cancelled && result.error.isEmpty()) {
            for (const auto &part : outcome.results)
                if (!part.rows.isEmpty()) {
                    quesail::recordOperationTiming(quesail::TimedOperation::QueryFirstRows, request.submitted.elapsed());
                    break;
                }
        }
    }
    if (request.authorization) {
        const bool failed = !result.cancelled && !result.error.isEmpty();
        QString detail;
        if (failed)
            detail = outcome.failedStatement >= 0 ?
                QStringLiteral("第 %1 条 SQL · %2").arg(outcome.failedStatement + 1).arg(result.error) : result.error;
        QJsonObject receipt{{"attemptedStatements", outcome.attemptedStatements},
                            {"executedStatements", outcome.executedStatements},
                            {"executionUnknown", result.executionUnknown},
                            {"committed", outcome.scriptCommitted},
                            {"rolledBack", outcome.scriptRolledBack}};
        if (outcome.failedStatement >= 0)
            receipt.insert("failedStatement", outcome.failedStatement + 1);
        if (!failed && !result.cancelled && !result.executionUnknown) {
            qint64 affectedRows = 0;
            for (const auto &part : outcome.results)
                affectedRows += qMax<qint64>(part.affectedRows, 0);
            receipt.insert("affectedRows", double(affectedRows));
        }
        request.authorization->finish(result.cancelled ? "cancelled" : failed ? "failed" :
            outcome.transactionState == quesail::TransactionState::Active ? "transaction_open" : "executed", detail, receipt);
    }
    constexpr qint64 budget = 64 * 1024 * 1024;
    QVector<QueryPane *> inactive;
    qint64 bytes = 0;
    for (int i = 0; i < tabs_.count(); ++i) {
        auto *pane = qobject_cast<QueryPane *>(tabs_.widget(i));
        if (!pane)
            continue;
        bytes += pane->cachedResultBytes();
        if (pane != tabs_.currentWidget() && pane != request.pane && !pane->executing && !pane->editingResultRows())
            inactive.push_back(pane);
    }
    for (auto *pane : inactive) {
        if (bytes <= budget)
            break;
        const auto cached = pane->cachedResultBytes();
        if (cached > 0) {
            bytes -= cached;
            pane->discardCachedResults();
        }
    }
    if (outcome.analyzedOnly) {
        emit statusChanged(result.cancelled ? "本地解析已停止"
                           : result.error.isEmpty() ? "本地 AST 解析完成 · SQL 未执行"
                                                    : "本地解析失败");
    } else {
        if (outcome.catalogChanged)
            emit catalogChanged(outcome.profileId);
        emit statusChanged(!result.error.isEmpty() ? QString("SQL 执行失败")
                           : outcome.explained && !result.cancelled ? "执行计划 · " + message
                                                                   : message);
    }
    emit activityChanged();
    if (!inlineError && !request.authorization && !outcome.analyzedOnly && !result.error.isEmpty() && !result.cancelled)
        emit errorOccurred("SQL 执行失败", result.error);
    emit operationFinished();
}

void QuerySessionController::cancelSafety(QueryPane *pane) {
    if (auto stop = safetyReviews_.take(pane))
        stop->store(true);
    if (auto authorization = safetySql_.take(pane))
        authorization->finish("cancelled");
}

void QuerySessionController::cancel(QueryPane &pane) {
    if (safetyReviews_.contains(&pane)) {
        cancelSafety(&pane);
        pane.setSafetyReviewPending(false);
        return;
    }
    const auto request = pending_.constFind(pane.sessionId);
    if (request != pending_.cend())
        service_.cancelQuery(request->profileId, request->database, pane.sessionId);
}

bool QuerySessionController::release(QueryPane &pane, bool confirm) {
    if (confirm && (pane.hasActiveTransaction() ||
                    pane.transactionState == quesail::TransactionState::Unknown) &&
        quesail::ui::MessageDialog::question(owner_, "关闭查询会话",
                              "此标签的未提交事务将回滚。继续关闭会话？",
                              QMessageBox::Yes | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Yes)
        return false;
    if (safetyReviews_.contains(&pane)) {
        cancelSafety(&pane);
        pane.setSafetyReviewPending(false);
    }
    if (liveSafetyPane_ == &pane) refreshLiveSafety();
    service_.disconnectSession(pane.profileId, pane.sessionDatabase, pane.sessionId);
    pane.resetSession();
    return true;
}

bool QuerySessionController::hasActiveTransaction(const QString &id, const QString *database) const {
    for (int i = 0; i < tabs_.count(); ++i)
        if (auto *pane = qobject_cast<QueryPane *>(tabs_.widget(i));
            pane && (id.isEmpty() || pane->profileId == id) &&
            (!database || pane->sessionDatabase == *database) && pane->hasActiveTransaction())
            return true;
    return false;
}

void QuerySessionController::disconnectProfile(const QString &id) {
    service_.disconnectProfile(id);
    resetScope(id, nullptr);
}

void QuerySessionController::disconnectDatabase(const QString &id, const QString &database) {
    service_.disconnectDatabase(id, database);
    resetScope(id, &database);
}

void QuerySessionController::resetScope(const QString &id, const QString *database) {
    for (int i = 0; i < tabs_.count(); ++i)
        if (auto *pane = qobject_cast<QueryPane *>(tabs_.widget(i));
            pane && pane->profileId == id && (!database || pane->sessionDatabase == *database)) {
            if (safetyReviews_.contains(pane)) {
                cancelSafety(pane);
                pane->setSafetyReviewPending(false);
            }
            pane->resetSession();
        }
    refreshLiveSafety();
}
