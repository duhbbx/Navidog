#include "quesail/database_sql.hpp"
#include "quesail/metadata_cache.hpp"
#include "query_pane.hpp"
#include "data_pane.hpp"
#include "quesail/etcd_commands.hpp"
#include "neo4j_graph_view.hpp"
#include "workspace_session_store.hpp"
#include "editor_sql_tools.hpp"
#include "quesail/operation_timing.hpp"
#include "quesail/result_filter.hpp"
#include "quesail/search_index.hpp"
#include "quesail/vector_service.hpp"
#include <algorithm>
#include "message_dialog.hpp"
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QScrollBar>
#include <QSignalBlocker>
#include <QScopedValueRollback>
#include <QRunnable>
#include <QThreadPool>
#include <QThread>
#include <atomic>
#include <utility>

namespace {
constexpr int draftByteLimit = quesail::editableScriptBytes * 2;
constexpr int maxEditableSqlLines = 2'000'000;
constexpr int maxEditableSqlLineLength = 2 * 1024 * 1024;

bool validateEditorSize(const QString &source) {
    int lines = 1;
    int lineStart = 0;
    bool longLine = false;
    for (int i = 0; i < source.size(); ++i) {
        if (source.at(i) == QChar('\n') || source.at(i) == QChar::ParagraphSeparator) {
            if (++lines > maxEditableSqlLines)
                throw std::runtime_error("SQL 文件超过编辑器的 200 万行上限");
            lineStart = i + 1;
        } else if (i - lineStart >= maxEditableSqlLineLength) {
            throw std::runtime_error("SQL 文件有单行超过 2 Mi 字符，无法在当前编辑器中流畅显示");
        } else if (i - lineStart >= 512 * 1024) {
            longLine = true;
        }
    }
    return longLine || lines > SqlEditor::largeLineCount ||
           source.size() > SqlEditor::largeTextThreshold;
}

struct ScriptReadResult {
    quesail::ScriptDocument document;
    std::unique_ptr<QTextDocument, void (*)(QTextDocument *)> prepared{
        nullptr, [](QTextDocument *doc) { doc->deleteLater(); }};
    QString error;
};

class ScriptReadTask final : public QObject, public QRunnable {
    Q_OBJECT
public:
    QString path;
    int byteLimit = quesail::editableScriptBytes;
    QThread *deliveryThread = nullptr;
    QFont editorFont;
    QTextOption editorTextOptions;
    std::shared_ptr<std::atomic_bool> canceled = std::make_shared<std::atomic_bool>(false);
    std::shared_ptr<ScriptReadResult> result = std::make_shared<ScriptReadResult>();

    void run() override {
        if (canceled->load())
            return;
        try {
            const quesail::OperationTimer elapsed(quesail::TimedOperation::ReadSqlFile);
            const auto size = QFileInfo(path).size();
            if (size > SqlEditor::largeTextThreshold) {
                const auto prefix = quesail::readScriptPrefix(path);
                if (!prefix.isEmpty())
                    emit previewReady(prefix);
            }
            auto source = quesail::readScriptDocument(path, byteLimit);
            const bool large = validateEditorSize(source.text) ||
                               source.byteSize > SqlEditor::largeTextThreshold;
            if (canceled->load())
                return;
            if (large) {
                auto document = std::make_unique<QTextDocument>();
                document->setDocumentMargin(0);
                document->setUndoRedoEnabled(false);
                document->setDefaultFont(editorFont);
                document->setDefaultTextOption(editorTextOptions);
                document->setPlainText(source.text);
                source.text.clear();
                // Allocate native block layouts before QPlainTextEdit's first relayout.
                // This prepares text structures without shaping every line.
                document->setDocumentLayout(new QPlainTextDocumentLayout(document.get()));
                for (auto block = document->firstBlock(); block.isValid(); block = block.next())
                    block.layout();
                if (canceled->load())
                    return;
                // The document remains detached from widgets until it reaches the GUI.
                document->moveToThread(deliveryThread);
                result->prepared.reset(document.release());
            }
            result->document = std::move(source);
        } catch (const std::exception &error) {
            result->error = QString::fromUtf8(error.what());
        }
        emit finished();
    }
signals:
    void previewReady(const QString &prefix);
    void finished();
};

QThreadPool &scriptReadPool() {
    static const auto pool = [] {
        // Keep the operation log alive until the file worker has stopped.
        quesail::operationLogSnapshot();
        auto worker = std::make_unique<QThreadPool>();
        worker->setMaxThreadCount(1);
        return worker;
    }();
    return *pool;
}

} // namespace

void QueryPane::connectControls() {
    connect(resultTabs, &QTabWidget::currentChanged, this,
            [this] { materializeResultPage(); });
    connect(resultFilter_, &QToolButton::clicked, this, [this] {
        if (auto* grid = activeResultGrid()) editResultFilter(*grid);
    });
    connect(resultSort_, &QToolButton::clicked, this, [this] {
        auto* grid = activeResultGrid();
        if (!grid) return;
        auto* header = grid->horizontalHeader();
        auto column = grid->currentIndex().column();
        for (int visual = 0; column < 0 && visual < header->count(); ++visual) {
            const int candidate = header->logicalIndex(visual);
            if (!header->isSectionHidden(candidate)) column = candidate;
        }
        const auto position = resultSort_->mapToGlobal(QPoint(0, resultSort_->height()));
        showResultSortMenu(*grid, column, position);
    });
    connect(resultColumns_, &QToolButton::clicked, this, [this] {
        if (auto* grid = activeResultGrid())
            quesail::ui::editResultColumns(*grid);
    });
    connect(resultColumnJump_, &QToolButton::clicked, this, [this] {
        if (auto* grid = activeResultGrid())
            quesail::ui::jumpToResultColumn(*grid);
    });
    connect(resultSource_, &QToolButton::clicked, this, [this] {
        if (dataSource_ && resultSource_->isEnabled()) {
            const auto target = *dataSource_;
            emit editSourceTableRequested(target);
        }
    });
    updateResultColumnActions();

    connect(editor, &SqlEditor::largeDocumentChanged, this, [this] {
        updateScriptPolicy();
        updateSqlActions();
    });
    connect(editor, &QPlainTextEdit::selectionChanged, this, &QueryPane::updateSqlActions);
    connect(run, &QToolButton::clicked, this, &QueryPane::runRequested);
    connect(runStatement, &QToolButton::clicked, this, &QueryPane::runStatementRequested);
    connect(stop, &QToolButton::clicked, this, [this] {
        stop->setEnabled(false);
        emit stopRequested();
    });
    connect(format, &QToolButton::clicked, this, &QueryPane::formatRequested);
    connect(exportButton, &QToolButton::clicked, this, &QueryPane::exportRequested);
    connect(explain, &QToolButton::clicked, this, &QueryPane::explainCurrent);
    connect(editor, &SqlEditor::conversionRequested, this,
            &QueryPane::requestConversion);
    connect(editor, &SqlEditor::optimizationRequested, this,
            &QueryPane::requestOptimization);
    connect(connection, QOverload<int>::of(&QComboBox::currentIndexChanged), this,
            [this] { emit contextChangeRequested(QueryContextPart::Connection); });
    connect(databaseContext, QOverload<int>::of(&QComboBox::activated), this,
            &QueryPane::requestDatabaseChange);
    connect(schemaContext, QOverload<int>::of(&QComboBox::activated), this,
            &QueryPane::requestSchemaChange);
    databaseContext->opening = [this] {
        if (databaseContext->property("databaseSelectable").toBool())
            emit namespaceListRequested(false);
    };
    schemaContext->opening = [this] {
        if (schemaContext->property("schemaSelectable").toBool())
            emit namespaceListRequested(true);
    };
    connect(beginTransaction, &QToolButton::clicked, this, [this] {
        {
            const QSignalBlocker blocker(autoCommit);
            autoCommit->setChecked(false);
        }
        emit transactionRequested(quesail::TransactionAction::Begin);
    });
    connect(commitTransaction, &QToolButton::clicked, this,
            [this] { emit transactionRequested(quesail::TransactionAction::Commit); });
    connect(rollbackTransaction, &QToolButton::clicked, this,
            [this] { emit transactionRequested(quesail::TransactionAction::Rollback); });
    connect(autoCommit, &QCheckBox::toggled, this, &QueryPane::toggleAutoCommit);
}

void QueryPane::requestConversion() { openSqlTool(EditorSqlTool::Convert); }

void QueryPane::requestOptimization() { openSqlTool(EditorSqlTool::Optimize); }

