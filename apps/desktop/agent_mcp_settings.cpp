#include "agent_mcp_settings.hpp"
#include "components.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/agent_review.hpp"
#include "quesail/agent_desktop.hpp"
#include "preferences_widgets.hpp"
#include <QTreeWidget>
#include <QTabWidget>
#include <QTimer>
#include "quesail/local_store.hpp"
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QFormLayout>
#include <QHeaderView>
#include <QJsonDocument>
#include <QProcess>
#include <QScrollArea>
#include <QSignalBlocker>
#include <QStandardItemModel>

using namespace quesail;
using namespace quesail::ui;

namespace {

QLabel *label(const QString &text = {}) {
    auto *result = new QLabel(text);
    result->setTextFormat(Qt::PlainText);
    result->setTextInteractionFlags(Qt::TextSelectableByMouse);
    result->setWordWrap(true);
    return result;
}

QString permissionLabel(AgentPermission mode) {
    switch (mode) {
    case AgentPermission::Inherit: return "继承";
    case AgentPermission::Schema: return "仅结构";
    case AgentPermission::ReadOnly: return "只读";
    case AgentPermission::DataWrite: return "数据读写";
    case AgentPermission::FullAccess: return "完全访问";
    default: return "关闭";
    }
}

void addPermission(Select *select, AgentPermission permission) {
    select->addItem(permissionLabel(permission), int(permission));
}

void showAudit(QWidget *parent, const QString &workspace) {
    Dialog dialog(parent);
    dialog.setWindowTitle("MCP 调用历史");
    dialog.resize(865, 480);
    auto *layout = new QVBoxLayout(&dialog);
    auto *grid = new ObjectGrid;
    grid->setEditTriggers(QAbstractItemView::NoEditTriggers);
    grid->setSelectionBehavior(QAbstractItemView::SelectRows);
    auto *model = new QStandardItemModel(grid);
    grid->setModel(model);
    layout->addWidget(grid, 1);
    auto *status = label();
    layout->addWidget(status);
    auto *actions = new QHBoxLayout;
    auto *refresh = new PushButton("刷新");
    auto *clear = new PushButton("清空历史");
    auto *close = new PushButton("关闭");
    actions->addWidget(refresh);
    actions->addWidget(clear);
    actions->addStretch();
    actions->addWidget(close);
    layout->addLayout(actions);
    const auto populate = [&] {
        model->clear();
        model->setHorizontalHeaderLabels({"时间", "传输", "客户端", "工具", "连接", "状态", "耗时"});
        try {
            const auto records = agentAuditHistory(workspace);
            for (int index = records.size() - 1; index >= 0; --index) {
                const auto entry = records.at(index).toObject();
                QList<QStandardItem *> row;
                row.append(new QStandardItem(QDateTime::fromString(entry.value("time").toString(), Qt::ISODateWithMs)
                     .toLocalTime().toString("yyyy-MM-dd HH:mm:ss")));
                for (const auto &key : {"transport", "client", "tool", "connection", "state"})
                    row.append(new QStandardItem(entry.value(key).toString()));
                row.append(new QStandardItem(QString("%1 ms").arg(entry.value("elapsedMs").toInt())));
                model->appendRow(row);
            }
            status->setText(records.isEmpty() ? "暂无记录。可在工具权限中开启记录。" :
                QString("%1 条调用").arg(records.size()));
        } catch (const std::exception &) {
            status->setText("调用历史无法读取。");
        }
        grid->resizeColumnsToContents();
    };
    QObject::connect(refresh, &QPushButton::clicked, &dialog, populate);
    QObject::connect(clear, &QPushButton::clicked, &dialog, [&] {
        try { clearAgentAudit(workspace); populate(); }
        catch (const std::exception &) { status->setText("无法清空调用历史。"); }
    });
    QObject::connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    populate();
    dialog.exec();
}

using Icon = QuickActionIcon;

PushButton *action(const QString &text, Icon icon) {
    auto *button = new PushButton(text);
    button->setIcon(quickActionIcon(icon, false));
    return button;
}

QLabel *heading(const QString &text) {
    auto *title = label(text);
    title->setObjectName("preferenceSection");
    return title;
}

QJsonArray toolCatalog() {
    auto catalog = agentToolDefinitions();
    for (const auto &group : {agentSessionTools(), agentReviewTools(), agentDesktopTools()})
        for (const auto &tool : group) catalog.append(tool);
    return catalog;
}

QString toolGroup(const QString &name) {
    if (name.startsWith("quesail_redis_")) return "Redis";
    if (name.startsWith("quesail_mongo_")) return "MongoDB";
    if (name.endsWith("_session")) return "只读会话";
    if (name == "quesail_propose_sql" || name == "quesail_review_status") return "SQL 审核";
    if (name == "quesail_open_object" || name == "quesail_open_sql_draft") return "桌面联动";
    if (name == "quesail_query" || name == "quesail_sample" || name == "quesail_select") return "SQL 查询";
    return "连接与对象";
}

QString toolDescription(const QString &name, const QString &fallback) {
    static const QHash<QString, QString> descriptions{
        {"quesail_connections", "列出已授权的连接"}, {"quesail_objects", "浏览表和视图"},
        {"quesail_context", "读取用于模型上下文的表结构"}, {"quesail_describe", "查看字段、注释和主键"},
        {"quesail_table_objects", "通过 Quesail 目录读取表的索引、触发器和约束"},
        {"quesail_query", "执行一条受限只读查询"}, {"quesail_sample", "读取指定列的少量示例数据"},
        {"quesail_select", "按条件筛选、排序或聚合"}, {"quesail_open_session", "建立固定的只读快照"},
        {"quesail_close_session", "释放只读快照"}, {"quesail_redis_scan", "分页查找 Redis 键"},
        {"quesail_redis_read", "查看键值、类型和过期时间"}, {"quesail_mongo_collections", "列出授权库的集合"},
        {"quesail_mongo_find", "筛选文档并读取指定字段"}, {"quesail_propose_sql", "提交 SQL 供桌面审核"},
        {"quesail_review_status", "查看审核状态"}, {"quesail_open_object", "在桌面打开对象结构"},
        {"quesail_open_sql_draft", "在桌面打开 SQL 草稿"},
    };
    return descriptions.value(name, fallback);
}

class McpSettings final : public QWidget {
public:
    McpSettings(AgentMcpRuntime &runtime, const QVector<ConnectionProfile> &profiles, QWidget *parent)
        : QWidget(parent), runtime_(runtime), workspace_(localStorePath(runtime.directory())) {
        setObjectName("mcpPreferences");
        setProperty("preferenceTitle", "MCP 服务与权限");
        setProperty("preferenceDetail", "stdio HTTP Codex Claude Cursor VS Code 工具能力 调用历史 查询超时");
        try {
            preferences_ = loadAgentPreferences(workspace_);
            policy_ = loadAgentPolicy(workspace_);
        } catch (const std::exception &) {
            available_ = false;
        }
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(2, 2, 8, 5);
        layout->setSpacing(10);
        auto *title = new QHBoxLayout;
        auto *icon = new QLabel;
        icon->setPixmap(quickActionIcon(Icon::Plug, false).pixmap(21));
        title->addWidget(icon);
        title->addWidget(heading("本机 MCP 服务"), 1);
        auto *audit = action("调用历史", Icon::Events);
        connect(audit, &QPushButton::clicked, this, [this] { showAudit(this, workspace_); });
        title->addWidget(audit);
        layout->addLayout(title);
        auto *tabs = new QTabWidget;
        tabs->setObjectName("mcpSettingsTabs");
        tabs->setDocumentMode(true);
        layout->addWidget(tabs, 1);
        tabs->addTab(buildTransport(), quickActionIcon(Icon::Plug, false), "接入方式");
        tabs->addTab(buildTools(), quickActionIcon(Icon::Settings, false), "工具能力");
        tabs->addTab(buildPermissions(profiles), quickActionIcon(Icon::Protection, false), "连接授权");
        feedback_ = label(available_ ? QString{} : QStringLiteral("无法读取 MCP 设置，请检查工作区。"));
        feedback_->setObjectName("mcpSettingsFeedback");
        layout->addWidget(feedback_);
        tabs->setEnabled(available_);
    }

