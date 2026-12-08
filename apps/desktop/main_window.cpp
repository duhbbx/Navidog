#include "quesail/database_tools.hpp"
#include "quesail/package_design.hpp"
#include "quesail/database_sql.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/vector_service.hpp"
#include "main_window.hpp"
#include "quesail/agent_desktop.hpp"
#include "ai_assistant.hpp"
#include "agent_mcp_settings.hpp"
#include "quesail/agent_review.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/query_data_source.hpp"
#include "query_snippet_controller.hpp"
#include "mysql_accounts_pane.hpp"
#include "server_accounts_pane.hpp"
#include "export_paths.hpp"
#include "hover_details.hpp"
#include "application_help.hpp"
#include "components.hpp"
#include "connection_controller.hpp"
#include "data_pane.hpp"
#include "editor.hpp"
#include "editor_sql_tools.hpp"
#include "er_pane.hpp"
#include "metadata_controller.hpp"
#include "namespace_dialog.hpp"
#include "quesail/credentials.hpp"
#include "quesail/database.hpp"
#include "quesail/local_store.hpp"
#include "navigation_pane.hpp"
#include "objects_pane.hpp"
#include "query_pane.hpp"
#include "query_session_controller.hpp"
#include "quick_action_icons.hpp"
#include "quick_entry_bar.hpp"
#include "result_model.hpp"
#include "source_pane.hpp"
#include "ssh_pane.hpp"
#include "redis_browser_pane.hpp"
#include "redis_workspace_tools.hpp"
#include "quesail/ssh_tunnel.hpp"
#include "debug_pane.hpp"
#include "sql_formatting.hpp"
#include "startup_timing.hpp"
#include "table_design_controller.hpp"
#include "table_pane.hpp"
#include "table_report_dialog.hpp"
#include "table_task_dialog.hpp"
#include "task_center.hpp"
#include "workspace_session_store.hpp"
#include <QRegularExpression>
#include <QAction>
#include <QApplication>
#include <QCheckBox>
#include <QClipboard>
#include <QCloseEvent>
#include <QComboBox>
#include <QCryptographicHash>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFormLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLabel>
#include <QLineEdit>
#include <QMenuBar>
#include "message_dialog.hpp"
#include <QMimeData>
#include <QScopeGuard>
#include <QSettings>
#include <QShortcut>
#include <QSignalBlocker>
#include <QSpinBox>
#include <QSplitter>
#include <QStatusBar>
#include <QTabBar>
#include <QTabWidget>
#include <QTableView>
#include <QTimer>
#include <QToolButton>
#include <QTreeWidget>
#include <QUuid>
#include <QVBoxLayout>
#include <algorithm>
#include <functional>
#include <utility>

namespace {
QString sampleQuery() {
    return "-- Quesail 示例库 · 100,000 条订单\n"
           "-- 选中一条 SQL 运行，或运行当前编辑器全部内容\n\n"
           "SELECT\n    o.order_no,\n    c.name AS customer,\n    c.city,\n    "
           "o.status,\n"
           "    ROUND(o.total_cents / 100.0, 2) AS amount,\n    o.created_at\n"
           "FROM orders AS o\nJOIN customers AS c ON c.id = o.customer_id\n"
           "WHERE o.status = 'paid'\nORDER BY o.id DESC\nLIMIT 100;";
}
QToolButton *button(const QString &text, const QString &objectName = {}) {
    return new quesail::ui::Button(text, objectName);
}
} // namespace

MainWindow::MainWindow(const QString &dataDirectory, QWidget *parent,
                       StartupTiming *startup, bool autoConnectOnStartup)
    : QMainWindow(parent), store_(quesail::localStorePath(dataDirectory)),
      service_(this), dataDirectory_(dataDirectory), startupTiming_(startup),
      autoConnectOnStartup_(autoConnectOnStartup) {

    // 记录启动的时候时间消耗
    const auto mark = [startup](const char *stage) {
        if (startup)
            startup->mark(stage);
    };

    mark("window_and_workers");

    // 获取本地的首选项
    QString preferencesWarning;
    try {
        preferences_ =
            loadApplicationSettings(quesail::localStorePath(dataDirectory_));
    } catch (const std::exception &e) {
        preferencesWarning = QString::fromUtf8(e.what());
    }

    quesail::ui::setExportDirectory(*this, preferences_.exportDirectory);
    setSqlTextAppearance(*this, preferences_.editorFontFamily,
        preferences_.editorFontSize, preferences_.editorIndentWidth);
    setSqlPreviewFormattingPath(*this, quesail::localStorePath(dataDirectory_));
    mark("application_settings");

    // 设置界面的宽高
    setWindowTitle("Quesail — 数据库工作台");
    setMinimumSize(980, 680);
    resize(1380, 900);

    // 设置主题
    quesail::ui::applyTheme(this);
    aiWorkspaceSplitter_ = new QSplitter(Qt::Horizontal);
    aiWorkspaceSplitter_->setObjectName("aiWorkspaceSplitter");
    aiWorkspaceSplitter_->setChildrenCollapsible(false);
    auto *root = new QWidget;
    auto *rootLayout = new QVBoxLayout(root);
    rootLayout->setContentsMargins(0, 0, 0, 0);
    rootLayout->setSpacing(0);
    quickEntries_ = new quesail::ui::QuickEntryBar(root);
    rootLayout->addWidget(quickEntries_);

    auto *split = new QSplitter(Qt::Horizontal);
    split->setObjectName("workspaceSplitter");
    split->setChildrenCollapsible(false);
    navigation_ = new NavigationPane(
        service_, profiles_, store_, quesail::localStorePath(dataDirectory_),
        tableSettings_,
        [this](const QJsonObject &settings) {
            return saveTableSettings(settings);
        },
        [this](quesail::ConnectionProfile &profile) {
            return promptPassword(profile);
        },
        split);
    navigation_->setObjectNavigationSettings(preferences_.objectNavigation);
    split->addWidget(navigation_);
    removeConnectionButton_ = button("删除", "removeConnection");
    removeConnectionButton_->setParent(navigation_);
    removeConnectionButton_->setEnabled(false);
    removeConnectionButton_->hide();

    // 工作区域
    auto *workspace = new QWidget;
    auto *work = new QVBoxLayout(workspace);
    work->setContentsMargins(0, 0, 0, 0);
    work->setSpacing(0);
    // Profile registry is not a shared toolbar: each query tab owns its context
    // controls.
    connection_ = new quesail::ui::Select(this);
    connection_->setObjectName("profileRegistry");
    connection_->hide();
    tabs_ = new quesail::ui::WorkspaceTabs;
    tabs_->setObjectName("queryTabs");
    tabs_->applyPreferences(preferences_.workspaceTabs);
    connect(tabs_, &quesail::ui::WorkspaceTabs::newQueryRequested, this, [this] { newQuery(); });
    auto *findTab = new QShortcut(QKeySequence("Ctrl+P"), this);
    connect(findTab, &QShortcut::activated, tabs_, [this] { tabs_->showTabPicker(); });
    metadata_ = std::make_unique<MetadataController>(
        service_, *tabs_, profiles_, quesail::localStorePath(dataDirectory_),
        preferences_.autoMetadata);
    work->addWidget(tabs_);
    using HoverDetails = quesail::ui::HoverDetails;
    auto* tabBar = tabs_->tabBar();
    auto* tabDetails = new HoverDetails(*tabBar, HoverDetails::Placement::Below,
        [this, tabBar](const QPoint& point) -> HoverDetails::Content {
            const int index = tabBar->tabAt(point);
            const auto* pane = dynamic_cast<WorkspacePane*>(tabs_->widget(index));
            if (!pane) return {};

            HoverDetails::Content content{tabBar->tabRect(index), tabBar->tabIcon(index),
                                          tabs_->tabText(index), {}};
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [pane](const auto& entry) { return entry.id == pane->profileId; });
            auto& rows = content.rows;
            if (profile != profiles_.cend()) rows.push_back({"连接", profile->name});
            if (!pane->database.isEmpty()) rows.push_back({"数据库", pane->database});
            if (const auto* query = dynamic_cast<const QueryPane*>(pane)) {
                if (!query->schema.isEmpty()) rows.push_back({"Schema", query->schema});
                if (!query->script.path.isEmpty()) rows.push_back({"文件", query->script.path});
            }
            return content;
        });
    connect(tabs_, &QTabWidget::currentChanged, tabDetails, &QWidget::hide);
    connect(tabBar, &QTabBar::tabMoved, tabDetails, &QWidget::hide);
    tabBar->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(tabBar, &QTabBar::customContextMenuRequested, this, [this, tabBar, tabDetails](const QPoint &point) {
        const int index = tabBar->tabAt(point);
        QPointer<WorkspacePane> target(dynamic_cast<WorkspacePane*>(tabs_->widget(index)));
        if (!target)
            return;
        tabDetails->hide();
        using Icon = quesail::ui::QuickActionIcon;
        QMenu menu(tabBar);
        if (QPointer<SshPane> pane(dynamic_cast<SshPane*>(target.data())); pane) {
            menu.setObjectName("sshWorkspaceTabMenu");
            quesail::ui::addIconAction(menu, Icon::Copy, "复制会话", this, [this, id = pane->profileId] {
                openSshWorkspace(id);
            })->setObjectName("sshDuplicateSession");
            auto* reconnect = quesail::ui::addIconAction(menu, Icon::Refresh, "重连", this, [pane] {
                if (pane) pane->reconnectHost();
            });
            reconnect->setEnabled(!pane->active());
            auto* disconnect = quesail::ui::addIconAction(menu, Icon::Disconnect, "断开连接", this, [pane] {
                if (pane) pane->disconnectHost();
            });
            disconnect->setObjectName("sshDisconnectSession");
            const auto sessions = pane->sessions();
            disconnect->setEnabled(std::any_of(sessions.cbegin(), sessions.cend(), [](const auto* session) {
                return session->active();
            }));
            menu.addSeparator();
        } else {
            menu.setObjectName("workspaceTabMenu");
        }
        const bool pinned = tabs_->isPinned(index);
        quesail::ui::addIconAction(menu, Icon::Protection, pinned ? "取消固定" : "固定标签页", this,
            [this, target, pinned] {
                if (target) tabs_->setPinned(tabs_->indexOf(target), !pinned);
            })->setObjectName("pinWorkspaceTab");
        menu.addSeparator();
        auto* close = quesail::ui::addIconAction(menu, Icon::Close, "关闭标签页", this, [this, target] {
            if (target) requestCloseWorkspaceTab(target);
        });
        close->setObjectName(dynamic_cast<SshPane*>(target.data()) ? "sshCloseSessionTab" : "closeCurrentWorkspaceTab");
        close->setEnabled(!pinned);
        QVector<QPointer<WorkspacePane>> others, toRight, all;
        for (int i = 0; i < tabs_->count(); ++i) {
            auto* pane = dynamic_cast<WorkspacePane*>(tabs_->widget(i));
            if (!pane || tabs_->isPinned(i))
                continue;
            all.append(pane);
            if (i != index) others.append(pane);
            if (i > index) toRight.append(pane);
        }
        const auto addBatch = [this, &menu](const QString& label, const char* name,
                                          const QVector<QPointer<WorkspacePane>>& panes) {
            auto* action = quesail::ui::addIconAction(menu, Icon::Close, label, this, [this, panes] {
                closeWorkspacePanes(panes);
            });
            action->setObjectName(name);
            action->setEnabled(!panes.isEmpty());
        };
        addBatch("关闭其他标签页", "closeOtherWorkspaceTabs", others);
        addBatch("关闭右侧标签页", "closeRightWorkspaceTabs", toRight);
        addBatch("关闭全部未固定标签页", "closeAllWorkspaceTabs", all);
        menu.exec(tabBar->mapToGlobal(point));
    });

    // 添加到工作区域
    split->addWidget(workspace);
    split->setSizes({260, 1120});
    rootLayout->addWidget(split, 1);
    aiWorkspaceSplitter_->addWidget(root);
    setCentralWidget(aiWorkspaceSplitter_);
    status_ = new QLabel("就绪");
    statusBar()->addWidget(status_, 1);
    auto* connectionsStatus = new QWidget;
    auto* connectionsLayout = new QHBoxLayout(connectionsStatus);
    connectionsLayout->setContentsMargins(0, 0, 0, 0);
    connectionsLayout->setSpacing(5);
    auto* connectionsIcon = new QLabel;
    connectionsIcon->setPixmap(quesail::ui::quickActionIcon(quesail::ui::QuickActionIcon::Plug, false)
                                   .pixmap(QSize(15, 15)));
    connectionsLayout->addWidget(connectionsIcon);
    connectionCount_ = new QLabel;
    connectionsLayout->addWidget(connectionCount_);
    statusBar()->addPermanentWidget(connectionsStatus);
    tasks_ = new quesail::BackgroundTasks(this);
    taskCenter_ = new quesail::ui::TaskCenter(*tasks_, *statusBar(), *this);
    statusBar()->setSizeGripEnabled(false);
    connectionController_ = new ConnectionController(
        service_, store_, profiles_, quesail::localStorePath(dataDirectory_),
        {[this] { return navigation_->connectionGroups(); },
         [this] {
             return workspaceCloseFlow_ || !pendingCloseTabs_.isEmpty() ||
                    !pendingEditAfterClose_.isEmpty();
         },
         [this](const QString &id) { return confirmConnectionTabClosure(id); },
         [this](quesail::DatabaseKind driver, std::function<void(QString)> resume) {
             openDriverManager(driver, std::move(resume));
         }},
        this);
    connectionController_->setSshDefaults(preferences_.sshDefaults);
    connect(connectionController_, &ConnectionController::connectionSaved, this,
            &MainWindow::handleConnectionSaved);
    connect(connectionController_, &ConnectionController::connectionsImported, this,
            [this](QVector<quesail::ConnectionGroup> groups) {
                navigation_->setConnectionGroups(std::move(groups));
                const auto current = connection_->currentData();
                const QSignalBlocker blocker(connection_);
                connection_->clear();
                for (const auto& profile : std::as_const(profiles_))
                    if (profile.driver != quesail::DatabaseKind::Ssh)
                        connection_->addItem(profile.name, profile.id);
                connection_->setCurrentIndex(connection_->findData(current));
                syncConnections();
                navigation_->rebuild();
            });
    connect(connectionController_, &ConnectionController::statusChanged, status_,
            &QLabel::setText);
    editorSqlTools_ = std::make_unique<EditorSqlTools>(
        profiles_, *metadata_, preferences_, quesail::localStorePath(dataDirectory_));
    snippets_ = new QuerySnippetController(quesail::localStorePath(dataDirectory_),*navigation_,this);
    connect(navigation_, &NavigationPane::queryLibraryRefreshRequested, this, [this] {
        try {
            snippets_->reload();
        } catch (const std::exception &error) {
            showError("刷新查询库失败", QString::fromUtf8(error.what()));
        }
    });
    connect(snippets_,&QuerySnippetController::queryRequested,this,[this](const QString &sql,const QString &profile,const QString &db){newQuery(sql,profile,db);});
    connect(snippets_,&QuerySnippetController::errorOccurred,this,&MainWindow::showError);
    connect(snippets_, &QuerySnippetController::paneRequested, this, [this](QuerySnippetPane *pane) {
        if (tabs_->indexOf(pane) < 0) {
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [pane](const auto &profile) { return profile.id == pane->profileId; });
            if (profile != profiles_.cend() && quesail::isMySqlFamily(profile->driver))
                pane->sqlEditor()->setDatabaseContext(*profile, pane->database);
            pane->setSqlTools(*editorSqlTools_);
            addWorkspaceTab(pane, pane->tabTitle(), quesail::ui::objectIcon("querySnippet"));
            metadata_->updateContext(*pane);
            connect(pane, &QuerySnippetPane::formatRequested, this, &MainWindow::formatCurrent);
            connect(pane, &QuerySnippetPane::changed, this, [this, pane] {
                const auto index = tabs_->indexOf(pane);
                if (index >= 0) tabs_->setTabText(index, pane->tabTitle());
            });
        }
        tabs_->setCurrentWidget(pane);
        pane->focusEditor();
    });
    querySessions_ = new QuerySessionController(
        service_, *connectionController_, profiles_, *tabs_,
        {[this] { return workspaceCloseFlow_; },
         [this](QueryPane &pane) {
             const QPointer<QueryPane> guarded(&pane);
             if (pane.databaseContext->property("databaseSelectable").toBool() &&
                 !changeQueryContext(&pane, QueryContextPart::Database))
                 return false;
             return guarded &&
                    (!pane.schemaContext->property("schemaSelectable").toBool() ||
                     changeQueryContext(&pane, QueryContextPart::Schema));
         },
         [this](const quesail::ConnectionProfile &profile, const QueryPane &pane) {
             if (pane.hasActiveTransaction() || pane.sessionContextChanged)
                 return quesail::MetadataSnapshotPtr{};
             return metadata_->snapshot(profile, pane.database, pane.schema);
         },
         [path = quesail::localStorePath(dataDirectory_)](const QString &profile,const QString &database,const QString &sql) {
             return expandStoredQuerySnippets(path,profile,database,sql);
         }},
        preferences_.querySafety, preferences_.queryStatementLimit, this);
    connect(querySessions_, &QuerySessionController::activityChanged,
            this, &MainWindow::refreshWorkspaceActivity);
    connect(querySessions_, &QuerySessionController::operationFinished,
            this, &MainWindow::queryFinished);
    connect(querySessions_, &QuerySessionController::statusChanged, status_, &QLabel::setText);
    connect(querySessions_, &QuerySessionController::errorOccurred, this, &MainWindow::showError);
    connect(querySessions_, &QuerySessionController::serverInfoReceived, this, &MainWindow::updateServerInfo);
    connect(querySessions_, &QuerySessionController::catalogChanged, navigation_,
            &NavigationPane::queueRefresh);
    mark("window_widgets_and_theme");

    // 加载之前的工作空间
    bool profilesLoaded = false;
    try {
        auto workspace = store_.loadWorkspace();
        profiles_ = workspace.connections;
        navigation_->setConnectionGroups(std::move(workspace.groups));
        bool migrated = false;
        for (auto &p : profiles_)
            if (p.credentialSource == quesail::CredentialSource::LocalDocker) {
                p.credentialSource = quesail::CredentialSource::Prompt;
                p.credentialContainer.clear();
                p.credentialVariable.clear();
                migrated = true;
            }
        for (auto &p : profiles_)
            migrated = quesail::useSessionCredentialsOnly(p) || migrated;
        if (migrated)
            store_.saveWorkspace({profiles_, navigation_->connectionGroups()});
        profilesLoaded = true;
    } catch (const std::exception &e) {
        status_->setText(QString::fromUtf8(e.what()));
    }

    mark("profiles_and_groups");
    const bool prepareDemo = profilesLoaded && autoConnectOnStartup_;
    if (prepareDemo) {
        try {
            const auto path = quesail::ensureDemoDatabase(dataDirectory);
            bool found = false;
            for (auto &p : profiles_)
                if (p.id == "harbor-demo") {
                    p.database = path;
                    if (p.name == "Harbor 示例库")
                        p.name = "Quesail 示例库";
                    found = true;
                }
            if (!found) {
                quesail::ConnectionProfile p;
                p.id = "harbor-demo";
                p.name = "Quesail 示例库";
                p.database = path;
                profiles_.prepend(p);
                store_.save(profiles_);
            }
        } catch (const std::exception &e) {
            status_->setText(QString::fromUtf8(e.what()));
        }
    }

    mark(prepareDemo ? "demo_database" : "demo_database_skipped");
    try {
        auto bytes = quesail::localDocument(
            quesail::localStorePath(dataDirectory_), "table-views",
            QDir(dataDirectory_).filePath("table-settings.json"));
        if (bytes) {
            auto doc = QJsonDocument::fromJson(*bytes);
            if (!doc.isObject())
                throw std::runtime_error("表视图设置格式无效");
            tableSettings_ = doc.object();
        }
    } catch (const std::exception &e) {
        tableSettingsWritable_ = false;
        status_->setText(QString::fromUtf8(e.what()));
    }
    mark("table_view_settings");
    for (const auto &p : profiles_)
        if (p.driver != quesail::DatabaseKind::Ssh)
            connection_->addItem(p.name, p.id);
    connection_->setCurrentIndex(connection_->findData("harbor-demo"));
    connect(navigation_, &NavigationPane::selectionChanged, this,
            &MainWindow::updateNodeActions);
    connect(navigation_, &NavigationPane::sshRequested, this, &MainWindow::openSshWorkspace);
    connect(navigation_, &NavigationPane::treeRebuilt, this,
            &MainWindow::refreshConnectionStates);
    connect(navigation_, &NavigationPane::connectionRenamed, this,
            [this](const QString &id, const QString &name) {
                const auto index = connection_->findData(id);
                if (index >= 0)
                    connection_->setItemText(index, name);
                syncConnections();
            });
    connect(navigation_, &NavigationPane::objectsRequested, this,
            [this](QTreeWidgetItem *item) { openObjects(item); });
    connect(navigation_, &NavigationPane::previewRequested, this,
            [this](QTreeWidgetItem *item) { openObject(item, false); });
    connect(navigation_, &NavigationPane::tableChildRequested, this,
            [this](QTreeWidgetItem *item) {
                const auto id = item->data(0, Qt::UserRole).toString();
                const auto node = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
                const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                    [&](const auto &entry) { return entry.id == id; });
                if (profile == profiles_.cend()) return;
                const bool duckDbChild = profile->driver == quesail::DatabaseKind::DuckDb &&
                    (node.kind == "column" || node.kind == "index");
                const bool designerChild = (quesail::usesGaussJdbc(profile->driver) ||
                    profile->driver == quesail::DatabaseKind::Firebird || quesail::isDistributedPostgres(profile->driver)) &&
                    QStringList{"column","index","primaryKey","foreignKey","check"}.contains(node.kind);
                if (duckDbChild || designerChild) {
                    editTableChild(item);
                } else if (quesail::usesExtendedCatalog(profile->driver) ||
                           quesail::usesGaussJdbc(profile->driver) ||
                           quesail::isMongoFamily(profile->driver)) {
                    if (node.kind != "column") openObject(item, true);
                } else {
                    editTableChild(item);
                }
            });
    connect(navigation_, &NavigationPane::sourceRequested, this,
            [this](QTreeWidgetItem *item) { openObject(item, true); });
    connect(navigation_, &NavigationPane::populateContextMenu, this,
            &MainWindow::populateNavigationMenu);
    connect(navigation_, &NavigationPane::populateBatchContextMenu, this,
            &MainWindow::populateBatchObjectMenu);
    connect(navigation_, &NavigationPane::catalogActivityChanged, this,
            &MainWindow::refreshWorkspaceActivity);
    connect(navigation_, &NavigationPane::catalogLoaded, this,
            &MainWindow::handleNavigationCatalog);
    connect(navigation_, &NavigationPane::serverInfoReceived, this,
            &MainWindow::updateServerInfo);
    connect(navigation_, &NavigationPane::statusChanged, status_,
            &QLabel::setText);
    connect(navigation_, &NavigationPane::errorOccurred, this,
            &MainWindow::showError);
    connect(
        &service_, &quesail::QueryService::catalogCompleted, this,
        [this](const QString &request, const quesail::CatalogResult &result) {
            if (queryCatalogRequests_.contains(request)) {
                refreshWorkspaceActivity();
                handleQueryCatalog(request, result);
            }
        });
    navigation_->rebuild();
    mark("connection_tree");
    using QuickEntryBar = quesail::ui::QuickEntryBar;
    connect(quickEntries_, &QuickEntryBar::newConnectionRequested, this,
            &MainWindow::addConnection);
    connect(quickEntries_, &QuickEntryBar::newQueryRequested, this,
            [this] { newQuery(); });
    connect(quickEntries_, &QuickEntryBar::browseFolderRequested, navigation_,
            &NavigationPane::navigateFolder);
    connect(quickEntries_, &QuickEntryBar::serverObjectsRequested, this,
            &MainWindow::browseServerObjects);
    connect(quickEntries_, &QuickEntryBar::queryLibraryRequested, this,
            [this] { openQueryLibrary(); });
    connect(navigation_, &NavigationPane::queryLibraryRequested, this, &MainWindow::openQueryLibrary);
    connect(navigation_, &NavigationPane::queryLibraryFileRequested, this, &MainWindow::openQueryLibraryFile);
    connect(quickEntries_, &QuickEntryBar::backupRequested, this,
            &MainWindow::showQuickBackup);
    connect(quickEntries_, &QuickEntryBar::automationRequested, this,
            &MainWindow::showQuickAutomation);
    connect(quickEntries_, &QuickEntryBar::aiRequested, this, &MainWindow::toggleAiAssistant);
    connect(quickEntries_, &QuickEntryBar::biRequested, this,
            &MainWindow::showQuickBi);
    connect(navigation_, &NavigationPane::serverAccountsRequested, this,
            [this](const QString& id) { openServerAccounts(id); });
    connect(removeConnectionButton_, &QToolButton::clicked, this,
            &MainWindow::removeConnection);
    connect(tabs_, &QTabWidget::currentChanged, this, [this] {
        navigation_->cancelFolderNavigation();
        if (auto *pane =
                dynamic_cast<WorkspacePane *>(tabs_->currentWidget())) {
            const QSignalBlocker blocker(connection_);
            connection_->setCurrentIndex(
                connection_->findData(pane->profileId));
        }
        updateWorkspaceActions();
    });
    connect(tabs_, &QTabWidget::tabCloseRequested, this, [this](int index) {
        if (tabs_->isPinned(index))
            return;
        QPointer<WorkspacePane> pane =
            dynamic_cast<WorkspacePane *>(tabs_->widget(index));
        QTimer::singleShot(0, this, [this, pane] {
            if (pane)
                requestCloseWorkspaceTab(pane);
        });
    });
    connect(this, &MainWindow::queryFinished, this, [this] {
        if (!pendingCloseTabs_.isEmpty())
            QTimer::singleShot(0, this,
                               &MainWindow::finishPendingWorkspaceClose);
    });
    connect(&service_, &quesail::QueryService::sessionCountChanged, this,
            [this](int count) {
                connectionCount_->setText(QString("%1 个连接 · %2 个会话")
                                              .arg(profiles_.size())
                                              .arg(count));
            });
    connect(&service_, &quesail::QueryService::connectionStatesChanged, this,
            [this] {
                refreshConnectionStates();
                refreshWorkspaceActivity();
                startPendingNamespaceDrop();
                if (!closingConnectionStatusId_.isEmpty() &&
                    !service_.isConnected(closingConnectionStatusId_)) {
                    closingConnectionStatusId_.clear();
                    if (status_->text() == "正在关闭连接…")
                        status_->setText("连接已关闭");
                }
            });
    connect(&service_, &quesail::QueryService::namespaceOptionsCompleted, this,
            &MainWindow::refreshWorkspaceActivity);
    connect(&service_, &quesail::QueryService::namespaceCompleted, this,
            [this](const QString &id, const quesail::NamespaceResult &result) {
                refreshWorkspaceActivity();
                if (!namespaceDeletion_ || namespaceDeletion_->request != id)
                    return;
                const auto operation = std::move(*namespaceDeletion_);
                namespaceDeletion_.reset();
                refreshWorkspaceActivity();
                if (operation.dialog) operation.dialog->finish(result);
                if (result.applied) {
                    navigation_->queueRefresh(operation.profile.id);
                    status_->setText(QString("已删除 %1").arg(operation.name));
                } else if (result.partial && operation.profile.driver == quesail::DatabaseKind::Firebird) {
                    navigation_->queueRefresh(operation.profile.id);
                    status_->setText("请核对 Firebird 文件状态");
                    if (!operation.dialog) showError("Firebird 删除时遇到文件错误", result.error);
                } else if (result.cancelled)
                    status_->setText("删除已停止，请刷新目录核对结果");
                else {
                    status_->setText("删除失败");
                    if (!operation.dialog) showError("删除数据库对象失败", result.error);
                }
            });
    connect(&service_, &quesail::QueryService::objectDetailsCompleted, this,
            &MainWindow::refreshWorkspaceActivity);
    connect(&service_, &quesail::QueryService::objectChangeCompleted, this,
            &MainWindow::refreshWorkspaceActivity);
    connect(&service_, &quesail::QueryService::tableTaskCompleted, this,
            &MainWindow::refreshWorkspaceActivity);
    auto *startupConnections = new QTimer(this);
    startupConnections->setInterval(350);
    QStringList startupIds;
    for (const auto &p : profiles_)
        if (autoConnectOnStartup_ && p.advanced.autoConnect && p.driver != quesail::DatabaseKind::Ssh)
            startupIds << p.id;
    connect(startupConnections, &QTimer::timeout, this,
            [this, startupConnections, ids = startupIds]() mutable {
                if (service_.busy())
                    return;
                if (ids.isEmpty()) {
                    startupConnections->stop();
                    startupConnections->deleteLater();
                    return;
                }
                auto id = ids.takeFirst();
                auto profile =
                    std::find_if(profiles_.begin(), profiles_.end(),
                                 [&](const auto &p) { return p.id == id; });
                if (profile == profiles_.end())
                    return;
                bool credentials =
                    profile->driver == quesail::DatabaseKind::SQLite ||
                    profile->savePassword ||
                    profile->credentialSource ==
                        quesail::CredentialSource::Passwordless ||
                    (profile->driver == quesail::DatabaseKind::Oracle &&
                     profile->oracle.externalAuthentication);
                if (!credentials ||
                    (profile->ssh.enabled && !profile->ssh.savePassword &&
                     (profile->ssh.authentication ==
                          quesail::SshAuthentication::Password ||
                      profile->ssh.authentication ==
                          quesail::SshAuthentication::PasswordAndKey))) {
                    status_->setText(profile->name +
                                     " 需要手动输入凭据，已跳过自动连接");
                    return;
                }
                navigation_->openConnection(navigation_->connectionItem(id));
            });
    if (!startupIds.isEmpty())
        startupConnections->start();
    else
        startupConnections->deleteLater();
    setupMenus();
    updateWorkspaceActions();
    connect(
        &service_, &quesail::QueryService::sourceDesignCompleted, this,
        [this](const QString &id, const quesail::SourceDesignResult &result) {
            auto *pane = sourcePane_.data();
            if (!pane || pane->requestId != id) {
                refreshWorkspaceActivity();
                return;
            }
            const bool saved = pane->saving;
            pane->loading = pane->saving = false;
            sourcePane_.clear();
            refreshWorkspaceActivity();
            if (!result.error.isEmpty() || result.cancelled) {
                // New packages are submitted as CREATE. Retrying cannot replace
                // an object even when the first outcome was uncertain.
                pane->needsReload |= result.partial &&
                    (pane->baseline.exists || !quesail::isPackageObject(pane->node.kind));
                if(saved && result.partial && !pane->baseline.exists)
                    pane->markPackageCreationUncertain();
                auto message =
                    result.cancelled ? QString("定义操作已停止") : result.error;
                if (result.rolledBack)
                    message += "\n本次修改已回滚。";
                if (result.restored)
                    message += pane->node.kind=="trigger"?"\n原触发器定义及执行顺序已恢复。":"\n原例程及授权已恢复。";
                if (result.partial)
                    message += "\n对象可能已改变，请重新读取核对后再操作。";
                if (!result.warning.isEmpty())
                    message += "\n" + result.warning;
                pane->message->setText(message);
                pane->setBusy(false);
                if (saved && !result.cancelled)
                    showError("对象操作失败", message);
                else
                    status_->setText(result.cancelled
                                         ? "定义操作已停止"
                                         : "读取定义失败，可在标签内重试");
            } else if (result.deleted) {
                auto index = tabs_->indexOf(pane);
                if (index >= 0)
                    tabs_->removeTab(index);
                pane->deleteLater();
                status_->setText("对象已删除");
            } else {
                pane->acceptDefinition(result.definition);
                pane->needsReload = !result.refreshError.isEmpty();
                pane->message->setText(
                    !result.refreshError.isEmpty()
                        ? "定义已提交，但刷新失败：" + result.refreshError
                    : !result.warning.isEmpty()
                        ? "定义已保存，操作提示：\n" + result.warning
                    : result.definition.creationContext.value("sourceFormat").toString().startsWith("iris-")
                        ? (saved ? "当前成员源码已保存，并已编译所属类。" : "已读取当前类成员的源码体；参数与成员属性由所属类维护。")
                    : saved ? "对象定义已保存"
                            : "完整定义已读取");
                if(!saved && pane->profile.driver==quesail::DatabaseKind::MariaDB &&
                   quesail::isPackageObject(pane->node.kind) && pane->node.kind!="packageBody")
                    pane->message->setText(pane->message->text()+"\nMariaDB 替换包头会删除包体。保存前会完整读取并保留包体草稿，保存包头后需要重新保存包体。");
                else if(!saved && quesail::isPackageObject(pane->node.kind) && pane->node.kind!="packageBody")
                    pane->message->setText(pane->message->text()+"\n保存包头前会完整备份包体；若服务器移除包体，将恢复为草稿以便重新创建。");
                if(!saved && pane->profile.driver==quesail::DatabaseKind::GBase8s && quesail::isPackageObject(pane->node.kind))
                    pane->message->setText(pane->message->text()+"\nGBase 8s 包 DDL 需要以所属用户连接，JDBC URL 需启用 DELIMIDENT=y。");
                if(result.definition.creationContext["wrapped"].toBool())
                    pane->message->setText(pane->message->text()+"\n这是 Oracle WRAPPED 编码定义，可复制或导出；修改逻辑时请使用原始未包装源码替换完整定义。");
                if(result.definition.creationContext["readOnlyDefinition"].toBool() && !result.definition.creationContext["readOnlyReason"].toString().isEmpty())pane->message->setText(result.definition.creationContext["readOnlyReason"].toString());
                pane->setBusy(false);
                status_->setText(saved ? "对象已保存" : "定义已读取");
            }
            if(saved && (result.applied || result.partial) && !result.dependentDrafts.isEmpty())
                recoverPackageBodyDrafts(pane,result.dependentDrafts);
            if(saved && result.applied && quesail::isSourceRelation(result.definition.node.kind)) {
                for(int i=0;i<tabs_->count();++i)
                    if(auto* data=qobject_cast<DataPane*>(tabs_->widget(i));data && data->matchesTable(pane->profileId,result.definition.node))
                        data->invalidateTable();
            }
            if (saved && result.applied) {
                auto profileId = pane->profileId;
                auto node = result.definition.node;
                QTimer::singleShot(0, this, [this, profileId, node] {
                    if (node.kind=="view" || !service_.busy())
                        navigation_->refreshFolder(profileId, node,
                                                   quesail::isPackageObject(node.kind)?QString("packages"):node.kind + "s");
                });
            }
            if (tabs_->count() == 0)
                newQuery();
            emit queryFinished();
        });
    // A cancelled read can finish after its data tab has closed.
    connect(&service_, &quesail::QueryService::dataPageCompleted, this,
            &MainWindow::refreshWorkspaceActivity, Qt::QueuedConnection);
    auto *runShortcut = new QShortcut(QKeySequence("Ctrl+Return"), this);
    connect(runShortcut, &QShortcut::activated, this, &MainWindow::runCurrent);
    auto *runF5 = new QShortcut(QKeySequence(Qt::Key_F5), this);
    connect(runF5, &QShortcut::activated, this, &MainWindow::runCurrent);
    mark("menus_and_actions");
    if (preferences_.restoreWorkspace)
        restoreSession();
    mark("restore_workspace");
    if (!restoredSession_) {
        newQuery(sampleQuery());
        mark("initial_query_tab");
    }
    if (!preferencesWarning.isEmpty())
        status_->setText(preferencesWarning);
    loadQuickAutomation();
    auto *newShortcut = new QShortcut(QKeySequence::AddTab, this);
    connect(newShortcut, &QShortcut::activated, this, [this] { newQuery(); });
}
MainWindow::~MainWindow() = default;