void QueryPane::openSqlTool(EditorSqlTool tool) {
    if (sqlTools_ && kind == quesail::WorkspaceTabKind::Query &&
        !property("closingWorkspace").toBool() && allowSqlAction())
        sqlTools_->open(*this, *editor, tool, profileId, database, schema);
}

void QueryPane::requestDatabaseChange() {
    emit contextChangeRequested(QueryContextPart::Database);
}

void QueryPane::requestSchemaChange() {
    emit contextChangeRequested(QueryContextPart::Schema);
}

void QueryPane::setContextEditable(bool databaseEditable, bool schemaEditable) {
    databaseContext->setProperty("databaseSelectable", databaseEditable);
    databaseContext->setEditable(databaseEditable);
    databaseContext->setInsertPolicy(QComboBox::NoInsert);
    schemaContext->setVisible(schemaEditable);
    schemaContext->setProperty("schemaSelectable", schemaEditable);
    schemaContext->setEditable(schemaEditable);
    schemaContext->setInsertPolicy(QComboBox::NoInsert);
    // setEditable can replace the line edit when a connection changes dialect.
    const auto configureEditor = [this](QComboBox* combo, const QString& kind, auto requestChange) {
        if (auto* edit = combo->lineEdit()) {
            if (!edit->findChild<QAction*>("queryContextIcon")) {
                auto* icon = edit->addAction(quesail::ui::objectIcon(kind), QLineEdit::LeadingPosition);
                icon->setObjectName("queryContextIcon");
            }
            connect(edit, &QLineEdit::editingFinished, this, requestChange, Qt::UniqueConnection);
        }
    };
    configureEditor(databaseContext, "database", &QueryPane::requestDatabaseChange);
    configureEditor(schemaContext, "schema", &QueryPane::requestSchemaChange);
}

void QueryPane::toggleAutoCommit(bool enabled) {
    const auto active = transactionState == quesail::TransactionState::Active ||
                        transactionState == quesail::TransactionState::Failed;
    if (enabled && active) {
        const auto answer = quesail::ui::MessageDialog::question(
            window(), "切换自动提交",
            "启用自动提交前是否提交当前事务？选择“否”将回滚。",
            QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel,
            QMessageBox::Cancel);
        if (answer == QMessageBox::Cancel) {
            const QSignalBlocker blocker(autoCommit);
            autoCommit->setChecked(false);
            return;
        }
        emit transactionRequested(answer == QMessageBox::Yes
            ? quesail::TransactionAction::Commit : quesail::TransactionAction::Rollback);
    }
    emit autoCommitChanged();
}

void QueryPane::setConnectionCapabilities(quesail::DatabaseKind driver,
                                          bool transactionsSupported) {
    statementDriver_ = driver;
    statementDialect_ = quesail::scriptDialect(driver);
    if (!quesail::isRedisFamily(driver)) redisSessionDatabase->hide();
    messages->setDatabaseKind(driver);
    transactionsSupported_ = transactionsSupported;
}

void QueryPane::updateEditorContext(const quesail::ConnectionProfile &profile) {
    statementDialect_ = quesail::connectionScriptDialect(profile);
    if (scriptReady()) {
        const auto kind = profile.driver;
        editor->setPlaceholderText(kind == quesail::DatabaseKind::Neo4j ? QString("输入 Cypher 查询") :
            kind == quesail::DatabaseKind::NebulaGraph ? QString("输入 nGQL 查询") :
            kind == quesail::DatabaseKind::InfluxDb ? QString("输入查询 · InfluxQL（1.x）或 Flux（2.x）") :
            kind == quesail::DatabaseKind::InfluxDb3 ? QString("输入 SQL 查询") :
            kind == quesail::DatabaseKind::VictoriaMetrics ? QString("输入 MetricsQL 查询，例如 up") :
            quesail::supportsVectorService(kind) ? quesail::vectorServiceCommandText({{"operation","collections"}}) :
            ((quesail::isHttpMetadataService(kind) && !quesail::usesRemoteSqliteDialect(kind)) || kind==quesail::DatabaseKind::Mqtt || kind==quesail::DatabaseKind::Nats) ? QString(R"({"operation":"info"})") : QString{});
    }
    if (kind == quesail::WorkspaceTabKind::Query)
        editor->setDatabaseContext(profile, database, schema);
    else
        editor->setDiagnosticContext(quesail::DatabaseKind::Unknown, quesail::metadataDatabase(profile, database),
            schema, false, quesail::compilerServerVersions(quesail::DatabaseKind::Unknown, profile.version,
                                                           profile.detectedVersion, profile.serverVersion));
}

bool QueryPane::canRun(bool exclusiveOperation) const {
    return scriptReady() && !exclusiveOperation && !executing && !safetyReviewPending_ && !resultEditor_ &&
        !property("closingWorkspace").toBool();
}

void QueryPane::setSafetyReviewPending(bool pending) {
    safetyReviewPending_ = pending;
    updateWorkspaceActivity(activity_);
}

void QueryPane::updateWorkspaceActivity(Activity activity) {
    activity_ = activity;
    const bool interactive = canRun(activity.exclusiveOperation);
    databaseContext->setEnabled(interactive && databaseContext->property("databaseSelectable").toBool());
    schemaContext->setEnabled(interactive && schemaContext->property("schemaSelectable").toBool());
    connection->setEnabled(interactive && kind == quesail::WorkspaceTabKind::Query);
    stop->setEnabled(executing || safetyReviewPending_);
    updateTransaction(!interactive);
    updateResultColumnActions();
    updateSqlActions();
}

void QueryPane::updateSqlActions() {
    const bool selected = !editor->largeDocument() || editor->hasBoundedSqlSelection();
    const bool sourceAvailable = scriptReady() && selected;
    const bool interactive = canRun(activity_.exclusiveOperation);
    run->setEnabled(interactive && sourceAvailable);
    runStatement->setEnabled(interactive && !editor->largeDocument());
    const bool command = quesail::isCommandDatabase(statementDriver_);
    const bool cql = quesail::isCqlFamily(statementDriver_);
    const bool hasCompiler = !command && !cql && statementDriver_ != quesail::DatabaseKind::Dameng;
    parseAst->setEnabled(interactive && sourceAvailable && hasCompiler);
    explain->setEnabled(interactive && sourceAvailable &&
                        (!command || quesail::isMongoFamily(statementDriver_)) && !cql);
    format->setEnabled(sourceAvailable && hasCompiler);
    conversion->setEnabled(sourceAvailable && hasCompiler);
    optimize->setEnabled(sourceAvailable && !command && !cql);
    if (auto *save = findChild<QToolButton *>("saveSqlFile"))
        save->setEnabled(scriptReady());
    if (auto *library = findChild<QToolButton *>("saveSqlToLibrary"))
        library->setEnabled(scriptReady() && !editor->largeDocument());
}

bool QueryPane::allowSqlAction() {
    if (!scriptReady()) {
        emit statusRequested("请等待 SQL 文件装入完毕");
        return false;
    }
    if (editor->largeDocument() && !editor->hasBoundedSqlSelection()) {
        emit statusRequested("大文件模式下，请选中至多 256 Ki 字符的 SQL 再操作");
        return false;
    }
    return true;
}

void QueryPane::updateScriptPolicy(const QString &progress) {
    if (!progress.isEmpty()) {
        scriptPolicy_->setText(progress);
        scriptPolicy_->show();
    } else if (!scriptReady()) {
        scriptPolicy_->setText("正在读取 SQL 文件…");
        scriptPolicy_->show();
    } else if (editor->largeDocument()) {
        scriptPolicy_->setText("大文件模式 · 可见行快速高亮 · 已暂停实时检查、补全和自动换行 · 运行与分析仅处理选区");
        scriptPolicy_->setToolTip("保留编辑、撤销、查找和保存。超长行仅高亮前 8192 个字符；格式化、转换、解释和运行需先选中至多 256 Ki 字符。");
        scriptPolicy_->show();
    } else {
        scriptPolicy_->hide();
    }
}