    bool save() {
        if (!available_) return true;
        try {
            if (optionsChanged_) {
                preferences_.audit = audit_->isChecked();
                preferences_.auditLimit = auditLimit_->value();
                preferences_.desktopControls = desktop_->isChecked();
                preferences_.queryTimeoutSeconds = timeout_->value();
                for (auto *item : toolRows_) {
                    const auto name = item->text(0);
                    preferences_.disabledTools.removeAll(name);
                    if (item->checkState(0) != Qt::Checked) preferences_.disabledTools.append(name);
                }
                saveAgentPreferences(workspace_, preferences_);
                optionsChanged_ = false;
            }
            if (grantsChanged_) {
                saveAgentPolicy(workspace_, policy_);
                grantsChanged_ = false;
            }
            return true;
        } catch (const std::exception &) {
            feedback_->setText("无法保存 MCP 设置，请检查工作区写入权限。");
            return false;
        }
    }

private:
    AgentMcpRuntime &runtime_;
    QString workspace_;
    AgentPreferences preferences_;
    QJsonObject policy_;
    QLabel *feedback_ = nullptr;
    CheckBox *audit_ = nullptr, *desktop_ = nullptr;
    NumberInput *timeout_ = nullptr, *auditLimit_ = nullptr;
    QVector<QTreeWidgetItem *> toolRows_;
    struct GrantRow {
        ConnectionProfile profile;
        QJsonObject scopes;
        QWidget *panel;
        Select *permission;
        QLabel *effective;
        PushButton *scope;
        CheckBox *review, *remote;
    };
    QVector<GrantRow> grants_;
    bool available_ = true, optionsChanged_ = false, grantsChanged_ = false;