void MainWindow::paintEvent(QPaintEvent *event) {
    QMainWindow::paintEvent(event);
    if (auto *startup = std::exchange(startupTiming_, nullptr)) {
        // The queued callback follows the paint pass for the window and its
        // children.
        QTimer::singleShot(0, this, [this, startup] {
            startup->mark("first_paint_processed");
            startup->write(dataDirectory_);
        });
    }
}
QueryPane *MainWindow::currentPane() const {
    return dynamic_cast<QueryPane *>(tabs_->currentWidget());
}
int MainWindow::addWorkspaceTab(WorkspacePane *pane, const QString &title, const QIcon &icon) {
    for (auto *editor : pane->findChildren<SqlEditor *>()) {
        editor->setQuerySafetyPolicy(preferences_.querySafety);
        editor->applyPreferences(
            preferences_.editorFontSize, preferences_.editorIndentWidth,
            preferences_.editorWordWrap, preferences_.editorCompletion,
            preferences_.completionMinPrefix);
    }
    using Icon = quesail::ui::QuickActionIcon;
    using Kind = quesail::WorkspaceTabKind;
    const auto defaultIcon = [pane] {
        switch (pane->kind) {
        case Kind::Preview:
        case Kind::TableData: return Icon::Tables;
        case Kind::Definition: return Icon::Document;
        case Kind::CreateTable: return Icon::NewTable;
        case Kind::AlterTable: return Icon::EditTable;
        case Kind::ErModel: return Icon::Model;
        case Kind::DriverManager: return Icon::Plug;
        case Kind::Ssh: return Icon::Terminal;
        case Kind::RedisConsole: return Icon::Terminal;
        case Kind::RedisBrowser: return Icon::Key;
        case Kind::Query: return Icon::Query;
        }
        return Icon::Document;
    };
    const auto index = tabs_->insertWorkspace(pane, icon.isNull() ? quesail::ui::quickActionIcon(defaultIcon(), false) : icon,
                                     title);
    refreshSqlTextAppearances(*pane);
    return index;
}
QJsonObject MainWindow::runAgentConnectionAction(const QString &name, const QJsonObject &arguments) {
    using namespace quesail;
    const auto fail = [](const QString &code, const QString &message) -> QJsonObject {
        return AgentToolResult{{}, code, message}.json();
    };
    const auto workspace = localStorePath(dataDirectory_);
    const auto minimum = agentConnectionToolPermission(name);
    if (!validAgentConnectionArguments(name, arguments))
        return fail("INVALID_ARGUMENTS", "Supply valid connection action fields.");
    try {
        const auto prefs = loadAgentPreferences(workspace);
        if (!prefs.desktopControls || prefs.disabledTools.contains(name) ||
            agentDefaultPermission(loadAgentPolicy(workspace)) < minimum)
            return fail("ACCESS_DENIED", "This action is disabled or exceeds the global MCP permission.");
        if (QApplication::activeModalWidget() || workspaceCloseFlow_ || !pendingCloseTabs_.isEmpty())
            return fail("DESKTOP_BUSY", "Finish editing or closing the current workspace view first.");

        const auto sourceId = arguments.value("connection").toString();
        const auto source = std::find_if(profiles_.cbegin(), profiles_.cend(),
            [&](const auto &entry) { return entry.id == sourceId; });
        if (name != "quesail_add_connection" && source == profiles_.cend())
            return fail("CONNECTION_NOT_FOUND", "Use a saved connection ID.");
        if (name == "quesail_delete_connection") {
            if (sourceId == "harbor-demo")
                return fail("ACCESS_DENIED", "The built-in example connection is protected.");
            if (service_.busy() || hasConnectionDrafts(sourceId))
                return fail("CONNECTION_BUSY", "The connection has active requests, transactions or unsaved work.");
            for (int i = 0; i < tabs_->count(); ++i)
                if (auto *query = qobject_cast<QueryPane *>(tabs_->widget(i));
                    query && query->profileId == sourceId && (query->dirty() || query->savingScript()))
                    return fail("CONNECTION_BUSY", "Save the connection's open query drafts before deleting it.");
            eraseConnection(sourceId);
            return {{"state", "deleted"}, {"connection", sourceId}};
        }

        ConnectionProfile profile;
        const bool duplicate = name == "quesail_duplicate_connection";
        const auto suppliedName = arguments.value("name").toString().trimmed();
        if (duplicate) {
            profile = *source;
            connectionController_->prepareDuplicate(profile);
            profile.advanced.initialSql.clear();
        } else {
            profile.driver = databaseKindFromKey(arguments.value("driver").toString());
            const auto registry = driverRegistry();
            const auto entry = std::find_if(registry.cbegin(), registry.cend(), [&](const auto &driver) {
                return driver.id == profile.driver;
            });
            if (entry == registry.cend() || profile.driver == DatabaseKind::Ssh)
                return fail("DRIVER_UNSUPPORTED", "Choose a registered database driver.");
            profile.port = arguments.value("port").toInt(entry->defaultPort);
            profile.host = arguments.value("host").toString().trimmed();
            profile.user = arguments.value("user").toString();
            profile.database = arguments.value("database").toString();
            profile.tls = arguments.value("tls").toBool(profile.tls);
            profile.credentialSource = arguments.value("passwordless").toBool() ?
                CredentialSource::Passwordless : CredentialSource::Prompt;
            if (isFileDatabase(profile.driver)) {
                const QFileInfo target(profile.database);
                if (!target.isAbsolute() || !target.isFile())
                    return fail("INVALID_DATABASE", "Provide an absolute path to an existing database file.");
                profile.database = target.canonicalFilePath();
            } else if (profile.host.isEmpty()) {
                return fail("INVALID_HOST", "Provide the server's host name.");
            }
            validateConnectionOptions(profile);
        }
        if (!suppliedName.isEmpty())
            profile.name = suppliedName;
        if (std::any_of(profiles_.cbegin(), profiles_.cend(), [&](const auto &entry) {
                return entry.name.compare(profile.name, Qt::CaseInsensitive) == 0;
            }))
            return fail("NAME_EXISTS", "A connection already uses this name.");
        profile.id = QUuid::createUuid().toString(QUuid::Id128);
        auto updated = profiles_;
        updated.append(profile);
        store_.save(updated);
        profiles_ = std::move(updated);
        handleConnectionSaved(profile.id, false, false);
        return {{"state", duplicate ? "duplicated" : "created"}, {"connection", profile.id}, {"name", profile.name}};
    } catch (const std::exception &) {
        return fail("CONNECTION_ACTION_FAILED", "Quesail could not save the requested connection change.");
    }
}