QString QueryPane::statementAtCursor(int *documentStart) const {
    if (documentStart) *documentStart = 0;
    if (quesail::isCommandDatabase(statementDriver_) && !quesail::isRedisFamily(statementDriver_)) {
        if (documentStart) *documentStart = editor->textCursor().selectionStart();
        return editor->selectedSqlOrAll();
    }
    if (!scriptReady() || editor->largeDocument())
        return {};
    if (quesail::isRedisFamily(statementDriver_)) {
        auto cursor = editor->textCursor();
        cursor.select(QTextCursor::LineUnderCursor);
        if (documentStart) *documentStart = cursor.selectionStart();
        return cursor.selectedText();
    }
    const auto sql = editor->textSnapshot();
    const auto bytes = sql.toUtf8();
    const auto spans = quesail::sql::splitStatements(bytes.toStdString(), statementDialect_,
        {quesail::sql::ScriptLimits{}.bytes, quesail::sql::maxQueryStatements});
    if (spans.empty())
        return {};
    const auto offset = std::size_t(sql.left(editor->textCursor().position()).toUtf8().size());
    const auto span = std::find_if(spans.begin(), spans.end(), [offset](const auto &entry) {
        return offset <= entry.end;
    });
    const auto &current = span == spans.end() ? spans.back() : *span;
    if (documentStart) *documentStart = int(QString::fromUtf8(bytes.constData(), int(current.begin)).size());
    return QString::fromUtf8(bytes.mid(current.begin, current.end - current.begin));
}

void QueryPane::explainCurrent() {
    if (kind != quesail::WorkspaceTabKind::Query ||
        statementDriver_ == quesail::DatabaseKind::Unknown || !allowSqlAction())
        return;

    auto sql = editor->textCursor().selectedText();
    int begin = editor->textCursor().selectionStart();
    sql.replace(QChar::ParagraphSeparator, '\n');
    if (sql.trimmed().isEmpty()) {
        try {
            sql = statementAtCursor(&begin);
        } catch (const std::exception &error) {
            emit errorRequested("SQL 无法解释", QString::fromUtf8(error.what()));
            return;
        }
    }
    if (sql.isEmpty()) {
        emit statusRequested("当前位置没有可解释的 SQL");
        return;
    }
    emit explainRequested(sql, begin);
}

QString QueryPane::resultSummary(const quesail::QueryResult &result) {
    if (result.cancelled)
        return "查询已停止";
    if (!result.error.isEmpty())
        return "执行失败：" + result.error;
    if (result.columns.isEmpty())
        return QString("执行成功 · 影响 %1 行 · %2 ms")
            .arg(result.affectedRows).arg(result.elapsedMs);
    return QString("%1 行 · %2 ms%3%4")
        .arg(result.rows.size()).arg(result.elapsedMs)
        .arg(result.truncated ? " · 已到缓存上限" : "")
        .arg(result.cellTruncated ? " · 部分单元格已截断" : "");
}

bool QueryPane::hasActiveTransaction() const {
    return transactionState == quesail::TransactionState::Active ||
           transactionState == quesail::TransactionState::Failed;
}

void QueryPane::resetSession() {
    aiEvidence_ = {};
    sessionId = QUuid::createUuid().toString(QUuid::Id128);
    sessionDatabase.clear();
    redisSessionDatabase->clear();
    redisSessionDatabase->hide();
    editor->setRedisKeys({});
    sessionContextChanged = false;
    dataSource_.reset();
    if (resultEditor_) resultEditor_->invalidate();
    updateResultColumnActions();
    transactionState = quesail::TransactionState::Idle;
    executing = false;
    updateTransaction(false);
}

void QueryPane::resetResultDetails() {
    dataSource_.reset();
    recordResultProfile_.clear();
    updateResultColumnActions();
    analysisOutcome_ = {};
    analysisPending_ = astPending_ = generatedPending_ = false;
    astView->reset();
    generatedSql->setSourceSql({});
}

QTableView* QueryPane::activeResultGrid() const {
    auto* grid = qobject_cast<QTableView*>(resultTabs->currentWidget());
    return grid && (dynamic_cast<ResultModel*>(grid->model()) || (resultEditor_ && grid == table)) &&
        grid->model()->columnCount() > 0
        ? grid : nullptr;
}

void QueryPane::updateResultColumnActions() {
    const auto* grid = activeResultGrid();
    const auto* data = grid ? dynamic_cast<const ResultModel*>(grid->model()) : nullptr;
    const bool available = data != nullptr;
    if (resultEditor_) {
        resultEditor_->setVisible(resultTabs->currentWidget() == table);
        resultEditor_->updateActions();
    }
    if (kind == quesail::WorkspaceTabKind::Query)
        exportButton->setEnabled(!resultEditor_);
    if (kind != quesail::WorkspaceTabKind::Query) {
        for (auto* control : {resultFilter_, resultSort_, resultColumns_, resultColumnJump_, exportButton})
            control->setVisible(available);
        exportButton->setEnabled(available && !executing && !previewing_);
    }
    resultFilter_->setEnabled(available && !executing && !previewing_);
    resultSort_->setEnabled(available && !executing && !previewing_);
    resultFilteredRows_->setVisible(data && data->hasFilter() && !previewing_);
    if (data && data->hasFilter())
        resultFilteredRows_->setText(QString("匹配 %1 / %2 行").arg(data->rowCount()).arg(data->result().rows.size()));
    resultColumns_->setEnabled(grid != nullptr);
    resultColumnJump_->setEnabled(grid != nullptr);
    const bool hasSource = dataSource_ && resultTabs->currentWidget() == table && available;
    resultSource_->setVisible(hasSource);
    const bool cachedAutocommit=hasSource && dataSource_->editableSnapshot &&
        transactionState==quesail::TransactionState::Unavailable;
    resultSource_->setEnabled(hasSource && canRun(activity_.exclusiveOperation) && !property("bindingQueryParameters").toBool() &&
        (transactionState==quesail::TransactionState::Idle || cachedAutocommit) && !sessionContextChanged);
    if (hasSource) {
        QStringList location{dataSource_->database};
        if (!dataSource_->schema.isEmpty() && dataSource_->schema != dataSource_->database)
            location << dataSource_->schema;
        location << dataSource_->object;
        resultSource_->setText(dataSource_->editableSnapshot ? QString("编辑结果") : QString("编辑源表"));
        resultSource_->setToolTip((dataSource_->editableSnapshot ? QString("编辑本次结果中的 %1 记录")
            : QString("在新标签页重新读取并编辑 %1")).arg(location.join(" / ")));
    }
}

void QueryPane::invalidateResultEditing() {
    dataSource_.reset();
    recordResultProfile_.clear();
    if (resultEditor_) resultEditor_->invalidate();
    updateResultColumnActions();
    emit statusRequested("请重新运行查询，读取最新结果");
}

bool QueryPane::hasResultEdits() const { return resultEditor_ && (resultEditor_->dirty() || table->isEditingCell()); }
bool QueryPane::committingResultEdits() const { return resultEditor_ && resultEditor_->busy(); }

void QueryPane::finishResultCellEditing() {
    if (resultEditor_) resultEditor_->finishCellEditing();
}

void QueryPane::replacePrimaryResultModel(QAbstractItemModel* replacement) {
    const auto header = table->horizontalHeader()->saveState();
    const int row = table->currentIndex().row(), column = table->currentIndex().column();
    auto* vertical = table->verticalScrollBar();
    auto* horizontal = table->horizontalScrollBar();
    const int top = vertical->value(), left = horizontal->value();
    auto* oldSelection = table->selectionModel();
    table->setModel(replacement);
    if (oldSelection && oldSelection->parent() == table) oldSelection->deleteLater();
    table->horizontalHeader()->restoreState(header);
    if (row >= 0 && column >= 0)
        table->setCurrentIndex(replacement->index(row, column));
    vertical->setValue(top);
    horizontal->setValue(left);
}

void QueryPane::editResultRows(quesail::QueryService& service, const quesail::ConnectionProfile& profile,
                               const quesail::EditableQuerySnapshot& snapshot,
                               std::function<std::optional<quesail::ConnectionProfile>()> resolveProfile) {
    if (!resultSource_->isEnabled() || resultTabs->currentWidget() != table || resultEditor_ ||
        property("bindingQueryParameters").toBool() || !dataSource_ || dataSource_->editableSnapshot.get() != &snapshot)
        return;
    resultReadDelegate_ = table->itemDelegate();
    resultEditor_ = new CachedQueryRowsEditor(*table, *model, service, profile, snapshot, std::move(resolveProfile));
    static_cast<QVBoxLayout*>(resultArea->layout())->insertWidget(1, resultEditor_);
    replacePrimaryResultModel(resultEditor_->model());
    resultEditor_->attach();
    connect(resultEditor_, &CachedQueryRowsEditor::activityChanged, this, &QueryPane::resultEditActivityChanged);
    connect(resultEditor_, &CachedQueryRowsEditor::closed, this, [this](const QString& status, bool stale) {
        auto* closing = std::exchange(resultEditor_, nullptr);
        closing->hide();
        table->setItemDelegate(resultReadDelegate_);
        table->setEditTriggers(QAbstractItemView::NoEditTriggers);
        table->setEnabled(true);
        replacePrimaryResultModel(model);
        closing->deleteLater();
        if (stale) {
            invalidateResultEditing();
            summary->setWordWrap(true);
            summary->setText(status);
            emit statusRequested(status);
        }
        updateWorkspaceActivity(activity_);
        emit resultEditActivityChanged();
    });
    table->setFocus();
    updateWorkspaceActivity(activity_);
    emit resultEditActivityChanged();
}

