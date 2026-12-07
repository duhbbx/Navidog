#include "navidog/postgres_routine.hpp"
#include "navidog/jdbc_routine_call.hpp"
#include "debug_pane.hpp"
#include "components.hpp"
#include "debug_controller.hpp"
#include "editor.hpp"
#include "navidog/catalog.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/script_document.hpp"
#include <QDateTime>
#include <QFileDialog>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLineEdit>
#include <QPushButton>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMessageBox>
#include <QRegularExpression>
#include <QSettings>
#include <QShortcut>
#include <QShowEvent>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStandardItemModel>
#include <QTextBlock>
#include <QTreeView>
#include <QUuid>
namespace {
QTreeView *table(QStandardItemModel *&model, QStringList columns,
                 QWidget *parent) {
    auto *view = new QTreeView(parent);
    view->setAlternatingRowColors(true);
    view->setUniformRowHeights(true);
    view->setSelectionMode(QAbstractItemView::ExtendedSelection);
    view->setEditTriggers(QAbstractItemView::NoEditTriggers);
    model = new QStandardItemModel(view);
    model->setHorizontalHeaderLabels(columns);
    view->setModel(model);
    view->header()->setStretchLastSection(true);
    view->header()->setDefaultSectionSize(180);
    return view;
}
QStandardItem *cell(QString text) {
    auto *item = new QStandardItem(text.left(32768));
    item->setEditable(false);
    item->setToolTip(text.left(32768));
    return item;
}
void variableRows(QStandardItem *parent, const navidog::DebugVariable &v,
                  int depth = 0) {
    if (depth > 8)
        return;
    auto *name = cell(v.name);
    auto *type = cell(v.type);
    auto *value = cell(v.stale              ? "执行后未更新：" + v.value
                       : !v.error.isEmpty() ? "不可用：" + v.error
                                            : v.value);
    if (v.changed)
        for (auto *item : {name, type, value})
            item->setBackground(QColor("#fff2b2"));
    if (v.stale || !v.error.isEmpty())
        value->setForeground(QColor("#ad3c44"));
    parent->appendRow({name, type, value});
    for (const auto &child : v.children)
        variableRows(name, child, depth + 1);
}
QString routineBody(const navidog::SourceDefinition &d,
                    navidog::DatabaseKind kind) {
    if (!d.debugSql.isEmpty())
        return d.debugSql;
    if (kind == navidog::DatabaseKind::Oracle) {
        auto text = d.sql;
        auto prefix =
            QRegularExpression(
                "^\\s*CREATE\\s+(?:OR\\s+REPLACE\\s+)?(?:(?:EDITIONABLE|"
                "NONEDITIONABLE|FORCE)\\s+)*(FUNCTION|PROCEDURE)\\b",
                QRegularExpression::CaseInsensitiveOption)
                .match(text);
        if (prefix.hasMatch())
            text.replace(0, prefix.capturedEnd(), prefix.captured(1));
        return text;
    }
    if (navidog::usesPostgresCatalogDdl(kind)) {
        QRegularExpression tag("\\$[a-zA-Z_0-9]*\\$");
        auto first = tag.match(d.sql);
        if (first.hasMatch()) {
            auto end = d.sql.indexOf(first.captured(), first.capturedEnd());
            if (end >= 0)
                return d.sql.mid(first.capturedEnd(),
                                 end - first.capturedEnd());
        }
    }
    return d.sql;
}
} // namespace
DebugPane::DebugPane(SqlEditor *source, QWidget *parent)
    : QWidget(parent), source_(source), controller_(new DebugController(this)),
      runId_(QUuid::createUuid().toString(QUuid::Id128)) {
    setObjectName("routineDebugger");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *toolbarStrip = new navidog::ui::OverflowStrip;
    auto *toolbar = toolbarStrip->row();
    startButton_ = new navidog::ui::Button("启动 / 继续", "debugContinue");
    into_ = new navidog::ui::Button("逐语句", "debugStepInto");
    over_ = new navidog::ui::Button("逐过程", "debugStepOver");
    out_ = new navidog::ui::Button("跳出", "debugStepOut");
    stop_ = new navidog::ui::Button("停止", "debugStop");
    check_ = new navidog::ui::Button("检查环境", "debugInspect");
    collapse_ = new navidog::ui::Button("辅助面板", "debugTogglePanels");
    collapse_->setCheckable(true);
    collapse_->setChecked(true);
    for (auto *b : {startButton_, into_, over_, out_, stop_, check_, collapse_})
        toolbar->addWidget(b);
    keymap_ = new navidog::ui::Select;
    keymap_->setObjectName("debugKeymap");
    keymap_->setMinimumWidth(135);
    keymap_->addItems({"VS Code 风格", "传统 IDE 风格"});
    keymap_->setCurrentIndex(
        QSettings().value("debugger/keymap", 0).toInt() == 1 ? 1 : 0);
    keymap_->setToolTip("调试快捷键方案（仅在当前调试页生效）");
    toolbar->addWidget(keymap_);
    auto *guide = new navidog::ui::Button("使用引导", "debugGuide");
    toolbar->addWidget(guide);
    toolbar->addStretch();
    toolbarStrip->complete(
        {startButton_, into_, over_, out_, stop_, check_, collapse_, guide},
        keymap_);
    keymap_->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Preferred);
    layout->addWidget(toolbarStrip);
    capability_ = new QLabel;
    capability_->setTextFormat(Qt::PlainText);
    capability_->setWordWrap(true);
    capability_->setContentsMargins(8, 4, 8, 4);
    layout->addWidget(capability_);
    auto *assistedStrip = new navidog::ui::OverflowStrip;
    auto *assisted = assistedStrip->row();
    auto *output = outputButton_ = new navidog::ui::Button("插入调试输出", "debugInsertOutput");
    auto *log = logButton_ = new navidog::ui::Button("插入日志写入", "debugInsertLog");
    auto *create = createLogButton_ = new navidog::ui::Button("创建调试日志表", "debugCreateLog");
    auto *selection = selectionButton_ =
        new navidog::ui::Button("执行定义选区", "debugExecuteSelection");
    using Icon = navidog::ui::QuickActionIcon;
    splStartButton_ = new navidog::ui::Button("插入追踪开始", "debugSplTraceStart", Icon::Debug);
    splStopButton_ = new navidog::ui::Button("插入追踪结束", "debugSplTraceStop", Icon::Stop);
    splCallButton_ = new navidog::ui::Button("生成调用 SQL", "debugSplCall", Icon::NewQuery);
    splOpenButton_ = new navidog::ui::Button("打开追踪文件", "debugSplOpenTrace", Icon::Import);
    auto *copy = new navidog::ui::Button("复制调试上下文", "debugCopyContext");
    mysqlCopyButton_ = new navidog::ui::Button("选择测试库",
                                               "debugChooseMySqlTestCopy");
    assisted->addWidget(mysqlCopyButton_);
    connect(mysqlCopyButton_, &QToolButton::clicked, this,
            &DebugPane::mysqlTestCopyRequested);
    assisted->addWidget(output);
    assisted->addWidget(log);
    assisted->addWidget(create);
    assisted->addWidget(selection);
    for (auto *button : {splStartButton_, splStopButton_, splCallButton_, splOpenButton_})
        assisted->addWidget(button);
    assisted->addStretch();
    assisted->addWidget(copy);
    assistedStrip->complete(
        {mysqlCopyButton_, output, log, create, selection,
         splStartButton_, splStopButton_, splCallButton_, splOpenButton_, copy});
    layout->addWidget(assistedStrip);
    connect(splStartButton_, &QToolButton::clicked, this, &DebugPane::insertSplTraceStart);
    connect(splStopButton_, &QToolButton::clicked, this, [this] { insertSplTraceSql("TRACE OFF;\n"); });
    connect(splCallButton_, &QToolButton::clicked, this, [this] {
        if (navidog::supportsJdbcRoutineTrace(profile_.driver))
            emit traceCallRequested();
        else
            openCallQuery();
    });
    connect(splOpenButton_, &QToolButton::clicked, this, &DebugPane::openSplTrace);
    connect(output, &QToolButton::clicked, this,
            [this] { insertOutput(false); });
    connect(log, &QToolButton::clicked, this, [this] { insertOutput(true); });
    connect(create, &QToolButton::clicked, this, &DebugPane::createLogTable);
    connect(selection, &QToolButton::clicked, this, [this] {
        if (!source_->textCursor().hasSelection()) {
            appendOutput(
                "请先在定义编辑器中选中 SQL "
                "语句。选区中的局部变量需手动声明；选区执行使用独立连接。");
            return;
        }
        if (!source_->hasBoundedSqlSelection()) {
            appendOutput("选区超过 256 KB 上限。");
            return;
        }
        executePreview(source_->selectedSqlOrAll(),
                       "分段执行（独立连接，不保留局部作用域）");
    });
    connect(copy, &QToolButton::clicked, this, [this] {
        QApplication::clipboard()->setText(
            navidog::debugContextText(start_, snapshot_));
        appendOutput("已复制上下文。分享前请检查参数和变量中的敏感数据。");
    });
    splitter_ = new QSplitter(Qt::Vertical);
    splitter_->setObjectName("debugSplitter");
    code_ = new SqlEditor;
    code_->setObjectName("debugSourceEditor");
    code_->setReadOnly(true);
    code_->setDebugGutterEnabled(true);
    splitter_->addWidget(code_);
    panels_ = new QTabWidget;
    panels_->setObjectName("debugPanels");
    panels_->addTab(table(variables_, {"名称", "类型", "值"}, panels_),
                    "局部变量");
    panels_->addTab(table(parameters_, {"名称", "类型 / 模式", "值"}, panels_),
                    "参数");
    auto *watches = new QWidget;
    auto *watchLayout = new QVBoxLayout(watches);
    watchLayout->setContentsMargins(0, 0, 0, 0);
    auto *watchTools = new QHBoxLayout;
    auto *add = new navidog::ui::Button("添加监视", "debugAddWatch");
    auto *remove = new navidog::ui::Button("删除监视", "debugRemoveWatch");
    watchTools->addWidget(add);
    watchTools->addWidget(remove);
    watchTools->addWidget(new QLabel(
        "表达式使用暂停时变量快照，在控制连接求值；函数调用可能有副作用。"));
    watchTools->addStretch();
    watchLayout->addLayout(watchTools);
    watchView_ = table(watchModel_, {"表达式", "类型", "值"}, watches);
    watchLayout->addWidget(watchView_);
    panels_->addTab(watches, "监视");
    connect(add, &QToolButton::clicked, this, &DebugPane::addWatch);
    connect(remove, &QToolButton::clicked, this, [this] {
        auto rows = watchView_->selectionModel()->selectedRows();
        std::sort(rows.begin(), rows.end(),
                  [](auto a, auto b) { return a.row() > b.row(); });
        for (auto row : rows)
            watches_.removeAt(row.row());
        watchModel_->removeRows(0, watchModel_->rowCount());
        for (const auto &expression : watches_)
            watchModel_->appendRow(
                {cell(expression), cell({}), cell("等待暂停")});
        sync();
        emit changed();
    });
    watchView_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(watchView_, &QWidget::customContextMenuRequested, this,
            [this](QPoint point) {
                navidog::ui::ContextMenu menu(this);
                navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Add, "添加监视", this, &DebugPane::addWatch);
                menu.execAt(watchView_->viewport()->mapToGlobal(point),
                            watchView_);
            });
    stackView_ = table(stack_, {"例程 : 行号", "参数"}, panels_);
    panels_->addTab(stackView_, "调用堆栈");
    connect(stackView_, &QTreeView::clicked, this,
            [this](const QModelIndex &index) {
                if (controller_->busy() || !controller_->active())
                    return;
                frame_ =
                    index.sibling(index.row(), 0).data(Qt::UserRole).toInt();
                sync();
            });
    auto *bps = new QWidget;
    auto *bpLayout = new QVBoxLayout(bps);
    bpLayout->setContentsMargins(0, 0, 0, 0);
    auto *bpTools = new QHBoxLayout;
    for (int mode = 0; mode < 3; ++mode) {
        auto *button = new navidog::ui::Button(mode == 0   ? "全部启用"
                                               : mode == 1 ? "全部禁用"
                                                           : "全部删除",
                                               mode == 0   ? "debugEnableAll"
                                               : mode == 1 ? "debugDisableAll"
                                                           : "debugDeleteAll");
        bpTools->addWidget(button);
        connect(button, &QToolButton::clicked, this, [this, mode] {
            if (controller_->busy())
                return;
            if (mode == 2)
                breakpoints_.clear();
            else
                for (auto &b : breakpoints_)
                    b.enabled = mode == 0;
            renderBreakpoints();
            sync();
            emit changed();
        });
    }
    bpTools->addStretch();
    bpLayout->addLayout(bpTools);
    bpView_ =
        table(bpModel_, {"启用", "例程", "行号", "条件", "第 N 次命中"}, bps);
    bpLayout->addWidget(bpView_);
    panels_->addTab(bps, "断点");
    connect(bpModel_, &QStandardItemModel::itemChanged, this,
            [this](QStandardItem *item) {
                if (updating_ || item->column() != 0 ||
                    item->row() >= breakpoints_.size())
                    return;
                breakpoints_[item->row()].enabled =
                    item->checkState() == Qt::Checked;
                renderBreakpoints();
                sync();
                emit changed();
            });
    connect(bpView_, &QTreeView::doubleClicked, this,
            [this](const QModelIndex &index) { editBreakpoint(index.row()); });
    bpView_->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(bpView_, &QWidget::customContextMenuRequested, this,
            [this](QPoint point) {
                auto index = bpView_->indexAt(point);
                if (!index.isValid())
                    return;
                navidog::ui::ContextMenu menu(this);
                navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Edit, "编辑条件 / 命中次数", this,
                               [this, index] { editBreakpoint(index.row()); });
                navidog::ui::addIconAction(menu, navidog::ui::QuickActionIcon::Remove, "删除所选断点", this, [this] {
                    if (controller_->busy())
                        return;
                    auto rows = bpView_->selectionModel()->selectedRows();
                    std::sort(rows.begin(), rows.end(),
                              [](auto a, auto b) { return a.row() > b.row(); });
                    for (auto row : rows)
                        breakpoints_.removeAt(row.row());
                    renderBreakpoints();
                    sync();
                    emit changed();
                });
                menu.execAt(bpView_->viewport()->mapToGlobal(point), bpView_);
            });
    panels_->addTab(table(checks_, {"检查项", "结果", "修复指引"}, panels_),
                    "环境检查");
    output_ = new QPlainTextEdit;
    installSqlTextAppearance(*output_);
    output_->setObjectName("debugOutput");
    output_->setReadOnly(true);
    output_->setMaximumBlockCount(1000);
    panels_->addTab(output_, "调试输出");
    auto *tracePage = new QWidget;
    auto *traceLayout = new QVBoxLayout(tracePage);
    traceLayout->setContentsMargins(0, 0, 0, 0);
    auto *traceTools = new QHBoxLayout;
    traceFilter_ = new navidog::ui::TextInput;
    traceFilter_->setObjectName("debugTraceFilter");
    traceFilter_->setPlaceholderText("按变量名精确筛选");
    auto *reload = new navidog::ui::Button("刷新轨迹", "debugReloadTrace");
    auto *newRun = new navidog::ui::Button("新建追踪批次", "debugNewTraceRun");
    traceTools->addWidget(traceFilter_);
    traceTools->addWidget(reload);
    traceTools->addWidget(newRun);
    traceLayout->addLayout(traceTools);
    auto *traceNote =
        new QLabel("每批次最多读取 1000 "
                   "条，按插入序号排序。日志与业务使用同一事务，回滚后日志可能"
                   "不可见；此处不会自动提交业务事务。");
    traceNote->setWordWrap(true);
    traceLayout->addWidget(traceNote);
    traceLayout->addWidget(
        table(trace_, {"序号", "时间", "例程", "变量", "值"}, tracePage));
    panels_->addTab(tracePage, "调试轨迹");
    splTraceOutput_ = new QPlainTextEdit;
    splTraceOutput_->setObjectName("debugSplTraceOutput");
    splTraceOutput_->setReadOnly(true);
    splTraceOutput_->setPlaceholderText("将服务器生成的 TRACE 文件下载到本机后，点击“打开追踪文件”。");
    installSqlTextAppearance(*splTraceOutput_);
    panels_->addTab(splTraceOutput_, "SPL 追踪");
    connect(reload, &QToolButton::clicked, this, &DebugPane::loadTrace);
    connect(traceFilter_, &QLineEdit::returnPressed, this,
            &DebugPane::loadTrace);
    connect(newRun, &QToolButton::clicked, this, [this] {
        runId_ = QUuid::createUuid().toString(QUuid::Id128);
        trace_->removeRows(0, trace_->rowCount());
        appendOutput("新的追踪批次：" + runId_ +
                     "。请重新插入日志写入语句后运行例程。");
        emit changed();
    });
    splitter_->addWidget(panels_);
    splitter_->setStretchFactor(0, 3);
    splitter_->setStretchFactor(1, 2);
    splitter_->setSizes({420, 260});
    layout->addWidget(splitter_, 1);
    inlineError_ = new QLabel;
    inlineError_->setObjectName("debugRuntimeError");
    inlineError_->setTextFormat(Qt::PlainText);
    inlineError_->setWordWrap(true);
    inlineError_->setStyleSheet("color:#b33142;background:#fff0f2;padding:6px");
    inlineError_->hide();
    layout->addWidget(inlineError_);
    status_ = new QLabel("未启动");
    status_->setObjectName("debugStatus");
    status_->setTextFormat(Qt::PlainText);
    layout->addWidget(status_);
    connect(startButton_, &QToolButton::clicked, this, &DebugPane::start);
    connect(into_, &QToolButton::clicked, this,
            [this] { controller_->advance(navidog::DebugCommand::StepInto); });
    connect(over_, &QToolButton::clicked, this,
            [this] { controller_->advance(navidog::DebugCommand::StepOver); });
    connect(out_, &QToolButton::clicked, this,
            [this] { controller_->advance(navidog::DebugCommand::StepOut); });
    connect(stop_, &QToolButton::clicked, this, &DebugPane::stop);
    connect(check_, &QToolButton::clicked, this, &DebugPane::inspect);
    connect(collapse_, &QToolButton::toggled, panels_, &QWidget::setVisible);
    connect(guide, &QToolButton::clicked, this, &DebugPane::showGuide);
    connect(
        keymap_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
            QSettings().setValue("debugger/keymap", keymap_->currentIndex());
            updateKeymap();
        });
    updateKeymap();
    connect(code_, &SqlEditor::debugBreakpointRequested, this,
            &DebugPane::toggleBreakpoint);
    connect(code_, &SqlEditor::debugWatchRequested, this, &DebugPane::addWatch);
    connect(source_, &QPlainTextEdit::textChanged, this,
            [this] { updateControls(); });
    connect(source_, &SqlEditor::debugAssistRequested, this,
            [this](int action) {
                if (action == 0)
                    insertOutput(false);
                else if (action == 1)
                    createLogTable();
                else if (action == 2)
                    insertOutput(true);
                else if (action == 3 && source_->textCursor().hasSelection())
                    executePreview(source_->selectedSqlOrAll(), "分段执行");
            });
    connect(controller_, &DebugController::executionStarted, this, [this] {
        code_->setDebugExecutionLine(0);
        for (auto *model : {variables_, parameters_, watchModel_})
            for (int row = 0; row < model->rowCount(); ++row) {
                auto *value = model->item(row, 2);
                if (value) {
                    value->setText("执行后未更新：" + value->text());
                    value->setForeground(QColor("#9b6e17"));
                }
            }
    });
    connect(controller_, &DebugController::operationChanged, this,
            [this](bool busy) {
                if (busy) {
                    status_->setText(controller_->active()
                                         ? "调试运行 / 通信中…"
                                         : "正在检查或执行…");
                    // Execution markers are cleared by executionStarted, not
                    // heartbeat.
                } else if (snapshot_.state == navidog::DebugState::Paused &&
                           controller_->active()) {
                    status_->setText(navidog::debugStateName(snapshot_.state) +
                                     " · " + snapshot_.routine + ":" +
                                     QString::number(snapshot_.line));
                }
                updateControls();
                emit activityChanged();
            });
    connect(controller_, &DebugController::capabilitiesReady, this,
            [this](const navidog::DebugCapabilities &c) {
                capabilities_ = c;
                capability_->setText(navidog::debugLevelName(c.level) + " · " +
                                     c.summary);
                checks_->removeRows(0, checks_->rowCount());
                for (const auto &item : c.checks)
                    checks_->appendRow(
                        {cell(item.name),
                         cell(item.passed ? (item.required ? "通过" : "提示")
                                          : "不通过"),
                         cell(item.guidance + (item.link.isEmpty()
                                                   ? QString{}
                                                   : "\n" + item.link))});
                panels_->setCurrentIndex(5);
                status_->setText(
                    c.ready ? "环境检查通过，可启动调试"
                            : "前置条件尚未满足，请按清单处理后重新检查");
                updateControls();
            });
    connect(controller_, &DebugController::snapshotReady, this,
            &DebugPane::applySnapshot);
    connect(controller_, &DebugController::failed, this,
            [this](const QString &error) {
                appendOutput(error);
                inlineError_->setText(error);
                inlineError_->show();
                updateControls();
            });
    connect(controller_, &DebugController::executionReady, this,
            [this](const navidog::QueryResult &result) {
                trace_->removeRows(0, trace_->rowCount());
                trace_->setHorizontalHeaderLabels(result.columns.isEmpty()
                                                      ? QStringList{"结果"}
                                                      : result.columns);
                for (const auto &row : result.rows) {
                    QList<QStandardItem *> items;
                    for (const auto &value : row)
                        items
                            << cell(value.isNull() ? "NULL" : value.toString());
                    trace_->appendRow(items);
                }
                if (!result.error.isEmpty())
                    appendOutput(result.error);
                else if (result.cancelled)
                    appendOutput("执行已停止");
                else
                    appendOutput(
                        QString("执行完成，返回 %1 行，影响 %2 行%3")
                            .arg(result.rows.size())
                            .arg(result.affectedRows)
                            .arg(result.truncated ? "（结果已截断）" : ""));
                panels_->setCurrentIndex(7);
            });
    for (auto pair : QVector<QPair<QToolButton *, QString>>{
             {output, "自动发现定义光标之前的参数 / "
                      "声明，勾选后插入；不会自动保存例程"},
             {log, "插入带本次 run_id 的日志写入语句"},
             {create, "预览并执行建表 SQL；不自动修改例程"},
             {selection,
              "在独立连接执行定义编辑器选区；局部变量和临时上下文不共享"},
             {copy, "复制例程、调用参数、行号和变量快照"},
             {check_, "检测组件、权限和连接条件"},
             {collapse_, "折叠 / 展开辅助面板；拖动分隔条调整高度"},
             {guide, "重新显示三步使用引导"}})
        pair.first->setToolTip(pair.second);
    updateControls();
}
bool DebugPane::active() const {
    return controller_->busy() || controller_->active();
}
void DebugPane::stop() { controller_->stop(); }
void DebugPane::setContext(const navidog::ConnectionProfile &profile,
                           const navidog::SourceDefinition &definition) {
    if (active())
        return;
    profile_ = profile;
    mysqlTestProfile_.reset();
    definition_ = definition;
    capabilities_ =
        navidog::debugCapabilities(profile.driver, profile.serverVersion);
    start_ = {};
    start_.definition = definition;
    snapshot_ = {};
    frame_ = 0;
    code_->setDiagnosticContext(profile.driver);
    code_->setPlainText(routineBody(definition, profile.driver));
    const bool splTrace = navidog::supportsSplFileTrace(profile.driver);
    const bool jdbcTrace = navidog::supportsJdbcRoutineTrace(profile.driver);
    const bool canInsert = navidog::canInsertRoutineTrace(profile.driver,definition) &&
        (!splTrace || navidog::canTraceSplDefinition(definition));
    source_->setDebugAssistanceEnabled(canInsert, splTrace, jdbcTrace);
    if (splTrace)
        status_->setText(navidog::canTraceSplDefinition(definition) ? "SPL 追踪就绪" : "请读取原生 SPL 例程定义");
    capability_->setText(navidog::debugLevelName(capabilities_.level) + " · " +
                         capabilities_.summary);
    renderBreakpoints();
    updateControls();
}
void DebugPane::activate(const navidog::ConnectionProfile &profile,
                         const navidog::SourceDefinition &definition) {
    if (active())
        return;
    setContext(profile, definition);
    if (navidog::supportsSplFileTrace(profile.driver)) {
        emit activated();
        collapse_->setChecked(true);
        panels_->setCurrentWidget(splTraceOutput_);
        return;
    }
    if (navidog::supportsJdbcRoutineTrace(profile.driver)) {
        emit activated();
        collapse_->setChecked(true);
        panels_->setCurrentWidget(output_);
        return;
    }
    if (capabilities_.backend == navidog::DebugBackend::None ||
        capabilities_.backend == navidog::DebugBackend::SqlServerExternal) {
        showAssistance();
        if (capabilities_.backend == navidog::DebugBackend::SqlServerExternal)
            inspect();
        return;
    }
    emit activated();
    if (!guideSeen_ ||
        QSettings().value("debugger/replayGuide", false).toBool()) {
        QSettings().setValue("debugger/replayGuide", false);
        showGuide();
    }
    inspect();
}
bool DebugPane::supportsMySqlTestCopy() const {
    return navidog::supportsMySqlTestCopy(profile_.driver) &&
           navidog::isRoutineObject(definition_.node.kind) && definition_.exists;
}
void DebugPane::activateMySqlTestCopy(navidog::ConnectionProfile profile) {
    if (active() || profile.driver != profile_.driver || !supportsMySqlTestCopy() ||
        source_->toPlainText() != definition_.sql)
        return;
    mysqlTestProfile_ = std::move(profile);
    capabilities_ = {};
    capabilities_.backend = navidog::DebugBackend::MySqlTestCopy;
    capabilities_.level = navidog::DebugLevel::Limited;
    snapshot_ = {};
    frame_ = 0;
    code_->setPlainText(definition_.sql);
    renderBreakpoints();
    emit activated();
    inspect();
}
void DebugPane::inspect() {
    if (source_->toPlainText() != definition_.sql && definition_.exists) {
        appendOutput("请先保存或重新读取例程定义，再启动交互调试。");
        return;
    }
    if (!active())
        controller_->inspect(mysqlTestProfile_ ? *mysqlTestProfile_ : profile_,
                             definition_.node, mysqlTestProfile_.has_value());
}
void DebugPane::appendOutput(const QString &text) {
    emit notice(text.left(4096));
    output_->appendPlainText(
        QDateTime::currentDateTime().toString("HH:mm:ss ") + text.left(32768));
}
void DebugPane::updateControls() {
    const bool busy = controller_->busy(),
               paused = controller_->active() &&
                        snapshot_.state == navidog::DebugState::Paused;
    const bool native =
        capabilities_.backend != navidog::DebugBackend::None &&
        capabilities_.backend != navidog::DebugBackend::SqlServerExternal;
    const bool mysqlCopy =
        capabilities_.backend == navidog::DebugBackend::MySqlTestCopy;
    for (auto *b : {startButton_, into_, over_, out_, stop_, check_}) {
        const bool visible =
            native && (!mysqlCopy || (b != over_ && b != out_));
        b->setProperty("overflowExcluded", !visible);
        b->setVisible(visible);
    }
    const bool chooseTestCopy = supportsMySqlTestCopy();
    mysqlCopyButton_->setProperty("overflowExcluded", !chooseTestCopy);
    mysqlCopyButton_->setVisible(chooseTestCopy);
    mysqlCopyButton_->setEnabled(!busy && !controller_->active());
    const bool spl = navidog::supportsSplFileTrace(profile_.driver);
    const bool jdbcTrace = navidog::supportsJdbcRoutineTrace(profile_.driver);
    keymap_->setVisible(!spl && !jdbcTrace);
    const bool loadedSpl = spl && navidog::canTraceSplDefinition(definition_);
    const bool writableSpl = loadedSpl && !profile_.readOnly && !profile_.http.enabled &&
        !definition_.creationContext.value("readOnlyDefinition").toBool();
    auto showControl = [](QToolButton *button, bool visible) {
        button->setProperty("overflowExcluded", !visible);
        button->setVisible(visible);
    };
    for (auto *button : {logButton_, createLogButton_, selectionButton_})
        showControl(button, !spl && !jdbcTrace);
    showControl(outputButton_, (!spl || loadedSpl) && navidog::canInsertRoutineTrace(profile_.driver,definition_));
    outputButton_->setText(spl ? "插入变量追踪" : "插入调试输出");
    outputButton_->setEnabled((!spl && !jdbcTrace) || writableSpl ||
        (jdbcTrace && !profile_.readOnly && !profile_.http.enabled &&
         !definition_.creationContext.value("readOnlyDefinition").toBool()));
    for (auto *button : {splStartButton_, splStopButton_, splOpenButton_})
        showControl(button, spl);
    showControl(splCallButton_, spl || jdbcTrace);
    const bool trinoTrial=profile_.driver == navidog::DatabaseKind::Trino;
    splCallButton_->setText(trinoTrial ? "试跑函数草稿" : jdbcTrace ? "跟踪例程调用" : "生成调用 SQL");
    splStartButton_->setEnabled(writableSpl);
    splStopButton_->setEnabled(writableSpl);
    const bool callableJdbcTrace = jdbcTrace && definition_.exists &&
        !profile_.readOnly && !profile_.http.enabled;
    splCallButton_->setEnabled((loadedSpl || callableJdbcTrace) &&
        (trinoTrial || source_->toPlainText() == definition_.sql));
    code_->setVisible(native);
    code_->setProperty("debugWatchUnavailable", mysqlCopy);
    bpView_->setColumnHidden(3, mysqlCopy);
    bpView_->setColumnHidden(4, mysqlCopy);
    for (int i = 0; i < 5; ++i)
        panels_->setTabVisible(i, native && (!mysqlCopy || (i != 2 && i != 3)));
    panels_->setTabVisible(7, !spl && !jdbcTrace);
    panels_->setTabVisible(panels_->indexOf(splTraceOutput_), spl);
    if (!native && panels_->currentIndex() < 5) {
        if (spl) panels_->setCurrentWidget(splTraceOutput_);
        else if (jdbcTrace) panels_->setCurrentWidget(output_);
        else panels_->setCurrentIndex(7);
    }
    startButton_->setText(paused ? "继续" : "启动调试");
    startButton_->setEnabled(
        !busy && (paused || capabilities_.ready &&
                                source_->toPlainText() == definition_.sql));
    into_->setEnabled(!busy && paused);
    over_->setEnabled(!busy && paused && !mysqlCopy);
    out_->setEnabled(!busy && paused && !mysqlCopy);
    stop_->setEnabled(busy || paused);
    check_->setEnabled(!busy && !controller_->active());
    bpView_->setEnabled(!busy);
    keymap_->setEnabled(!busy);
}
void DebugPane::updateKeymap() {
    const bool traditional = keymap_->currentIndex() == 1;
    const auto continueKey = QString(traditional ? "F9" : "F5"),
               overKey = QString(traditional ? "F8" : "F10"),
               intoKey = QString(traditional ? "F7" : "F11"),
               outKey = QString(traditional ? "Shift+F8" : "Shift+F11");
    for (auto pair :
         QVector<QPair<QToolButton *, QString>>{{startButton_, continueKey},
                                                {over_, overKey},
                                                {into_, intoKey},
                                                {out_, outKey},
                                                {stop_, "Shift+F5"}}) {
        pair.first->setShortcut(QKeySequence(pair.second));
        for (auto *action : pair.first->actions())
            action->setShortcutContext(Qt::WidgetWithChildrenShortcut);
    }
    // QToolButton shortcuts are window-scoped; use explicit widget-scoped
    // actions.
    for (auto *shortcut :
         findChildren<QShortcut *>(QString{}, Qt::FindDirectChildrenOnly))
        delete shortcut;
    for (auto pair :
         QVector<QPair<QToolButton *, QString>>{{startButton_, continueKey},
                                                {over_, overKey},
                                                {into_, intoKey},
                                                {out_, outKey},
                                                {stop_, "Shift+F5"}}) {
        pair.first->setShortcut({});
        auto *shortcut = new QShortcut(QKeySequence(pair.second), this);
        shortcut->setContext(Qt::WidgetWithChildrenShortcut);
        connect(shortcut, &QShortcut::activated, pair.first,
                &QToolButton::click);
    }
    startButton_->setToolTip("启动 / 继续（" + continueKey +
                             "）：运行到断点或结束");
    over_->setToolTip("逐过程（" + overKey + "）：完整执行当前调用");
    into_->setToolTip("逐语句（" + intoKey + "）：进入被调用例程");
    out_->setToolTip("跳出（" + outKey +
                     "）：返回调用者；PostgreSQL 通过逐过程推进实现");
    stop_->setToolTip("停止（Shift+F5）：终止会话，不可恢复");
}
void DebugPane::start() {
    if (controller_->busy())
        return;
    if (controller_->active()) {
        controller_->advance(navidog::DebugCommand::Continue);
        return;
    }
    if (!capabilities_.ready)
        return;
    if (capabilities_.backend == navidog::DebugBackend::MySqlTestCopy) {
        startMySqlTestCopy();
        return;
    }
    if (capabilities_.backend == navidog::DebugBackend::InterSystems) {
        navidog::ui::Dialog launch(this);
        launch.setObjectName("atelierDebugStart");
        launch.setWindowTitle("启动 ObjectScript 调试");
        launch.resize(590,420);
        auto* layout=new QVBoxLayout(&launch);
        auto* help=new QLabel("填写输入参数。数值类型按原值传入，文本类型保留原样。"
                              "例程在独立调试进程运行，已提交的操作无法撤回。");
        help->setWordWrap(true);
        layout->addWidget(help);
        auto* parameters=new QFormLayout;
        layout->addLayout(parameters);
        QVector<QLineEdit*> inputs;
        for (const auto& parameter:definition_.parameters) {
            if (parameter.name=="RETURN" || parameter.detail.section(' ',0,0).toUpper()!="IN") continue;
            auto* value=new navidog::ui::TextInput;
            value->setMaxLength(4096);
            parameters->addRow(parameter.name+"  "+parameter.detail,value);
            inputs<<value;
        }
        auto* preview=new QPlainTextEdit;
        preview->setReadOnly(true);
        preview->setMaximumHeight(90);
        preview->setObjectName("atelierDebugInvocation");
        layout->addWidget(preview);
        auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
        auto* run=buttons->button(QDialogButtonBox::Ok);
        run->setText("启动调试");
        layout->addWidget(buttons);
        connect(buttons,&QDialogButtonBox::accepted,&launch,&QDialog::accept);
        connect(buttons,&QDialogButtonBox::rejected,&launch,&QDialog::reject);
        QVector<QVariant> values;
        const auto update=[&] {
            values.clear();
            for (const auto* input:inputs) values<<input->text();
            try {
                preview->setPlainText(navidog::interSystemsDebugInvocation(definition_,values));
                run->setEnabled(true);
            } catch (const std::exception& e) {
                preview->setPlainText(QString::fromUtf8(e.what()));
                run->setEnabled(false);
            }
        };
        for (auto* input:inputs) connect(input,&QLineEdit::textChanged,&launch,update);
        update();
        if (launch.exec()!=QDialog::Accepted) return;
        start_={};
        start_.definition=definition_;
        start_.objectScriptArguments=values;
        frame_=0;
        snapshot_.state=navidog::DebugState::Starting;
        appendOutput("启动 ObjectScript 调试进程…");
        controller_->start(start_,breakpoints_,watches_);
        return;
    }
    navidog::ui::Dialog dialog(this);
    dialog.setObjectName("debugStartDialog");
    dialog.setWindowTitle("启动例程调试");
    dialog.resize(760, 600);
    auto *layout = new QVBoxLayout(&dialog);
    auto *mode = new navidog::ui::Select;
    mode->addItems(
        {"直接调试：在独立会话调用例程", "上下文调试：等待 / 附加其他会话"});
    layout->addWidget(mode);
    auto *params = new QStandardItemModel(&dialog);
    params->setHorizontalHeaderLabels(
        {"参数", "类型 / 模式", "SQL 值 / 表达式"});
    auto *paramView = new QTreeView;
    paramView->setObjectName("debugStartParameters");
    paramView->setModel(params);
    paramView->header()->setStretchLastSection(true);
    const bool oracle = profile_.driver == navidog::DatabaseKind::Oracle;
    const bool dameng = capabilities_.backend == navidog::DebugBackend::Dameng;
    const bool yashan = capabilities_.backend == navidog::DebugBackend::YashanDb;
    const bool jdbc = dameng || yashan || profile_.driver==navidog::DatabaseKind::Oscar;
    if (!capabilities_.context) mode->removeItem(1);
    const bool postgres = (navidog::usesPostgresCatalogDdl(profile_.driver) || profile_.driver==navidog::DatabaseKind::YugabyteDb) &&
        definition_.creationContext.contains("pgCallOverloaded");
    for (int index = 0; index < definition_.parameters.size(); ++index) {
        const auto& p = definition_.parameters[index];
        if (p.name != "RETURN") {
            const bool input = (jdbc || postgres) ? navidog::jdbcRoutineInput(p) : !oracle || navidog::oracleRoutineInput(p);
            auto *value = new QStandardItem(input
                ? ((oracle || jdbc) && p.tableProperties.value("defaulted").toBool() ? QString("DEFAULT") : QString("NULL"))
                : QString("调用后返回"));
            value->setEditable(input);
            if (input) value->setData(index, Qt::UserRole);
            params->appendRow({cell(p.name), cell(p.detail), value});
        }
    }
    layout->addWidget(paramView);
    auto *invocation = new SqlEditor;
    invocation->setSqlToolsEnabled(false, false);
    invocation->setHighlightDialect(navidog::compilerDialectFor(profile_.driver)
        .value_or(navidog::sql::compiler::Dialect::PostgreSQL));
    invocation->setObjectName("debugInvocation");
    const auto postgresInvocation = [this, params] {
        using Mode = navidog::JdbcRoutineArgumentMode;
        QHash<int,navidog::JdbcRoutineArgument> args;
        for (int row = 0; row < params->rowCount(); ++row) {
            const auto* value = params->item(row,2);
            if (!value->isEditable()) continue;
            const auto text = value->text();
            const auto marker = text.trimmed().toUpper();
            args.insert(value->data(Qt::UserRole).toInt(),{
                marker == "NULL" ? Mode::Null : marker == "DEFAULT" ? Mode::Default : Mode::Value, text});
        }
        return navidog::postgresRoutineCallSql(definition_,args);
    };
    QString templateSql;
    try {
        if (navidog::usesGaussJdbc(profile_.driver)) {
            const auto quote = [this](QString name) {
                return navidog::quoteIdentifier(name, profile_.driver);
            };
            QStringList args;
            for (auto type :
                 definition_.node.detail.split(',', Qt::SkipEmptyParts))
                args << "NULL::" + type.trimmed();
            templateSql =
                QString(definition_.node.kind == "procedure" ? "CALL "
                                                             : "SELECT ") +
                quote(definition_.node.schema) + "." +
                quote(definition_.node.object) + "(" + args.join(", ") + ");";
        } else if (oracle || jdbc) {
            QHash<int, QString> inputs;
            for (int row = 0; row < params->rowCount(); ++row) {
                const auto* value = params->item(row, 2);
                if (value->isEditable()) inputs.insert(value->data(Qt::UserRole).toInt(), value->text());
            }
            templateSql = jdbc ? navidog::jdbcDebugCallSql(profile_.driver, definition_, inputs)
                                  : navidog::oracleRoutineCallSql(profile_, definition_, inputs);
        } else if (postgres) templateSql = postgresInvocation();
        else
            templateSql = navidog::sourceCallSql(profile_, definition_);
    } catch (...) {
        templateSql = navidog::usesGaussJdbc(profile_.driver)
                          ? "CALL " + definition_.node.object + "();"
                          : "";
    }
    invocation->setPlainText(templateSql);
    layout->addWidget(new QLabel("调用 SQL（请核对参数；可直接编辑完整调用）"));
    layout->addWidget(invocation, 1);
    auto* invocationError = new QLabel;
    invocationError->setTextFormat(Qt::PlainText);
    invocationError->setWordWrap(true);
    invocationError->hide();
    layout->addWidget(invocationError);
    connect(params, &QStandardItemModel::itemChanged, &dialog,
            [=, this](QStandardItem *item) {
                if (item->column() != 2)
                    return;
                if (postgres) {
                    try {
                        invocation->setPlainText(postgresInvocation());
                        invocationError->hide();
                    } catch (const std::exception& error) {
                        invocation->clear();
                        invocationError->setText(QString::fromUtf8(error.what()));
                        invocationError->show();
                    }
                    return;
                }
                if (oracle || jdbc) {
                    QHash<int, QString> inputs;
                    for (int row = 0; row < params->rowCount(); ++row) {
                        const auto* value = params->item(row, 2);
                        if (value->isEditable()) inputs.insert(value->data(Qt::UserRole).toInt(), value->text());
                    }
                    try {
                        invocation->setPlainText(jdbc ? navidog::jdbcDebugCallSql(profile_.driver, definition_, inputs)
                                                       : navidog::oracleRoutineCallSql(profile_, definition_, inputs));
                        invocationError->hide();
                    } catch (const std::exception& error) {
                        invocation->clear();
                        invocationError->setText(QString::fromUtf8(error.what()));
                        invocationError->show();
                    }
                    return;
                }
                auto sql = templateSql;
                int search = 0;
                for (int i = 0; i < params->rowCount(); ++i) {
                    const auto value = params->item(i, 2)->text().trimmed();
                    auto pos = sql.indexOf("NULL", search, Qt::CaseSensitive);
                    if (pos < 0)
                        break;
                    sql.replace(pos, 4, value.isEmpty() ? "NULL" : value);
                    search = pos + value.size();
                }
                invocation->setPlainText(sql);
            });
    auto *attach = new navidog::ui::TextInput;
    attach->setObjectName("debugAttachId");
    attach->setPlaceholderText(
        capabilities_.backend == navidog::DebugBackend::Oracle
            ? "外部会话调试 ID（INITIALIZE 返回值）"
        : capabilities_.backend == navidog::DebugBackend::OpenGauss
            ? "turn_on 返回的节点名"
            : "目标 backend PID（可空；空表示任意调用会话）");
    auto *port = new navidog::ui::NumberInput;
    port->setRange(0, 65535);
    port->setPrefix("端口 ");
    port->setVisible(false);
    attach->hide();
    layout->addWidget(attach);
    layout->addWidget(port);
    auto *help =
        new QLabel(yashan ? "崖山 JDBC 独立会话会回滚未提交的事务。监视可读取当前帧变量。" :
                   dameng ? "dmdbg 在独立会话执行调用。例程可以提交事务，监视支持变量、成员和数组下标。" :
                   "直接调试使用独立目标连接，完成或停止后回滚未提交事务。例程"
                   "内显式提交、DDL "
                   "隐式提交等已提交操作无法撤销。监视中的函数在控制连接执行。"
                   "上下文调试会暂停调用者，事务提交由原调用者决定。");
    help->setWordWrap(true);
    help->setTextFormat(Qt::PlainText);
    layout->addWidget(help);
    auto *contextHelp = new QPlainTextEdit;
    contextHelp->setReadOnly(true);
    contextHelp->setMaximumHeight(90);
    contextHelp->hide();
    contextHelp->setPlainText(
        capabilities_.backend == navidog::DebugBackend::Oracle
            ? "在目标会话：调用 DBMS_DEBUG.INITIALIZE 取得 ID；执行 "
              "DBMS_DEBUG.DEBUG_ON；再调用目标例程。将 ID "
              "填入此处附加；需要目标会话配合。"
        : capabilities_.backend == navidog::DebugBackend::OpenGauss
            ? "在目标会话：SELECT * FROM "
              "dbe_pldebugger.turn_on(例程OID);"
              "\n填写返回的节点和端口，然后执行目标例程并在此附加。"
            : "为当前例程注册全局入口断点，等待其他会话调用。可填写 backend "
              "PID 限定调用者。等待最多 60 秒，可随时停止。");
    layout->addWidget(contextHelp);
    connect(mode, qOverload<int>(&QComboBox::currentIndexChanged), &dialog,
            [=, this](int index) {
                attach->setVisible(index == 1);
                port->setVisible(index == 1 &&
                                 capabilities_.backend ==
                                     navidog::DebugBackend::OpenGauss);
                contextHelp->setVisible(index == 1);
                paramView->setEnabled(index == 0);
                invocation->setEnabled(index == 0);
            });
    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("启动调试");
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;
    start_ = {};
    start_.definition = definition_;
    start_.invocation = invocation->toPlainText();
    start_.inContext = mode->currentIndex() == 1;
    start_.attachId = attach->text().trimmed();
    start_.attachNode = attach->text().trimmed();
    start_.attachPort = port->value();
    start_.targetPid = attach->text().toInt();
    frame_ = 0;
    snapshot_.state = start_.inContext ? navidog::DebugState::Waiting
                                       : navidog::DebugState::Starting;
    appendOutput(start_.inContext ? "等待目标会话…" : "启动独立目标会话…");
    controller_->start(start_, breakpoints_, watches_);
}
void DebugPane::startMySqlTestCopy() {
    if (!mysqlTestProfile_)
        return;
    navidog::ui::Dialog dialog(this);
    dialog.setObjectName("mysqlTestCopyStart");
    dialog.setWindowTitle("启动测试副本");
    auto *layout = new QVBoxLayout(&dialog);
    auto *target = new QLabel("测试库 " + mysqlTestProfile_->name + " / " +
                              mysqlTestProfile_->database);
    target->setTextFormat(Qt::PlainText);
    layout->addWidget(target);
    auto *help = new QLabel(
        "在测试库创建临时调试对象。输入参数按例程类型转换，勾选 NULL "
        "可传入空值。结束时回滚未提交事务并删除调试对象。");
    help->setWordWrap(true);
    layout->addWidget(help);
    auto *params = new QStandardItemModel(&dialog);
    params->setHorizontalHeaderLabels(
        {"参数", "类型 / 模式", "输入值", "NULL"});
    for (const auto &parameter : definition_.parameters) {
        if (parameter.detail.startsWith("RETURN ")) continue;
        auto *value = new QStandardItem;
        auto *null = cell({});
        null->setCheckable(true);
        null->setCheckState(Qt::Checked);
        const bool output = parameter.detail.startsWith("OUT ");
        value->setEditable(!output);
        null->setEnabled(!output);
        params->appendRow(
            {cell(parameter.name), cell(parameter.detail), value, null});
    }
    if (params->rowCount()) {
        auto *view = new QTreeView;
        view->setObjectName("mysqlTestCopyParameters");
        view->setModel(params);
        view->setRootIsDecorated(false);
        view->setAlternatingRowColors(true);
        view->header()->setSectionResizeMode(2, QHeaderView::Stretch);
        layout->addWidget(view);
        connect(
            params, &QStandardItemModel::itemChanged, &dialog,
            [params](QStandardItem *item) {
                if (item->column() == 2)
                    params->item(item->row(), 3)->setCheckState(Qt::Unchecked);
            });
    }
    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("启动测试副本");
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec() != QDialog::Accepted)
        return;
    start_ = {};
    start_.definition = definition_;
    start_.invocation = "测试库 " + mysqlTestProfile_->name + " / " +
                        mysqlTestProfile_->database;
    for (int i = 0; i < params->rowCount(); ++i) {
        const bool isNull = params->item(i, 3)->checkState() == Qt::Checked;
        const auto value = params->item(i, 2)->text();
        start_.mysqlArguments << (isNull ? QVariant{} : QVariant(value));
        start_.invocation += "\n" + params->item(i, 0)->text() + " = " +
                             (isNull ? "NULL" : value.left(4096));
    }
    frame_ = 0;
    snapshot_.state = navidog::DebugState::Starting;
    appendOutput("正在创建并启动测试副本…");
    controller_->start(start_, breakpoints_, {});
}
void DebugPane::applySnapshot(const navidog::DebugSnapshot &snapshot) {
    snapshot_ = snapshot;
    frame_ = snapshot.selectedFrame;
    status_->setText(navidog::debugStateName(snapshot.state) +
                     (snapshot.routine.isEmpty()
                          ? QString{}
                          : " · " + snapshot.routine + ":" +
                                QString::number(snapshot.line)));
    variables_->removeRows(0, variables_->rowCount());
    parameters_->removeRows(0, parameters_->rowCount());
    watchModel_->removeRows(0, watchModel_->rowCount());
    stack_->removeRows(0, stack_->rowCount());
    for (const auto &v : snapshot.variables)
        variableRows(
            (v.parameter ? parameters_ : variables_)->invisibleRootItem(), v);
    for (const auto &v : snapshot.watches)
        variableRows(watchModel_->invisibleRootItem(), v);
    for (const auto &frame : snapshot.frames) {
        auto *item = cell(frame.routine + " : " + QString::number(frame.line));
        item->setData(frame.index, Qt::UserRole);
        auto font = item->font();
        font.setBold(frame.index == 0);
        item->setFont(font);
        stack_->appendRow({item, cell(frame.arguments)});
    }
    if (!snapshot.source.isEmpty() && snapshot.source != code_->toPlainText())
        code_->setPlainText(snapshot.source);
    const bool paused = snapshot.state == navidog::DebugState::Paused;
    int line = snapshot.line;
    for (const auto &frame : snapshot.frames)
        if (frame.index == snapshot.selectedFrame)
            line = frame.line;
    code_->setDebugExecutionLine((paused || !snapshot.error.isEmpty()) &&
                                         snapshot.selectedFrame == 0
                                     ? line
                                     : 0,
                                 snapshot.error);
    if (paused && line > 0) {
        auto block = code_->document()->findBlockByNumber(line - 1);
        if (block.isValid()) {
            code_->setTextCursor(QTextCursor(block));
            code_->centerCursor();
        }
    }
    inlineError_->setText(snapshot.error);
    inlineError_->setVisible(!snapshot.error.isEmpty());
    if (!snapshot.error.isEmpty()) {
        appendOutput(snapshot.error);
        if (!paused)
            panels_->setCurrentIndex(6);
    } else if (paused && panels_->currentIndex() == 5)
        panels_->setCurrentIndex(0);
    if (!paused) {
        if (snapshot.error.isEmpty())
            code_->setDebugExecutionLine(0);
        capabilities_.ready = false;
    }
    if (!snapshot.output.isEmpty())
        appendOutput(snapshot.output);
    renderBreakpoints();
    updateControls();
    emit activityChanged();
}
QString DebugPane::sourceKey() const {
    return snapshot_.sourceKey.isEmpty() ? definition_.node.key
                                         : snapshot_.sourceKey;
}
QString DebugPane::sourceRoutine() const {
    for (const auto &f : snapshot_.frames)
        if (f.index == frame_)
            return f.routine;
    return definition_.node.object;
}
QString DebugPane::sourceSchema() const {
    for (const auto &f : snapshot_.frames)
        if (f.index == frame_ && !f.schema.isEmpty())
            return f.schema;
    return definition_.node.schema;
}
void DebugPane::renderBreakpoints() {
    updating_ = true;
    bpModel_->removeRows(0, bpModel_->rowCount());
    QMap<int, QPair<bool, QString>> markers;
    for (const auto &b : breakpoints_) {
        auto *enabled = cell({});
        enabled->setCheckable(true);
        enabled->setCheckState(b.enabled ? Qt::Checked : Qt::Unchecked);
        bpModel_->appendRow(
            {enabled, cell(b.schema + "." + b.routine),
             cell(QString::number(b.line)), cell(b.condition),
             cell(b.hitCount ? QString::number(b.hitCount) : "每次")});
        if ((!sourceKey().isEmpty() && b.key == sourceKey()) ||
            (b.routine == sourceRoutine() && b.schema == sourceSchema()))
            markers[b.line] = {
                b.enabled,
                b.condition +
                    (b.hitCount
                         ? "\n第 " + QString::number(b.hitCount) + " 次命中暂停"
                         : "")};
    }
    code_->setDebugBreakpoints(markers);
    updating_ = false;
}
void DebugPane::toggleBreakpoint(int line, bool disable) {
    if (controller_->busy() ||
        capabilities_.backend == navidog::DebugBackend::None ||
        capabilities_.backend == navidog::DebugBackend::SqlServerExternal)
        return;
    auto key = sourceKey();
    for (int i = 0; i < breakpoints_.size(); ++i)
        if (breakpoints_[i].line == line && breakpoints_[i].key == key &&
            breakpoints_[i].routine == sourceRoutine()) {
            if (disable)
                breakpoints_[i].enabled = !breakpoints_[i].enabled;
            else
                breakpoints_.removeAt(i);
            renderBreakpoints();
            sync();
            emit changed();
            return;
        }
    if (capabilities_.backend == navidog::DebugBackend::MySqlTestCopy &&
        !snapshot_.executableLines.isEmpty() &&
        !snapshot_.executableLines.contains(line)) {
        appendOutput(QString("第 %1 行没有可暂停的语句。").arg(line));
        return;
    }
    navidog::DebugBreakpoint b;
    b.key = key;
    b.routine = sourceRoutine();
    b.schema = sourceSchema();
    b.line = line;
    breakpoints_ << b;
    renderBreakpoints();
    sync();
    emit changed();
}
void DebugPane::editBreakpoint(int row) {
    if (controller_->busy() || row < 0 || row >= breakpoints_.size() ||
        capabilities_.backend == navidog::DebugBackend::MySqlTestCopy ||
        capabilities_.backend == navidog::DebugBackend::Dameng ||
        capabilities_.backend == navidog::DebugBackend::YashanDb)
        return;
    navidog::ui::Dialog dialog(this);
    dialog.setWindowTitle("断点条件");
    auto *layout = new QFormLayout(&dialog);
    auto *condition = new navidog::ui::TextInput;
    condition->setText(breakpoints_[row].condition);
    condition->setMaxLength(4096);
    auto *count = new navidog::ui::NumberInput;
    count->setRange(0, 1000000000);
    count->setSpecialValueText("每次");
    count->setValue(breakpoints_[row].hitCount);
    layout->addRow(capabilities_.backend==navidog::DebugBackend::InterSystems ?
        "ObjectScript 条件" : "布尔表达式（暂停快照求值）", condition);
    layout->addRow("仅第 N 次到达时暂停", count);
    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;
    breakpoints_[row].condition = condition->text();
    breakpoints_[row].hitCount = count->value();
    renderBreakpoints();
    sync();
    emit changed();
}
void DebugPane::sync() {
    if (controller_->active() && !controller_->busy())
        controller_->refresh(frame_, breakpoints_, watches_);
}
void DebugPane::addWatch() {
    if (watches_.size() >= 128 ||
        capabilities_.backend == navidog::DebugBackend::MySqlTestCopy)
        return;
    bool ok = false;
    auto selection = code_->textCursor().selectedText();
    auto expression =
        QInputDialog::getText(
            this, "添加监视",
            "变量或 SQL 表达式（使用暂停快照；函数在控制连接执行）",
            QLineEdit::Normal, selection, &ok)
            .trimmed();
    if (!ok || expression.isEmpty() || expression.size() > 4096 ||
        watches_.contains(expression))
        return;
    watches_ << expression;
    watchModel_->appendRow({cell(expression), cell({}), cell("等待暂停")});
    sync();
    emit changed();
}
void DebugPane::insertOutput(bool log) {
    if (source_->isReadOnly()) {
        appendOutput("当前定义只读或尚未载入，不能插入调试语句。");
        return;
    }
    if (active()) {
        appendOutput("请结束交互调试后修改例程定义。");
        return;
    }
    if (navidog::supportsSplFileTrace(profile_.driver) &&
        (log || !navidog::canTraceSplDefinition(definition_)))
        return;
    auto candidates = navidog::discoverDebugVariables(
        source_->toPlainText(), profile_.driver,
        source_->textCursor().blockNumber() + 1, definition_.parameters);
    navidog::ui::Dialog dialog(this);
    dialog.setObjectName("debugVariablePicker");
    dialog.setWindowTitle(log ? "选择写入日志的变量" : "选择输出变量");
    dialog.resize(500, 440);
    auto *layout = new QVBoxLayout(&dialog);
    auto *help = new QLabel("从参数与光标前的声明中发现候选变量；请核对嵌套作用"
                            "域与条件分支。可补充未识别的变量路径。");
    help->setWordWrap(true);
    layout->addWidget(help);
    auto *list = new QListWidget;
    for (const auto &v : candidates) {
        auto *item = new QListWidgetItem(v.name + " · " + v.type, list);
        item->setData(Qt::UserRole, v.name);
        item->setFlags(item->flags() | Qt::ItemIsUserCheckable);
        item->setCheckState(Qt::Unchecked);
    }
    layout->addWidget(list);
    auto *manual = new navidog::ui::TextInput;
    manual->setPlaceholderText("可选：补充变量路径，逗号分隔");
    layout->addWidget(manual);
    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return;
    QStringList names;
    for (int i = 0; i < list->count(); ++i)
        if (list->item(i)->checkState() == Qt::Checked)
            names << list->item(i)->data(Qt::UserRole).toString();
    for (auto s : manual->text().split(',', Qt::SkipEmptyParts))
        names << s.trimmed();
    names.removeDuplicates();
    if (names.isEmpty())
        return;
    try {
        auto sql =
            log ? navidog::debugLogInsertSql(profile_.driver, runId_,
                                             definition_.node.schema + "." +
                                                 definition_.node.object,
                                             names, traceSchema())
                : navidog::debugOutputSql(profile_.driver, names,
                                          definition_.node.kind == "function");
        if (navidog::supportsSplFileTrace(profile_.driver))
            insertSplTraceSql(sql);
        else {
            emit sourceInsertionRequested(sql);
            appendOutput("已插入到定义光标位置；请核对并保存例程。" +
                         (log ? "本次追踪批次：" + runId_ : QString{}));
        }
    } catch (const std::exception &e) {
        appendOutput(QString::fromUtf8(e.what()));
    }
}
void DebugPane::executePreview(const QString &sql, const QString &title) {
    if (active())
        return;
    if (profile_.readOnly) {
        appendOutput("只读连接不能执行调试辅助语句。");
        return;
    }
    navidog::ui::Dialog dialog(this);
    dialog.setObjectName("debugSqlPreview");
    dialog.setWindowTitle(title);
    dialog.resize(720, 420);
    auto *layout = new QVBoxLayout(&dialog);
    auto *preview = new SqlReadOnlyView;
    preview->setDatabaseKind(profile_.driver);
    preview->setSourceSql(sql);
    layout->addWidget(preview);
    auto *help = new QLabel("将在独立连接执行以上 SQL。DDL "
                            "和已提交更改不会因停止而撤销。不会自动保存例程。");
    help->setWordWrap(true);
    layout->addWidget(help);
    auto *buttons =
        new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("执行 SQL");
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() == QDialog::Accepted)
        controller_->execute(profile_, sql);
}
void DebugPane::createLogTable() {
    executePreview(navidog::debugLogTableSql(profile_.driver, traceSchema()),
                   "创建调试日志表");
}
void DebugPane::loadTrace() {
    if (active())
        return;
    emit activated();
    panels_->setCurrentIndex(7);
    controller_->execute(profile_,
                         navidog::debugTraceSql(profile_.driver, runId_,
                                                traceFilter_->text().trimmed(),
                                                traceSchema()));
}
void DebugPane::insertSplTraceStart() {
    if (!navidog::canTraceSplDefinition(definition_) || source_->isReadOnly())
        return;
    bool accepted = false;
    const auto path = QInputDialog::getText(this, "SPL 追踪文件",
        "输入数据库服务器上可写的新文件路径。运行追踪前请确认文件尚不存在。",
        QLineEdit::Normal, "navidog-" + QUuid::createUuid().toString(QUuid::Id128) + ".trace",
        &accepted);
    if (!accepted)
        return;
    try {
        insertSplTraceSql(navidog::splTraceStartSql(path));
    } catch (const std::exception &error) {
        appendOutput(QString::fromUtf8(error.what()));
    }
}
void DebugPane::insertSplTraceSql(const QString &sql) {
    if (active() || !navidog::canTraceSplDefinition(definition_) || source_->isReadOnly())
        return;
    auto cursor = source_->textCursor();
    if (cursor.hasSelection() || !cursor.block().text().trimmed().isEmpty()) {
        appendOutput("请先把定义光标放在 SPL 可执行语句区的空行。");
        return;
    }
    cursor.movePosition(QTextCursor::StartOfBlock);
    source_->setTextCursor(cursor);
    emit sourceInsertionRequested(sql);
    appendOutput("已插入 SPL 追踪语句。请检查定义，并在测试环境中保存和调用。");
}
void DebugPane::openSplTrace() {
    const auto path = QFileDialog::getOpenFileName(this, "打开本地 SPL 追踪文件", {},
        "追踪文件 (*.trace *.log *.out *.txt);;所有文件 (*)");
    if (path.isEmpty())
        return;
    try {
        auto document = navidog::readScriptDocument(path);
        splTraceOutput_->setPlainText(document.text);
        collapse_->setChecked(true);
        panels_->setCurrentWidget(splTraceOutput_);
        appendOutput("已载入本地 SPL 追踪文件。");
    } catch (const std::exception &error) {
        const auto message = "无法打开追踪文件。对于其他编码，请先转成 UTF-8。\n" +
            QString::fromUtf8(error.what());
        inlineError_->setText(message);
        inlineError_->show();
        appendOutput(message);
        return;
    }
    inlineError_->hide();
}
void DebugPane::openCallQuery() {
    try {
        emit queryRequested(navidog::sourceCallSql(profile_, definition_));
    } catch (const std::exception &error) {
        appendOutput(QString::fromUtf8(error.what()));
    }
}
void DebugPane::showAssistance() {
    capability_->setText(navidog::debugLevelName(capabilities_.level) + " · " +
                         capabilities_.summary);
    checks_->removeRows(0, checks_->rowCount());
    checks_->appendRow(
        {cell("交互式调试"), cell("不可用"), cell(capabilities_.summary)});
    if (suppressAssistance_) {
        emit activated();
        panels_->setCurrentIndex(7);
        return;
    }
    auto *dialog = new navidog::ui::Dialog(this);
    dialog->setObjectName("debugAssistanceDialog");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("数据库调试能力说明");
    auto *layout = new QVBoxLayout(dialog);
    auto *label = new QLabel(capabilities_.summary);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    layout->addWidget(label);
    if (supportsMySqlTestCopy()) {
        auto *copy = new navidog::ui::Button("在测试库调试副本",
                                             "mysqlTestCopyRequested");
        copy->setToolTip(
            "为存储过程的测试副本提供断点、继续、逐语句和变量查看");
        layout->addWidget(copy);
        connect(copy, &QToolButton::clicked, this, [this, dialog] {
            dialog->close();
            emit mysqlTestCopyRequested();
        });
    }
    for (int action = 0; action < 5; ++action) {
        auto *button = new navidog::ui::Button(
            QStringList{"插入调试输出", "创建调试日志表", "插入日志写入",
                        "查看调试轨迹",
                        capabilities_.backend ==
                                navidog::DebugBackend::SqlServerExternal
                            ? "生成调用 SQL / 外部调试"
                            : "生成调用 SQL"}[action],
            "debugAssistance" + QString::number(action));
        layout->addWidget(button);
        connect(button, &QToolButton::clicked, this, [this, dialog, action] {
            dialog->close();
            if (action == 0)
                insertOutput(false);
            else if (action == 1)
                createLogTable();
            else if (action == 2)
                insertOutput(true);
            else if (action == 3)
                loadTrace();
            else
                openCallQuery();
        });
    }
    auto *suppress = new navidog::ui::CheckBox("不再提示此例程的能力说明");
    suppress->setChecked(false);
    layout->addWidget(suppress);
    connect(suppress, &QCheckBox::toggled, this, [this](bool checked) {
        suppressAssistance_ = checked;
        emit changed();
    });
    auto *close = new QDialogButtonBox(QDialogButtonBox::Close);
    layout->addWidget(close);
    connect(close, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    dialog->resize(560, 320);
    dialog->show();
}
void DebugPane::showGuide() {
    guideSeen_ = true;
    emit changed();
    auto *dialog = new navidog::ui::Dialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle("数据库调试 · 三步引导");
    auto *layout = new QVBoxLayout(dialog);
    auto *instructions = new QLabel(navidog::supportsSplFileTrace(profile_.driver) ?
        "① 在测试例程的可执行语句区插入追踪开始，可按需插入变量追踪和结束语句。\n\n"
        "② 核对并保存例程，生成调用 SQL，填入测试参数后执行。\n\n"
        "③ 从数据库服务器取回日志，在此打开、选择和复制。测试结束后移除追踪语句。"
        : profile_.driver == navidog::DatabaseKind::Trino ?
        "① 在定义页修改 SQL 函数体并保留原参数类型。\n\n"
        "② 点击“试跑函数草稿”，填写参数后执行。\n\n"
        "③ 查看返回值、错误和耗时。试跑使用当前账号的权限。"
        : profile_.driver == navidog::DatabaseKind::Redshift && definition_.node.kind == "function" ?
        "① 点击“跟踪例程调用”，并提供明确的参数值。\n\n"
        "② 执行后对照返回值或报错。\n\n"
        "③ 在调用结果的“会话跟踪”页查看 Redshift 返回的查询状态和耗时。"
        : profile_.driver == navidog::DatabaseKind::Redshift ?
        "① 在测试存储过程中插入 RAISE NOTICE 语句并保存。\n\n"
        "② 点击“跟踪例程调用”，填入参数后执行。\n\n"
        "③ 在调用结果的“会话跟踪”页查看状态、耗时和输出的变量。"
        : navidog::supportsJdbcRoutineTrace(profile_.driver) ?
        "① 在测试例程中插入变量输出并保存。\n\n"
        "② 点击“跟踪例程调用”，填入参数后执行。\n\n"
        "③ 在调用结果的“会话跟踪”页查看这次执行记录的输出。"
        : "① 在调试源码行号旁点击设置断点；Shift+单击切换启用。\n\n② "
                   "检查环境，点击启动调试，填写参数并核对调用 SQL。\n\n③ "
                   "逐语句执行，在变量 / "
                   "监视面板查看黄色的值变化标记。\n\n随时通过“使用引导”重新打"
                   "开；快捷键方案可在工具栏设置。");
    instructions->setWordWrap(true);
    layout->addWidget(instructions);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    buttons->button(QDialogButtonBox::Close)->setText("知道了 / 跳过");
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, dialog, &QDialog::close);
    dialog->show();
}
QJsonObject DebugPane::sessionState() const {
    QJsonArray bps, watches;
    for (const auto &b : breakpoints_)
        bps << navidog::debugBreakpointJson(b);
    for (const auto &expression : watches_)
        watches << expression;
    return {
        {"breakpoints", bps},
        {"watches", watches},
        {"runId", runId_},
        {"suppressAssistance", suppressAssistance_},
        {"guideSeen", guideSeen_},
        {"splitter", QString::fromLatin1(splitter_->saveState().toBase64())},
        {"panelsOpen", collapse_->isChecked()}};
}
void DebugPane::restoreState(const QJsonObject &state) {
    breakpoints_.clear();
    watches_.clear();
    for (const auto &value : state["breakpoints"].toArray()) {
        if (breakpoints_.size() >= 512)
            break;
        breakpoints_ << navidog::debugBreakpointFromJson(value.toObject());
    }
    for (const auto &value : state["watches"].toArray()) {
        if (watches_.size() >= 128)
            break;
        watches_ << value.toString().left(4096);
    }
    auto id = state["runId"].toString();
    if (QRegularExpression("^[a-fA-F0-9]{32}$").match(id).hasMatch())
        runId_ = id;
    suppressAssistance_ = state["suppressAssistance"].toBool();
    guideSeen_ = state["guideSeen"].toBool();
    splitter_->restoreState(
        QByteArray::fromBase64(state["splitter"].toString().toLatin1()));
    collapse_->setChecked(state["panelsOpen"].toBool(true));
    renderBreakpoints();
}

void DebugPane::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    keymap_->setCurrentIndex(
        QSettings().value("debugger/keymap", 0).toInt() == 1 ? 1 : 0);
    updateKeymap();
}

QString DebugPane::traceSchema() const {
    return navidog::isMySqlFamily(profile_.driver)
               ? (definition_.node.database.isEmpty()
                      ? profile_.database
                      : definition_.node.database)
               : definition_.node.schema;
}