bool MainWindow::openAgentTarget(const QJsonObject &request) {
    const auto action = request.value("action").toString();
    if (action != "quesail_open_object" && action != "quesail_open_sql_draft")
        return false;
    const auto workspace = quesail::localStorePath(dataDirectory_);
    const auto id = request.value("connection").toString();
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&id](const auto &p) { return p.id == id; });
    if (profile == profiles_.cend() || quesail::agentProfileIdentity(*profile) != request.value("identity").toString())
        return false;
    const auto database = request.value("database").toString();
    const auto schema = request.value("schema").toString();
    try {
        const auto prefs = quesail::loadAgentPreferences(workspace);
        const auto policy = quesail::loadAgentPolicy(workspace);
        if (!prefs.desktopControls || prefs.disabledTools.contains(action) ||
            quesail::agentDatabasePermission(policy, *profile, database) == quesail::AgentPermission::Disabled)
            return false;
    } catch (const std::exception &) {
        return false;
    }
    if (action == "quesail_open_sql_draft") {
        const auto sql = request.value("sql").toString();
        if (sql.trimmed().isEmpty() || sql.size() > 16000)
            return false;
        newQuery(sql, id, database, quesail::WorkspaceTabKind::Query, schema, true, false);
        raise();
        return true;
    }
    quesail::CatalogNode node;
    const auto kind = request.value("objectKind").toString();
    const auto object = request.value("object").toString();
    if ((kind != "table" && kind != "view" && kind != "materializedView" && kind != "materialized_view") ||
        object.isEmpty() || object.size() > 256)
        return false;
    node.kind = kind == "materialized_view" ? QString("materializedView") : kind;
    node.name = node.object = object;
    node.database = database;
    node.schema = schema;
    if (kind == "table")
        createTablePane(*profile, node, true);
    else
        createSourcePane(*profile, node, true);
    raise();
    return true;
}

void MainWindow::openAiAssistant() {
    if (!aiAssistant_) {
        auto boundContext = [this](const QString &id, const QString &database, const QString &schema) {
            AiQueryContext result;
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [&id](const auto &p) { return p.id == id; });
            if (profile == profiles_.cend() || profile->driver == quesail::DatabaseKind::Ssh)
                return result;
            result.profileId = profile->id;
            result.profileName = profile->name;
            result.identity = quesail::metadataIdentity(*profile) + QChar::Null + profile->database;
            result.driver = profile->driver;
            result.executionIdentity = quesail::agentProfileIdentity(*profile);
            result.database = quesail::metadataDatabase(*profile, database);
            result.schema = schema;
            if (!quesail::isCommandDatabase(profile->driver))
                result.metadata = metadata_->assistantSnapshot(*profile, result.database, result.schema);
            return result;
        };
        auto context = [this, boundContext](bool includeCurrentSql) {
            const auto *pane = currentPane();
            const auto *tab = dynamic_cast<WorkspacePane *>(tabs_->currentWidget());
            if (!tab)
                return AiQueryContext{};
            const auto *source = activeSourceEditor(tabs_->currentWidget());
            const quesail::CatalogNode *object = nullptr;
            QString tabKind;
            if (auto *data = dynamic_cast<const DataPane *>(tab)) {
                object = &data->tableNode();
                tabKind = "表数据";
            } else if (auto *table = dynamic_cast<const TablePane *>(tab)) {
                object = &table->tableNode();
                tabKind = "表设计";
            } else if (source) {
                object = &source->node;
                tabKind = "对象定义";
            } else if (auto *objects = dynamic_cast<const ObjectsPane *>(tab)) {
                object = &objects->folder;
                tabKind = "对象浏览";
            } else if (pane) {
                tabKind = pane->kind == quesail::WorkspaceTabKind::Query ? "SQL 编辑器" : "查询预览";
            }
            const auto db = pane && !pane->sessionDatabase.isEmpty() ? pane->sessionDatabase : tab->database;
            const auto schema = pane ? pane->schema : object ? object->schema : tab->metadataEditor().schema;
            auto result = boundContext(tab->profileId, db, schema);
            if (result.profileId.isEmpty())
                return result;
            result.tabKind = tabKind;
            if (object && (!object->object.isEmpty() || tabKind != QStringLiteral("对象浏览"))) {
                result.objectName = object->object.isEmpty() ? object->name : object->object;
                result.objectKind = object->kind;
            }
            const auto *editor = pane ? pane->editor : source ? source->editor : nullptr;
            if (editor && !quesail::isCommandDatabase(result.driver)) {
                result.hasCurrentSql = !editor->largeDocument() && !editor->document()->isEmpty() &&
                    editor->document()->characterCount() <= 256000;
                if (includeCurrentSql && result.hasCurrentSql) {
                    try {
                        if (pane)
                            result.currentSql = pane->statementAtCursor().left(12001);
                        else {
                            QTextCursor range(editor->document());
                            range.setPosition(qMin(12001, editor->document()->characterCount() - 1), QTextCursor::KeepAnchor);
                            result.currentSql = range.selectedText().replace(QChar::ParagraphSeparator, '\n');
                        }
                    } catch (const std::exception &) {}
                }
                const auto cursor = editor->textCursor();
                if (cursor.hasSelection()) {
                    QTextCursor slice(editor->document());
                    slice.setPosition(cursor.selectionStart());
                    slice.setPosition(cursor.selectionStart() + qMin(16001, cursor.selectionEnd() - cursor.selectionStart()), QTextCursor::KeepAnchor);
                    result.selection = slice.selectedText().replace(QChar::ParagraphSeparator, '\n');
                }
            }
            if (!pane)
                return result;
            const auto &evidence = pane->aiEvidence();
            if (evidence.profile == pane->profileId && evidence.database == pane->database &&
                evidence.schema == pane->schema && evidence.revision == pane->editor->document()->revision()) {
                result.error = evidence.error;
                result.failedSql = evidence.failedSql;
                const auto &cached = pane->primaryCachedResult();
                if (evidence.hasRows && !cached.columns.isEmpty()) {
                    QJsonArray columns, rows;
                    const int width = std::min<int>(cached.columns.size(), 12);
                    for (int index = 0; index < width; ++index)
                        columns.append(cached.columns.at(index).left(120));
                    for (int index = 0; index < cached.rows.size() && index < 5; ++index) {
                        QJsonArray row;
                        for (int column = 0; column < width; ++column) {
                            const auto cell = cached.rows.at(index).value(column);
                            row.append(!cell.isValid() || cell.isNull() ? QJsonValue(QJsonValue::Null) :
                                QJsonValue(cell.userType() == QMetaType::QByteArray ? QString("[binary]") :
                                                                                     cell.toString().left(140)));
                        }
                        rows.append(row);
                    }
                    result.result = {{"columns", columns}, {"rows", rows}, {"truncated",
                        cached.truncated || cached.cellTruncated || cached.rows.size() > 5 || cached.columns.size() > width}};
                }
            }
            return result;
        };
        auto openDraft = [this](const AiQueryContext &context, const QString &sql, quesail::AiDraftTarget target) {
            if (!context.profileId.isEmpty()) {
                const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                    [&context](const auto &p) { return p.id == context.profileId; });
                if (profile == profiles_.cend() ||
                    (quesail::metadataIdentity(*profile) + QChar::Null + profile->database) != context.identity)
                    return false;

                if (target == quesail::AiDraftTarget::MatchingEditor) {
                    const auto matches = [&context, &profile](const QueryPane *pane) {
                        return pane && pane->kind == quesail::WorkspaceTabKind::Query && !pane->editor->isReadOnly() &&
                            pane->profileId == context.profileId && pane->schema == context.schema &&
                            quesail::metadataDatabase(*profile, pane->database) == context.database;
                    };
                    auto *destination = currentPane();
                    if (!matches(destination)) {
                        destination = nullptr;
                        for (int i = 0; i < tabs_->count(); ++i) {
                            auto *candidate = dynamic_cast<QueryPane *>(tabs_->widget(i));
                            if (matches(candidate)) {
                                destination = candidate;
                                break;
                            }
                        }
                    }
                    if (destination) {
                        auto cursor = destination->editor->textCursor();
                        cursor.movePosition(QTextCursor::End);
                        cursor.insertText((destination->editor->document()->isEmpty() ? QString{} : QStringLiteral("\n\n")) + sql);
                        destination->editor->setTextCursor(cursor);
                        tabs_->setCurrentWidget(destination);
                        destination->editor->setFocus();
                        return true;
                    }
                }
            }
            newQuery(sql, context.profileId, context.database, quesail::WorkspaceTabKind::Query,
                     context.schema, true, false);
            return true;
        };
        auto runChatSql = [this](const QString &id, const QString &database, const QString &schema,
                                 const QString &sql, QuerySessionController::SqlPermission allowed,
                                 QuerySessionController::SqlFinished finished,
                                 const AiAssistant::RegisterSqlCancel &registerCancel = {}) {
            newQuery(sql, id, database, quesail::WorkspaceTabKind::Query, schema, true, false);
            auto *pane = currentPane();
            if (!pane || pane->profileId != id || pane->editor->toPlainText() != sql)
                return false;
            if (registerCancel) {
                const auto cancelled = quesail::cancellation();
                const QPointer<MainWindow> self(this);
                const QPointer<QueryPane> query(pane);
                registerCancel([self, query, cancelled] {
                    cancelled->store(true);
                    if (self && query)
                        self->querySessions_->cancel(*query);
                });
                allowed = [cancelled, guard = std::move(allowed)](const auto &profile, const auto &database,
                                                                 const auto &schema) {
                    return !cancelled->load() && guard(profile, database, schema);
                };
            }
            querySessions_->runAuthorizedSql(*pane, sql, std::move(allowed), std::move(finished), bool(registerCancel));
            return true;
        };
        auto executeReview = [this, runChatSql](const QJsonObject &draft) {
            const auto id = draft.value("connection").toString();
            const auto selected = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [&id](const auto &profile) { return profile.id == id; });
            if (selected == profiles_.cend() || selected->readOnly ||
                connectionController_->sshEnvironment(*selected) == quesail::SshEnvironment::Production)
                return false;
            const auto sql = draft.value("sql").toString();
            const auto reviewId = draft.value("id").toString();
            const auto workspace = quesail::localStorePath(dataDirectory_);
            try {
                const auto authorized = quesail::authorizeAgentReview(workspace, reviewId, sql, true);
                if (authorized.isEmpty())
                    return false;
                const auto finished = [workspace, reviewId](const QString &state, const QString &, const QJsonObject &) {
                    try {
                        quesail::updateAgentReviewResult(workspace, reviewId, state == "blocked" ? "cancelled" : state);
                    } catch (const std::exception &) {}
                };
                if (runChatSql(id, authorized.value("database").toString(), authorized.value("schema").toString(), sql,
                    [workspace, reviewId, sql](const auto &profile, const auto &database, const auto &schema) {
                        return quesail::canExecuteAgentReview(workspace, reviewId, sql, profile, database, schema);
                    }, finished))
                    return true;
                finished("cancelled", {}, {});
            } catch (const std::exception &) {}
            return false;
        };
        aiAssistant_ = new AiAssistant(dataDirectory_, context, [this] { return profiles_; }, openDraft, executeReview,
            [this](const QString &id) { return connectionController_->authenticatedProfile(id); },
            aiSessionSecrets_, [this] { showSettings(aiSettingsCategory); },
            [this] { showSettings(mcpSettingsCategory); }, this);
        aiAssistant_->setSystemObjectVisibility([this] { return preferences_.objectNavigation.showSystemObjects; });
        aiAssistant_->setReplySqlExecutor([this, context, boundContext](const AiQueryContext &original, const QString &sql) {
            const auto target = original.profileId.isEmpty() ? context(false) :
                boundContext(original.profileId, original.database, original.schema);
            if (target.profileId.isEmpty() || quesail::isCommandDatabase(target.driver) ||
                (!original.identity.isEmpty() && original.identity != target.identity) ||
                (!original.executionIdentity.isEmpty() && original.executionIdentity != target.executionIdentity) ||
                service_.operationBusy())
                return false;
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &candidate) {
                return candidate.id == target.profileId;
            });
            if (profile == profiles_.cend()) return false;
            const auto savedProfile = *profile;
            const auto matches = [&](const QueryPane *pane) {
                return pane && pane->kind == quesail::WorkspaceTabKind::Query &&
                    pane->profileId == target.profileId && quesail::metadataDatabase(savedProfile, pane->database) == target.database &&
                    quesail::agentSqlSchemaMatches(target.driver, pane->schema, target.schema);
            };
            auto *pane = currentPane();
            if (!matches(pane) || !pane->canRun(false) || pane->hasActiveTransaction() ||
                pane->sessionContextChanged || pane->property("bindingQueryParameters").toBool()) {
                auto *previous = tabs_->currentWidget();
                newQuery(sql, target.profileId, target.database, quesail::WorkspaceTabKind::Query,
                         target.schema, true, false);
                pane = currentPane();
                if (!matches(pane) || pane == previous || pane->editor->toPlainText() != sql)
                    return false;
                querySessions_->run(*pane, sql, 0);
                return true;
            }
            auto cursor = pane->editor->textCursor();
            cursor.movePosition(QTextCursor::End);
            if (!cursor.atStart()) cursor.insertText("\n\n");
            const auto start = cursor.position();
            cursor.insertText(sql);
            pane->editor->setTextCursor(cursor);
            querySessions_->run(*pane, sql, start);
            return true;
        });
        aiAssistant_->setAuthorizationPreferences([this](const AiQueryContext &context) {
            showSettings(mcpSettingsCategory, context.profileId, context.database);
        });
        aiAssistant_->setDirectExecutor([this, runChatSql](const AiQueryContext &context, const QString &sql,
                                                           QuerySessionController::SqlFinished finished,
                                                           AiAssistant::RegisterSqlCancel registerCancel) -> QString {
            const auto workspace = quesail::localStorePath(dataDirectory_);
            const auto sameTarget = [context](const auto &profile, const auto &database, const auto &schema) {
                return profile.id == context.profileId && database == context.database &&
                    quesail::agentSqlSchemaMatches(profile.driver, context.schema, schema) &&
                    quesail::agentProfileIdentity(profile) == context.executionIdentity;
            };
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [&context](const auto &p) { return p.id == context.profileId; });
            try {
                if (profile == profiles_.cend() || !sameTarget(*profile, context.database, context.schema))
                    return "原连接或数据库范围已变化。";
                if (profile->readOnly)
                    return "目标连接处于只读模式。";
                if (connectionController_->sshEnvironment(*profile) == quesail::SshEnvironment::Production ||
                    quesail::agentIsProtectedConnection(*profile, workspace))
                    return "目标连接受保护。";
                const auto error = quesail::agentDirectSqlError(workspace, sql, *profile, context.database, context.schema);
                if (!error.isEmpty())
                    return error;
                const auto allowed = [workspace, sameTarget, sql](const auto &live, const auto &database, const auto &schema) {
                    return sameTarget(live, database, schema) &&
                        quesail::canExecuteAgentDirectSql(workspace, sql, live, database, schema);
                };
                if (runChatSql(context.profileId, context.database, context.schema, sql, allowed, std::move(finished),
                               registerCancel))
                    return {};
                return "查询页未能接收完整的 SQL。";
            } catch (const std::exception &) {
                return "无法读取原连接的授权。";
            }
        });
        aiAssistant_->setContextSources(boundContext, [this](const QString &id) {
            auto scopes = navigation_->namespaces(id);
            for (const auto &database : queryDatabases_.value(id))
                scopes.append({"database", database, database});
            const auto prefix = id + QChar(0x1f);
            for (auto it = querySchemas_.cbegin(); it != querySchemas_.cend(); ++it)
                if (it.key().startsWith(prefix))
                    for (const auto &schema : it.value())
                        scopes.append({"schema", schema, it.key().mid(prefix.size()), schema});
            for (int i = 0; i < tabs_->count(); ++i) {
                const auto *pane = dynamic_cast<QueryPane *>(tabs_->widget(i));
                if (pane && pane->profileId == id) {
                    const auto database = pane->sessionDatabase.isEmpty() ? pane->database : pane->sessionDatabase;
                    if (!database.isEmpty())
                        scopes.append({"database", database, database});
                    if (!pane->schema.isEmpty())
                        scopes.append({"schema", pane->schema, database, pane->schema});
                }
            }
            return scopes;
        }, [this](const AiQueryContext &context) {
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(), [&context](const auto &p) {
                return p.id == context.profileId;
            });
            return profile != profiles_.cend() && !quesail::isCommandDatabase(profile->driver) &&
                quesail::metadataIdentity(*profile) + QChar::Null + profile->database == context.identity &&
                metadata_->requestAssistantObjects(*profile, context.database, context.schema);
        });
        aiWorkspaceSplitter_->addWidget(aiAssistant_);
        aiWorkspaceSplitter_->setStretchFactor(0, 1);
        aiWorkspaceSplitter_->setStretchFactor(1, 0);
        aiWorkspaceSplitter_->setSizes({qMax(300, aiWorkspaceSplitter_->width() - 405), 405});
        connect(aiAssistant_, &AiAssistant::expansionChanged, this, [this](bool expanded) {
            auto *workbench = aiWorkspaceSplitter_->widget(0);
            if (expanded)
                aiWorkspaceSizes_ = aiWorkspaceSplitter_->sizes();
            workbench->setVisible(!expanded);
            if (!expanded && aiWorkspaceSizes_.size() == 2)
                aiWorkspaceSplitter_->setSizes(aiWorkspaceSizes_);
        });
        connect(tabs_, &QTabWidget::currentChanged, aiAssistant_, [this] { aiAssistant_->refreshContext(); });
    }
    aiAssistant_->show();
    quickEntries_->setAiAssistantVisible(true);
    if (auto *entry = findChild<QAction *>("menuAiAssistant"))
        entry->setChecked(true);
    aiAssistant_->refreshContext();
}