void QueryPane::prepareResultGrid(quesail::ui::ObjectGrid* grid) {
    auto* source = static_cast<ResultModel*>(grid->model());
    quesail::ui::configureResultGrid(grid,[this,source,grid](QMenu& menu,const QModelIndex& index) {
        if (resultEditor_ && grid == table) {
            resultEditor_->appendCellActions(menu, index);
            return;
        }
        using namespace quesail;
        using Icon = ui::QuickActionIcon;
        const auto records=source->result().cachedRecordKind;
        const auto& vectorScope=source->result().vectorRecordScope;
        if (!vectorScope.isEmpty()) {
            if (!index.isValid() || recordResultProfile_!=profileId || recordResultProfile_.isEmpty() ||
                executing || previewing_ || sessionContextChanged) return;
            const bool chroma=resultExportDriver==DatabaseKind::ChromaDb;
            const bool weaviate=resultExportDriver==DatabaseKind::Weaviate;
            const bool qdrant=resultExportDriver==DatabaseKind::Qdrant;
            const bool milvus=resultExportDriver==DatabaseKind::Milvus;
            if (!chroma && !weaviate && !qdrant && !milvus) return;
            const auto idColumn=source->result().columns.indexOf(vectorScope.value("idColumn","id").toString());
            if (!milvus && idColumn<0) return;
            CatalogNode node;
            node.kind=chroma?"chromaRecord":weaviate?"weaviateRecord":qdrant?"qdrantRecord":"milvusRecord";
            node.schema=vectorScope.value(milvus?"partition":"tenant").toString();
            node.database=vectorScope.value("database").toString();
            node.object=vectorScope.value(chroma?"collectionId":"collection").toString();
            if (!milvus) node.key=source->index(index.row(),idColumn).data(Qt::UserRole).toString();
            if (weaviate) node.key=node.key.toLower();
            if ((!milvus && node.key.isEmpty()) || node.object.isEmpty() ||
                (chroma && (node.schema.isEmpty() || node.database.isEmpty()))) return;
            if (milvus) {
                QVariantMap cells;
                const auto& columns=source->result().columns;
                for (qsizetype i=0;i<columns.size();++i) {
                    const auto cell=source->index(index.row(),i).data(Qt::UserRole);
                    if (cell.isValid() && !cell.isNull()) cells.insert(columns.at(i),cell);
                }
                node.tableProperties["resultCells"]=cells;
            }
            if (qdrant) {
                const auto shardColumn=source->result().columns.indexOf("shard_key");
                if (shardColumn>=0) {
                    const auto key=source->index(index.row(),shardColumn).data(Qt::UserRole);
                    if (key.isValid() && !key.isNull()) node.tableProperties["shardKey"]=key;
                }
            }
            if (!menu.isEmpty()) menu.addSeparator();
            if (qdrant) {
                ui::addIconAction(menu,Icon::Edit,"编辑 Payload",grid,[this,node] {
                    emit editResultRecordRequested(node,"payload");
                });
                ui::addIconAction(menu,Icon::Edit,"编辑向量",grid,[this,node] {
                    emit editResultRecordRequested(node,"vector");
                });
            } else ui::addIconAction(menu,Icon::Edit,"编辑此记录",grid,[this,node] {
                emit editResultRecordRequested(node,"update");
            });
            ui::addIconAction(menu,Icon::Remove,"删除此记录",grid,[this,node] {
                emit editResultRecordRequested(node,"delete");
            });
            return;
        }
        if (records==CachedRecordKind::NacosHistory) {
            if (!index.isValid() || executing || previewing_) return;
            const auto value=[&](int column) { return source->index(index.row(),column).data(Qt::UserRole).toString(); };
            CatalogNode node;
            node.kind="nacosConfig";
            node.database=value(7);
            node.schema=value(6);
            node.name=node.object=value(5);
            ui::addIconAction(menu,Icon::Document,"查看此历史版本",grid,[this,node,version=value(0)] {
                emit openNacosHistoryVersionRequested(node,version);
            });
            return;
        }
        const bool legacy=records==CachedRecordKind::EtcdV2Key;
        if (recordResultProfile_.isEmpty() || recordResultProfile_!=profileId || executing || previewing_ ||
            (records!=CachedRecordKind::EtcdKey && !legacy && records!=CachedRecordKind::ZooKeeperNode &&
             records!=CachedRecordKind::ConsulKey && records!=CachedRecordKind::NacosConfig)) return;
        if (!menu.isEmpty()) menu.addSeparator();
        const auto add=[&](Icon icon,const QString& label,const QString& operation,const CatalogNode& node) {
            ui::addIconAction(menu,icon,label,grid,[this,operation,node] {
                emit editResultRecordRequested(node,operation);
            });
        };
        if (records==CachedRecordKind::ZooKeeperNode) {
            if (!index.isValid()) return;
            CatalogNode node;
            node.kind="zooNode";
            node.name=node.object=source->index(index.row(),0).data(Qt::UserRole).toString();
            node.tableProperties["zooDataVersion"]=source->index(index.row(),2).data(Qt::UserRole);
            node.tableProperties["zooChildCount"]=source->index(index.row(),3).data(Qt::UserRole);
            node.tableProperties["zooData"]=source->index(index.row(),1).data(Qt::UserRole);
            node.tableProperties["zooCreationZxid"]=source->index(index.row(),4).data(Qt::UserRole);
            if (node.object.isEmpty()) return;
            add(Icon::Add,"新建子节点","create",node);
            add(Icon::Edit,"编辑节点数据","set",node);
            if (node.object!="/" && !node.tableProperties.value("zooChildCount").toInt())
                add(Icon::Remove,"删除空节点","delete",node);
            return;
        }
        if (records==CachedRecordKind::NacosConfig) {
            CatalogNode node;
            node.kind="nacosConfig";
            if (index.isValid()) {
                node.name=node.object=source->index(index.row(),0).data(Qt::UserRole).toString();
                node.schema=source->index(index.row(),1).data(Qt::UserRole).toString();
                node.database=source->index(index.row(),2).data(Qt::UserRole).toString();
            }
            add(Icon::Add,"新增配置","createConfig",node);
            if (!node.object.isEmpty() && !node.database.isEmpty() && !node.schema.isEmpty()) {
                add(Icon::Edit,"编辑配置","updateConfig",node);
                add(Icon::Remove,"删除配置","deleteConfig",node);
            }
            return;
        }
        if (records==CachedRecordKind::ConsulKey) {
            CatalogNode node;
            node.kind="consulKeys";
            add(Icon::Add,"新增键","create",node);
            if (!index.isValid()) return;
            node.kind="consulKey";
            node.name=node.object=source->index(index.row(),0).data(Qt::UserRole).toString();
            const auto version=source->index(index.row(),2).data(Qt::UserRole).toString();
            if (node.object.isEmpty() || !version.toULongLong()) return;
            node.tableProperties["configurationRevision"]=version;
            node.tableProperties["configurationValue"]=source->index(index.row(),1).data(Qt::UserRole);
            node.tableProperties["consulFlags"]=source->index(index.row(),4).data(Qt::UserRole);
            add(Icon::Edit,"编辑此键","update",node);
            add(Icon::Remove,"删除此键","delete",node);
            return;
        }
        CatalogNode folder;
        folder.kind="etcdKeys";
        add(Icon::Add,"新增键","create",folder);
        if (legacy) add(Icon::NewFolder,"新增目录","createDirectory",folder);
        if (!index.isValid()) return;
        const auto key=source->index(index.row(),0).data(Qt::UserRole).toByteArray();
        const auto revision=source->index(index.row(),legacy ? 3 : 2).data(Qt::UserRole).toString();
        const bool directory=legacy && source->index(index.row(),2).data(Qt::UserRole).toBool();
        if (key.isEmpty() || (!directory && revision.toULongLong()<1)) return;
        auto node=folder;
        node.kind=directory ? "etcdDirectory" : "etcdKey";
        node.expandable=false;
        node.name=etcdKeyLabel(key);
        const auto selector=etcdKeySelector(key);
        node.object=selector.value("key").toString();
        node.key=selector.value("key_b64").toString();
        if (directory) {
            node.schema=node.object;
            add(Icon::Add,"在此目录新增键","create",node);
            add(Icon::NewFolder,"在此目录新增子目录","createDirectory",node);
            if (node.object!="/") add(Icon::Remove,"删除空目录","deleteDirectory",node);
            return;
        }
        node.tableProperties["configurationRevision"]=revision;
        node.tableProperties["configurationValue"]=source->index(index.row(),1).data(Qt::UserRole);
        if (legacy) {
            const auto ttl=source->index(index.row(),6).data(Qt::UserRole).toLongLong();
            if (ttl>0) node.tableProperties["etcdTtl"]=ttl;
        }
        add(Icon::Edit,"编辑此键","update",node);
        add(Icon::Remove,"删除此键","delete",node);
    });
    auto* header = grid->horizontalHeader();
    header->setSectionsClickable(true);
    header->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(source, &QAbstractItemModel::modelReset, this, [this, header, source] {
        const auto& order = source->sortColumns();
        header->setSortIndicatorShown(!order.isEmpty());
        if (!order.isEmpty()) header->setSortIndicator(order.front().column, order.front().order);
        updateResultColumnActions();
    });
    connect(header, &QHeaderView::sectionClicked, this, [this, source](int column) {
        if (executing || previewing_) return;
        const auto& order = source->sortColumns();
        const auto descending = !order.isEmpty() && order.front().column == column &&
            order.front().order == Qt::AscendingOrder;
        source->setSortColumn(column, descending ? Qt::DescendingOrder : Qt::AscendingOrder);
    });
    connect(header, &QHeaderView::customContextMenuRequested, this, [this, grid, header](const QPoint& position) {
        showResultSortMenu(*grid, header->logicalIndexAt(position), header->mapToGlobal(position));
    });
}