    QString clientConfig(bool http, int client, bool revealToken) const {
        if (http && !runtime_.port()) return {};
        const auto executable = agentExecutable();
        if (!http && executable.isEmpty()) return {};
        const auto token = http ? (revealToken ? agentHttpToken(workspace_) : QByteArray("<本机令牌>")) : QByteArray{};
        if (http && revealToken && !validAgentHttpToken(token)) return {};
        if (client == 3)
            return http ? agentHttpCodexConfig(runtime_.port(), token) : agentCodexConfig(executable, runtime_.directory());
        auto config = http ? agentHttpConfig(runtime_.port(), token) : agentClientConfig(executable, runtime_.directory());
        if (client == 2) {
            auto servers = config.take("mcpServers").toObject();
            if (!http) {
                auto server = servers.value("quesail").toObject();
                server.insert("type", "stdio");
                servers.insert("quesail", server);
            }
            config.insert("servers", servers);
        }
        return QString::fromUtf8(QJsonDocument(config).toJson(QJsonDocument::Indented));
    }

    QWidget *buildTransport() {
        auto *page = new QWidget;
        page->setObjectName("settingsPage");
        auto *form = new PreferenceForm(page);
        form->section("连接 MCP 客户端");
        auto *transport = new Select;
        transport->setObjectName("mcpTransport");
        transport->addItem(quickActionIcon(Icon::Terminal, false), "本地 stdio", false);
        transport->addItem(quickActionIcon(Icon::Network, false), "本机 HTTP", true);
        transport->setCurrentIndex(runtime_.active() ? 1 : 0);
        form->addRow("传输方式", transport);
        auto *address = label();
        auto *runtimeActions = new QWidget;
        auto *runtimeRow = new QHBoxLayout(runtimeActions);
        runtimeRow->setContentsMargins(0, 0, 0, 0);
        auto *port = new NumberInput;
        port->setRange(0, 65535);
        port->setValue(runtime_.port() ? runtime_.port() : 5225);
        port->setAccessibleName("HTTP 端口，0 为自动分配");
        auto *start = action("启动 HTTP", Icon::Run);
        auto *rotate = action("轮换令牌", Icon::Refresh);
        runtimeRow->addWidget(label("端口"));
        runtimeRow->addWidget(port);
        runtimeRow->addWidget(start);
        runtimeRow->addWidget(rotate);
        runtimeRow->addStretch();
        form->addRow("服务控制", runtimeActions, {}, true);
        form->addNote(address);
        form->section("运行参数");
        timeout_ = new NumberInput;
        timeout_->setObjectName("mcpQueryTimeout");
        timeout_->setRange(1, 60);
        timeout_->setValue(preferences_.queryTimeoutSeconds);
        timeout_->setSuffix(" 秒");
        form->addRow("查询超时", timeout_, "应用于本工作区的新 Agent 查询及目录读取。");
        form->section("客户端配置");
        auto *client = new Select;
        client->setObjectName("mcpClientFormat");
        client->addItems({"通用 JSON", "Claude Code / Cursor", "VS Code", "Codex"});
        auto *copy = action("复制配置", Icon::Copy);
        copy->setObjectName("mcpCopyConfig");
        auto *clientRow = new QWidget;
        auto *actions = new QHBoxLayout(clientRow);
        actions->setContentsMargins(0, 0, 0, 0);
        actions->addWidget(client, 1);
        actions->addWidget(copy);
        auto *preview = new MultiLineInput;
        preview->setObjectName("mcpConfigPreview");
        preview->setReadOnly(true);
        preview->setFixedHeight(168);
        preview->setStyleSheet(preview->styleSheet() + QStringLiteral("QPlainTextEdit#mcpConfigPreview { font-family: Menlo, Consolas, monospace; background:#f3f7fb; }"));
        auto *box = new QWidget;
        auto *boxLayout = new QVBoxLayout(box);
        boxLayout->setContentsMargins(0, 0, 0, 0);
        boxLayout->addWidget(clientRow);
        boxLayout->addWidget(preview);
        form->addRow("接入配置", box, "Codex 等客户端统一连接 Quesail MCP。服务使用 Quesail 已配置的数据库驱动和连接授权。HTTP 令牌在复制配置时加入。", true);
        connect(timeout_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { optionsChanged_ = true; });
        const auto refresh = [this, transport, runtimeActions, port, start, address, client, copy, preview] {
            const bool http = transport->currentData().toBool();
            runtimeActions->parentWidget()->setVisible(http);
            port->setEnabled(!runtime_.active());
            start->setText(runtime_.active() ? "停止 HTTP" : "启动 HTTP");
            start->setIcon(quickActionIcon(runtime_.active() ? Icon::Stop : Icon::Run, false));
            address->setText(http ? (runtime_.status().isEmpty() ? "未启动 · 仅监听 127.0.0.1" : runtime_.status()) :
                (agentExecutable().isEmpty() ? "找不到随应用安装的 quesail-cli。" : "使用随 Quesail 安装的原生 CLI。"));
            const auto config = clientConfig(http, client->currentIndex(), false);
            copy->setEnabled(!config.isEmpty());
            preview->setPlainText(config);
            preview->setPlaceholderText(http ? "启动 HTTP 后可生成配置。" : "CLI 可用后显示配置。");
        };
        connect(transport, qOverload<int>(&QComboBox::currentIndexChanged), this, refresh);
        connect(client, qOverload<int>(&QComboBox::currentIndexChanged), this, refresh);
        connect(&runtime_, &AgentMcpRuntime::changed, page, refresh);
        connect(start, &QPushButton::clicked, this, [this, port] { runtime_.toggleHttp(port->value()); });
        connect(rotate, &QPushButton::clicked, this, [this] { runtime_.rotateToken(); });
        connect(copy, &QPushButton::clicked, this, [this, transport, client] {
            try {
                const auto config = clientConfig(transport->currentData().toBool(), client->currentIndex(), true);
                if (!config.isEmpty()) {
                    QApplication::clipboard()->setText(config);
                    feedback_->setText("已复制 MCP 配置。");
                }
            } catch (const std::exception &) {
                feedback_->setText("无法读取 MCP 配置。");
            }
        });
        refresh();
        return preferenceScroll(page);
    }