void MainWindow::toggleAiAssistant() {
    if (aiAssistant_ && !aiAssistant_->isHidden()) {
        aiAssistant_->setExpanded(false);
        aiAssistant_->hide();
        quickEntries_->setAiAssistantVisible(false);
        if (auto *entry = findChild<QAction *>("menuAiAssistant"))
            entry->setChecked(false);
    } else {
        openAiAssistant();
    }
}

void MainWindow::newQuery(const QString &sql, const QString &explicitProfile,
                          const QString &explicitDatabase,
                          quesail::WorkspaceTabKind kind,
                          const QString &explicitSchema, bool forceSqlEditor,
                          bool useSelectedConnection) {
    auto id = useSelectedConnection && explicitProfile.isEmpty() ? connection_->currentData().toString()
                                        : explicitProfile;
    QString database = explicitDatabase, schema = explicitSchema;
    if (useSelectedConnection && explicitProfile.isEmpty() && sql.isEmpty()) {
        auto *item = navigation_->currentItem();
        if (item && !item->data(0, Qt::UserRole).toString().isEmpty()) {
            id = item->data(0, Qt::UserRole).toString();
            for (auto *ancestor = item; ancestor;
                 ancestor = ancestor->parent()) {
                auto n = ancestor->data(0, Qt::UserRole + 2)
                             .value<quesail::CatalogNode>();
                if (database.isEmpty())
                    database = n.database;
                if (schema.isEmpty())
                    schema = n.schema;
            }
        } else if (auto *pane = currentPane()) {
            id = pane->profileId;
            database = pane->database;
            schema = pane->schema;
        }
    }
    if (std::any_of(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) {
        return p.id == id && p.driver == quesail::DatabaseKind::Ssh;
    })) {
        id = connection_->currentData().toString();
        database.clear();
        schema.clear();
    }
    if (!forceSqlEditor && kind == quesail::WorkspaceTabKind::Query && sql.isEmpty() &&
        openRedisConsole(id, database, sql))
        return;
    auto *pane = new QueryPane(profiles_, kind);
    if (kind == quesail::WorkspaceTabKind::Query) {
        pane->editor->setProperty("aiSelectionAction", true);
        connect(pane->editor, &SqlEditor::aiSelectionRequested, this, [this] {
            openAiAssistant();
            aiAssistant_->includeEditorSelection();
        });
        pane->messages->hasAiError = [pane] { return pane->hasCurrentAiError(); };
        pane->messages->fixWithAi = [this, pane] {
            if (pane == currentPane() && pane->hasCurrentAiError()) {
                openAiAssistant();
                aiAssistant_->includeEditorSelection(true);
            }
        };
    }
    pane->setSqlTools(*editorSqlTools_);
    pane->limit->setCurrentIndex(
        pane->limit->findData(preferences_.queryRowLimit));
    pane->setResultsLayout(preferences_.resultsBeside);
    pane->profileId = id;
    pane->database = database;
    pane->connection->setCurrentIndex(pane->connection->findData(id));
    pane->connection->setEnabled(kind == quesail::WorkspaceTabKind::Query);
    pane->schema = schema;
    configureQueryContext(pane);
    connect(pane, &QueryPane::namespaceListRequested, this,
            [this, pane](bool schemaList) { requestQueryCatalog(pane, schemaList); });
    connect(pane, &QueryPane::contextChangeRequested, this,
            [this, pane](QueryContextPart part) { changeQueryContext(pane, part); });

    querySessions_->bind(*pane);
    snippets_->bind(*pane);
    connect(pane, &QueryPane::formatRequested, this, &MainWindow::formatCurrent);
    connect(pane, &QueryPane::exportRequested, this, &MainWindow::exportCurrent);
    connect(pane,&QueryPane::editResultRecordRequested,this,[this,pane](const quesail::CatalogNode& node,const QString& operation) {
        const auto refresh=[guard=QPointer<QueryPane>(pane)] {
            if (guard) guard->invalidateResultEditing();
        };
        if (node.kind=="milvusRecord") openMilvusRecordEditor(pane->profileId,node,operation=="delete",refresh);
        else if (node.kind=="chromaRecord" || node.kind=="weaviateRecord" || node.kind=="qdrantRecord")
            openVectorRecordEditor(pane->profileId,node,operation,refresh);
        else if (node.kind=="zooNode") openZooKeeperEditor(pane->profileId,node,operation,refresh);
        else if (node.kind=="nacosConfig" || node.kind=="nacosNamespace") openNacosEditor(pane->profileId,node,operation,refresh);
        else openEtcdKeyEditor(pane->profileId,node,operation,refresh);
    });
    connect(pane,&QueryPane::openNacosHistoryVersionRequested,this,
        [this,pane](const quesail::CatalogNode& node,const QString& version) {
            const QJsonObject command{{"operation","historyVersion"},{"namespaceId",node.database},
                {"groupName",node.schema},{"dataId",node.object},{"historyId",version}};
            newQuery(QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Indented)),pane->profileId,node.database);
            runCurrent();
        });
    connect(pane, &QueryPane::editSourceTableRequested, this,
            [this, pane](const quesail::QueryDataSource &source) {
                const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                    [&](const auto& p) { return p.id == pane->profileId; });
                if (profile == profiles_.cend() || profile->readOnly ||
                    (!quesail::supportsDataEditing(profile->driver) && profile->driver != quesail::DatabaseKind::QuestDb &&
                     profile->driver != quesail::DatabaseKind::Tdengine && profile->driver!=quesail::DatabaseKind::IoTDb && profile->driver!=quesail::DatabaseKind::CnosDb) ||
                    service_.operationBusy())
                    return;
                if (source.editableSnapshot) {
                    if (!quesail::supportsCachedQueryEditing(profile->driver)) return;
                    const auto resolve = [this, pane, id = profile->id, session = pane->sessionId,
                                          identity = quesail::agentProfileIdentity(*profile),
                                          node = source.editableSnapshot->table.node]() -> std::optional<quesail::ConnectionProfile> {
                        const auto current = std::find_if(profiles_.cbegin(), profiles_.cend(),
                            [&id](const auto& entry) { return entry.id == id; });
                        if (current == profiles_.cend() || current->readOnly ||
                            quesail::agentProfileIdentity(*current) != identity || pane->sessionId != session)
                            return std::nullopt;
                        auto authenticated = connectionController_->authenticatedProfile(id);
                        if (!authenticated || authenticated->readOnly || pane->sessionId != session)
                            return std::nullopt;
                        return quesail::scopeDatabase(std::move(*authenticated), node);
                    };
                    pane->editResultRows(service_, *profile, *source.editableSnapshot, resolve);
                    return;
                }
                quesail::CatalogNode node;
                node.kind = "table";
                node.database = source.database;
                node.schema = source.schema;
                node.name = node.object = source.object;
                createDataPane(*profile, node)->openSavedView({{"filterExpression", source.filter}});
            });
    connect(pane, &QueryPane::resultEditActivityChanged, this, &MainWindow::refreshWorkspaceActivity);
    auto profile = std::find_if(profiles_.begin(), profiles_.end(),
                                [&](const auto &p) { return p.id == id; });
    const auto defaultSql =
        profile != profiles_.end() && profile->driver==quesail::DatabaseKind::ZooKeeper ? R"({"operation":"children"})" :
        profile != profiles_.end() && profile->driver==quesail::DatabaseKind::Kafka ? R"({"operation":"topics"})" :
        profile != profiles_.end() && profile->driver==quesail::DatabaseKind::Pulsar ? R"({"operation":"tenants"})" :
        profile != profiles_.end() && profile->driver==quesail::DatabaseKind::RocketMq ? R"({"op":"topics"})" :
        profile != profiles_.end() && profile->driver==quesail::DatabaseKind::Nacos ? R"({"operation":"configs"})" :
        profile != profiles_.end() && profile->driver==quesail::DatabaseKind::Consul ? R"({"operation":"keys"})" :
        profile != profiles_.end() && quesail::isEtcd(profile->driver) ? R"({"operation":"prefix"})" :
        profile != profiles_.end() && profile->driver==quesail::DatabaseKind::RabbitMq ? R"({"resource":"overview"})" :
        profile != profiles_.end() && quesail::isRedisFamily(profile->driver) ? "PING" :
        profile != profiles_.end() && quesail::isMongoFamily(profile->driver) ? "{\"ping\":1}" :
        profile != profiles_.end() && (quesail::usesOracleSql(profile->driver) || profile->driver==quesail::DatabaseKind::Dameng)
            ? "SELECT 1 FROM dual" : "SELECT 1;";
    pane->editor->setPlainText(sql.isEmpty() ? defaultSql : sql);
    const auto namespaceName = profile != profiles_.end() && profile->driver == quesail::DatabaseKind::Dameng
        ? pane->schema : database;
    auto label = namespaceName.isEmpty() ? QString("查询 %1").arg(tabs_->count() + 1)
                                        : namespaceName + " · 查询";
    if (profile != profiles_.end() && quesail::isRedisFamily(profile->driver)) {
        const auto selected = database.isEmpty() ? profile->database : database;
        label = QString("db%1 · 查询").arg(selected.isEmpty() ? QStringLiteral("0") : selected);
    }
    auto index = addWorkspaceTab(pane, label);
    pane->setProperty("queryBaseTitle", label);
    connect(pane, &QueryPane::openSqlRequested, this, &MainWindow::openSqlFile);
    connect(pane, &QueryPane::statusRequested, status_, &QLabel::setText);
    connect(pane, &QueryPane::errorRequested, this, &MainWindow::showError);
    connect(pane, &QueryPane::documentChanged, this, [this, pane] {
        auto index = tabs_->indexOf(pane);
        if (index < 0)
            return;
        auto title = pane->script.path.isEmpty()
                         ? pane->property("queryBaseTitle").toString()
                         : QFileInfo(pane->script.path).fileName();
        tabs_->setTabText(index, title + (pane->dirty() ? " *" : ""));
        if (!pane->script.path.isEmpty())
            tabs_->setTabToolTip(index, pane->script.path);
    });
    tabs_->setCurrentIndex(index);
    pane->editor->setFocus();
    refreshWorkspaceActivity();
    connect(pane, &QueryPane::saveInLibraryRequested, this,
            [this, pane] { saveQueryInLibrary(pane); });
}
void MainWindow::refreshWorkspaceActivity() {
    navigation_->scheduleRefresh();
    const WorkspacePane::Activity activity{service_.busy(), service_.operationBusy()};
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_->widget(i)))
            pane->updateWorkspaceActivity(activity);
    updateNodeActions();
    updateWorkspaceActions();
}
void MainWindow::analyzeCurrent() {
    if (auto *pane = currentPane())
        querySessions_->analyzeEditor(*pane);
}

void MainWindow::runCurrent() {
    if (auto *pane = currentPane())
        querySessions_->runEditor(*pane);
    else if (auto *console = dynamic_cast<RedisConsolePane *>(tabs_->currentWidget()))
        console->runCommand();
}

void MainWindow::refreshConnectionStates() {
    const auto opened = navigation_->refreshConnectionStates(
        namespaceDeletion_ ? namespaceDeletion_->profile.id : QString{});
    connectionCount_->setText(QString("%1 个连接 · %2 已打开 · %3 个会话")
                                  .arg(profiles_.size())
                                  .arg(opened)
                                  .arg(service_.sessionCount()));
    updateNodeActions();
}

void MainWindow::closeConnection(QTreeWidgetItem *item) {
    if (!item || navigation_->dialogOpen() ||
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>().kind !=
            "connection")
        return;
    const auto id = item->data(0, Qt::UserRole).toString();
    bool ssh = false;
    for (auto *pane : sshPanes()) {
        if (pane->profileId == id) {
            pane->disconnectSession();
            ssh = true;
        }
    }
    if (ssh) return;
    if (service_.busy()) return;
    const QPersistentModelIndex index(navigation_->indexFor(item));
    navigation_->setDialogOpen(true);
    const auto dialogClosed =
        qScopeGuard([this] { navigation_->setDialogOpen(false); });
    if (service_.isConnected(id) &&
        quesail::ui::MessageDialog::question(this, "关闭连接",
                              "关闭此连接的所有会话？未提交的 SQL "
                              "事务会回滚，查询文本和本地编辑草稿会保留。",
                              QMessageBox::Yes | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    if (!index.isValid())
        return;
    if (service_.busy()) {
        status_->setText("当前有数据库操作正在执行，请稍后关闭连接");
        return;
    }
    for (int tab = 0; tab < tabs_->count(); ++tab)
        if (auto* data = dynamic_cast<DataPane*>(tabs_->widget(tab)); data && data->profileId == id)
            data->stopAutomaticRefresh();
    querySessions_->disconnectProfile(id);
    navigation_->clearConnectionCatalog(navigation_->itemFor(index));
    refreshObjectsPanes();
    navigation_->focusTree();
    closingConnectionStatusId_ = id;
    status_->setText("正在关闭连接…");
    refreshWorkspaceActivity();
}
void MainWindow::openObject(QTreeWidgetItem *item, bool definition) {
    auto node = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    auto id = item->data(0, Qt::UserRole).toString();
    for (const auto &p : profiles_)
        if (p.id == id) {
            if (node.kind=="redisKey" && quesail::isRedisFamily(p.driver)) {
                openRedisKey(id,node);
                return;
            }
            if (p.driver == quesail::DatabaseKind::TimescaleDb && node.kind == "timescaleHypertable") {
                node.kind="table";
                node.tableProperties["timescaleHypertable"]=true;
            } else if (p.driver == quesail::DatabaseKind::TimescaleDb && node.kind == "timescaleAggregate") {
                node.kind="materializedView";
                node.tableProperties["timescaleContinuous"]=true;
            }
            if(quesail::isPackageObject(node.kind)){openSource(item,true);return;}
            if(((p.driver==quesail::DatabaseKind::SQLite || p.driver==quesail::DatabaseKind::PrestoSql) && node.kind=="builtin") || (quesail::isRoutineObject(node.kind) && !quesail::supportsSourceDesign(p.driver,node) && quesail::supportsObjectProperties(p.driver,node.kind))) {
                showObjectProperties(id,node);return;
            }
            if (node.kind == "tablespace") {
                showObjectProperties(id, node);
                return;
            }
            if (p.driver==quesail::DatabaseKind::Materialize && (node.kind=="streamSource" || node.kind=="streamSink")) {
                if (node.kind=="streamSink" || definition) openSource(item,true);
                else if (!service_.operationBusy()) createDataPane(p,node)->requestRefresh();
                return;
            }
            if (p.driver==quesail::DatabaseKind::RisingWave && node.kind=="streamSource") {
                if (definition) openSource(item,true);
                else showObjectProperties(id,node);
                return;
            }
            if (p.driver==quesail::DatabaseKind::RisingWave && node.kind=="streamSink") {
                showObjectProperties(id,node);
                return;
            }
            if(node.kind=="sequence") {
                if(definition)showObjectProperties(id,node);
                else sequenceDialog(id,node,true);
                return;
            }
            const bool sparkObjects = p.driver != quesail::DatabaseKind::Kyuubi ||
                node.tableProperties.value("kyuubiSparkCatalog").toBool();
            const bool opensData = !definition && sparkObjects &&
                (node.kind == "table" || node.kind == "view" || node.kind == "materializedView" ||
                 (p.driver==quesail::DatabaseKind::IoTDb && node.kind=="iotdbDevice") ||
                 (p.driver==quesail::DatabaseKind::CnosDb && node.kind=="cnosStream")) &&
                quesail::supportsDataBrowsing(p.driver);
            if (opensData ? service_.operationBusy() : service_.busy()) {
                status_->setText("请等待当前操作完成");
                return;
            }
            if (definition && (p.driver==quesail::DatabaseKind::CnosDb || p.driver==quesail::DatabaseKind::HsqlDb || p.driver==quesail::DatabaseKind::Derby || p.driver==quesail::DatabaseKind::Ignite3 || p.driver==quesail::DatabaseKind::Ignite2) && node.kind=="table") {
                showObjectProperties(id,node);
                return;
            }
            if ((definition || node.kind=="accessSavedQuery") &&
                (quesail::isGenericJdbc(p.driver) || p.driver==quesail::DatabaseKind::Access ||
                 p.driver==quesail::DatabaseKind::Kylin || quesail::usesRemoteSqliteDialect(p.driver)) &&
                quesail::supportsObjectProperties(p.driver,node.kind)) {
                showObjectProperties(id,node);
                return;
            }
            if (definition && (node.kind == "materializedView" ||
                ((p.driver==quesail::DatabaseKind::YugabyteDb || p.driver==quesail::DatabaseKind::PolarDbPostgres) &&
                 node.kind=="table"))) {
                showObjectProperties(id, node);
                return;
            }
            const bool specialView=p.driver==quesail::DatabaseKind::ClickHouse && node.kind=="view" && !node.detail.isEmpty() && node.detail!="View";
            if (definition && sparkObjects && !specialView && quesail::supportsSourceDesign(p.driver, node.kind)) {
                openSource(item, true);
                return;
            }
            if (opensData) {
                createDataPane(p, node)->requestRefresh();
                return;
            }
            newQuery(definition ? quesail::definitionSql(p, node)
                                : quesail::previewSql(p, node),
                     id, node.database,
                     definition ? quesail::WorkspaceTabKind::Definition
                                : quesail::WorkspaceTabKind::Preview, node.schema);
            if (quesail::isRedisFamily(p.driver))
                currentPane()->setProperty("redisPreviewKey", node.key);
            tabs_->setTabText(tabs_->currentIndex(),
                              node.name + ((quesail::isHttpMetadataService(p.driver) && !quesail::supportsVectorService(p.driver) &&
                                  (node.kind=="httpServiceInfo" || (!quesail::usesRemoteSqliteDialect(p.driver) &&
                                      p.driver!=quesail::DatabaseKind::Pulsar))) ? " · 连接" : p.driver == quesail::DatabaseKind::RabbitMq ? " · 管理指标" : definition ? " · 定义" : " · 数据"));
            tabs_->setTabToolTip(tabs_->currentIndex(),
                                 p.name + " · " + node.database + " · " +
                                     node.schema);
            runCurrent();
            break;
        }
}
DataPane *MainWindow::createDataPane(const quesail::ConnectionProfile &p,
                                     const quesail::CatalogNode &node) {
    auto *pane = new DataPane(p, node, service_, [this, id = p.id] {
        return connectionController_->authenticatedProfile(id);
    });
    const auto index = addWorkspaceTab(pane, pane->tabTitle());
    tabs_->setTabToolTip(index,
                         p.name + " / " + node.database + " / " + node.schema);
    tabs_->setCurrentIndex(index);
    connect(pane, &DataPane::activityChanged, this, &MainWindow::refreshWorkspaceActivity);
    connect(pane, &DataPane::operationFinished, this, &MainWindow::queryFinished);
    connect(pane, &DataPane::statusChanged, status_, &QLabel::setText);
    connect(pane, &DataPane::errorOccurred, this, &MainWindow::showError);
    connect(pane, &DataPane::tableDesignRequested, this, [this, pane] {
        openTableDesigner(pane->profileId, pane->tableNode(), true);
    });
    connect(pane, &DataPane::cqlTableEditRequested, this,
            [this, pane](const quesail::CatalogNode& table, quesail::CqlTableAction action) {
                cqlTableDialog(pane->profileId, table, action);
            });
    connect(pane, &DataPane::tablePropertiesRequested, this, [this, pane] {
        showObjectProperties(pane->profileId, pane->tableNode());
    });
    connect(pane, &DataPane::tableTaskRequested, this, [this, pane](quesail::TableAction task) {
        tableTaskDialog(pane->profileId, pane->tableNode(), task);
    });
    connect(pane, &DataPane::tabTitleChanged, this, [this, pane](const QString &title) {
        if (const auto index = tabs_->indexOf(pane); index >= 0)
            tabs_->setTabText(index, title);
    });
    return pane;
}
bool MainWindow::promptPassword(quesail::ConnectionProfile &profile) {
    return connectionController_->promptPassword(profile);
}
void MainWindow::showError(const QString &title, const QString &detail) {
    auto *box = dynamic_cast<quesail::ui::DatabaseErrorDialog *>(
        findChild<QDialog *>("databaseErrorDialog"));
    if (!box)
        box = new quesail::ui::DatabaseErrorDialog(this);
    box->setError(title, detail);
    box->show();
    box->raise();
    box->activateWindow();
}

void MainWindow::syncConnections() {
    queryDatabases_.clear();
    querySchemas_.clear();
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = dynamic_cast<QueryPane *>(tabs_->widget(i))) {
            QSignalBlocker blocker(pane->connection);
            pane->connection->clear();
            for (const auto &profile : profiles_)
                if (profile.driver != quesail::DatabaseKind::Ssh)
                    pane->connection->addItem(quesail::ui::connectionListIcon(profile.driver),
                                              profile.name, profile.id);
            pane->connection->setCurrentIndex(
                pane->connection->findData(pane->profileId));
        }
    refreshObjectsPanes();
}
TablePane *MainWindow::createTablePane(const quesail::ConnectionProfile &profile,
                                       const quesail::CatalogNode &node,
                                       bool existing) {
    auto *pane = new TablePane(profile, node, existing);
    if (profile.driver==quesail::DatabaseKind::Dameng && !existing) {
        QStringList schemas;
        for (const auto &scope : navigation_->namespaces(profile.id))
            if (scope.kind == "schema") schemas << scope.schema;
        pane->setSchemaChoices(schemas);
    }
    auto *controller = new TableDesignController(
        *pane, service_,
        [this, pane] { return databaseToolProfile(pane->profileId, pane->tableNode()); },
        [this](const QString &id, const quesail::CatalogNode &table) {
            return hasTableDataDraft(id, table);
        });
    connect(controller, &TableDesignController::activityChanged, this,
            &MainWindow::refreshWorkspaceActivity);
    connect(controller, &TableDesignController::statusChanged, status_, &QLabel::setText);
    connect(controller, &TableDesignController::errorOccurred, this, &MainWindow::showError);
    connect(controller, &TableDesignController::operationFinished, this, &MainWindow::queryFinished);
    connect(controller, &TableDesignController::structureSaved, this,
            &MainWindow::handleTableStructureSaved);
    connect(pane, &TablePane::draftChanged, this, [this, pane] {
        if (const auto index = tabs_->indexOf(pane); index >= 0)
            tabs_->setTabText(index, pane->tabTitle());
    });

    const auto index = addWorkspaceTab(pane, existing ? pane->tabTitle() : "新建表");
    tabs_->setCurrentIndex(index);
    pane->updateWorkspaceActivity({service_.busy(), service_.operationBusy()});
    metadata_->updateContext(*pane);
    return pane;
}

bool MainWindow::hasTableDataDraft(const QString &id, const quesail::CatalogNode &node) const {
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = dynamic_cast<DataPane *>(tabs_->widget(i));
            pane && pane->matchesTable(id, node) && pane->dirty())
            return true;
    return false;
}