void QueryPane::showResultSortMenu(QTableView& grid, int column, const QPoint& screenPosition) {
    if (executing || previewing_ || column < 0) return;
    const auto source = QPointer<ResultModel>(dynamic_cast<ResultModel*>(grid.model()));
    if (!source || column >= source->columnCount()) return;
    using Icon = quesail::ui::QuickActionIcon;
    quesail::ui::ContextMenu menu(&grid);
    const auto name = source->headerData(column, Qt::Horizontal, Qt::UserRole).toString();
    menu.addSection(QString("第 %1 列  %2").arg(column + 1).arg(name));
    const auto sort = [&](const QString& text, Icon icon, Qt::SortOrder direction, bool append) {
        return quesail::ui::addIconAction(menu, icon, text, &grid, [this, source, column, direction, append] {
            if (source && !executing && !previewing_)
                source->setSortColumn(column, direction, append);
        });
    };
    sort("升序", Icon::Up, Qt::AscendingOrder, false)->setObjectName("resultSortAscending");
    sort("降序", Icon::Down, Qt::DescendingOrder, false)->setObjectName("resultSortDescending");
    if (!source->sortColumns().isEmpty()) {
        sort("追加升序", Icon::Up, Qt::AscendingOrder, true);
        sort("追加降序", Icon::Down, Qt::DescendingOrder, true);
        menu.addSeparator();
        quesail::ui::addIconAction(menu, Icon::Undo, "恢复查询顺序", &grid, [this, source] {
            if (source && !executing && !previewing_) source->setSortColumn(-1, Qt::AscendingOrder);
        })->setObjectName("resultSortReset");
    }
    menu.execAt(screenPosition, &grid);
}

void QueryPane::editResultFilter(QTableView& grid) {
    if (executing || previewing_) return;
    const auto source = QPointer<ResultModel>(dynamic_cast<ResultModel*>(grid.model()));
    if (!source || source->columnCount() == 0) return;
    using Op = ResultModel::FilterOperator;
    using Icon = quesail::ui::QuickActionIcon;
    quesail::ui::Dialog dialog(&grid);
    dialog.setObjectName("queryResultFilterDialog");
    dialog.setWindowTitle("筛选查询结果");
    dialog.setMinimumWidth(430);
    auto* layout = new QVBoxLayout(&dialog);
    const bool searchHits = quesail::supportsSearchIndexManagement(resultExportDriver) &&
        source->result().columns == QStringList{"文档 ID","结果"};
    const bool dynamoDocuments=resultExportDriver==quesail::DatabaseKind::DynamoDb &&
        source->result().columns==QStringList{"主键","文档","DynamoDB 属性值"};
    const auto& resultColumns=source->result().columns;
    const bool httpDocuments=(resultExportDriver==quesail::DatabaseKind::CosmosDb && resultColumns.value(1)=="资源") ||
        ((resultExportDriver==quesail::DatabaseKind::Couchbase || resultExportDriver==quesail::DatabaseKind::CouchDb ||
          resultExportDriver==quesail::DatabaseKind::RavenDb) && resultColumns.value(1)=="文档") ||
        (resultExportDriver==quesail::DatabaseKind::Firestore && resultColumns.value(1)=="字段") ||
        (resultExportDriver==quesail::DatabaseKind::HBase && resultColumns.value(1)=="单元格（JSON，值为 Base64）");
    const int documentColumn = searchHits || dynamoDocuments || httpDocuments ? 1 : quesail::isMongoFamily(resultExportDriver) ? 0 : -1;
    const bool documentFilter = documentColumn>=0;
    auto* mode = (documentFilter || quesail::supportsCachedSqlWhere(resultExportDriver)) ? new quesail::ui::Select(&dialog) : nullptr;
    auto* where = mode ? new quesail::ui::MultiLineInput(&dialog) : nullptr;
    if (mode) {
        mode->setObjectName("queryResultFilterMode");
        mode->addItems({"按字段筛选", documentFilter ? "文档条件" : "WHERE 条件"});
        layout->addWidget(mode);
        where->setObjectName("queryResultWhereCondition");
        where->setPlaceholderText(searchHits && quesail::isSearchService(resultExportDriver) ? R"(例如 {"_source.status":"active","_id":{"$exists":true}})" :
            documentFilter ? R"(例如 {"status":"active","total":{"$gte":100}})" :
            "例如 AMOUNT >= 100 AND STATUS IS NOT NULL");
        where->setMaximumHeight(110);
        layout->addWidget(where);
    }
    auto* basic = new QWidget(&dialog);
    auto* form = new QFormLayout(basic);
    auto* columns = new quesail::ui::Select(&dialog);
    columns->setObjectName("queryResultFilterColumn");
    for (int i = 0; i < source->columnCount(); ++i) {
        const auto label = source->headerData(i, Qt::Horizontal, Qt::UserRole).toString();
        columns->addItem(QString("%1  ·  第 %2 列").arg(label).arg(i + 1), i);
    }
    form->addRow("字段", columns);
    auto* operations = new quesail::ui::Select(&dialog);
    operations->setObjectName("queryResultFilterOperator");
    operations->addItem("包含文本", int(Op::Contains));
    operations->addItem("文本等于", int(Op::Equals));
    operations->addItem("以文本开头", int(Op::StartsWith));
    operations->addItem("为 NULL", int(Op::IsNull));
    operations->addItem("非 NULL", int(Op::IsNotNull));
    form->addRow("条件", operations);
    auto* value = new quesail::ui::TextInput(&dialog);
    value->setObjectName("queryResultFilterValue");
    value->setClearButtonEnabled(true);
    form->addRow("值", value);
    layout->addWidget(basic);
    auto* note = new QLabel("仅筛选当前已缓存的行。文本比较忽略大小写。", &dialog);
    note->setObjectName("muted");
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* buttons = new quesail::ui::FormButtons(&dialog);
    auto* apply = buttons->button(QDialogButtonBox::Save);
    apply->setText("应用筛选");
    apply->setObjectName("applyQueryResultFilter");
    auto* clear = new quesail::ui::PushButton("清除筛选", &dialog);
    clear->setObjectName("clearQueryResultFilter");
    clear->setIcon(quesail::ui::quickActionIcon(Icon::Undo, false));
    clear->setEnabled(source->hasFilter());
    buttons->addButton(clear, QDialogButtonBox::ResetRole);
    layout->addWidget(buttons);
    bool cleared = false;
    connect(clear, &QPushButton::clicked, &dialog, [&] {
        cleared = true;
        dialog.accept();
    });
    const auto update = [&] {
        const bool sql = mode && mode->currentIndex() == 1;
        basic->setVisible(!sql);
        if (where) where->setVisible(sql);
        note->setText(sql ? "仅匹配当前缓存。可用比较、NULL 和逻辑条件，文本按区分大小写的二进制规则比较。" :
                            "仅筛选当前已缓存的行。文本比较忽略大小写。");
        if (sql) {
            apply->setEnabled(!where->toPlainText().trimmed().isEmpty());
            return;
        }
        const auto op = Op(operations->currentData().toInt());
        value->setEnabled(op != Op::IsNull && op != Op::IsNotNull);
        apply->setEnabled(!value->isEnabled() || op == Op::Equals || !value->text().isEmpty());
    };
    connect(operations, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, update);
    connect(value, &QLineEdit::textChanged, &dialog, update);
    if (mode) connect(mode, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, update);
    if (where) connect(where, &QPlainTextEdit::textChanged, &dialog, update);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(source.data(), &QAbstractItemModel::modelReset, &dialog, &QDialog::reject);
    if (where && !source->whereFilter().isEmpty()) {
        where->setPlainText(source->whereFilter());
        mode->setCurrentIndex(1);
    } else if (source->filter()) {
        const auto& filter = *source->filter();
        columns->setCurrentIndex(filter.column);
        operations->setCurrentIndex(operations->findData(int(filter.op)));
        value->setText(filter.text);
    } else if (grid.currentIndex().isValid()) {
        columns->setCurrentIndex(grid.currentIndex().column());
    }
    update();
    if (where && mode->currentIndex() == 1) where->setFocus();
    else value->setFocus();
    if (dialog.exec() != QDialog::Accepted || !source || source != grid.model() || executing || previewing_)
        return;
    if (resultFilterCancellation_) resultFilterCancellation_->store(true);
    if (!cleared && where && mode->currentIndex() == 1) {
        auto token = resultFilterCancellation_ = quesail::cancellation();
        auto snapshot = source->result();
        const auto expression = where->toPlainText().trimmed();
        const auto driver = resultExportDriver;
        const QPointer<QueryPane> pane(this);
        emit statusRequested("正在筛选已缓存结果…");
        QThreadPool::globalInstance()->start([pane, source, snapshot = std::move(snapshot), expression, driver, token, documentColumn] {
            QVector<int> rows;
            QString error;
            try {
                rows = documentColumn>=0 ? quesail::filterCachedDocuments(snapshot,expression,token,documentColumn)
                                      : quesail::filterCachedResult(snapshot,driver,expression,token);
            }
            catch (const std::exception& failure) { error = QString::fromUtf8(failure.what()); }
            QMetaObject::invokeMethod(QCoreApplication::instance(),
                [pane, source, snapshot, expression, token, rows = std::move(rows), error] {
                    if (!pane || !source || token->load() || pane->executing || pane->previewing_ ||
                        source->result().rows.constData() != snapshot.rows.constData()) return;
                    if (!error.isEmpty()) {
                        emit pane->statusRequested("筛选失败 · " + error.left(220));
                        return;
                    }
                    const auto count = rows.size();
                    source->setWhereFilter(expression, rows);
                    emit pane->statusRequested(QString("匹配 %1 行").arg(count));
                }, Qt::QueuedConnection);
        });
        return;
    }
    source->setFilter(cleared ? std::nullopt : std::optional(ResultModel::Filter{
        columns->currentData().toInt(), Op(operations->currentData().toInt()), value->text()}));
}