    QWidget *buildTools() {
        auto *page = new QWidget;
        page->setObjectName("settingsPage");
        auto *layout = new QVBoxLayout(page);
        layout->setContentsMargins(2, 12, 3, 0);
        auto *filters = new QHBoxLayout;
        auto *search = new TextInput;
        search->setPlaceholderText("搜索分组或工具");
        search->setClearButtonEnabled(true);
        search->addAction(quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
        auto *enabled = new CheckBox("仅显示已开启");
        filters->addWidget(search, 1);
        filters->addWidget(enabled);
        layout->addLayout(filters);
        auto *tree = new QTreeWidget;
        tree->setObjectName("mcpToolList");
        tree->setHeaderLabels({"工具 / 分组", "用途"});
        tree->header()->setStretchLastSection(true);
        tree->header()->resizeSection(0, 230);
        tree->setUniformRowHeights(true);
        QMap<QString, QTreeWidgetItem *> groups;
        for (const auto &entry : toolCatalog()) {
            const auto tool = entry.toObject();
            const auto name = tool.value("name").toString();
            const auto category = toolGroup(name);
            auto *group = groups.value(category);
            if (!group) {
                group = new QTreeWidgetItem(tree, {category});
                group->setFlags(group->flags() | Qt::ItemIsAutoTristate | Qt::ItemIsUserCheckable);
                group->setCheckState(0, Qt::Unchecked);
                group->setIcon(0, quickActionIcon(category == "SQL 审核" ? Icon::Protection : Icon::Folder, false));
                groups.insert(category, group);
            }
            const auto description = toolDescription(name, tool.value("description").toString());
            auto *row = new QTreeWidgetItem(group, {name, description});
            row->setToolTip(1, description);
            row->setCheckState(0, preferences_.disabledTools.contains(name) ? Qt::Unchecked : Qt::Checked);
            toolRows_.append(row);
        }
        tree->expandAll();
        layout->addWidget(tree, 1);
        auto *summary = label();
        summary->setObjectName("preferenceHelp");
        layout->addWidget(summary);
        auto *group = new QWidget;
        auto *form = new PreferenceForm(group);
        form->section("审计与桌面");
        audit_ = new PreferenceSwitch("记录工具调用");
        audit_->setChecked(preferences_.audit);
        auditLimit_ = new NumberInput;
        auditLimit_->setRange(10, 500);
        auditLimit_->setValue(preferences_.auditLimit);
        desktop_ = new PreferenceSwitch("允许打开桌面对象和 SQL 草稿");
        desktop_->setChecked(preferences_.desktopControls);
        form->addRow(audit_, "保留调用时间、客户端、工具、连接、耗时和状态。");
        form->addRow("最多保留记录", auditLimit_);
        form->addRow(desktop_, "外部客户端可在桌面打开已授权的对象和草稿。");
        layout->addWidget(group);
        const auto refresh = [this, search, groups, enabled, summary] {
            const auto query = search->text().trimmed();
            int count = 0;
            for (auto *parent : groups) {
                bool visible = false;
                for (int i = 0; i < parent->childCount(); ++i) {
                    auto *row = parent->child(i);
                    const bool checked = row->checkState(0) == Qt::Checked;
                    count += checked;
                    const bool match = (!enabled->isChecked() || checked) && (row->text(0).contains(query, Qt::CaseInsensitive) ||
                        row->text(1).contains(query, Qt::CaseInsensitive) || parent->text(0).contains(query, Qt::CaseInsensitive));
                    row->setHidden(!match);
                    visible |= match;
                }
                parent->setHidden(!visible);
                if (!query.isEmpty() && visible) parent->setExpanded(true);
            }
            summary->setText(QString("已启用 %1 / %2 项工具").arg(count).arg(toolRows_.size()));
        };
        connect(tree, &QTreeWidget::itemChanged, page, [this, refresh] { optionsChanged_ = true; refresh(); });
        connect(search, &QLineEdit::textChanged, page, refresh);
        connect(enabled, &QCheckBox::toggled, page, refresh);
        connect(audit_, &QCheckBox::toggled, page, [this](bool on) { optionsChanged_ = true; auditLimit_->setEnabled(on); });
        connect(desktop_, &QCheckBox::toggled, page, [this] { optionsChanged_ = true; });
        connect(auditLimit_, qOverload<int>(&QSpinBox::valueChanged), page, [this] { optionsChanged_ = true; });
        auditLimit_->setEnabled(audit_->isChecked());
        refresh();
        return page;
    }

    QWidget *buildPermissions(const QVector<ConnectionProfile> &profiles) {
        auto *page = new QWidget;
        page->setObjectName("settingsPage");
        auto *layout = new QVBoxLayout(page);
        layout->setContentsMargins(2, 12, 3, 0);
        auto *defaults = new QFrame;
        defaults->setObjectName("preferenceGroup");
        auto *global = new QGridLayout(defaults);
        global->setContentsMargins(12, 8, 12, 8);
        global->addWidget(heading("MCP 全局默认权限"), 0, 0);
        global->setColumnStretch(0, 1);
        auto *defaultPermission = new Select;
        defaultPermission->setObjectName("mcpDefaultPermission");
        defaultPermission->setAccessibleName("MCP 全局默认权限");
        for (const auto mode : {AgentPermission::Disabled, AgentPermission::ReadOnly, AgentPermission::DataWrite, AgentPermission::FullAccess})
            addPermission(defaultPermission, mode);
        defaultPermission->setCurrentIndex(defaultPermission->findData(int(agentDefaultPermission(policy_))));
        global->addWidget(defaultPermission, 0, 1);
        auto *description = label();
        description->setObjectName("preferenceHelp");
        global->addWidget(description, 1, 0, 1, 2);
        layout->addWidget(defaults);
        auto *filters = new QHBoxLayout;
        auto *search = new TextInput;
        search->setPlaceholderText("搜索连接、数据库或驱动");
        search->setClearButtonEnabled(true);
        search->addAction(quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
        auto *allowed = new CheckBox("仅显示已授权");
        filters->addWidget(search, 1);
        filters->addWidget(allowed);
        layout->addLayout(filters);
        auto *list = new QWidget;
        list->setObjectName("settingsPage");
        auto *rows = new QVBoxLayout(list);
        rows->setContentsMargins(0, 1, 5, 0);
        rows->setSpacing(5);
        auto *empty = label();
        rows->addWidget(empty);
        for (const auto &profile : profiles) {
            auto *panel = new QFrame;
            panel->setObjectName("preferenceGroup");
            auto *grid = new QGridLayout(panel);
            grid->setContentsMargins(10, 6, 10, 6);
            auto *icon = new QLabel;
            icon->setPixmap(databaseIcon(profile.driver).pixmap(22, 22));
            icon->setObjectName("mcpConnectionDriverIcon");
            grid->addWidget(icon, 0, 0);
            auto *name = label(profile.name);
            name->setObjectName("preferenceLabel");
            grid->addWidget(name, 0, 1);
            grid->setColumnStretch(1, 1);
            auto *permission = new Select;
            permission->setAccessibleName(profile.name + " · MCP 权限");
            permission->setObjectName("mcpConnectionPermission");
            addPermission(permission, AgentPermission::Inherit);
            addPermission(permission, AgentPermission::Disabled);
            if (agentSupportsSchema(profile)) addPermission(permission, AgentPermission::Schema);
            if (agentSupportsQuery(profile)) addPermission(permission, AgentPermission::ReadOnly);
            if (agentSupportsWriteReview(profile)) {
                addPermission(permission, AgentPermission::DataWrite);
                addPermission(permission, AgentPermission::FullAccess);
            }
            permission->setCurrentIndex(qMax(0, permission->findData(int(agentConnectionPermission(policy_, profile)))));
            permission->setEnabled(agentSupportsSchema(profile));
            grid->addWidget(permission, 0, 2);
            auto *scope = action("数据库范围", Icon::Filter);
            scope->setVisible(agentSupportsDatabaseScopes(profile.driver));
            grid->addWidget(scope, 0, 3);
            auto *effective = label();
            effective->setObjectName("preferenceHelp");
            grid->addWidget(effective, 1, 1, 1, 3);
            auto *options = new QHBoxLayout;
            auto *review = new CheckBox("保留旧版单条写入审核", panel);
            review->setVisible(agentSupportsWriteReview(profile));
            review->setChecked(agentWriteReviewAllowed(policy_, profile));
            options->addWidget(review);
            auto *remote = new CheckBox("允许执行受限 SELECT", panel);
            remote->setVisible(profile.driver == DatabaseKind::PostgreSQL || profile.driver == DatabaseKind::MySQL ||
                profile.driver == DatabaseKind::MariaDB);
            remote->setChecked(agentRemoteSqlAllowed(policy_, profile));
            options->addWidget(remote);
            options->addStretch();
            if (agentSupportsWriteReview(profile) || profile.driver == DatabaseKind::PostgreSQL ||
                profile.driver == DatabaseKind::MySQL || profile.driver == DatabaseKind::MariaDB)
                grid->addLayout(options, 2, 1, 1, 3);
            else delete options;
            const int index = int(grants_.size());
            grants_.append({profile, agentDatabaseScopes(policy_, profile), panel, permission, effective, scope, review, remote});
            rows->addWidget(panel);
            connect(scope, &QPushButton::clicked, this, [this, index] {
                auto &row = grants_[index];
                if (editAgentDatabaseScopes(this, row.profile.database, agentPermission(policy_, row.profile), row.scopes)) {
                    if (agentConnectionPermission(policy_, row.profile) == AgentPermission::Inherit)
                        setAgentPermission(policy_, row.profile, AgentPermission::Inherit);
                    setAgentDatabaseScopes(policy_, row.profile, row.scopes);
                    grantsChanged_ = true;
                    updateGrant(row);
                }
            });
            connect(review, &QCheckBox::toggled, this, [this, index](bool enabled) {
                auto &row = grants_[index];
                setAgentWriteReview(policy_, row.profile, enabled);
                grantsChanged_ = true;
                updateGrant(row);
            });
            connect(remote, &QCheckBox::toggled, this, [this, index](bool enabled) {
                auto &row = grants_[index];
                setAgentRemoteSql(policy_, row.profile, enabled);
                grantsChanged_ = true;
                updateGrant(row);
            });
            updateGrant(grants_.last());
        }
        rows->addStretch();
        layout->addWidget(preferenceScroll(list), 1);
        const auto refresh = [this, search, allowed, empty] {
            int visible = 0;
            const auto query = search->text().trimmed();
            for (auto &row : grants_) {
                updateGrant(row);
                const auto permission = agentPermission(policy_, row.profile);
                bool found = row.profile.name.contains(query, Qt::CaseInsensitive) ||
                    databaseKindName(row.profile.driver).contains(query, Qt::CaseInsensitive) ||
                    row.profile.database.contains(query, Qt::CaseInsensitive);
                for (const auto &database : row.scopes.keys()) found |= database.contains(query, Qt::CaseInsensitive);
                const bool show = found && (!allowed->isChecked() || permission != AgentPermission::Disabled);
                row.panel->setVisible(show);
                visible += show;
            }
            empty->setText(grants_.isEmpty() ? "创建连接后可在这里授权。" : "没有符合条件的连接。");
            empty->setVisible(visible == 0);
        };
        for (int index = 0; index < grants_.size(); ++index) {
            connect(grants_[index].permission, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, index, refresh] {
                auto &row = grants_[index];
                const auto mode = AgentPermission(row.permission->currentData().toInt());
                setAgentPermission(policy_, row.profile, mode);
                setAgentDatabaseScopes(policy_, row.profile, row.scopes);
                if (mode == AgentPermission::ReadOnly) {
                    setAgentWriteReview(policy_, row.profile, false);
                    setAgentRemoteSql(policy_, row.profile, true);
                }
                grantsChanged_ = true;
                refresh();
            });
        }
        const auto updateDefault = [this, defaultPermission, description, refresh] {
            const auto mode = AgentPermission(defaultPermission->currentData().toInt());
            QString help;
            switch (mode) {
            case AgentPermission::ReadOnly: help = "允许读取结构和驱动支持的只读查询。"; break;
            case AgentPermission::DataWrite: help = "允许查询及提交有范围限制的 INSERT、UPDATE 和 DELETE 脚本。写入在桌面审核后执行。"; break;
            case AgentPermission::FullAccess: help = "允许提交包括建表、索引、触发器和全表变更的受支持脚本。执行仍由桌面审核确认。"; break;
            default: help = "继承此设置的连接暂未授权。"; break;
            }
            description->setText(help + " 连接可单独覆盖此权限。");
            refresh();
        };
        connect(defaultPermission, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, defaultPermission, updateDefault] {
            setAgentDefaultPermission(policy_, AgentPermission(defaultPermission->currentData().toInt()));
            grantsChanged_ = true;
            updateDefault();
        });
        connect(search, &QLineEdit::textChanged, page, refresh);
        connect(allowed, &QCheckBox::toggled, page, refresh);
        updateDefault();
        return page;
    }