void MainWindow::handleTableStructureSaved(const QString &id, const quesail::CatalogNode &node) {
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = dynamic_cast<DataPane *>(tabs_->widget(i));
            pane && pane->matchesTable(id, node))
            pane->preventEditingAfterSchemaChange();
    navigation_->invalidateTable(id, node);
    QTimer::singleShot(0, this, [this, id, node] {
        if (!service_.busy())
            navigation_->refreshFolder(id, node, "tables", true);
    });
}

void MainWindow::openTableDesigner(QTreeWidgetItem *item, bool existing) {
    if (!item)
        return;
    openTableDesigner(item->data(0, Qt::UserRole).toString(),
                      item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>(), existing);
}
void MainWindow::openTableDesigner(const QString &id, quesail::CatalogNode n, bool existing) {
    if (existing ? n.kind != "table"
                 : (n.kind != "schema" && n.kind != "database" &&
                    n.kind != "tables" && n.kind != "tableGroup" &&
                    n.kind != "table" && n.kind != "timescaleHypertables" && n.kind!="tdStables"))
        return;
    auto it = std::find_if(profiles_.begin(), profiles_.end(),
                           [&](auto p) { return p.id == id; });
    if (it == profiles_.end() || (it->driver==quesail::DatabaseKind::IoTDb && !it->iotdbTable) || (quesail::usesExtendedCatalog(it->driver) && !quesail::hasExtendedTableDesigner(it->driver)) || quesail::isCommandDatabase(it->driver))
        return;
    if (quesail::isGenericJdbc(it->driver) &&
        (!existing || it->readOnly || it->http.enabled ||
         quesail::genericJdbcTableDesignDialect(n)==quesail::DatabaseKind::Unknown))
        return;
    if (existing && it->driver==quesail::DatabaseKind::Tdengine &&
        n.tableProperties.value("tdengineTableKind")=="CHILD_TABLE") {
        n.object=n.name=n.tableProperties.value("tdengineStable").toString();
        n.tableProperties["tdengineTableKind"]="SUPER_TABLE";
        n.key.clear();
    }
    if (existing)
        for (int i = 0; i < tabs_->count(); ++i)
            if (auto *p = dynamic_cast<TablePane *>(tabs_->widget(i));
                p && p->originalDefinition().exists && p->matchesTable(id, n)) {
                tabs_->setCurrentIndex(i);
                return;
            }
    if (!existing) {
        if (n.kind == "timescaleHypertables") n.tableProperties["timescaleHypertableDraft"] = true;
        if (it->driver==quesail::DatabaseKind::Tdengine)
            n.tableProperties["tdengineTableKind"] = n.kind=="tdStables" ? "SUPER_TABLE" : "NORMAL_TABLE";
        n.kind = "table";
        n.object.clear();
        n.name.clear();
        if (it->driver==quesail::DatabaseKind::Ignite3) n.key.clear();
        if ((quesail::usesUpstreamPostgres(it->driver) || it->driver==quesail::DatabaseKind::KwDb ||
             quesail::isStreamingSql(it->driver)) && n.schema.isEmpty())
            n.schema = "public";
        if (it->driver == quesail::DatabaseKind::SQLServer &&
            n.schema.isEmpty())
            n.schema = "dbo";
    }
    auto *pane = createTablePane(*it, n, existing);
    if (existing)
        pane->requestReload();
    else
        pane->focusName();
}
void MainWindow::editTableChild(QTreeWidgetItem *item, int operation) {
    if (!item)
        return;
    auto child = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    auto *table = item;
    while (
        table &&
        table->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>().kind !=
            "table")
        table = table->parent();
    if (!table)
        return;
    openTableDesigner(table, true);
    auto *pane = dynamic_cast<TablePane *>(tabs_->currentWidget());
    if (pane && pane->tableNode().object == child.object &&
        pane->profileId == item->data(0, Qt::UserRole).toString())
        pane->focusObject(child.kind, child.name, operation);
}
void MainWindow::addConnection() {
    for (int i = 0; i < tabs_->count(); ++i)
        if (returnFromDriverManager(dynamic_cast<WorkspacePane*>(tabs_->widget(i))))
            return;
    connectionController_->create(navigation_->selectedConnectionGroup());
}
RedisBrowserPane *MainWindow::openRedisBrowser(const QString &id, const QString &database, bool scan) {
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &profile) {
        return profile.id == id && quesail::isRedisFamily(profile.driver);
    });
    if (entry == profiles_.cend()) return nullptr;
    auto profile = *entry;
    profile.ssh.environment = connectionController_->sshEnvironment(profile);
    if (profile.ssh.environment == quesail::SshEnvironment::Production) profile.readOnly = true;
    if (!database.isEmpty()) profile.database = database;
    const auto db = profile.database.isEmpty() ? QStringLiteral("0") : profile.database;
    auto *pane = new RedisBrowserPane(profile, service_,
        [this, id] { return connectionController_->authenticatedProfile(id); },
        [this, id, db](QVector<QByteArray> keys) {
            if (auto *console = openRedisConsole(id, db)) console->setKeys(std::move(keys));
        }, tabs_);
    const auto index = addWorkspaceTab(pane, QString("%1 · db%2 键").arg(entry->name, db),
                                        quesail::ui::databaseIcon(entry->driver));
    if (scan) {
        tabs_->setCurrentIndex(index);
        pane->startScan();
    }
    return pane;
}

void MainWindow::openRedisKey(const QString& id,const quesail::CatalogNode& node) {
    const auto decoded=QByteArray::fromBase64Encoding(node.key.toLatin1(),QByteArray::AbortOnBase64DecodingErrors);
    if (!decoded) return;
    if (auto* pane=openRedisBrowser(id,node.database,false)) {
        tabs_->setCurrentWidget(pane);
        pane->openKey(decoded.decoded);
    }
}

RedisConsolePane *MainWindow::openRedisConsole(const QString &id, const QString &database, const QString &draft) {
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &profile) {
        return profile.id == id && quesail::isRedisFamily(profile.driver);
    });
    if (entry == profiles_.cend()) return nullptr;
    auto profile = *entry;
    if (!database.isEmpty()) profile.database = database;
    if (connectionController_->sshEnvironment(profile) == quesail::SshEnvironment::Production)
        profile.readOnly = true;
    auto *pane = new RedisConsolePane(profile, service_,
        [this, id] { return connectionController_->authenticatedProfile(id); }, tabs_);
    pane->setDraft(draft);
    tabs_->setCurrentIndex(addWorkspaceTab(pane, QString("db%1 · 命令行").arg(pane->database)));
    pane->focusCommand();
    return pane;
}

void MainWindow::openSshWorkspace(const QString &id) {
    auto *pane = createSshPane(id, false);
    if (!pane) return;
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) { return p.id == id; });
    const int index = addWorkspaceTab(pane, pane->tabTitle(entry->name));
    tabs_->setCurrentIndex(index);
}

QList<SshPane*> MainWindow::sshPanes() const {
    QList<SshPane*> result;
    for (int index = 0; index < tabs_->count(); ++index)
        if (auto *root = dynamic_cast<SshPane*>(tabs_->widget(index))) result += root->sessions();
    return result;
}

namespace {
QString sshSettingsPrefix(const QString &directory) {
    return "ssh/" + QString::fromLatin1(QCryptographicHash::hash(directory.toUtf8(), QCryptographicHash::Sha256).toHex());
}
}

SshPane *MainWindow::createSshPane(const QString &id, bool split, bool connectNow) {
    const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                    [&](const auto &p) { return p.id == id; });
    if (entry == profiles_.cend() || entry->driver != quesail::DatabaseKind::Ssh) return nullptr;
    if (!quesail::sshAvailable()) {
        if (connectNow) showError("无法打开 SSH 连接", "此构建未包含 SSH 支持。");
        return nullptr;
    }
    auto profile = connectNow ? connectionController_->authenticatedProfile(id) : std::optional{*entry};
    if (!profile) return nullptr;
    if (!connectNow) profile->ssh.environment = connectionController_->sshEnvironment(*profile);
    if (connectNow && profile->ssh.runStartupCommand && !profile->ssh.startupCommand.trimmed().isEmpty() &&
        profile->ssh.environment == quesail::SshEnvironment::Production) {
        QMessageBox confirm(QMessageBox::Warning, "生产环境登录命令",
            QString("在 %1@%2:%3 执行以下登录命令？\n\n%4")
                .arg(profile->ssh.user, profile->ssh.host).arg(profile->ssh.port).arg(profile->ssh.startupCommand),
            QMessageBox::Yes | QMessageBox::No | QMessageBox::Cancel, this);
        confirm.setTextFormat(Qt::PlainText);
        confirm.button(QMessageBox::Yes)->setText("执行并打开");
        confirm.button(QMessageBox::No)->setText("仅打开终端");
        confirm.setDefaultButton(QMessageBox::No);
        const auto decision = confirm.exec();
        if (decision != QMessageBox::Yes && decision != QMessageBox::No) return nullptr;
        profile->ssh.runStartupCommand = decision == QMessageBox::Yes;
    }
    QSet<int> usedNumbers;
    for (auto *pane : sshPanes())
        if (pane->profileId == id)
            usedNumbers.insert(pane->sessionNumber());
    int session = 1;
    while (usedNumbers.contains(session)) ++session;
    auto* pane = new SshPane(*profile, session, [this](const QString &hostId, const QString &key) {
        auto found = std::find_if(profiles_.begin(), profiles_.end(), [&](const auto &p) { return p.id == hostId; });
        if (found == profiles_.end()) return false;
        const auto previous = found->ssh.hostKey;
        found->ssh.hostKey = key;
        if (saveWorkspace()) return true;
        found->ssh.hostKey = previous;
        return false;
    }, [this, id] {
        bool connected = false;
        for (const auto *pane : sshPanes()) {
            if (pane->profileId == id && pane->connected()) {
                connected = true;
                break;
            }
        }
        navigation_->setSshConnected(id, connected);
        refreshConnectionStates();
    }, [this](SshPane *root, Qt::Orientation orientation) {
        QPointer<SshPane> anchor(root);
        if (root->sessions().size() >= 4) {
            status_->setText("每个 SSH 标签最多打开 4 个分屏。");
            return;
        }
        const auto selected = chooseSshConnection(root->profileId);
        if (!anchor || selected.isEmpty()) return;
        if (auto *child = createSshPane(selected, true)) {
            if (anchor) anchor->addSplit(child, orientation);
            else child->deleteLater();
        }
    }, split, nullptr, connectNow, [this, id] { return connectionController_->authenticatedProfile(id); });
    pane->setCursorAppearance(preferences_.sshCursorStyle, preferences_.sshCursorBlink);
    if (!connectNow) return pane;
    QSettings settings;
    const auto key = sshSettingsPrefix(dataDirectory_) + "/recent";
    auto recent = settings.value(key).toStringList();
    recent.removeAll(id);
    recent.prepend(id);
    while (recent.size() > 16) recent.removeLast();
    settings.setValue(key, recent);
    return pane;
}

QString MainWindow::chooseSshConnection(const QString &current) {
    using namespace quesail::ui;
    const auto favoritesKey = sshSettingsPrefix(dataDirectory_) + "/favorites";
    QSettings settings;
    auto favorites = settings.value(favoritesKey).toStringList();
    const auto recent = settings.value(sshSettingsPrefix(dataDirectory_) + "/recent").toStringList();
    Dialog dialog(this);
    dialog.setObjectName("sshHostPicker");
    dialog.setWindowTitle(current.isEmpty() ? "快速连接 SSH" : "选择分屏连接");
    dialog.resize(690, 450);
    auto *layout = new QVBoxLayout(&dialog);
    auto *search = new TextInput(&dialog);
    search->setObjectName("sshHostSearch");
    search->setPlaceholderText("搜索名称、主机、用户名、分组或环境");
    layout->addWidget(search);
    auto *list = new QTreeWidget(&dialog);
    list->setObjectName("sshHostResults");
    list->setRootIsDecorated(false);
    list->setUniformRowHeights(true);
    list->setHeaderLabels({"连接", "主机", "环境", "分组"});
    list->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    list->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    layout->addWidget(list, 1);
    auto *actions = new QHBoxLayout;
    auto *favorite = new Button("收藏", "sshFavorite", QuickActionIcon::Save);
    actions->addWidget(favorite);
    actions->addStretch();
    auto *buttons = new FormButtons(&dialog);
    auto *open = buttons->button(QDialogButtonBox::Save);
    open->setText(current.isEmpty() ? "打开连接" : "打开分屏");
    actions->addWidget(buttons);
    layout->addLayout(actions);
    QString selected;
    auto updateActions = [&] {
        const auto *item = list->currentItem();
        selected = item ? item->data(0, Qt::UserRole).toString() : QString{};
        favorite->setEnabled(!selected.isEmpty());
        favorite->setText(favorites.contains(selected) ? "取消收藏" : "收藏");
        open->setEnabled(!selected.isEmpty());
    };
    auto rebuild = [&](const QString &preferred) {
        QHash<QString, QString> groups;
        for (const auto &group : navigation_->connectionGroups()) groups.insert(group.id, group.name);
        QVector<const quesail::ConnectionProfile*> entries;
        for (const auto &profile : std::as_const(profiles_))
            if (profile.driver == quesail::DatabaseKind::Ssh) entries.append(&profile);
        auto rank = [&](const QString &id) {
            if (favorites.contains(id)) return 0;
            const auto index = recent.indexOf(id);
            return index >= 0 ? int(index) + 1 : 100;
        };
        std::sort(entries.begin(), entries.end(), [&](const auto *left, const auto *right) {
            const int a = rank(left->id), b = rank(right->id);
            return a == b ? left->name.localeAwareCompare(right->name) < 0 : a < b;
        });
        list->clear();
        const auto tokens = search->text().split(QRegularExpression("\\s+"), Qt::SkipEmptyParts);
        QTreeWidgetItem *preferredItem = nullptr;
        for (const auto *profile : entries) {
            const auto group = groups.value(profile->groupId);
            const auto environment = quesail::sshEnvironmentLabel(connectionController_->sshEnvironment(*profile));
            const auto host = QString("%1@%2:%3").arg(profile->ssh.user, profile->ssh.host).arg(profile->ssh.port);
            const auto label = QStringList{profile->name, host, group, environment}.join(' ');
            if (!std::all_of(tokens.cbegin(), tokens.cend(), [&](const auto &word) { return label.contains(word, Qt::CaseInsensitive); })) continue;
            auto *item = new QTreeWidgetItem(list, {favorites.contains(profile->id) ? "★ " + profile->name : profile->name,
                                                   host, environment, group});
            item->setData(0, Qt::UserRole, profile->id);
            if (profile->id == preferred) preferredItem = item;
        }
        list->setCurrentItem(preferredItem ? preferredItem : list->topLevelItem(0));
        search->setToolTip(entries.isEmpty() ? "请先新建 SSH 连接，或在连接菜单导入 OpenSSH 配置。" : QString{});
        updateActions();
    };
    connect(search, &QLineEdit::textChanged, &dialog, [&] { rebuild({}); });
    connect(list, &QTreeWidget::currentItemChanged, &dialog, updateActions);
    connect(favorite, &QToolButton::clicked, &dialog, [&] {
        const auto id = selected;
        if (id.isEmpty()) return;
        if (!favorites.removeOne(id)) favorites.prepend(id);
        settings.setValue(favoritesKey, favorites);
        rebuild(id);
    });
    auto accept = [&] { if (!selected.isEmpty()) dialog.accept(); };
    connect(search, &QLineEdit::returnPressed, &dialog, accept);
    for (const auto direction : {Qt::Key_Up, Qt::Key_Down}) {
        auto *step = new QShortcut(QKeySequence(direction), search);
        step->setContext(Qt::WidgetShortcut);
        connect(step, &QShortcut::activated, &dialog, [list, direction] {
            const auto row = list->indexOfTopLevelItem(list->currentItem()) + (direction == Qt::Key_Down ? 1 : -1);
            if (auto *item = list->topLevelItem(row)) { list->setCurrentItem(item); list->scrollToItem(item); }
        });
    }
    connect(list, &QTreeWidget::itemActivated, &dialog, accept);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    rebuild(current);
    search->setFocus();
    return dialog.exec() == QDialog::Accepted ? selected : QString{};
}