void QueryPane::materializeResultPage() {
    const quesail::OperationTimer timing(quesail::TimedOperation::ApplyQueryDetails);
    auto *active = resultTabs->currentWidget();
    if (active == analysis && std::exchange(analysisPending_, false)) {
        analysis->setPlainText(quesail::queryAnalysisText(analysisOutcome_));
    } else if (active == astView && std::exchange(astPending_, false)) {
        astView->setReport(analysisOutcome_.analysis);
    } else if (active == generatedSqlPage_ && std::exchange(generatedPending_, false)) {
        QString text;
        for (const auto &statement : analysisOutcome_.analysis.statements) {
            text += QString("-- 第 %1 条 · %2 · 同方言规范输出\n").arg(statement.index + 1).arg(statement.kind);
            text += statement.generatedSql.isEmpty()
                ? "-- 未生成：" + QString(statement.generationDetail.isEmpty()
                    ? statement.detail : statement.generationDetail).replace('\n', ' ')
                : statement.generatedSql;
            text += "\n\n";
        }
        generatedSql->setDatabaseKind(analysisDriver_);
        generatedSql->setSourceSql(text);
    } else if (auto entry = pendingResultGrids_.find(active); entry != pendingResultGrids_.end()) {
        auto *grid = static_cast<quesail::ui::ObjectGrid *>(active);
        auto *data = new ResultModel(grid);
        data->setResult(std::move(entry.value()));
        pendingResultGrids_.erase(entry);
        grid->setModel(data);
        prepareResultGrid(grid);
    }
    updateResultColumnActions();
}

void QueryPane::showResults(const quesail::QueryOutcome &outcome) {
    if (editorFocus)
        setEditorFocus(false);
    const bool query = kind == quesail::WorkspaceTabKind::Query;
    if (query) {
        // The analysis text needs execution status and the report, not row storage.
        analysisOutcome_.analysis = outcome.analysis;
        analysisOutcome_.analyzedOnly = outcome.analyzedOnly;
        analysisOutcome_.explained = outcome.explained;
        analysisOutcome_.attemptedStatements = outcome.attemptedStatements;
        analysisOutcome_.failedStatement = outcome.failedStatement;
        analysisOutcome_.result.error = outcome.result.error;
        analysisOutcome_.result.cancelled = outcome.result.cancelled;
        analysisDriver_ = statementDriver_;
        analysisPending_ = astPending_ = generatedPending_ = true;
    }
    if (outcome.analyzedOnly) {
        resultTabs->setCurrentWidget(astView);
        materializeResultPage();
        return;
    }

    const QSignalBlocker pauseSelection(resultTabs);
    for (int i = resultTabs->count() - 1; i >= 0; --i) {
        auto *widget = resultTabs->widget(i);
        if (widget == table || widget == messages || widget == analysis || widget == astView ||
            widget == generatedSqlPage_ || widget == planView)
            continue;
        pendingResultGrids_.remove(widget);
        resultTabs->removeTab(i);
        delete widget;
    }
    resultTabs->setTabVisible(resultTabs->indexOf(table), true);
    if (query) {
        planView->setExportContext(resultExportContext);
        planView->setPlan(outcome.explained ? outcome.estimatedPlan : quesail::EstimatedPlan{});
    }
    int count = 0;
    for (const auto &result : outcome.results) {
        if (result.columns.isEmpty())
            continue;
        if (count >= 32)
            break;
        if (count == 0) {
            if (previewing_ && !outcome.result.cancelled && outcome.result.error.isEmpty())
                model->finishPreview(result);
            else
                model->setResult(result);
            if (query)
                resultTabs->setTabText(resultTabs->indexOf(table), outcome.explained ? "执行计划" : "结果 1");
        } else {
            auto *grid = new quesail::ui::ObjectGrid;
            grid->setObjectName("resultTable");
            pendingResultGrids_.insert(grid, result);
            resultTabs->insertTab(resultTabs->indexOf(messages), grid, QString("结果 %1").arg(count + 1));
        }
        if (quesail::isGraphDatabase(statementDriver_)) {
            if (auto *graph = neo4jGraphView(result,resultTabs))
                resultTabs->insertTab(resultTabs->indexOf(messages),graph,"图结果");
        }
        ++count;
    }
    if (count == 0) {
        if (outcome.results.isEmpty() && outcome.result.error.isEmpty() && !outcome.result.cancelled)
            model->setResult(outcome.result);
        else
            model->setResult({});
    }
    previewing_ = false;
    if (!query || (outcome.result.error.isEmpty() && !outcome.result.cancelled && count))
        resultTabs->setCurrentWidget(table);
    else
        resultTabs->setCurrentWidget(messages);
    if (query && outcome.explained && (outcome.estimatedPlan.complete ||
        (outcome.estimatedPlan.format == "h2-text" && !outcome.estimatedPlan.raw.isEmpty())))
        resultTabs->setCurrentWidget(planView);
    showReturnedDefinition(outcome);
    updateResultTabBar();
}

void QueryPane::updateResultTabBar() {
    if (kind == quesail::WorkspaceTabKind::Query) return;
    int visiblePages = 0;
    for (int i = 0; i < resultTabs->count(); ++i)
        visiblePages += resultTabs->isTabVisible(i);
    resultTabs->tabBar()->setVisible(visiblePages > 1);
}