    void updateGrant(const GrantRow &row) const {
        const auto permission = agentPermission(policy_, row.profile);
        const auto selected = agentConnectionPermission(policy_, row.profile);
        const bool granted = permission != AgentPermission::Disabled;
        const QSignalBlocker reviewBlocker(row.review);
        const QSignalBlocker remoteBlocker(row.remote);
        row.scope->setEnabled(granted);
        const bool legacyReview = selected == AgentPermission::ReadOnly && agentWriteReviewAllowed(policy_, row.profile);
        row.review->setVisible(legacyReview);
        row.review->setChecked(legacyReview);
        row.remote->setVisible(selected == AgentPermission::ReadOnly &&
            (row.profile.driver == DatabaseKind::PostgreSQL || row.profile.driver == DatabaseKind::MySQL ||
             row.profile.driver == DatabaseKind::MariaDB));
        row.remote->setChecked(agentRemoteSqlAllowed(policy_, row.profile));
        const auto driver = databaseKindName(row.profile.driver);
        if (!granted) {
            const auto detail = row.permission->isEnabled() ? QStringLiteral("未授权") : QStringLiteral("驱动不提供 MCP 访问");
            row.effective->setText(QString("%1 · %2").arg(driver, detail));
            return;
        }
        const auto scope = row.scopes.isEmpty() ? QStringLiteral("连接默认数据库") :
            QString("已指定 %1 个数据库").arg(row.scopes.size());
        const auto source = selected == AgentPermission::Inherit ? "全局默认" : "连接设置";
        QStringList grants{driver, QString("%1（%2）").arg(permissionLabel(permission), source), scope};
        if (legacyReview)
            grants.append("旧版单条写入审核");
        row.effective->setText(grants.join(" · "));
    }
};
}