void MainWindow::editConnection() {
    auto *item = navigation_->currentItem();
    if (!item ||
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>().kind !=
            "connection")
        return;
    connectionController_->edit(item->data(0, Qt::UserRole).toString());
}
bool MainWindow::hasConnectionDrafts(const QString &id) const {
    for (int i = 0; i < tabs_->count(); ++i) {
        auto *pane = dynamic_cast<WorkspacePane *>(tabs_->widget(i));
        if (!pane || pane->profileId != id)
            continue;
        if (auto *query = dynamic_cast<QueryPane *>(pane);
            query && (query->hasActiveTransaction() || query->hasResultEdits() || query->committingResultEdits()))
            return true;
        for (auto *source : sourceEditors(pane))
            if (source->dirty())
                return true;
        if (auto *data = dynamic_cast<DataPane *>(pane); data && data->dirty())
            return true;
        if (auto *table = dynamic_cast<TablePane *>(pane);
            table && table->dirty())
            return true;
    }
    return false;
}
void MainWindow::handleConnectionSaved(const QString &id, bool edited, bool endpointChanged) {
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto &entry) { return entry.id == id; });
    if (profile == profiles_.cend())
        return;
    const auto name = profile->name;
    if (profile->driver == quesail::DatabaseKind::Ssh) {
        if (endpointChanged)
            for (auto *pane : sshPanes())
                if (pane->usesProfile(id)) pane->disconnectSession();
        for (int i = tabs_->count() - 1; i >= 0; --i) {
            if (auto* pane = dynamic_cast<SshPane*>(tabs_->widget(i)); pane && pane->profileId == id) {
                if (endpointChanged) {
                    disposeWorkspacePane(pane);
                } else {
                    tabs_->setTabText(i, pane->tabTitle(name));
                }
            }
        }
        navigation_->rebuild();
        navigation_->selectItem(navigation_->connectionItem(id), true);
        return;
    }
    if (endpointChanged) {
        metadata_->removeProfile(id);
        querySessions_->disconnectProfile(id);
        if (auto *item = navigation_->connectionItem(id))
            navigation_->clearConnectionCatalog(item);
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *query = dynamic_cast<QueryPane *>(tabs_->widget(i));
                query && query->profileId == id)
                query->database.clear();
            if (auto *data = dynamic_cast<DataPane *>(tabs_->widget(i));
                data && data->profileId == id)
                data->preventEditingAfterConnectionChange();
            if (auto *table = dynamic_cast<TablePane *>(tabs_->widget(i));
                table && table->profileId == id)
                table->invalidateConnection();
            for (auto *source : sourceEditors(tabs_->widget(i)))
                if (source->profileId == id) {
                    source->needsReload = true;
                    source->loaded = false;
                    source->setBusy(false);
                    source->message->setText("连接配置已修改，请重新读取对象定义。");
                }
        }
    }
    if (edited)
        connection_->setItemText(connection_->findData(id), name);
    else {
        connection_->addItem(name, id);
        connection_->setCurrentIndex(connection_->count() - 1);
    }
    syncConnections();
    navigation_->rebuild();
    navigation_->selectItem(navigation_->connectionItem(id), true);
}
void MainWindow::namespaceDialog(QTreeWidgetItem *item,
                                 quesail::NamespaceKind kind) {
    if (!item || service_.busy())
        return;
    const auto node =
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    const auto id = item->data(0, Qt::UserRole).toString();
    auto it = std::find_if(profiles_.begin(), profiles_.end(),
                           [&](const auto &p) { return p.id == id; });
    if (it == profiles_.end())
        return;
    if (!quesail::supportsNamespace(it->driver, kind) || it->readOnly)
        return;
    if (kind == quesail::NamespaceKind::Schema && node.kind != "database" &&
        node.kind != "schema" &&
        !(node.kind == "connection" && (quesail::usesSchemaAtConnection(it->driver) ||
          it->driver == quesail::DatabaseKind::DuckDb || quesail::isInterSystems(it->driver) || quesail::isSpanner(it->driver))))
        return;
    if (!promptPassword(*it))
        return;
    auto target = *it;
    if (kind == quesail::NamespaceKind::Schema &&
        target.driver != quesail::DatabaseKind::Oracle && target.driver != quesail::DatabaseKind::DuckDb &&
        !quesail::isSpanner(target.driver) && !node.database.isEmpty())
        target.database = node.database;
    NamespaceDialog dialog(target, kind, service_, this);
    const bool accepted = dialog.exec() == QDialog::Accepted;
    refreshWorkspaceActivity();
    if (!accepted && !dialog.partialResult())
        return;
    const auto draft = dialog.draft();
    const bool firebird = target.driver == quesail::DatabaseKind::Firebird;
    if (target.driver == quesail::DatabaseKind::SQLite || firebird) {
        auto created = firebird ? target : quesail::ConnectionProfile{};
        created.id = QUuid::createUuid().toString(QUuid::Id128);
        created.database = firebird ? draft.name.trimmed() : draft.filePath;
        created.name = firebird ? created.database.section(QRegularExpression("[/\\\\]"), -1)
                                : draft.name.trimmed();
        created.groupId = target.groupId;
        if (firebird) {
            created.advanced.initialSql.clear();
            created.advanced.autoConnect = false;
            created.savePassword = false;
            created.ssh.savePassword = false;
            if (created.credentialSource != quesail::CredentialSource::Passwordless)
                created.credentialSource = quesail::CredentialSource::Prompt;
        }
        const auto base = created.name;
        int suffix = 2;
        while (
            std::any_of(profiles_.begin(), profiles_.end(), [&](const auto &p) {
                return p.name.compare(created.name, Qt::CaseInsensitive) == 0;
            }))
            created.name = base + " " + QString::number(suffix++);
        profiles_.push_back(created);
        if (!saveWorkspace()) {
            profiles_.pop_back();
            showError(
                "数据库已创建",
                QString("数据库文件已保存到 "
                        "%1，但连接配置保存失败。可通过新建连接打开该文件。")
                    .arg(created.database));
            return;
        }
        connection_->addItem(created.name, created.id);
        syncConnections();
        navigation_->rebuild();
        navigation_->selectItem(navigation_->connectionItem(created.id), true);
    } else {
        auto *targetItem =
            kind == quesail::NamespaceKind::Database ||
                    quesail::usesSchemaAtConnection(target.driver) ||
                    target.driver == quesail::DatabaseKind::DuckDb
                ? navigation_->connectionItem(id)
                : navigation_->findCatalogItem(id, [&](const auto &node) {
                      return node.kind == "database" &&
                             node.database == target.database;
                  });
        if (targetItem) {
            navigation_->expandCatalog(targetItem, true, true);
            targetItem->setExpanded(true);
        }
    }
    status_->setText(
        dialog.partialResult()
            ? QString("用户已创建，后续授权未完成：") + draft.name
            : (quesail::isCqlFamily(target.driver) ? "键空间"
               : target.driver == quesail::DatabaseKind::Oracle ? "用户 / Schema"
               : kind == quesail::NamespaceKind::Schema       ? "Schema"
                                                              : "数据库") +
                  QString("已创建：") + draft.name);
}
void MainWindow::dropNamespaceDialog(QTreeWidgetItem *item, bool cascade) {
    if (!item || service_.busy() || namespaceDeletion_)
        return;
    const auto node =
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    if (node.kind != "database" && node.kind != "schema")
        return;
    const auto id = item->data(0, Qt::UserRole).toString();
    auto saved = std::find_if(profiles_.begin(), profiles_.end(),
                              [&](const auto &p) { return p.id == id; });
    if (saved == profiles_.end() || saved->readOnly)
        return;
    const bool database = node.kind == "database";
    const auto kind = database ? quesail::NamespaceKind::Database
                               : quesail::NamespaceKind::Schema;
    if (!quesail::supportsNamespaceDrop(saved->driver, kind))
        return;
    const auto name = database ? node.database : node.schema;
    auto profile = *saved;
    if (!database && profile.driver != quesail::DatabaseKind::Oracle &&
        profile.driver != quesail::DatabaseKind::DuckDb && !node.database.isEmpty())
        profile.database = node.database;
    QString sql;
    try {
        sql = quesail::dropNamespaceSql(profile, kind, name, cascade);
    } catch (const std::exception &e) {
        showError("无法生成删除语句", QString::fromUtf8(e.what()));
        return;
    }
    NamespaceDropDialog dialog(profile.driver, kind, name, sql, this, cascade);
    dialog.setSubmit([&, driver = profile.driver] {
        if (service_.busy() || namespaceDeletion_) return false;
        const auto current = std::find_if(profiles_.begin(), profiles_.end(),
                                          [&](const auto& entry) { return entry.id == id; });
        if (current == profiles_.end() || current->driver != driver || !promptPassword(*current))
            return false;
        auto target = *current;
        if (!database && target.driver != quesail::DatabaseKind::Oracle &&
            target.driver != quesail::DatabaseKind::DuckDb && !node.database.isEmpty())
            target.database = node.database;
        namespaceDeletion_ = NamespaceDeletion{target, kind, name, QUuid::createUuid().toString(),
                                               false, cascade, node.key, &dialog};
        if (database) querySessions_->disconnectDatabase(id, name);
        startPendingNamespaceDrop();
        return true;
    });
    dialog.exec();
}
void MainWindow::startPendingNamespaceDrop() {
    if (!namespaceDeletion_ || namespaceDeletion_->started || service_.busy())
        return;
    auto &deletion = *namespaceDeletion_;
    if (service_.dropNamespace(deletion.profile, deletion.kind, deletion.name,
                               deletion.request, deletion.cascade, deletion.expectedIdentity)) {
        deletion.started = true;
        refreshWorkspaceActivity();
        status_->setText(QString("正在删除 %1…").arg(deletion.name));
    }
}
bool MainWindow::saveTableSettings(const QJsonObject &settings) {
    if (!tableSettingsWritable_) {
        quesail::ui::MessageDialog::warning(
            this, "设置未保存",
            "原表视图设置文件无法读取；请先修复该文件，程序未覆盖它。");
        return false;
    }
    auto bytes = QJsonDocument(settings).toJson();
    if (bytes.size() > 4 * 1024 * 1024) {
        quesail::ui::MessageDialog::warning(this, "设置未保存", "表视图设置超过上限");
        return false;
    }
    try {
        quesail::LocalStore db(quesail::localStorePath(dataDirectory_));
        db.putDocument("table-views", bytes);
        return true;
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, "设置未保存", QString::fromUtf8(e.what()));
        return false;
    }
}
void MainWindow::saveTableView(QTreeWidgetItem *item) {
    if (!item)
        return;
    const auto id = item->data(0, Qt::UserRole).toString();
    const auto node =
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    auto *pane = dynamic_cast<DataPane *>(tabs_->currentWidget());
    if (!pane || !pane->isLoaded() || !pane->matchesTable(id, node)) {
        quesail::ui::MessageDialog::information(this, "保存配置",
                                 "请先打开该表的数据页并应用筛选 / 排序。");
        return;
    }
    bool ok = false;
    auto name = QInputDialog::getText(this, "保存表视图配置", "配置名称",
                                      QLineEdit::Normal, {}, &ok)
                    .trimmed();
    if (!ok || name.isEmpty())
        return;
    auto key = NavigationPane::tableSettingsKey(id, node);
    auto before = tableSettings_;
    auto settings = tableSettings_[key].toObject();
    auto all = settings["profiles"].toObject();
    auto views = all[node.object].toArray();
    for (auto view : views)
        if (view.toObject()["name"].toString() == name) {
            quesail::ui::MessageDialog::information(this, "名称重复", "请使用新的配置名称。");
            return;
        }
    auto view = pane->viewSettings();
    view["name"] = name;
    views << view;
    all[node.object] = views;
    settings["profiles"] = all;
    tableSettings_[key] = settings;
    if (!saveTableSettings(tableSettings_))
        tableSettings_ = before;
}
void MainWindow::openTableView(QTreeWidgetItem *item, const QJsonObject &view) {
    if (!item || service_.busy())
        return;
    const auto id = item->data(0, Qt::UserRole).toString();
    const auto n =
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    for (auto p : profiles_)
        if (p.id == id) {
            createDataPane(p, n)->openSavedView(view);
            return;
        }
}
void MainWindow::tableTaskDialog(QTreeWidgetItem *item,
                                 quesail::TableAction action,
                                 const QString &option, bool withData, bool cascade) {
    if (item)
        tableTaskDialog(item->data(0, Qt::UserRole).toString(),
                        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>(),
                        action, option, withData, cascade);
}
void MainWindow::tableTaskDialog(const QString &id, quesail::CatalogNode node,
                                 quesail::TableAction action,
                                 const QString &option, bool withData, bool cascade) {
    if (service_.busy())
        return;
    auto profile = std::find_if(profiles_.begin(), profiles_.end(),
                                [&](const auto &p) { return p.id == id; });
    if (profile == profiles_.end() ||
        !quesail::supportsTableAction(profile->driver, action) ||
        (profile->readOnly && quesail::tableActionWrites(action)))
        return;
    if (quesail::tableActionWrites(action))
        for (int i = 0; i < tabs_->count(); ++i) {
            if (auto *pane = dynamic_cast<DataPane *>(tabs_->widget(i));
                pane && pane->matchesTable(id, node, node.object.isEmpty()) &&
                pane->dirty()) {
                quesail::ui::MessageDialog::information(this, "未提交编辑",
                                         "请先处理该表的数据草稿。");
                return;
            }
            if (auto *pane = dynamic_cast<TablePane *>(tabs_->widget(i));
                pane && pane->matchesTable(id, node, node.object.isEmpty()) &&
                pane->dirty()) {
                quesail::ui::MessageDialog::information(this, "未保存结构",
                                         "请先处理该表的结构草稿。");
                return;
            }
        }
    if (!promptPassword(*profile))
        return;
    auto target = quesail::scopeDatabase(*profile, node);
    quesail::TableTask task;
    task.node = node;
    task.action = action;
    task.option = option;
    task.withData = withData;
    task.cascade = cascade;
    if (action == quesail::TableAction::GenerateData)
        task.maxRows = 100;
    if (quesail::tableActionRunsInBackground(action)) {
        auto* dialog = new TableTaskDialog(target, task, service_, this, quesail::localStorePath(dataDirectory_));
        connect(dialog, &QDialog::finished, dialog, &QObject::deleteLater);
        connect(dialog, &TableTaskDialog::backgroundStarted, this, [this, dialog](const QString& job) {
            taskCenter_->rememberDialog(job, *dialog);
        });
        connect(dialog, &TableTaskDialog::backgroundCompleted, this,
                [this, id](const quesail::TableTask& request, const quesail::TableTaskResult& outcome) {
            if (!outcome.applied || !quesail::tableActionWrites(request.action)) return;
            for (int i = 0; i < tabs_->count(); ++i)
                if (auto* pane = dynamic_cast<DataPane*>(tabs_->widget(i));
                    pane && pane->matchesTable(id, request.node))
                    pane->invalidateTable();
        });
        dialog->show();
        return;
    }
    TableTaskDialog dialog(target, task, service_, this);
    dialog.exec();
    refreshWorkspaceActivity();
    if (!dialog.succeeded())
        return;
    task = dialog.task();
    node = task.node;
    using T = quesail::TableAction;
    if (action == T::ReverseModel || action == T::BuildBI) {
        auto *report = new TableReportDialog(task, dialog.outcome(), this,
            quesail::ui::exportContext(target, task.node.database, task.node.schema));
        report->show();
    }
    if (action == T::Rename || action == T::Drop)
        navigation_->updateTableSettingsForObjectChange(
            id, node, action == T::Rename ? task.targetName : QString{});
    if (quesail::tableActionWrites(action)) {
        for (int i = tabs_->count() - 1; i >= 0; --i) {
            auto *data = dynamic_cast<DataPane *>(tabs_->widget(i));
            auto *table = dynamic_cast<TablePane *>(tabs_->widget(i));
            if ((data && data->matchesTable(id, node)) ||
                (table && table->matchesTable(id, node))) {
                if (action == T::Drop) {
                    auto *pane = tabs_->widget(i);
                    tabs_->removeTab(i);
                    pane->deleteLater();
                    continue;
                }
                if (action != T::CopyData && action != T::CopyStructure) {
                    const auto renamedTo = action == T::Rename ? task.targetName : QString{};
                    if (data)
                        data->invalidateTable(renamedTo);
                    if (table)
                        table->invalidateTable(renamedTo);
                }
            }
        }
        if (tabs_->count() == 0)
            newQuery();
        if (task.cascade) navigation_->queueRefresh(id);
        else navigation_->refreshFolder(id, node, "tables");
    }
    status_->setText(dialog.outcome().report);
}
void MainWindow::pasteTable(QTreeWidgetItem *item) {
    if (!item || service_.busy())
        return;
    auto *mime = QApplication::clipboard()->mimeData();
    if (!mime)
        return;
    auto ref =
        QJsonDocument::fromJson(mime->data("application/x-quesail-table"))
            .object();
    auto target = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    const auto id = item->data(0, Qt::UserRole).toString();
    if (ref["profile"].toString() != id ||
        ref["database"].toString() != target.database ||
        ref["schema"].toString() != target.schema)
        return;
    auto source = target;
    source.kind = "table";
    source.name = source.object = ref["table"].toString();
    tableTaskDialog(id, std::move(source), quesail::TableAction::CopyData);
}
void MainWindow::removeConnection() {
    if (service_.busy()) {
        status_->setText("请先停止查询");
        return;
    }
    auto *item = navigation_->currentItem();
    if (!item || NavigationPane::isConnectionGroup(item) ||
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>().kind !=
            "connection")
        return;
    const auto id = item->data(0, Qt::UserRole).toString();
    if (id.isEmpty() || id == "harbor-demo") {
        status_->setText("示例连接保留用于本地体验");
        return;
    }
    if (hasConnectionDrafts(id)) {
        quesail::ui::MessageDialog::information(this, "删除连接",
                                 "请先处理此连接下的未提交事务和编辑草稿。");
        return;
    }
    int tabCount = 0;
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_->widget(i));
            pane && pane->profileId == id)
            ++tabCount;
    if (quesail::ui::MessageDialog::question(
            this, "删除连接",
            QString(
                "删除连接“%"
                "1”？\n仅删除本地配置，数据库文件与数据不受影响。\n将关闭此连"
                "接的 %2 个标签；未提交的 SQL 事务会回滚。")
                .arg(item->text(0))
                .arg(tabCount),
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    try {
        eraseConnection(id);
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, "无法保存", QString::fromUtf8(e.what()));
    }
}