void QueryPane::showQueryPreview(const quesail::QueryResult &batch) {
    if (!executing || kind == quesail::WorkspaceTabKind::Definition)
        return;
    if (!previewing_) {
        if (editorFocus)
            setEditorFocus(false);
        model->setResult(batch);
        previewing_ = true;
        if (kind == quesail::WorkspaceTabKind::Query)
            resultTabs->setTabText(resultTabs->indexOf(table), "结果 1");
        resultTabs->setCurrentWidget(table);
    } else {
        model->appendPreview(batch);
    }
    summary->setText(QString("正在接收… 已显示 %1 行").arg(model->rowCount()));
}

qint64 QueryPane::cachedResultBytes() const {
    qint64 total = model->result().cachedBytes + analysisOutcome_.analysis.payloadBytes;
    for (const auto &result : pendingResultGrids_)
        total += result.cachedBytes;
    for (int i = 0; i < resultTabs->count(); ++i)
        if (auto *grid = qobject_cast<QTableView *>(resultTabs->widget(i)); grid && grid != table)
            if (auto *secondary = dynamic_cast<ResultModel *>(grid->model()))
                total += secondary->result().cachedBytes;
    return total;
}

void QueryPane::discardCachedResults() {
    if (resultEditor_) return;
    model->setResult({});
    for (int i = resultTabs->count() - 1; i >= 0; --i) {
        auto *page = resultTabs->widget(i);
        if (page->objectName() != "neo4jGraphResults") continue;
        resultTabs->removeTab(i);
        delete page;
    }
    for (int i = 0; i < resultTabs->count(); ++i)
        if (auto *grid = qobject_cast<QTableView *>(resultTabs->widget(i)); grid && grid != table)
            if (auto *secondary = dynamic_cast<ResultModel *>(grid->model()))
                secondary->setResult({});
    pendingResultGrids_.clear();
    analysis->clear();
    resetResultDetails();
    summary->setText("为释放内存，已清理此标签的缓存结果。可重新执行查询。");
}

void QueryPane::startExecution(bool analyzeOnly, quesail::TransactionAction action) {
    executing = true;
    updateResultColumnActions();
    if (action != quesail::TransactionAction::None)
        return;
    if (!analyzeOnly) {
        summary->setWordWrap(false);
        summary->setText("正在执行…");
    }
    if (kind == quesail::WorkspaceTabKind::Query)
        analysis->setPlainText(analyzeOnly ? "正在本地解析 · SQL 未执行" : "正在解析和执行…");
    else
        summary->setWordWrap(false);
    resetResultDetails();
}

void QueryPane::showReturnedDefinition(const quesail::QueryOutcome &outcome) {
    if (kind != quesail::WorkspaceTabKind::Definition || outcome.result.cancelled ||
        !outcome.result.error.isEmpty())
        return;
    const auto &result = outcome.results.isEmpty() ? outcome.result : outcome.results.front();
    if (result.rows.size() != 1)
        return;
    for (int i = 0; i < result.columns.size(); ++i) {
        const auto column = result.columns.at(i);
        if (column.compare("sql", Qt::CaseInsensitive) != 0 &&
            column.compare("definition", Qt::CaseInsensitive) != 0 &&
            column.compare("create_statement", Qt::CaseInsensitive) != 0 &&
            !(statementDriver_ == quesail::DatabaseKind::ClickHouse && column == "statement") &&
            !column.startsWith("Create ", Qt::CaseInsensitive))
            continue;
        const auto sql = result.rows.front().value(i).toString();
        if (sql.trimmed().isEmpty())
            continue;
        auto *preview = new SqlReadOnlyView;
        preview->setObjectName("returnedDefinitionSql");
        preview->setDatabaseKind(statementDriver_);
        preview->setSourceSql(sql);
        preview->setFormattingEnabled(!result.cellTruncated);
        auto *page = preview->withActions();
        resultTabs->insertTab(0, page, "对象 SQL");
        resultTabs->setCurrentWidget(page);
        const bool onlyDefinition = result.columns.size() == 1 ||
            (result.columns.size() == 2 && result.columns.at(1 - i).compare("table", Qt::CaseInsensitive) == 0);
        if (onlyDefinition && outcome.results.size() <= 1)
            resultTabs->setTabVisible(resultTabs->indexOf(table), false);
        return;
    }
}

bool QueryPane::hasCurrentAiError() const {
    return !aiEvidence_.error.isEmpty() && !aiEvidence_.failedSql.isEmpty() &&
        aiEvidence_.profile == profileId && aiEvidence_.database == database && aiEvidence_.schema == schema &&
        aiEvidence_.revision == editor->document()->revision();
}

void QueryPane::applyOutcome(const quesail::QueryOutcome &outcome,
                             const QString &summaryText,
                             const quesail::ConnectionProfile *profile,
                             const QueryMessageSource& source) {
    executing = false;
    if (outcome.sessionClosed) {
        redisSessionDatabase->clear();
        redisSessionDatabase->hide();
        editor->setRedisKeys({});
    } else if (const auto db = outcome.result.redisSelectedDatabase) {
        if (redisSessionDatabase->text() != QString("会话 db%1").arg(*db))
            editor->setRedisKeys({});
        redisSessionDatabase->setText(QString("会话 db%1").arg(*db));
        redisSessionDatabase->show();
    }
    sessionContextChanged |= outcome.sessionContextChanged;
    if (outcome.analyzedOnly) {
        showResults(outcome);
        messages->appendPlainText(outcome.result.cancelled
            ? "本地解析已停止；SQL 未执行" : "本地 AST 解析完成；SQL 未执行");
        return;
    }

    const bool hasResults = outcome.transactionAction == quesail::TransactionAction::None;
    if (hasResults && !outcome.explained && !outcome.result.cancelled && outcome.sessionId == sessionId &&
        source.document == editor->document() && source.revision == editor->document()->revision()) {
        aiEvidence_ = {profileId, database, schema, outcome.result.error.left(2500),
                       source.revision, !outcome.result.columns.isEmpty() || !outcome.results.isEmpty(), {}};
        if (!aiEvidence_.error.isEmpty()) {
            int begin = 0;
            int end = source.length;
            const auto statement = std::find_if(outcome.statementTrace.cbegin(), outcome.statementTrace.cend(),
                [&outcome](const auto &trace) { return trace.index == outcome.failedStatement; });
            if (statement != outcome.statementTrace.cend() && statement->begin >= 0 &&
                statement->end > statement->begin && statement->end <= source.length) {
                begin = statement->begin;
                end = statement->end;
            }
            if (end > begin && source.start >= 0 && source.start + end < editor->document()->characterCount()) {
                QTextCursor slice(editor->document());
                slice.setPosition(source.start + begin);
                slice.setPosition(source.start + begin + qMin(12001, end - begin), QTextCursor::KeepAnchor);
                aiEvidence_.failedSql = slice.selectedText().replace(QChar::ParagraphSeparator, '\n');
            }
        }
    } else {
        aiEvidence_ = {};
    }
    const bool query = kind == quesail::WorkspaceTabKind::Query;
    if (query) {
        for (const auto& statement : outcome.statementTrace)
            messages->appendSql(QString("执行 SQL · 第 %1 条").arg(statement.index + 1),
                                statement.sql, source, statement.begin, statement.end);
        if (outcome.explained) {
            for (const auto& command : outcome.estimatedPlan.request.commands)
                messages->appendSql("执行计划请求", quesail::queryTraceText(command), source, 0, source.length);
            if (outcome.estimatedPlan.request.genericParameters)
                messages->appendPlainText("执行计划使用占位符估算，参数值未发送。");
        }
        messages->appendOutcome(summaryText, !outcome.result.cancelled && !outcome.result.error.isEmpty());
    } else {
        summary->setWordWrap(!outcome.result.error.isEmpty());
    }
    if (hasResults)
        summary->setText(query && !outcome.result.cancelled && !outcome.result.error.isEmpty() ? QString{} : summaryText);
    if (hasResults) {
        resultExportContext = profile ? quesail::ui::exportContext(*profile, outcome.database, schema)
                                      : scriptExportContext();
        resultExportDriver = profile ? profile->driver : quesail::DatabaseKind::SQLite;
        recordResultProfile_ = profile && !profile->readOnly && kind==quesail::WorkspaceTabKind::Query &&
            !outcome.result.cancelled && outcome.result.error.isEmpty() ? profile->id : QString{};
        showResults(outcome);
    }
    transactionState = outcome.transactionState;
    if (hasResults)
        dataSource_ = profile && !profile->readOnly && kind == quesail::WorkspaceTabKind::Query &&
            !sessionContextChanged && !outcome.sessionClosed ? outcome.dataSource : std::nullopt;
    updateResultColumnActions();
    if (transactionState == quesail::TransactionState::Active ||
        transactionState == quesail::TransactionState::Failed) {
        const QSignalBlocker blocker(autoCommit);
        autoCommit->setChecked(false);
    }
    if (query && outcome.executedStatements > 1)
        messages->appendPlainText(QString("已执行 %1 条语句 · %2 个结果")
            .arg(outcome.executedStatements).arg(outcome.results.size()));
    if (query && outcome.sessionClosed)
        messages->appendPlainText("此查询会话已关闭；未提交事务已终止。提交时断线的结果请重新查询确认。");
}