AgentMcpRuntime::AgentMcpRuntime(QString directory, QObject *parent)
    : QObject(parent), directory_(std::move(directory)), workspace_(localStorePath(directory_)), process_(new QProcess(this)) {
    connect(process_, &QProcess::readyReadStandardOutput, this, [this] {
        while (process_->canReadLine()) {
            const auto details = QJsonDocument::fromJson(process_->readLine()).object();
            if (const auto port = details.value("port").toInt(); port > 0) {
                actualPort_ = port;
                setStatus(QString("运行中 · http://127.0.0.1:%1/mcp").arg(port));
            }
        }
    });
    connect(process_, &QProcess::readyReadStandardError, this, [this] { process_->readAllStandardError(); });
    connect(process_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this, [this](int code, QProcess::ExitStatus exit) {
        const bool started = actualPort_ > 0;
        actualPort_ = 0;
        setStatus(started ? "本机 HTTP 已停止。" : (code || exit != QProcess::NormalExit) ?
            "HTTP 启动失败。请检查端口。" : "本机 HTTP 已退出。");
    });
    connect(process_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) setStatus("无法启动 quesail-cli。");
    });
}

AgentMcpRuntime::~AgentMcpRuntime() {
    process_->disconnect(this);
    if (active()) {
        process_->terminate();
        if (!process_->waitForFinished(400)) {
            process_->kill();
            process_->waitForFinished(800);
        }
    }
}