void MainWindow::eraseConnection(const QString &id) {
    auto updated = profiles_;
    updated.erase(std::remove_if(updated.begin(), updated.end(), [&](const auto &p) { return p.id == id; }),
                  updated.end());
    store_.save(updated);
    navigation_->setSshConnected(id, false);
    for (auto *pane : sshPanes())
        if (pane->usesProfile(id)) pane->disconnectSession();
    metadata_->removeProfile(id);
    querySessions_->disconnectProfile(id);
    if (auto *item = navigation_->connectionItem(id)) navigation_->clearConnectionCatalog(item);
    profiles_ = updated;
    if (const auto index = connection_->findData(id); index >= 0) connection_->removeItem(index);
    for (int i = tabs_->count() - 1; i >= 0; --i)
        if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_->widget(i));
            pane && pane->profileId == id) {
            tabs_->removeTab(i);
            pane->deleteLater();
        }
    syncConnections();
    navigation_->rebuild();
    if (tabs_->count() == 0)
        newQuery();
    status_->setText("连接已删除，数据库数据未改变。");
}
void MainWindow::formatCurrent() {
    formatWorkspaceEditor(activeSourceEditor(tabs_->currentWidget()));
}
void MainWindow::formatWorkspaceEditor(SourcePane *source) {
    auto *query = source ? nullptr : currentPane();
    auto *snippet = source ? nullptr : qobject_cast<QuerySnippetPane *>(tabs_->currentWidget());
    auto *workspace = source ? sourceWorkspace(source) : dynamic_cast<WorkspacePane *>(tabs_->currentWidget());
    if (!workspace || workspace->property("closingWorkspace").toBool() ||
        (!source && !snippet &&
         (!query || query->kind != quesail::WorkspaceTabKind::Query)))
        return;
    auto *editor = snippet ? snippet->sqlEditor() : source ? source->editor : query->editor;
    if (query && !query->allowSqlAction())
        return;
    if (source && (source->loading || source->saving || !source->loaded))
        return;
    if(source && !source->sqlToolsAvailable())return;
    const auto id = workspace->profileId;
    auto p = std::find_if(profiles_.begin(), profiles_.end(),
                          [&](const auto &p) { return p.id == id; });
    const auto driver = snippet ? editor->databaseKind()
        : p == profiles_.end() ? quesail::DatabaseKind::SQLite : p->driver;
    const auto dialect = quesail::compilerDialectFor(driver)
            .value_or(quesail::sql::compiler::Dialect::SQLite);
    if (p != profiles_.end() && quesail::isCommandDatabase(p->driver))
        return;
    const auto db = query ? query->sessionDatabase : workspace->database,
               schema = query ? query->schema : source ? source->node.schema : QString{};
    QPointer<MainWindow> self(this);
    QPointer<WorkspacePane> guarded(source ? source : workspace);
    formatEditorAsync(
        editor, dialect, quesail::localStorePath(dataDirectory_), {},
        [guarded, id, db, schema] {
            if (!guarded || guarded->property("closingWorkspace").toBool() ||
                guarded->profileId != id)
                return false;
            if (auto *q = dynamic_cast<QueryPane *>(guarded.data()))
                return q->sessionDatabase == db && q->schema == schema;
            if (auto *snippet = qobject_cast<QuerySnippetPane *>(guarded.data()))
                return snippet->database == db;
            auto *s = dynamic_cast<SourcePane *>(guarded.data());
            return s && s->database == db && s->node.schema == schema &&
                   !sourceWorkspace(s)->property("closingWorkspace").toBool() &&
                   !s->loading && !s->saving;
        },
        [self](const QString &message) {
            if (self)
                self->status_->setText(message);
        });
}
void MainWindow::applyEditorSettings() {
    setSqlTextAppearance(*this, preferences_.editorFontFamily,
        preferences_.editorFontSize, preferences_.editorIndentWidth);
    for (auto *editor : findChildren<SqlEditor *>()) {
        editor->setQuerySafetyPolicy(preferences_.querySafety);
        editor->applyPreferences(
            preferences_.editorFontSize, preferences_.editorIndentWidth,
            preferences_.editorWordWrap, preferences_.editorCompletion,
            preferences_.completionMinPrefix);
    }
    applyDatabaseConsoleSettings();
    querySessions_->refreshLiveSafety();
}
void MainWindow::showSettings(int category, const QString &mcpConnection, const QString &mcpDatabase) {
    if (!mcpRuntime_) mcpRuntime_ = new AgentMcpRuntime(dataDirectory_, this);
    auto *pane = currentPane();
    auto *source = activeSourceEditor(tabs_->currentWidget());
    auto *workspace = dynamic_cast<WorkspacePane *>(tabs_->currentWidget());
    auto p =
        std::find_if(profiles_.begin(), profiles_.end(), [&](const auto &p) {
            return workspace && p.id == workspace->profileId;
        });
    const auto dialect =
        quesail::compilerDialectFor(p == profiles_.end() ? quesail::DatabaseKind::SQLite : p->driver)
            .value_or(quesail::sql::compiler::Dialect::SQLite);
    const QPointer<SqlEditor> editor = source ? source->editor : pane ? pane->editor : nullptr;
    std::function<QString()> sample;
    if (editor && !editor->largeDocument() && !editor->document()->isEmpty())
        sample = [editor] { return editor ? editor->toPlainText().left(12000) : QString{}; };
    if (!settingsEditor_)
        settingsEditor_ = std::make_unique<ApplicationSettingsEditor>(this, quesail::localStorePath(dataDirectory_),
                                                                       preferences_, &aiSessionSecrets_, mcpRuntime_);
    const bool preferencesSaved = settingsEditor_->open(dialect, std::move(sample), category,
        profiles_, mcpConnection, mcpDatabase);
    if (aiAssistant_)
        aiAssistant_->reloadModelSettings();
    if (preferencesSaved) {
        const auto showedSystemObjects = preferences_.objectNavigation.showSystemObjects;
        preferences_ = settingsEditor_->settings();
        tabs_->applyPreferences(preferences_.workspaceTabs);
        navigation_->setObjectNavigationSettings(preferences_.objectNavigation);
        if (showedSystemObjects != preferences_.objectNavigation.showSystemObjects) {
            for (int i = 0; i < tabs_->count(); ++i)
                if (auto *query = dynamic_cast<QueryPane *>(tabs_->widget(i)))
                    configureQueryContext(query, true);
            refreshObjectsPanes();
        }
        connectionController_->setSshDefaults(preferences_.sshDefaults);
        for (auto *ssh : sshPanes()) ssh->setCursorAppearance(preferences_.sshCursorStyle, preferences_.sshCursorBlink);
        quesail::ui::setExportDirectory(*this, preferences_.exportDirectory);
        applyEditorSettings();
        metadata_->setAutoRefreshEnabled(preferences_.autoMetadata);
        status_->setText("设置已保存。");
    }
}
void MainWindow::exportCurrent() {
    if (auto *pane = dynamic_cast<DataPane *>(tabs_->currentWidget())) {
        pane->exportData();
        return;
    }
    quesail::QueryResult result;
    quesail::ui::ExportContext context;
    auto kind = quesail::DatabaseKind::SQLite;
    if (auto *pane = currentPane()) {
        if (pane->editingResultRows()) {
            status_->setText("请先结束查询结果编辑再导出。");
            return;
        }
        if (pane->hasQueryPreview()) {
            status_->setText("请等待查询完成后再导出");
            return;
        }
        auto *grid = qobject_cast<QTableView *>(pane->resultTabs->currentWidget());
        auto *model = grid ? dynamic_cast<ResultModel *>(grid->model()) : pane->model;
        if (model)
            result = model->displayedResult();
        context = pane->resultExportContext;
        kind = pane->resultExportDriver;
    }
    if (result.columns.isEmpty()) {
        status_->setText("请先加载数据再导出");
        return;
    }
    try {
        const auto path = quesail::ui::exportCachedResult(
            this, result, context, "查询结果", kind, "exported_result");
        if (!path.isEmpty())
            status_->setText("已提交导出任务：" + path);
    } catch (const std::exception &e) {
        showError("导出失败", QString::fromUtf8(e.what()));
    }
}

bool MainWindow::saveWorkspace() {
    try {
        store_.saveWorkspace({profiles_, navigation_->connectionGroups()});
        return true;
    } catch (const std::exception &e) {
        quesail::ui::MessageDialog::warning(this, "无法保存", QString::fromUtf8(e.what()));
        return false;
    }
}
void MainWindow::closeDatabase(QTreeWidgetItem *item) {
    if (!item || service_.busy())
        return;
    auto n = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    if (n.kind != "database" && n.kind != "schema")
        return;
    const auto id = item->data(0, Qt::UserRole).toString();
    auto actualDatabase = n.database;
    for (const auto &profile : profiles_)
        if (profile.id == id && profile.driver == quesail::DatabaseKind::SQLite)
            actualDatabase = profile.database;
    if (n.kind == "database" && querySessions_->hasActiveTransaction(id, &actualDatabase) &&
        quesail::ui::MessageDialog::question(
            this, "关闭数据库",
            "该数据库的查询标签仍有未提交事务，关闭后将回滚。继续？",
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    navigation_->clearNamespace(item);
    if (n.kind == "database")
        querySessions_->disconnectDatabase(id, actualDatabase);
    status_->setText(n.kind == "schema"
                         ? "Schema 已收起"
                         : "数据库已关闭；该数据库会话中未提交事务会回滚");
}
void MainWindow::updateNodeActions() {
    auto *item = navigation_->currentItem();
    const auto node =
        item ? item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>()
             : quesail::CatalogNode{};
    const bool group = NavigationPane::isConnectionGroup(item);
    const bool connection = item && !group && node.kind == "connection" &&
                            !item->data(0, Qt::UserRole).toString().isEmpty();
    const bool idle = !service_.busy();
    const bool connected =
        connection &&
        navigation_->connectionOpen(item->data(0, Qt::UserRole).toString());
    const auto p =
        std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) {
            return item && p.id == item->data(0, Qt::UserRole).toString();
        });
    const bool ssh = p != profiles_.cend() && p->driver == quesail::DatabaseKind::Ssh;
    quickEntries_->setNewConnectionEnabled(idle);
    removeConnectionButton_->setEnabled(
        idle && connection &&
        item->data(0, Qt::UserRole).toString() != "harbor-demo");
    if (newConnectionAction_)
        newConnectionAction_->setEnabled(idle);
    if (renameAction_)
        renameAction_->setEnabled(idle && (group || connection));
    if (removeAction_)
        removeAction_->setEnabled(idle && connection &&
                                  item->data(0, Qt::UserRole).toString() !=
                                      "harbor-demo");
    if (connectAction_) {
        connectAction_->setText(ssh ? "新建 SSH 会话" : "打开连接");
        connectAction_->setEnabled(connection && (ssh || (idle && !connected)));
    }
    if (editConnectionAction_)
        editConnectionAction_->setEnabled(
            connection && !service_.operationBusy() &&
            !service_.catalogBusy() && !workspaceCloseFlow_ &&
            pendingCloseTabs_.isEmpty() && pendingEditAfterClose_.isEmpty());
    if (disconnectAction_) {
        disconnectAction_->setText(ssh ? "断开所有 SSH 会话" : "关闭连接");
        disconnectAction_->setEnabled((idle || ssh) && connection && connected);
    }
    if (refreshAction_)
        refreshAction_->setEnabled(item && (group || (idle && node.expandable)));
    const bool create =
        item && (node.kind == "schema" || node.kind == "tables" ||
                 node.kind == "tableGroup" || node.kind == "table" ||
                 node.kind == "database");
    const bool writable = idle && p != profiles_.cend() && !p->readOnly &&
                          (!quesail::usesExtendedCatalog(p->driver) || quesail::hasExtendedTableDesigner(p->driver));
    if (newTableAction_)
        newTableAction_->setEnabled(create && writable);
    if (alterTableAction_)
        alterTableAction_->setEnabled(item && node.kind == "table" && writable);
    quickEntries_->setSelectedCategory(navigation_->selectedObjectCategory());
}

void MainWindow::updateWorkspaceActions() {
    auto *active = tabs_->currentWidget();
    auto *query = currentPane();
    const bool editableQuery =
        query && query->kind == quesail::WorkspaceTabKind::Query &&
        !query->property("closingWorkspace").toBool();
    const bool canRun = query && query->canRun(service_.operationBusy());
    const bool source = activeSourceEditor(active) != nullptr;
    const bool snippet = qobject_cast<QuerySnippetPane *>(active) != nullptr;
    if (runAction_)
        runAction_->setEnabled(canRun);
    if (formatAction_)
        formatAction_->setEnabled(editableQuery || source || snippet);
    if (exportAction_)
        exportAction_->setEnabled(query || dynamic_cast<DataPane *>(active));
    if (auto *action = findChild<QAction *>("menuSaveSqlAs"))
        action->setEnabled(editableQuery);
    if (auto *action = findChild<QAction *>("menuSaveDocument"))
        action->setEnabled(
            editableQuery || dynamic_cast<ErPane *>(active) || snippet ||
            (!service_.busy() && (dynamic_cast<TablePane *>(active) || source)));
    auto *snippetEditor = snippetActionEditor();
    if (auto *action = findChild<QAction *>("menuSaveQuerySnippet"))
        action->setEnabled(snippetEditor && snippetEditor->hasBoundedSqlSelection());
    if (auto *action = findChild<QAction *>("menuInsertQuerySnippet"))
        action->setEnabled(snippetEditor);
    if (auto *action = findChild<QAction *>("menuExplainSql"))
        action->setEnabled(editableQuery && canRun);
    if (auto *action = findChild<QAction *>("menuStopCurrentQuery"))
        action->setEnabled(query && query->executing);

}
SqlEditor *MainWindow::snippetActionEditor() const {
    auto *workspace = dynamic_cast<WorkspacePane *>(tabs_->currentWidget());
    if (!workspace || workspace->database.isEmpty() || workspace->property("closingWorkspace").toBool())
        return nullptr;
    auto *query = qobject_cast<QueryPane *>(workspace);
    auto *snippet = qobject_cast<QuerySnippetPane *>(workspace);
    auto *editor = snippet ? snippet->sqlEditor()
        : query && query->kind == quesail::WorkspaceTabKind::Query ? query->editor : nullptr;
    return editor && quesail::isMySqlFamily(editor->databaseKind()) && !editor->isReadOnly() ? editor : nullptr;
}
void MainWindow::updateServerInfo(const QString &id, const QString &raw,
                                  quesail::DatabaseVersion detected) {
    if (raw.isEmpty())
        return;
    for (auto &p : profiles_)
        if (p.id == id) {
            if (p.serverVersion != raw || p.detectedVersion != detected) {
                const bool languageChanged =
                    quesail::compilerServerVersions(p.driver, p.version, p.detectedVersion, p.serverVersion) !=
                    quesail::compilerServerVersions(p.driver, p.version, detected, raw);
                p.serverVersion = raw;
                p.detectedVersion = detected;
                try {
                    store_.saveWorkspace(
                        {profiles_, navigation_->connectionGroups()});
                } catch (const std::exception &e) {
                    status_->setText(QString::fromUtf8(e.what()));
                }
                if (languageChanged) {
                    for (int i = 0; i < tabs_->count(); ++i) {
                        auto *workspace = dynamic_cast<WorkspacePane *>(tabs_->widget(i));
                        if (!workspace || workspace->profileId != id)
                            continue;
                        if (auto *pane = qobject_cast<QueryPane *>(workspace))
                            pane->updateEditorContext(p);
                        else if (auto *snippet = qobject_cast<QuerySnippetPane *>(workspace);
                                 snippet && quesail::isMySqlFamily(p.driver))
                            snippet->sqlEditor()->setDatabaseContext(p, snippet->database);
                    }
                }
            }
            navigation_->updateConnectionTooltip(p);
            break;
        }
}
void MainWindow::editFocused(int operation) {
    for (auto *target = QApplication::focusWidget(); target && target != this;
         target = target->parentWidget()) {
        if (auto *text = qobject_cast<QPlainTextEdit *>(target)) {
            if (operation == 0)
                text->undo();
            else if (operation == 1)
                text->redo();
            else if (operation == 2)
                text->cut();
            else if (operation == 3)
                text->copy();
            else if (operation == 4)
                text->paste();
            return;
        }
        if (auto *text = qobject_cast<QLineEdit *>(target)) {
            if (operation == 0)
                text->undo();
            else if (operation == 1)
                text->redo();
            else if (operation == 2)
                text->cut();
            else if (operation == 3)
                text->copy();
            else if (operation == 4)
                text->paste();
            return;
        }
        if (auto *grid = qobject_cast<QTableView *>(target)) {
            if (operation == 3)
                try {
                    const auto role =
                        dynamic_cast<DataGridModel *>(grid->model())
                            ? Qt::EditRole
                        : dynamic_cast<ResultModel *>(grid->model())
                            ? Qt::UserRole
                            : Qt::DisplayRole;
                    auto text =
                        quesail::ui::resultSelectionText(grid, false, role);
                    if (!text.isNull())
                        QApplication::clipboard()->setText(text);
                } catch (const std::exception &e) {
                    showError("复制失败", QString::fromUtf8(e.what()));
                }
            return;
        }
    }
}
void MainWindow::setupMenus() {
    using Icon = quesail::ui::QuickActionIcon;
    using quesail::ui::addIconAction;
    auto *file = menuBar()->addMenu("文件");
    newConnectionAction_ =
        addIconAction(*file, Icon::Connection, "新建连接", this, &MainWindow::addConnection);
    newConnectionAction_->setObjectName("menuNewConnection");
    addIconAction(*file, Icon::NewFolder, "新建连接分组", navigation_,
                    &NavigationPane::addConnectionGroup)
        ->setObjectName("menuNewGroup");
    addIconAction(*file, Icon::Import, "导入连接", connectionController_, &ConnectionController::importConnections)
        ->setObjectName("menuImportConnections");
    addIconAction(*file, Icon::Export, "导出连接", connectionController_, [this] { connectionController_->exportConnections(); })
        ->setObjectName("menuExportConnections");
    file->addSeparator();
    addIconAction(*file, Icon::NewQuery, "新建查询", this, [this] { newQuery(); });
    auto *openSql =
        addIconAction(*file, Icon::Open, "打开 SQL 文件", this, &MainWindow::openSqlFile);
    openSql->setObjectName("menuOpenSql");
    openSql->setShortcut(QKeySequence::Open);
    auto *saveSql =
        addIconAction(*file, Icon::Save, "保存", this, [this] { saveCurrentDocument(); });
    saveSql->setObjectName("menuSaveDocument");
    saveSql->setShortcut(QKeySequence::Save);
    auto *saveAs = addIconAction(*file, Icon::SaveAs, "SQL 另存为", this,
                                   [this] { saveCurrentDocument(true); });
    saveAs->setObjectName("menuSaveSqlAs");
    saveAs->setShortcut(QKeySequence::SaveAs);
    exportAction_ =
        addIconAction(*file, Icon::Export, "导出查询结果", this, &MainWindow::exportCurrent);
    file->addSeparator();
    auto *closeWindow = addIconAction(*file, Icon::Close, "关闭窗口", this, &QWidget::close);
    closeWindow->setShortcut(QKeySequence("Ctrl+Shift+W"));
    auto *closeTab = addIconAction(*file, Icon::Close, "关闭标签", this, [this] {
        if (tabs_->currentIndex() >= 0)
            emit tabs_->tabCloseRequested(tabs_->currentIndex());
    });
    closeTab->setObjectName("menuCloseTab");
    closeTab->setShortcut(QKeySequence::Close);
    auto *edit = menuBar()->addMenu("编辑");
    addIconAction(*edit, Icon::Undo, "撤销", this, [this] { editFocused(0); });
    addIconAction(*edit, Icon::Redo, "重做", this, [this] { editFocused(1); });
    edit->addSeparator();
    addIconAction(*edit, Icon::Cut, "剪切", this, [this] { editFocused(2); });
    addIconAction(*edit, Icon::Copy, "复制", this, [this] { editFocused(3); });
    addIconAction(*edit, Icon::Paste, "粘贴", this, [this] { editFocused(4); });
    edit->addSeparator();
    auto searchEditor = [this]() -> SqlEditor * {
        auto *widget = tabs_->currentWidget();
        return widget ? widget->findChild<SqlEditor *>() : nullptr;
    };
    auto *find = addIconAction(*edit, Icon::Search, "查找", this, [searchEditor] {
        if (auto *editor = searchEditor())
            editor->showFind();
    });
    find->setObjectName("menuFindSql");
    find->setShortcut(QKeySequence::Find);
    auto *replace = addIconAction(*edit, Icon::Compare, "替换", this, [searchEditor] {
        if (auto *editor = searchEditor())
            editor->showFind(true);
    });
    replace->setObjectName("menuReplaceSql");
    replace->setShortcut(QKeySequence::Replace);
    auto *next = addIconAction(*edit, Icon::Next, "查找下一个", this, [searchEditor] {
        if (auto *editor = searchEditor())
            editor->findNext();
    });
    next->setShortcut(QKeySequence::FindNext);
    auto *previous = addIconAction(*edit, Icon::Previous, "查找上一个", this, [searchEditor] {
        if (auto *editor = searchEditor())
            editor->findNext(true);
    });
    previous->setShortcut(QKeySequence::FindPrevious);
    auto searchActions = [searchEditor, find, replace, next, previous] {
        auto *editor = searchEditor();
        find->setEnabled(editor);
        replace->setEnabled(editor && !editor->isReadOnly());
        next->setEnabled(editor);
        previous->setEnabled(editor);
    };
    connect(tabs_, &QTabWidget::currentChanged, this,
            [searchActions](int) { searchActions(); });
    connect(edit, &QMenu::aboutToShow, this, searchActions);
    searchActions();
    edit->addSeparator();
    auto *indent = addIconAction(*edit, Icon::Indent, "增加缩进", this, [searchEditor] {
        if (auto *editor = searchEditor())
            editor->indentLines();
    });
    indent->setObjectName("menuIndentSql");
    auto *outdent = addIconAction(*edit, Icon::Outdent, "减少缩进", this, [searchEditor] {
        if (auto *editor = searchEditor())
            editor->indentLines(true);
    });
    outdent->setObjectName("menuOutdentSql");
    auto *comment = addIconAction(*edit, Icon::Message, "切换行注释", this, [searchEditor] {
        if (auto *editor = searchEditor())
            editor->toggleLineComment();
    });
    comment->setObjectName("menuCommentSql");
    comment->setShortcut(QKeySequence("Ctrl+/"));
    auto *goLine = addIconAction(*edit, Icon::Locate, "转到行", this, [searchEditor] {
        if (auto *editor = searchEditor())
            editor->goToLine();
    });
    goLine->setObjectName("menuGoToSqlLine");
    goLine->setShortcut(QKeySequence("Ctrl+Alt+L"));
    auto *complete = addIconAction(*edit, Icon::Outline, "补全 SQL", this, [searchEditor] {
        if (auto *editor = searchEditor())
            QTimer::singleShot(0, editor,
                               [editor] { editor->showCompletion(); });
    });
    complete->setObjectName("menuCompleteSql");
    auto commandActions = [searchEditor, indent, outdent, comment, goLine,
                           complete] {
        auto *editor = searchEditor();
        const bool writable = editor && !editor->isReadOnly();
        indent->setEnabled(writable);
        outdent->setEnabled(writable);
        comment->setEnabled(writable);
        goLine->setEnabled(editor);
        complete->setEnabled(writable);
    };
    connect(tabs_, &QTabWidget::currentChanged, this,
            [commandActions](int) { commandActions(); });
    connect(edit, &QMenu::aboutToShow, this, commandActions);
    commandActions();
    auto *view = menuBar()->addMenu("视图");
    auto *sidebar = addIconAction(*view, Icon::Sidebar, "连接资源");
    sidebar->setObjectName("menuConnectionResources");
    sidebar->setCheckable(true);
    sidebar->setChecked(true);
    connect(sidebar, &QAction::toggled, navigation_, &QWidget::setVisible);
    refreshAction_ = addIconAction(*view, Icon::Refresh, "刷新选中对象", this, [this] {
        navigation_->expandCatalog(navigation_->currentItem(), true);
    });
    refreshAction_->setShortcut(QKeySequence("Ctrl+R"));
    auto *connections = menuBar()->addMenu("连接");
    auto *quickSsh = addIconAction(*connections, Icon::Terminal, "快速连接 SSH", this, [this] {
        const auto id = chooseSshConnection();
        if (!id.isEmpty()) openSshWorkspace(id);
    });
    quickSsh->setObjectName("quickSshConnection");
    quickSsh->setShortcut(QKeySequence("Ctrl+Shift+K"));
    addIconAction(*connections, Icon::Import, "导入 OpenSSH 配置", connectionController_,
                  &ConnectionController::importOpenSshConfig)->setObjectName("importOpenSshConfig");
    connectAction_ = addIconAction(*connections, Icon::Plug, "打开连接", this, [this] {
        navigation_->openConnection(navigation_->currentItem());
    });
    connectAction_->setObjectName("menuOpenConnection");
    editConnectionAction_ =
        addIconAction(*connections, Icon::Edit, "编辑连接", this, &MainWindow::editConnection);
    editConnectionAction_->setObjectName("menuEditConnection");
    disconnectAction_ = addIconAction(*connections, Icon::Disconnect, "关闭连接", this, [this] {
        closeConnection(navigation_->currentItem());
    });
    disconnectAction_->setObjectName("menuCloseConnection");
    connections->addSeparator();
    renameAction_ = addIconAction(*connections, Icon::Edit, "重命名", navigation_,
                                           &NavigationPane::renameSelection);
    renameAction_->setObjectName("menuRenameConnection");
    renameAction_->setShortcut(QKeySequence("F2"));
    removeAction_ = addIconAction(*connections, Icon::Remove, "删除连接", this,
                                           &MainWindow::removeConnection);
    removeAction_->setObjectName("menuDeleteConnection");
    auto *table = menuBar()->addMenu("表");
    newTableAction_ = addIconAction(*table, Icon::NewTable, "新建表", this, [this] {
        openTableDesigner(navigation_->currentItem(), false);
    });
    newTableAction_->setObjectName("menuNewTable");
    alterTableAction_ = addIconAction(*table, Icon::EditTable, "修改表", this, [this] {
        openTableDesigner(navigation_->currentItem(), true);
    });
    alterTableAction_->setObjectName("menuAlterTable");
    auto *query = menuBar()->addMenu("查询");
    connect(query,&QMenu::aboutToShow,this,&MainWindow::updateWorkspaceActions);
    auto *newSql = addIconAction(*query, Icon::NewQuery, "新建查询", this, [this] { newQuery(); });
    newSql->setObjectName("menuNewQuery");
    newSql->setShortcut(QKeySequence("Ctrl+Y"));
    query->addSeparator();
    runAction_ = addIconAction(*query, Icon::Run, "运行", this, &MainWindow::runCurrent);
    addIconAction(*query, Icon::Folder, "查询库", this, [this] { openQueryLibrary(); })
        ->setObjectName("menuQueryLibrary");
    addIconAction(*query, Icon::Save, "保存到查询库", this,
                    [this] { saveQueryInLibrary(currentPane()); })
        ->setObjectName("menuSaveQueryInLibrary");
    addIconAction(*query, Icon::SaveAs, "将选中 SQL 另存为片段",this,[this] {
        if (auto *editor = snippetActionEditor()) emit editor->saveSnippetRequested();
    })->setObjectName("menuSaveQuerySnippet");
    addIconAction(*query, Icon::Link, "插入片段引用",this,[this] {
        if (auto *editor = snippetActionEditor()) emit editor->insertSnippetRequested();
    })->setObjectName("menuInsertQuerySnippet");
    addIconAction(*query, Icon::Bi, "解释当前语句", this, [this] {
        if (auto *pane = currentPane())
            pane->explainCurrent();
    })
        ->setObjectName("menuExplainSql");
    addIconAction(*query, Icon::Stop, "停止当前查询", this,
                    [this] {
                        if (auto *pane = currentPane())
                            querySessions_->cancel(*pane);
                    })
        ->setObjectName("menuStopCurrentQuery");
    addIconAction(*query, Icon::Compare, "转换 SQL", this, [this] {
        if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_->currentWidget()))
            pane->openSqlTool(EditorSqlTool::Convert);
    })->setObjectName("menuConvertSql");
    addIconAction(*query, Icon::Settings, "本地优化", this, [this] {
        if (auto *pane = dynamic_cast<WorkspacePane *>(tabs_->currentWidget()))
            pane->openSqlTool(EditorSqlTool::Optimize);
    })->setObjectName("menuOptimizeSql");
    formatAction_ =
        addIconAction(*query, Icon::Format, "格式化 SQL", this, &MainWindow::formatCurrent);
    formatAction_->setShortcut(QKeySequence("Ctrl+Shift+F"));
    auto *tools = menuBar()->addMenu("工具");
    auto *settings =
        addIconAction(*tools, Icon::Settings, "首选项", this, [this] { showSettings(); });
    settings->setObjectName("applicationSettingsAction");
    settings->setMenuRole(QAction::PreferencesRole);
    settings->setShortcut(QKeySequence("Ctrl+,"));
    tools->addSeparator();
    auto *assistant = addIconAction(*tools, Icon::Message, "AI 助手", this, &MainWindow::toggleAiAssistant);
    assistant->setObjectName("menuAiAssistant");
    assistant->setCheckable(true);
    assistant->setShortcut(QKeySequence("Ctrl+Shift+I"));
    addIconAction(*query, Icon::Message, "发送 SQL 选区给 AI", this, [this] {
        openAiAssistant();
        aiAssistant_->includeEditorSelection();
    })->setObjectName("menuSendSelectionToAi");
    addIconAction(*tools, Icon::Plug, "驱动与运行时", this, [this] { openDriverManager(); })
        ->setObjectName("menuDriverStatus");
    updateNodeActions();
    auto *modeling = menuBar()->addMenu("建模");
    auto *newModel = addIconAction(*modeling, Icon::NewQuery, "新建 ER 模型", this, &MainWindow::newErProject);
    newModel->setObjectName("menuNewErModel");
    auto *openModel = addIconAction(*modeling, Icon::Open, "打开 ER 模型", this, &MainWindow::openErProject);
    openModel->setObjectName("menuOpenErModel");
    auto *reverseModel = addIconAction(*modeling, Icon::Import, "从数据库逆向导入", this,
        [this] { importErProject(navigation_->currentItem()); });
    reverseModel->setObjectName("menuReverseErModel");
    quickEntries_->setModelActions({newModel, openModel, reverseModel});
    auto *help = menuBar()->addMenu("帮助");
    applicationHelp_ =
        new ApplicationHelp(help, this, dataDirectory_, startupTiming_);
}
void MainWindow::scheduleUpdateCheck() {
    if (!preferences_.automaticUpdateCheck)
        return;
    QTimer::singleShot(5000, this, [this] {
        if (preferences_.automaticUpdateCheck && isVisible())
            applicationHelp_->checkForUpdates(false);
    });
}