bool QueryPane::dirty() const {
    if (!scriptReady())
        return restoreModified_;
    return editor->document()->isModified() ||
        (!editor->largeDocument() && !script.path.isEmpty() && script.text != editor->textSnapshot());
}

void QueryPane::setScriptDocument(const quesail::ScriptDocument &document) {
    script = document;
    editor->setPlainText(document.text);
    finishScriptLoad();
}

void QueryPane::finishScriptLoad() {
    loadingScript_ = false;
    restoringScript_ = false;
    editor->document()->setModified(restoreModified_);
    restoreModified_ = false;
    draftRevision_ = editor->document()->revision();
    editor->setReadOnly(false);
    editor->setPlaceholderText({});
    emit documentChanged();
    updateScriptPolicy();
    updateWorkspaceActivity(activity_);
    emit statusRequested("已打开 SQL 文件，尚未执行");
}

void QueryPane::openScriptFile(const QString &path) {
    draftId_.clear();
    draftRevision_ = -1;
    script.path = path;
    pendingReadPath_ = path;
    restoringScript_ = true;
    editor->setReadOnly(true);
    editor->clear();
    updateScriptPolicy();
    updateWorkspaceActivity(activity_);
    emit documentChanged();
    if (isVisible())
        startReadingScript();
}

void QueryPane::restoreLargeScript(const QJsonObject &state, const QString &draftPath) {
    restoreScriptState(state);
    draftId_ = state["draft"].toString();
    restoreModified_ = state["file"].toObject()["modified"].toBool();
    restoringScript_ = true;
    pendingReadPath_ = draftId_.isEmpty() ? script.path : draftPath;
    editor->setReadOnly(true);
    editor->setPlaceholderText("切换到此标签后加载 SQL 文件");
    updateScriptPolicy(pendingReadPath_.isEmpty() ? "无法找到 SQL 草稿"
                                                  : "大文件 · 切换到此标签后加载");
    updateWorkspaceActivity(activity_);
    if (isVisible())
        startReadingScript();
}

void QueryPane::showEvent(QShowEvent *event) {
    WorkspacePane::showEvent(event);
    startReadingScript();
}

void QueryPane::startReadingScript() {
    if (pendingReadPath_.isEmpty() || loadingScript_)
        return;
    loadingScript_ = true;
    const auto path = std::exchange(pendingReadPath_, {});
    updateScriptPolicy("正在读取 SQL 文件…");
    auto *task = new ScriptReadTask;
    task->path = path;
    task->deliveryThread = thread();
    task->editorFont = editor->font();
    task->editorTextOptions = editor->document()->defaultTextOption();
    task->editorTextOptions.setWrapMode(QTextOption::NoWrap);
    if (!draftId_.isEmpty())
        task->byteLimit = draftByteLimit;
    const auto lifetime = connect(this, &QObject::destroyed, [flag = task->canceled] { flag->store(true); });
    connect(task, &ScriptReadTask::previewReady, this, [this](const QString &prefix) {
        editor->setLineWrapMode(QPlainTextEdit::NoWrap);
        editor->setPlainText(prefix);
        updateScriptPolicy("已显示文件开头 · 正在后台装入全文，完成后可编辑");
    }, Qt::QueuedConnection);
    connect(task, &ScriptReadTask::finished, this, [this, result = task->result, lifetime] {
        disconnect(lifetime);
        if (!result->error.isEmpty()) {
            loadingScript_ = false;
            updateScriptPolicy((editor->document()->isEmpty() ? QString("SQL 文件未能打开 · ")
                                                             : QString("仅预览文件开头 · ")) + result->error);
            return;
        }
        if (result->prepared) {
            if (draftId_.isEmpty())
                script = std::move(result->document);
            editor->installLargeDocument(result->prepared.release());
            finishScriptLoad();
        } else if (draftId_.isEmpty()) {
            setScriptDocument(result->document);
        } else {
            editor->setPlainText(result->document.text);
            finishScriptLoad();
        }
    }, Qt::QueuedConnection);
    scriptReadPool().start(task);
}

void QueryPane::restoreScriptState(const QJsonObject &state) {
    const auto file = state["file"].toObject();
    script.path = file["path"].toString();
    script.text = editor->toPlainText();
    script.fingerprint = QByteArray::fromBase64(file["fingerprint"].toString().toLatin1());
    script.encoding = static_cast<quesail::ScriptEncoding>(std::clamp(file["encoding"].toInt(), 0, 3));
    script.crlf = file["crlf"].toBool();
    editor->document()->setModified(file["modified"].toBool());
    emit documentChanged();
}

QString QueryPane::reusableDraft() const {
    if (!scriptReady() || (needsExternalDraft() && editor->document()->revision() == draftRevision_))
        return draftId_;
    return {};
}

bool QueryPane::externalScriptState() const {
    return editor->largeDocument() || !scriptReady();
}

bool QueryPane::needsExternalDraft() const {
    return scriptReady() && editor->largeDocument() && (dirty() || script.path.isEmpty());
}

QJsonObject QueryPane::sessionState() const {
    if (property("mysqlEventList").toBool())
        return {{"kind", "mysqlEventList"}, {"profileId", profileId}, {"database", database}, {"schema", schema}};
    QJsonObject state{
        {"file", QJsonObject{{"path", script.path},
                             {"fingerprint", QString::fromLatin1(script.fingerprint.toBase64())},
                             {"encoding", static_cast<int>(script.encoding)},
                             {"crlf", script.crlf}, {"modified", dirty()}}},
        {"resultLayout", resultSplitter->orientation() == Qt::Horizontal ? "beside" : "below"},
        {"editorFocus", editorFocus}, {"outlineOpen", editorArea_->outlineOpen()},
        {"autoCommit", autoCommit->isChecked()},
        {"kind", kind == quesail::WorkspaceTabKind::Preview ? "preview" :
                 kind == quesail::WorkspaceTabKind::Definition ? "definition" : "query"},
        {"profileId", profileId}, {"database", database}, {"schema", schema},
        {"rowLimit", limit->currentData().toInt()}};
    if (externalScriptState()) {
        state["externalSql"] = true;
        if (const auto draft = reusableDraft(); !draft.isEmpty())
            state["draft"] = draft;
    } else {
        state["sql"] = editor->textSnapshot();
    }
    return state;
}
quesail::ui::ExportContext QueryPane::scriptExportContext() const {
    auto context = selectedExportContext;
    context.connection = connection->itemText(connection->findData(profileId));
    return context;
}
bool QueryPane::saveSqlFile(bool saveAs) {
    if (kind != quesail::WorkspaceTabKind::Query || !scriptReady() || savingScript_)
        return false;
    const QScopedValueRollback<bool> saving(savingScript_, true);
    auto path = script.path;
    const bool chosen = saveAs || path.isEmpty();
    if (chosen) {
        path = quesail::ui::chooseExportFile(this, "保存 SQL 文件", scriptExportContext(),
            "查询脚本", "SQL 文件 (*.sql);;所有文件 (*)");
        if (path.isEmpty())
            return false;
    }
    const auto revision = editor->document()->revision();
    const auto text = editor->toPlainText();
    const auto original = script;
    const bool large = editor->largeDocument();
    const auto save = [&](bool allowChanged) {
        quesail::ScriptDocument saved;
        const auto write = [&] {
            saved = quesail::writeScriptDocument(original, path, text, allowChanged, quesail::editableScriptBytes);
            if (large)
                saved.text.clear();
        };
        if (large)
            runWorkspaceDiskWrite(write);
        else
            write();
        return saved;
    };
    try {
        try {
            script = save(chosen);
        } catch (const quesail::ScriptConflict &) {
            if (quesail::ui::MessageDialog::question(this, "SQL 文件已改变",
                    "磁盘上的文件已被其他程序修改或删除。是否用当前编辑内容覆盖？",
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
                return false;
            script = save(true);
        }
        if (editor->document()->revision() == revision)
            editor->document()->setModified(false);
        emit documentChanged();
        return true;
    } catch (const std::exception &error) {
        quesail::ui::MessageDialog::warning(this, "保存 SQL 失败", QString::fromUtf8(error.what()));
        return false;
    }
}

#include "query_pane.moc"