bool AgentMcpRuntime::active() const { return process_->state() != QProcess::NotRunning; }

void AgentMcpRuntime::setStatus(const QString &text) {
    status_ = text;
    emit changed();
}

void AgentMcpRuntime::toggleHttp(int port) {
    if (active()) {
        const auto pid = process_->processId();
        process_->terminate();
        QTimer::singleShot(1200, this, [this, pid] {
            if (active() && process_->processId() == pid) process_->kill();
        });
        return;
    }
    const auto cli = agentExecutable();
    if (cli.isEmpty()) {
        setStatus("找不到 quesail-cli。");
        return;
    }
    try {
        if (!validAgentHttpToken(agentHttpToken(workspace_))) rotateAgentHttpToken(workspace_);
        process_->start(cli, {"--data-dir", directory_, "--port", QString::number(port), "serve"});
        setStatus("正在启动本机 HTTP 服务。");
    } catch (const std::exception &) {
        setStatus("无法保存本机 HTTP MCP 令牌。");
    }
}

void AgentMcpRuntime::rotateToken() {
    try {
        rotateAgentHttpToken(workspace_);
        setStatus(actualPort_ ? QString("正在监听 127.0.0.1:%1 · 令牌已轮换，请重新复制配置。").arg(actualPort_) :
            QStringLiteral("令牌已轮换。启动服务后可复制配置。"));
    } catch (const std::exception &) {
        setStatus("令牌轮换失败。");
    }
}