void MainWindow::closeEvent(QCloseEvent *event) {
    for (int i = 0; i < tabs_->count(); ++i) {
        if (returnFromDriverManager(dynamic_cast<WorkspacePane*>(tabs_->widget(i)))) {
            status_->setText("请先保存或取消当前连接设置");
            event->ignore();
            return;
        }
    }
    if (tasks_->activeCount()) {
        status_->setText("请等待后台任务完成，或在任务列表中取消后再退出");
        taskCenter_->show();
        event->ignore();
        return;
    }
    if (workspaceCloseFlow_ || !pendingCloseTabs_.isEmpty()) {
        status_->setText("正在关闭标签，请稍候再退出");
        event->ignore();
        return;
    }
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = qobject_cast<QueryPane *>(tabs_->widget(i)); pane && pane->savingScript()) {
            status_->setText("请等待 SQL 文件保存完成再退出");
            event->ignore();
            return;
        }
    if (service_.busy()) {
        status_->setText("请等待当前数据库请求完成或停止后再退出");
        event->ignore();
        return;
    }
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *pane = dynamic_cast<ErPane *>(tabs_->widget(i));
            pane && pane->busy()) {
            tabs_->setCurrentWidget(pane);
            status_->setText("请等待 ER 工作区操作完成，或停止后再退出");
            event->ignore();
            return;
        }
    for(int i=0;i<tabs_->count();++i)if(auto* source=qobject_cast<SourcePane*>(tabs_->widget(i));source && source->debugging()){
        source->debugger->stop();tabs_->setCurrentWidget(source);
        status_->setText("正在停止数据库调试并释放目标会话；完成后可退出，查询草稿会保留");event->ignore();return;
    }
    bool activeTransaction = querySessions_->hasActiveTransaction();
    for (int i = 0; i < tabs_->count(); ++i)
        activeTransaction |= databaseConsoleHasTransaction(tabs_->widget(i));
    if (activeTransaction &&
        quesail::ui::MessageDialog::question(
            this, "未提交事务",
            "退出会关闭查询会话，未提交事务将回滚。仍要退出？",
            QMessageBox::Yes | QMessageBox::Cancel,
            QMessageBox::Cancel) != QMessageBox::Yes) {
        event->ignore();
        return;
    }
    bool dirty = false;
    for (int i = 0; i < tabs_->count(); ++i) {
        if (auto *pane = dynamic_cast<DataPane *>(tabs_->widget(i));
            pane && pane->dirty())
            dirty = true;
        if (auto *query = qobject_cast<QueryPane *>(tabs_->widget(i))) {
            query->finishResultCellEditing();
            dirty |= query->hasResultEdits();
        }
    }
    if (dirty &&
        quesail::ui::MessageDialog::question(this, "未提交数据",
                              "数据页或查询结果中仍有未提交修改。丢弃这些修改并退出？",
                              QMessageBox::Discard | QMessageBox::Cancel,
                              QMessageBox::Cancel) != QMessageBox::Discard) {
        event->ignore();
        return;
    }
    for (int i = 0; i < tabs_->count(); ++i)
        if (auto *diagram = dynamic_cast<ErPane *>(tabs_->widget(i)))
            try {
                diagram->persistDraft();
            } catch (const std::exception &e) {
                showError("ER 草稿保存失败", QString::fromUtf8(e.what()));
                event->ignore();
                return;
            }
    try {
        workspaceCloseFlow_ = true;
        const auto resetCloseFlow = qScopeGuard([this] { workspaceCloseFlow_ = false; });
        WorkspaceSessionStore(dataDirectory_).save(*this, *tabs_, !navigation_->isHidden());
    } catch (const std::exception &e) {
        status_->setText("查询标签保存失败：" + QString::fromUtf8(e.what()));
        event->ignore();
        return;
    }
    event->accept();
}
void MainWindow::restoreSession() {
    std::optional<WorkspaceSession> session;
    try {
        session = WorkspaceSessionStore(dataDirectory_).load();
    } catch (const std::exception &e) {
        status_->setText(QString::fromUtf8(e.what()));
        return;
    }
    if (!session)
        return;
    if (!session->geometry.isEmpty())
        restoreGeometry(session->geometry);
    if (!session->splitterState.isEmpty())
        if (auto *splitter = findChild<QSplitter *>("workspaceSplitter"))
            splitter->restoreState(session->splitterState);
    if (auto *sidebar = findChild<QAction *>("menuConnectionResources"))
        sidebar->setChecked(session->sidebarVisible);
    if (!session->tabs)
        return;
    const auto &queries = *session->tabs;
    if (queries.isEmpty()) {
        restoredSession_ = true;
        return;
    }
    tabs_->setRestoring(true);
    const auto restoreTabLayout = qScopeGuard([this] { tabs_->setRestoring(false); });
    for (auto item : queries) {
        auto q = item.toObject();
        const int previousCount = tabs_->count();
        const auto restoreTabPreferences = qScopeGuard([this, previousCount, &q] {
            if (tabs_->count() > previousCount)
                tabs_->restoreTabState(previousCount, q["tabPinned"].toBool(),
                                       q["tabLastUsed"].toString().toULongLong());
        });
        auto id = q["profileId"].toString();
        auto kind = q["kind"].toString("query");
        if (kind != "erModel" && kind != "queryLibrary" && kind != "driverManager" &&
            std::none_of(profiles_.begin(), profiles_.end(),
                         [&](auto &p) { return p.id == id; }))
            continue;
        if (kind == "redisBrowser") {
            if (auto *pane = openRedisBrowser(id, q["database"].toString(), false)) pane->restoreView(q);
        } else if (kind == "redisConsole") {
            if (!openRedisConsole(id, q["database"].toString(), q["commandDraft"].toString())) continue;
        } else if (kind == "ssh") {
            auto *pane = createSshPane(id, false, false);
            if (!pane) continue;
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                              [&](const auto &p) { return p.id == id; });
            addWorkspaceTab(pane, pane->tabTitle(profile->name));
            const auto orientation = q["orientation"].toInt() == Qt::Vertical ? Qt::Vertical : Qt::Horizontal;
            const auto children = q["children"].toArray();
            for (int index = 0; index < qMin(3, int(children.size())); ++index) {
                const auto state = children.at(index).toObject();
                if (auto *child = createSshPane(state["profileId"].toString(), true, false)) {
                    pane->addSplit(child, orientation);
                    child->restoreView(state);
                }
            }
            pane->restoreView(q);
        } else if (kind == "erModel") {
            createErPane()->restore(q);
        } else if (kind == "querySnippet") {
            snippets_->restorePane(q);
            continue;
        } else if (kind == "driverManager") {
            openDriverManager(quesail::DatabaseKind::Unknown, {}, q["section"].toInt(-1));
        } else if (kind == "queryLibrary") {
            openQueryLibrary(id, q["database"].toString(),
                             q["schema"].toString(), q["group"].toString());
        } else if (kind == "databaseSearch" || kind == "databaseConsole") {
            quesail::CatalogNode scope;
            scope.database = q["database"].toString();
            scope.schema = q["schema"].toString();
            scope.kind = scope.schema.isEmpty() ? "database" : "schema";
            if (kind == "databaseSearch")
                openDatabaseSearch(id, scope, q);
            else
                openDatabaseConsole(id, scope);
        } else if (kind == "serverAccounts") {
            if (auto *pane = openServerAccounts(id, q["database"].toString(), false))
                pane->restoreState(q);
        } else if (kind == "mysqlAccounts") {
            if (auto *pane = openMySqlAccounts(id, false))
                pane->restoreState(q);
        } else if (restoreEventWorkspace(q)) {
            continue;
        } else if (kind == "objects") {
            auto p = *std::find_if(profiles_.begin(), profiles_.end(),
                                   [&](const auto &p) { return p.id == id; });
            quesail::CatalogNode folder;
            folder.kind = q["folderKind"].toString();
            folder.name = q["folderName"].toString();
            folder.database = q["database"].toString();
            folder.schema = q["schema"].toString();
            folder.key = q["key"].toString();
            auto *restoredObjects = createObjectsPane(p, folder);
            tabs_->setCurrentWidget(restoredObjects);
        } else if (kind == "data") {
            auto p = *std::find_if(profiles_.begin(), profiles_.end(),
                                   [&](auto p) { return p.id == id; });
            quesail::CatalogNode n;
            n.kind = q["nodeKind"].toString("table");
            n.object = n.name = q["object"].toString();
            n.database = q["database"].toString();
            n.schema = q["schema"].toString();
            createDataPane(p, n)->restoreState(q);
        } else if (kind == "source" || kind == "packageSplit") {
            const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                [&](const auto &p) { return p.id == id; });
            restoreSourceTab(*profile, q);
        } else if (kind == "createTable" || kind == "alterTable") {
            auto p = *std::find_if(profiles_.begin(), profiles_.end(),
                                   [&](auto p) { return p.id == id; });
            quesail::CatalogNode n;
            n.kind = "table";
            n.name = n.object = q["object"].toString();
            n.database = q["database"].toString();
            n.schema = q["schema"].toString();
            auto *pane = createTablePane(p, n, kind == "alterTable");
            pane->restoreState(q);
        } else {
            const auto sql = q["sql"].toString();
            if (kind == "query" && !q["externalSql"].toBool() && q["file"].toObject()["path"].toString().isEmpty() &&
                !sql.contains('\n') && openRedisConsole(id, q["database"].toString(), sql))
                continue;
            newQuery(sql, id, q["database"].toString(),
                     kind == "preview" ? quesail::WorkspaceTabKind::Preview
                     : kind == "definition"
                         ? quesail::WorkspaceTabKind::Definition
                         : quesail::WorkspaceTabKind::Query,
                     q["schema"].toString(), true);
            auto *pane = currentPane();
            if (sql.isEmpty())
                pane->editor->clear();
            if (q["externalSql"].toBool())
                pane->restoreLargeScript(q, WorkspaceSessionStore(dataDirectory_).sqlDraftPath(q["draft"].toString()));
            else
                pane->restoreScriptState(q);
            pane->setResultsLayout(q["resultLayout"].toString() == "beside");
            pane->setEditorFocus(q["editorFocus"].toBool());
            pane->restoreOutlineState(q);
            auto limit = pane->limit->findData(q["rowLimit"].toInt(1000));
            pane->limit->setCurrentIndex(limit < 0 ? 0 : limit);
            {
                QSignalBlocker blocker(pane->autoCommit);
                pane->autoCommit->setChecked(q["autoCommit"].toBool(true));
            }
        }
        if (tabs_->count() > previousCount)
            tabs_->setTabText(previousCount, q["title"].toString("查询"));
    }
    if (tabs_->count()) {
        tabs_->setCurrentIndex(
            std::clamp(session->activeTab, 0, tabs_->count() - 1));
        restoredSession_ = true;
    }
}

void MainWindow::openSqlFile() {
    const auto path = QFileDialog::getOpenFileName(
        this, "打开 SQL 文件", {}, "SQL 文件 (*.sql);;所有文件 (*)");
    if (path.isEmpty())
        return;
    QString id = connection_->currentData().toString(), database, schema;
    if (auto *current = dynamic_cast<WorkspacePane *>(tabs_->currentWidget())) {
        id = current->profileId;
        database = current->database;
        if (auto *query = dynamic_cast<QueryPane *>(current))
            schema = query->schema;
    }
    newQuery({}, id, database, quesail::WorkspaceTabKind::Query, schema, true);
    currentPane()->openScriptFile(path);
}
void MainWindow::saveCurrentDocument(bool saveAs) {
    if (auto *widget = tabs_->currentWidget();
        widget && widget->property("closingWorkspace").toBool())
        return;
    if (auto *pane = dynamic_cast<ErPane *>(tabs_->currentWidget())) {
        pane->saveFile(saveAs);
        return;
    }
    if (auto *pane = qobject_cast<QuerySnippetPane *>(tabs_->currentWidget())) {
        if (!saveAs) emit pane->saveRequested();
        return;
    }
    if (auto *pane = currentPane()) {
        pane->saveSqlFile(saveAs);
        return;
    }
    if (saveAs)
        return;
    if (auto *pane = dynamic_cast<TablePane *>(tabs_->currentWidget()))
        pane->requestSave();
    else if (auto *pane = activeSourceEditor(tabs_->currentWidget());
             pane && pane->save->isEnabled())
        saveSource(pane);
}