QWidget *createAgentMcpSettings(AgentMcpRuntime &runtime, const QVector<ConnectionProfile> &profiles,
                               std::function<bool()> &save, QWidget *parent) {
    auto *page = new McpSettings(runtime, profiles, parent);
    save = [page] { return page->save(); };
    return page;
}
bool editAgentDatabaseScopes(QWidget *parent, const QString &initial, AgentPermission maximum, QJsonObject &scopes) {
    Dialog dialog(parent);
    dialog.setWindowTitle("授权数据库范围");
    dialog.resize(540, 390);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(label("可添加允许访问的数据库。列表为空时使用连接配置的初始数据库。"));
    auto *list = new QTreeWidget;
    list->setRootIsDecorated(false);
    list->setHeaderLabels({"数据库", "权限"});
    layout->addWidget(list, 1);
    QJsonObject working = scopes;
    auto *entry = new TextInput;
    entry->setPlaceholderText(initial.isEmpty() ? "数据库名称" : initial);
    entry->setMaxLength(256);
    auto *permission = new Select;
    permission->addItem("继承连接权限", "inherit");
    for (const auto mode : {AgentPermission::Schema, AgentPermission::ReadOnly, AgentPermission::DataWrite, AgentPermission::FullAccess})
        if (mode <= maximum)
            permission->addItem(permissionLabel(mode), agentPermissionKey(mode));
    auto *add = new PushButton("加入范围");
    auto *remove = new PushButton("移除");
    auto *row = new QHBoxLayout;
    row->addWidget(entry, 1);
    row->addWidget(permission);
    row->addWidget(add);
    row->addWidget(remove);
    layout->addLayout(row);
    auto *buttons = new FormButtons(&dialog);
    layout->addWidget(buttons);
    const auto populate = [&] {
        list->clear();
        for (auto it = working.begin(); it != working.end(); ++it) {
            const auto key = it.value().toString();
            const auto index = permission->findData(key);
            new QTreeWidgetItem(list, {it.key(), index >= 0 ? permission->itemText(index) : permissionLabel(maximum)});
        }
    };
    populate();
    QObject::connect(add, &QPushButton::clicked, &dialog, [&] {
        const auto name = entry->text().trimmed();
        if (!name.isEmpty() && working.size() < 64) {
            working.insert(name, permission->currentData().toString());
            entry->clear();
            populate();
        }
    });
    QObject::connect(remove, &QPushButton::clicked, &dialog, [&] {
        if (auto *item = list->currentItem()) {
            working.remove(item->text(0));
            populate();
        }
    });
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() != QDialog::Accepted)
        return false;
    scopes = working;
    return true;
}
