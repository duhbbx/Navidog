#include "agent_mcp_settings.hpp"
#include "application_settings.hpp"
#include "quesail/ai_profiles.hpp"
#include "components.hpp"
#include "connection_categories.hpp"
#include "quesail/sql.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/agent_review.hpp"
#include "quesail/agent_desktop.hpp"
#include "preferences_widgets.hpp"
#include <QTreeWidget>
#include <QTabWidget>
#include <QTimer>
#include "quesail/database.hpp"
#include "quesail/local_store.hpp"
#include <QApplication>
#include <QButtonGroup>
#include <QGridLayout>
#include <QListWidget>
#include <QClipboard>
#include <QDateTime>
#include <QEvent>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QFontDatabase>
#include <QJsonDocument>
#include <QProcess>
#include <QScrollArea>
#include <QScrollBar>
#include <QStackedWidget>
#include <QSignalBlocker>
#include <QStandardItemModel>
#include <QStyle>
#include <algorithm>

using namespace quesail;
using namespace quesail::ui;

QString agentAccessLimitText(AgentAccessLimit limit) {
    switch (limit) {
    case AgentAccessLimit::Unsupported: return "当前驱动或连接方式未开放 MCP 访问";
    case AgentAccessLimit::SchemaOnly: return "当前驱动的 MCP 仅支持读取结构";
    case AgentAccessLimit::ReadOnlyDriver: return "当前驱动的 MCP 仅支持只读访问";
    case AgentAccessLimit::ReadOnlyConnection: return "此连接启用了只读保护";
    case AgentAccessLimit::Production: return "此连接受生产环境保护";
    case AgentAccessLimit::None: return {};
    }
    return {};
}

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

QJsonArray toolCatalog(const QString &workspace, int statementLimit) {
    QJsonArray catalog;
    for (const auto &tool : agentToolDefinitions())
        catalog.append(agentMcpQueryDefinition(agentReadQueryDefinition(tool.toObject(), statementLimit), false));
    for (const auto &group : {agentSessionTools(), agentReviewTools(workspace), agentDesktopTools(), agentConnectionTools()})
        for (const auto &tool : group) catalog.append(tool);
    return catalog;
}

enum class ToolSet { Metadata, Sql, Session, Redis, Mongo, Review, Desktop, Connections };

struct ToolSetInfo {
    ToolSet id;
    const char *title;
    Icon icon;
    const char *description;
    const char *requirement;
    AgentPermission access;
    bool highRisk = false;
};

constexpr ToolSetInfo toolSets[]{
    {ToolSet::Metadata, "连接与对象", Icon::Tables, "发现已共享的连接，查看模式、表、字段、索引和约束。",
     "仅结构即可浏览已授权的元数据。", AgentPermission::Schema},
    {ToolSet::Sql, "SQL 查询", Icon::Query, "只读查询、数据抽样和结构化筛选。",
     "需要只读或更高权限。直接发送 SELECT 还需符合该连接的受限查询设置。", AgentPermission::ReadOnly},
    {ToolSet::Session, "只读会话", Icon::Events, "在多次调用之间使用同一个只读快照。",
     "需要只读或更高权限。", AgentPermission::ReadOnly},
    {ToolSet::Redis, "Redis", Icon::Key, "浏览键、读取值、写入精确键或清空已授权的逻辑库。",
     "读键需要只读，精确键写入需要数据读写。非集群连接清空逻辑库需要完全访问。", AgentPermission::DataWrite, true},
    {ToolSet::Mongo, "MongoDB", Icon::Database, "浏览集合、查找文档或按 ID 修改单条文档。",
     "查询需要只读，单文档变更需要数据读写，创建、清空或删除集合需要完全访问。", AgentPermission::DataWrite, true},
    {ToolSet::Review, "SQL 审核", Icon::Protection, "提交 SQL 变更，查询桌面的审核状态。",
     "提交需要数据读写或完全访问。旧版只读授权只允许在启用写入审核时提交单条受限 DML。", AgentPermission::DataWrite, true},
    {ToolSet::Desktop, "桌面联动", Icon::Open, "在 Quesail 中打开对象结构或 SQL 草稿。",
     "需要启用桌面联动并授权目标连接。", AgentPermission::Schema},
    {ToolSet::Connections, "连接管理", Icon::Connection, "添加、复制或删除保存的连接配置。",
     "需要桌面联动。添加和复制使用全局数据读写权限，删除需要全局完全访问。", AgentPermission::DataWrite, true},
};

ToolSet toolGroup(const QString &name) {
    if (name.startsWith("quesail_redis_")) return ToolSet::Redis;
    if (name.startsWith("quesail_mongo_")) return ToolSet::Mongo;
    if (name.endsWith("_session")) return ToolSet::Session;
    if (name == "quesail_propose_sql" || name == "quesail_review_status") return ToolSet::Review;
    if (agentConnectionToolPermission(name) != AgentPermission::Disabled) return ToolSet::Connections;
    if (name == "quesail_open_object" || name == "quesail_open_sql_draft") return ToolSet::Desktop;
    if (name == "quesail_query" || name == "quesail_sample" || name == "quesail_select") return ToolSet::Sql;
    return ToolSet::Metadata;
}

int capabilityCategory(ToolSet group) {
    switch (group) {
    case ToolSet::Redis:
    case ToolSet::Mongo: return 2;
    case ToolSet::Desktop:
    case ToolSet::Connections: return 3;
    default: return 1;
    }
}

bool driverScopedTool(const QString &tool) {
    return tool != "quesail_close_session" && tool != "quesail_review_status" &&
           agentConnectionToolPermission(tool) == AgentPermission::Disabled;
}

bool supportsCapabilityTool(const ConnectionProfile &profile, const QString &tool) {
    if (!driverScopedTool(tool) || !agentSupportsSchema(profile))
        return false;
    const bool redis = isRedisFamily(profile.driver);
    const bool mongo = isMongoFamily(profile.driver);
    if (tool.startsWith("quesail_redis_"))
        return redis && (tool != "quesail_redis_write" || agentSupportsDataWrite(profile));
    if (tool.startsWith("quesail_mongo_"))
        return mongo && (tool != "quesail_mongo_write" || agentSupportsDataWrite(profile));
    if (tool == "quesail_connections")
        return true;
    if (tool == "quesail_schemas")
        return agentSupportsSchemaCatalog(profile);
    if (tool == "quesail_propose_sql")
        return agentSupportsWriteReview(profile);
    if (tool == "quesail_query" || tool == "quesail_sample" || tool == "quesail_select" ||
        tool == "quesail_open_session")
        return !redis && !mongo && agentSupportsQuery(profile);
    return !redis && !mongo;
}

QString capabilityPermission(const QString &tool) {
    const auto management = agentConnectionToolPermission(tool);
    if (management != AgentPermission::Disabled)
        return permissionLabel(management) + QStringLiteral("（全局）");
    if (tool == "quesail_propose_sql")
        return "数据读写或完全访问，提交后需审核";
    if (tool == "quesail_redis_write")
        return "数据读写，清空逻辑库需要完全访问";
    if (tool == "quesail_mongo_write")
        return "数据读写，管理集合需要完全访问";
    if (tool == "quesail_close_session")
        return "已打开的只读会话";
    if (tool == "quesail_review_status")
        return "现有审核记录";
    if (tool == "quesail_schemas")
        return "仅结构，读取已授权数据库中可访问的用户模式";
    if (tool == "quesail_open_object" || tool == "quesail_open_sql_draft")
        return "桌面联动与目标连接授权";
    if (tool == "quesail_query")
        return "只读，服务端连接需开启受限 SELECT";
    if (toolGroup(tool) == ToolSet::Sql || toolGroup(tool) == ToolSet::Session ||
        tool == "quesail_redis_scan" || tool == "quesail_redis_read" || tool == "quesail_mongo_find")
        return "只读";
    return "仅结构";
}

QString sqlCapabilityLimit(const QString &tool, int readLimit, const AiAssistantPreferences &ai) {
    if (tool == "quesail_query")
        return QStringLiteral("每次调用最多 %1 条只读 SQL。").arg(readLimit);
    if (tool == "quesail_propose_sql")
        return QStringLiteral("每批最多 %1 条 / %2 字节，可在 AI 首选项调整。旧版审核授权最多 %3 条。")
            .arg(ai.sqlStatementLimit).arg(ai.sqlByteLimit)
            .arg(agentReviewStatementLimit(AgentPermission::ReadOnly, ai.sqlStatementLimit));
    return {};
}

QString postgresReviewDdlCoverage() {
    return QStringLiteral("PostgreSQL 与瀚高 HighGo 的「完全访问」支持为表、列、视图、物化视图、索引和序列设置或清除注释"
                          "（COMMENT ON），创建物化视图（CREATE MATERIALIZED VIEW），以及修改受支持的序列常量选项"
                          "（ALTER SEQUENCE）。目标对象需要带当前用户模式的限定名。");
}

QLabel *helpLabel(const QString &text = {}) {
    auto *help = label(text);
    help->setObjectName("preferenceHelp");
    return help;
}

QLabel *accessBadge(const QString &title, const char *foreground, const char *background) {
    auto *badge = label(title);
    badge->setWordWrap(false);
    badge->setStyleSheet(QString("color:%1; background:%2; border-radius:4px; padding:2px 6px;").arg(foreground, background));
    return badge;
}

QWidget *permissionGuide() {
    auto *guide = new QWidget;
    auto *layout = new QVBoxLayout(guide);
    layout->setContentsMargins(0, 0, 0, 0);
    auto *toggle = new QToolButton;
    toggle->setObjectName("mcpPermissionGuide");
    toggle->setText("权限说明");
    toggle->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
    toggle->setIconSize(QSize(13, 13));
    toggle->setIcon(quickActionIcon(Icon::Next, false));
    toggle->setCheckable(true);
    toggle->setAutoRaise(true);
    layout->addWidget(toggle, 0, Qt::AlignLeft);
    auto *details = new QWidget;
    details->setObjectName("mcpPermissionMatrix");
    auto *content = new QVBoxLayout(details);
    content->setContentsMargins(0, 2, 0, 0);
    content->addWidget(helpLabel("工具需要在「工具能力」开启。能否执行还取决于目标库的生效权限和调用方式。"));
    auto *matrix = new QFrame;
    matrix->setObjectName("preferenceGroup");
    auto *grid = new QGridLayout(matrix);
    grid->setContentsMargins(10, 7, 10, 7);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(6);
    grid->setColumnStretch(0, 1);
    grid->addWidget(heading("操作"), 0, 0);
    const AgentPermission levels[]{AgentPermission::ReadOnly, AgentPermission::DataWrite, AgentPermission::FullAccess};
    for (int i = 0; i < 3; ++i)
        grid->addWidget(heading(permissionLabel(levels[i])), 0, i + 1, Qt::AlignCenter);
    const std::pair<const char *, AgentPermission> operations[]{
        {"查询与读取", AgentPermission::ReadOnly},
        {"范围可控的数据变更", AgentPermission::DataWrite},
        {"全量变更和清空数据", AgentPermission::FullAccess},
        {"受支持的 DDL 和库级管理命令", AgentPermission::FullAccess},
        {"添加、复制连接（全局权限）", AgentPermission::DataWrite},
        {"删除保存的连接（全局权限）", AgentPermission::FullAccess},
    };
    int row = 1;
    for (const auto &[name, minimum] : operations) {
        auto *line = new QFrame;
        line->setFixedHeight(1);
        line->setStyleSheet("background:#e1e9f0; border:0;");
        grid->addWidget(line, row++, 0, 1, 4);
        auto *operation = label(name);
        operation->setMinimumHeight(20);
        grid->addWidget(operation, row, 0);
        for (int i = 0; i < 3; ++i) {
            const bool allowed = levels[i] >= minimum;
            auto *value = label();
            value->setPixmap(quickActionIcon(allowed ? Icon::Check : Icon::Close, false,
                QColor(allowed ? "#177a63" : "#7b8c9c")).pixmap(14));
            value->setAccessibleName(QString("%1 · %2 · %3").arg(name, permissionLabel(levels[i]),
                                                                  allowed ? "允许" : "禁止"));
            value->setToolTip(allowed ? "允许" : "禁止");
            grid->addWidget(value, row, i + 1, Qt::AlignCenter);
        }
        ++row;
    }
    content->addWidget(matrix);
    content->addWidget(helpLabel("连接和数据库可单独授权。驱动能力、账号权限、只读保护和生产保护仍生效。"));
    details->hide();
    layout->addWidget(details);
    QObject::connect(toggle, &QToolButton::toggled, details, [toggle, details](bool expanded) {
        details->setVisible(expanded);
        toggle->setIcon(expanded ? QIcon(":/action-icons/chevron-down.png") : quickActionIcon(Icon::Next, false));
    });
    return guide;
}

class PermissionScrollArea final : public QScrollArea {
public:
    PermissionScrollArea(QWidget *content, QWidget *position, QWidget *filters)
        : position_(position), filters_(filters) {
        setObjectName("preferenceScroll");
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setWidgetResizable(true);
        setWidget(content);
        filters_->setParent(viewport());
        filters_->show();
        filters_->raise();
        position_->installEventFilter(this);
        filters_->installEventFilter(this);
        placeFilters();
    }

    void revealConnection(QWidget *row) {
        ensureWidgetVisible(row);
        const auto rowTop = row->mapTo(viewport(), QPoint()).y();
        if (filters_->y() == 0 && rowTop < filters_->height()) {
            auto *bar = verticalScrollBar();
            bar->setValue(bar->value() + rowTop - filters_->height() - 4);
        }
    }

protected:
    void scrollContentsBy(int dx, int dy) override {
        QScrollArea::scrollContentsBy(dx, dy);
        placeFilters();
    }

    void resizeEvent(QResizeEvent *event) override {
        QScrollArea::resizeEvent(event);
        placeFilters();
    }

    bool eventFilter(QObject *watched, QEvent *event) override {
        if ((watched == position_ && (event->type() == QEvent::Move || event->type() == QEvent::Resize)) ||
            (watched == filters_ && event->type() == QEvent::LayoutRequest))
            placeFilters();
        return QScrollArea::eventFilter(watched, event);
    }

private:
    void placeFilters() {
        if (filters_->parentWidget() != viewport() || !viewport()->isAncestorOf(position_))
            return;
        const int height = filters_->sizeHint().height();
        if (position_->minimumHeight() != height)
            position_->setFixedHeight(height);
        const auto slot = position_->mapTo(viewport(), QPoint());
        filters_->setGeometry(slot.x(), qMax(0, slot.y()), position_->width(), height);
    }

    QWidget *position_, *filters_;
};

QString toolDescription(const QString &name, const QString &fallback) {
    static const QHash<QString, QString> descriptions{
        {"quesail_connections", "列出已授权的连接"}, {"quesail_objects", "浏览表和视图"},
        {"quesail_schemas", "查询系统目录中的模式名称和当前数据库"},
        {"quesail_context", "读取用于模型上下文的表结构"}, {"quesail_describe", "查看字段、注释和主键"},
        {"quesail_table_objects", "通过 Quesail 目录读取表的索引、触发器和约束"},
        {"quesail_query", "执行受限只读查询"}, {"quesail_sample", "读取指定列的少量示例数据"},
        {"quesail_select", "按条件筛选、排序或聚合"}, {"quesail_open_session", "建立固定的只读快照"},
        {"quesail_close_session", "释放只读快照"}, {"quesail_redis_scan", "分页查找 Redis 键"},
        {"quesail_redis_read", "查看键值、类型和过期时间"}, {"quesail_mongo_collections", "列出授权库的集合"},
        {"quesail_mongo_find", "筛选文档并读取指定字段"}, {"quesail_propose_sql", "提交 SQL 供桌面审核"},
        {"quesail_redis_write", "按精确键写入或删除，完全访问可清理逻辑库"},
        {"quesail_mongo_write", "按 _id 写入或删除，完全访问可管理集合"},
        {"quesail_add_connection", "添加本地连接配置"}, {"quesail_duplicate_connection", "复制本地连接配置"},
        {"quesail_delete_connection", "删除本地连接配置"},
        {"quesail_review_status", "查看审核状态"}, {"quesail_open_object", "在桌面打开对象结构"},
        {"quesail_open_sql_draft", "在桌面打开 SQL 草稿"},
    };
    return descriptions.value(name, fallback);
}

bool editAgentDatabaseScopes(QWidget *parent, const QString &initial, AgentPermission maximum, QJsonObject &scopes,
                             const QString &target, bool redis, bool defaultAll);

QJsonObject loadMcpSettingsPolicy(const QString &workspace) {
    auto policy = loadAgentPolicy(workspace);
    if (policy.isEmpty())
        setAgentDefaultAllDatabases(policy, true);
    return policy;
}

class McpSettings final : public QWidget {
public:
    McpSettings(AgentMcpRuntime &runtime, const QVector<ConnectionProfile> &profiles,
                const QString &connection, const QString &database, QWidget *parent)
        : QWidget(parent), runtime_(runtime), workspace_(localStorePath(runtime.directory())) {
        setObjectName("mcpPreferences");
        setProperty("preferenceTitle", "MCP 服务与权限");
        setProperty("preferenceDetail", "stdio HTTP Codex Claude Cursor VS Code 工具能力 调用历史 查询超时");
        try {
            preferences_ = loadAgentPreferences(workspace_);
            policy_ = loadMcpSettingsPolicy(workspace_);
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
        tabs_ = new QTabWidget;
        auto *tabs = tabs_;
        tabs->setObjectName("mcpSettingsTabs");
        tabs->setDocumentMode(true);
        layout->addWidget(tabs, 1);
        tabs->addTab(buildTransport(), quickActionIcon(Icon::Plug, false), "接入方式");
        tabs->addTab(buildTools(profiles), quickActionIcon(Icon::Settings, false), "工具能力");
        auto *permissions = buildPermissions(profiles);
        tabs->addTab(permissions, quickActionIcon(Icon::Protection, false), "连接授权");
        feedback_ = label(available_ ? QString{} : QStringLiteral("无法读取 MCP 设置，请检查工作区。"));
        feedback_->setObjectName("mcpSettingsFeedback");
        layout->addWidget(feedback_);
        tabs->setEnabled(available_);
        locateAuthorization(connection, database);
    }

    bool matches(const QVector<ConnectionProfile> &profiles, bool checkStore) const {
        if (!available_ || optionsChanged_ || grantsChanged_ || profiles.size() != grants_.size())
            return false;
        for (int i = 0; i < profiles.size(); ++i) {
            const auto &previous = grants_[i].profile;
            const auto &next = profiles[i];
            if (previous.id != next.id || previous.name != next.name || previous.driver != next.driver ||
                previous.database != next.database || agentProfileIdentity(previous) != agentProfileIdentity(next) ||
                agentSupportsSchema(previous) != agentSupportsSchema(next) ||
                agentSupportsDataWrite(previous) != agentSupportsDataWrite(next))
                return false;
        }
        if (!checkStore)
            return true;
        try {
            const auto current = loadAgentPreferences(workspace_);
            return current.audit == preferences_.audit && current.auditLimit == preferences_.auditLimit &&
                current.desktopControls == preferences_.desktopControls && current.disabledTools == preferences_.disabledTools &&
                current.queryTimeoutSeconds == preferences_.queryTimeoutSeconds &&
                current.queryStatementLimit == preferences_.queryStatementLimit && loadMcpSettingsPolicy(workspace_) == policy_;
        } catch (const std::exception &) {
            return false;
        }
    }

    void locateAuthorization(const QString &connection, const QString &database) {
        refreshSqlLimits();
        connection_ = connection;
        database_ = database;
        const auto row = std::find_if(grants_.begin(), grants_.end(), [&](const auto &row) {
            return !connection.isEmpty() && row.profile.id == connection;
        });
        auto *selected = row == grants_.end() ? nullptr : row->panel;
        if (highlighted_ != selected) {
            if (highlighted_) setHighlighted(highlighted_, false);
            highlighted_ = selected;
            if (highlighted_) setHighlighted(highlighted_, true);
        }
        target_->setVisible(!connection.isEmpty());
        target_->setToolTip(database);
        if (connection.isEmpty()) {
            tabs_->setCurrentIndex(0);
            return;
        }
        tabs_->setCurrentIndex(2);
        permissionSearch_->clear();
        onlyAllowed_->setChecked(false);
        if (row == grants_.end()) {
            target_->setText("本次请求的连接已不在列表中。请回到对话重新选择目标。");
            return;
        }
        const auto databaseName = isFileDatabase(row->profile.driver) ? QFileInfo(database).fileName() : database;
        const auto name = databaseName.isEmpty() ? row->profile.name : row->profile.name + " / " + databaseName;
        target_->setText(QString("本次请求的目标：%1").arg(name));
        QTimer::singleShot(0, permissionScroll_, [this, index = int(row - grants_.begin())] {
            const auto &row = grants_[index];
            permissionScroll_->revealConnection(row.panel);
            const auto permission = agentPermission(policy_, row.profile);
            if (!row.scope->isHidden() && row.scope->isEnabled() && permission >= AgentPermission::DataWrite &&
                !database_.isEmpty() && (agentDatabasePermission(policy_, row.profile, database_) < permission || !row.scopes.isEmpty()))
                row.scope->setFocus(Qt::OtherFocusReason);
            else
                row.permission->setFocus(Qt::OtherFocusReason);
        });
    }

    bool save() {
        if (!available_) return true;
        try {
            if (optionsChanged_) {
                auto updated = preferences_;
                updated.audit = audit_->isChecked();
                updated.auditLimit = auditLimit_->value();
                updated.desktopControls = desktop_->isChecked();
                updated.queryTimeoutSeconds = timeout_->value();
                updated.queryStatementLimit = queryStatements_->value();
                updated.disabledTools = draftDisabledTools_;
                saveAgentPreferences(workspace_, updated);
                preferences_ = std::move(updated);
                optionsChanged_ = false;
                refreshSqlLimits();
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
    void refreshSqlLimits() {
        if (!sqlLimits_ || !available_) return;
        try {
            const auto application = loadApplicationSettings(workspace_);
            const auto ai = loadAiAssistantPreferences(workspace_);
            sqlLimits_->setText(QStringLiteral(
                "每批语句上限  普通查询页 %1 条，AI 自动执行和常规 SQL 审核 %2 条 / %3 字节，"
                "MCP 只读查询 %4 条，SQL 文件每个 %5 条。")
                .arg(application.queryStatementLimit).arg(ai.sqlStatementLimit).arg(ai.sqlByteLimit)
                .arg(preferences_.queryStatementLimit).arg(application.sqlFileStatementLimit));
        } catch (const std::exception &) {
            sqlLimits_->clear();
        }
    }

    static void setHighlighted(QWidget *widget, bool on) {
        widget->setProperty("authorizationTarget", on);
        widget->style()->unpolish(widget);
        widget->style()->polish(widget);
        widget->update();
    }

    QTabWidget *tabs_ = nullptr;
    PermissionScrollArea *permissionScroll_ = nullptr;
    TextInput *permissionSearch_ = nullptr;
    CheckBox *onlyAllowed_ = nullptr;
    QLabel *target_ = nullptr;
    QWidget *highlighted_ = nullptr;
    QString connection_, database_;
    AgentMcpRuntime &runtime_;
    QString workspace_;
    AgentPreferences preferences_;
    QJsonObject policy_;
    QLabel *feedback_ = nullptr, *sqlLimits_ = nullptr;
    CheckBox *audit_ = nullptr, *desktop_ = nullptr;
    NumberInput *timeout_ = nullptr, *auditLimit_ = nullptr, *queryStatements_ = nullptr;
    QStringList draftDisabledTools_;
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
        queryStatements_ = new NumberInput;
        queryStatements_->setObjectName("mcpQueryStatementLimit");
        queryStatements_->setRange(1, maxAgentReadStatements);
        queryStatements_->setValue(preferences_.queryStatementLimit);
        queryStatements_->setSuffix(" 条");
        form->addRow("每次只读查询最多执行", queryStatements_,
            "用于 quesail_query。批次共用一次查询超时，每条语句分别校验权限。");
        connect(queryStatements_, qOverload<int>(&QSpinBox::valueChanged), this, [this] { optionsChanged_ = true; });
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

    struct CapabilityTool {
        QString id, description, clientDescription;
        QJsonObject schema;
    };

    void setToolEnabled(const QString &id, bool enabled) {
        if (enabled == !draftDisabledTools_.contains(id)) return;
        if (enabled) draftDisabledTools_.removeAll(id);
        else draftDisabledTools_.append(id);
        optionsChanged_ = true;
    }

    static QWidget *buildToolParameters(const QJsonObject &schema) {
        const auto properties = schema.value("properties").toObject();
        if (properties.isEmpty())
            return helpLabel("此工具无需参数。");
        const auto required = schema.value("required").toArray();
        auto *grid = new QWidget;
        auto *layout = new QGridLayout(grid);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setHorizontalSpacing(12);
        layout->setVerticalSpacing(6);
        layout->setColumnStretch(3, 1);
        const QStringList headers{"参数", "类型", "必填", "说明与限制"};
        for (int column = 0; column < headers.size(); ++column)
            layout->addWidget(heading(headers.at(column)), 0, column, Qt::AlignTop);
        const auto mono = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        int row = 1;
        for (auto param = properties.begin(); param != properties.end(); ++param, ++row) {
            const auto field = param.value().toObject();
            const auto type = field.value("type");
            QStringList types;
            if (type.isString()) types << type.toString();
            for (const auto &choice : type.toArray()) types << choice.toString();
            const auto item = field.value("items").toObject().value("type").toString();
            if (!item.isEmpty()) types << QString("元素 %1").arg(item);
            QStringList details;
            const auto description = field.value("description").toString();
            if (!description.isEmpty()) details << description;
            const auto formatNumber = [](const QJsonValue &value) {
                return value.isDouble() ? QString::number(value.toDouble(), 'g', 12) :
                    value.isBool() ? (value.toBool() ? QStringLiteral("true") : QStringLiteral("false")) : value.toString();
            };
            const std::pair<const char *, const char *> limits[]{
                {"default", "默认"}, {"minimum", "最小"}, {"maximum", "最大"},
                {"maxLength", "最多字符"}, {"minItems", "最少项数"}, {"maxItems", "最多项数"}
            };
            for (const auto &[key, caption] : limits)
                if (field.contains(key)) details << QString("%1 %2").arg(caption, formatNumber(field.value(key)));
            QStringList choices;
            for (const auto &choice : field.value("enum").toArray()) choices << formatNumber(choice);
            if (!choices.isEmpty()) details << QString("可选值 %1").arg(choices.join("、"));
            auto *name = label(param.key());
            name->setFont(mono);
            layout->addWidget(name, row, 0, Qt::AlignTop);
            layout->addWidget(helpLabel(types.join(" / ")), row, 1, Qt::AlignTop);
            layout->addWidget(label(required.contains(param.key()) ? "是" : "否"), row, 2, Qt::AlignTop);
            layout->addWidget(helpLabel(details.join(" · ")), row, 3);
        }
        return grid;
    }

    QWidget *buildToolCoverage(const QVector<CapabilityTool> &tools, const QVector<ConnectionProfile> &profiles) {
        auto *page = new QWidget;
        auto *layout = new QVBoxLayout(page);
        layout->setContentsMargins(4, 8, 4, 4);
        auto *filters = new QHBoxLayout;
        auto *search = new TextInput;
        search->setObjectName("mcpCoverageSearch");
        search->setPlaceholderText("搜索数据库类型");
        search->setClearButtonEnabled(true);
        search->addAction(quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
        filters->addWidget(search, 1);
        auto *tool = new Select;
        tool->setObjectName("mcpCoverageTool");
        tool->setAccessibleName("覆盖范围工具筛选");
        tool->addItem("全部数据库工具", QString{});
        for (const auto &entry : tools)
            if (driverScopedTool(entry.id)) tool->addItem(entry.description, entry.id);
        filters->addWidget(tool);
        auto *savedOnly = new CheckBox("有已保存连接");
        savedOnly->setObjectName("mcpCoverageSavedOnly");
        filters->addWidget(savedOnly);
        layout->addLayout(filters);
        const bool hasDrivers = tool->count() > 1;
        if (!hasDrivers) {
            search->hide();
            tool->hide();
            savedOnly->hide();
            layout->addWidget(label("本工具集作用于工作区保存的连接配置，使用全局授权。"));
            layout->addStretch();
            return page;
        }
        layout->addWidget(helpLabel("有连接的类型会高亮。展开可查看各工具的支持情况，实际权限见「连接授权」。"));
        auto *drivers = new QTreeWidget;
        drivers->setObjectName("mcpCoverageList");
        drivers->setHeaderLabels({"数据库类型", "驱动支持", "已保存连接"});
        drivers->setAlternatingRowColors(true);
        drivers->header()->setStretchLastSection(false);
        drivers->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        drivers->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        drivers->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
        layout->addWidget(drivers, 1);
        auto *empty = helpLabel("没有符合条件的数据库类型。");
        layout->addWidget(empty);
        const auto registry = driverRegistry();
        QMap<DatabaseKind, int> savedCounts;
        for (const auto &profile : profiles)
            ++savedCounts[profile.driver];
        const auto refresh = [=] {
            drivers->clear();
            const auto query = search->text().trimmed();
            const auto selected = tool->currentData().toString();
            for (const auto &[category, caption] : connectionCategories) {
                QTreeWidgetItem *group = nullptr;
                int count = 0;
                for (const auto &driver : registry) {
                    const auto key = databaseKindKey(driver.id);
                    const int saved = savedCounts.value(driver.id);
                    if (connectionCategory(driver.id) != category || (savedOnly->isChecked() && !saved) ||
                        (!driver.name.contains(query, Qt::CaseInsensitive) &&
                         !key.contains(query, Qt::CaseInsensitive) &&
                         !QString::fromUtf8(caption).contains(query, Qt::CaseInsensitive)))
                        continue;
                    ConnectionProfile probe;
                    probe.driver = driver.id;
                    QStringList supported, unavailable;
                    for (const auto &entry : tools) {
                        if (!driverScopedTool(entry.id) || (!selected.isEmpty() && selected != entry.id))
                            continue;
                        (supportsCapabilityTool(probe, entry.id) ? supported : unavailable).append(entry.description);
                    }
                    if (supported.isEmpty())
                        continue;
                    if (!group) {
                        group = new QTreeWidgetItem(drivers, {QString::fromUtf8(caption)});
                        auto font = group->font(0);
                        font.setBold(true);
                        group->setFont(0, font);
                    }
                    ++count;
                    const auto ratio = QString("%1/%2").arg(supported.size()).arg(supported.size() + unavailable.size());
                    auto *row = new QTreeWidgetItem(group, {driver.name,
                        (unavailable.isEmpty() ? QStringLiteral("完整 ") : QStringLiteral("部分 ")) + ratio,
                        saved ? QString::number(saved) : QStringLiteral("—")});
                    row->setData(0, Qt::UserRole, key);
                    row->setIcon(0, databaseIcon(driver.id));
                    row->setTextAlignment(1, Qt::AlignCenter);
                    row->setTextAlignment(2, Qt::AlignCenter);
                    if (saved) {
                        row->setBackground(0, QBrush(QColor("#e1f0fa")));
                        row->setForeground(2, QBrush(QColor("#235f82")));
                    }
                    if (!unavailable.isEmpty())
                        row->setForeground(1, QBrush(QColor("#87551a")));
                    for (const auto &name : supported)
                        new QTreeWidgetItem(row, {name, "支持"});
                    for (const auto &name : unavailable)
                        new QTreeWidgetItem(row, {name, "不支持"});
                }
                if (group) {
                    group->setText(0, QString("%1  %2").arg(caption).arg(count));
                    group->setExpanded(true);
                }
            }
            empty->setVisible(drivers->topLevelItemCount() == 0);
        };
        connect(search, &QLineEdit::textChanged, page, refresh);
        connect(tool, qOverload<int>(&QComboBox::currentIndexChanged), page, refresh);
        connect(savedOnly, &QCheckBox::toggled, page, refresh);
        refresh();
        return page;
    }

    void showToolSet(const ToolSetInfo &set, QVector<CapabilityTool> tools,
                     const QVector<ConnectionProfile> &profiles) {
        const auto ai = loadAiAssistantPreferences(workspace_);
        const auto catalog = toolCatalog(workspace_, preferences_.queryStatementLimit);
        for (auto &tool : tools) {
            if (tool.id != "quesail_query" && tool.id != "quesail_propose_sql") continue;
            const auto definition = std::find_if(catalog.cbegin(), catalog.cend(), [&tool](const auto &entry) {
                return entry.toObject().value("name") == tool.id;
            });
            if (definition == catalog.cend()) continue;
            tool.clientDescription = definition->toObject().value("description").toString();
            tool.schema = definition->toObject().value("inputSchema").toObject();
        }
        Dialog dialog(this);
        dialog.setWindowTitle(QString("MCP 工具集 · %1").arg(set.title));
        dialog.setObjectName("mcpToolSetDetails");
        dialog.resize(710, 560);
        auto *layout = new QVBoxLayout(&dialog);
        layout->addWidget(heading(set.title));
        layout->addWidget(helpLabel(set.requirement));
        auto *tabs = new QTabWidget;
        tabs->setDocumentMode(true);
        layout->addWidget(tabs, 1);
        auto *toolPage = new QWidget;
        toolPage->setObjectName("settingsPage");
        auto *rows = new QVBoxLayout(toolPage);
        rows->setContentsMargins(6, 7, 8, 7);
        auto *feedback = helpLabel();
        auto *apply = action("应用本工具集", Icon::Check);
        apply->setObjectName("mcpApplyToolSet");
        const auto updateApply = [this, tools, apply, feedback] {
            const bool changed = std::any_of(tools.cbegin(), tools.cend(), [this](const auto &tool) {
                return draftDisabledTools_.contains(tool.id) != preferences_.disabledTools.contains(tool.id);
            });
            apply->setEnabled(changed);
            feedback->setText(changed ? "本工具集有待保存修改。" : "本工具集已应用。");
        };
        for (const auto &tool : tools) {
            auto *row = new QFrame;
            row->setObjectName("preferenceGroup");
            auto *body = new QGridLayout(row);
            body->setContentsMargins(10, 7, 10, 7);
            body->setColumnStretch(0, 1);
            auto *disclose = new QToolButton;
            disclose->setObjectName("mcpToolDisclosure");
            disclose->setProperty("toolId", tool.id);
            disclose->setText(tool.description);
            disclose->setCheckable(true);
            disclose->setAutoRaise(true);
            disclose->setToolButtonStyle(Qt::ToolButtonTextBesideIcon);
            disclose->setIconSize(QSize(13, 13));
            const auto collapsed = quickActionIcon(Icon::Next, false);
            const QIcon expanded(":/action-icons/chevron-down.png");
            disclose->setIcon(collapsed);
            body->addWidget(disclose, 0, 0, Qt::AlignLeft);
            auto *switcher = new PreferenceSwitch(tool.description);
            switcher->setObjectName("mcpIndividualTool");
            switcher->setProperty("toolId", tool.id);
            switcher->setChecked(!draftDisabledTools_.contains(tool.id));
            body->addWidget(switcher, 0, 1, 2, 1, Qt::AlignVCenter);
            auto *identity = helpLabel(tool.id);
            identity->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            body->addWidget(identity, 1, 0);
            auto *detail = new QWidget;
            detail->setObjectName("mcpToolDetails");
            auto *details = new QVBoxLayout(detail);
            details->setContentsMargins(12, 8, 0, 1);
            details->addWidget(label(QString("权限 %1").arg(capabilityPermission(tool.id))));
            if (!tool.clientDescription.isEmpty())
                details->addWidget(helpLabel(tool.clientDescription));
            if (const auto limit = sqlCapabilityLimit(tool.id, preferences_.queryStatementLimit, ai); !limit.isEmpty())
                details->addWidget(label(limit));
            if (tool.id == "quesail_propose_sql") {
                details->addWidget(heading("支持的 SQL 语句"));
                details->addWidget(helpLabel("「数据读写」支持插入、带有效筛选的更新和删除。「完全访问」还支持受支持的表、视图、索引等结构变更。"));
                details->addWidget(helpLabel(postgresReviewDdlCoverage()));
            }
            details->addWidget(heading("调用参数"));
            details->addWidget(buildToolParameters(tool.schema));
            detail->hide();
            body->addWidget(detail, 2, 0, 1, 2);
            connect(disclose, &QToolButton::toggled, detail, [disclose, detail, collapsed, expanded](bool open) {
                disclose->setIcon(open ? expanded : collapsed);
                detail->setVisible(open);
            });
            connect(switcher, &QCheckBox::toggled, &dialog, [this, id = tool.id, updateApply](bool enabled) {
                setToolEnabled(id, enabled);
                updateApply();
            });
            rows->addWidget(row);
        }
        rows->addStretch();
        tabs->addTab(preferenceScroll(toolPage), "工具");
        tabs->addTab(buildToolCoverage(tools, profiles), "覆盖范围");
        auto *footer = new QHBoxLayout;
        footer->addWidget(feedback, 1);
        auto *close = new PushButton("完成");
        footer->addWidget(close);
        footer->addWidget(apply);
        connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
        connect(apply, &QPushButton::clicked, &dialog, [this, tools, updateApply, feedback] {
            try {
                auto current = loadAgentPreferences(workspace_);
                for (const auto &tool : tools) {
                    current.disabledTools.removeAll(tool.id);
                    if (draftDisabledTools_.contains(tool.id))
                        current.disabledTools.append(tool.id);
                }
                saveAgentPreferences(workspace_, current);
                preferences_.disabledTools = current.disabledTools;
                updateApply();
            } catch (const std::exception &) {
                feedback->setText("无法应用本工具集，请检查工作区写入权限。");
            }
        });
        layout->addLayout(footer);
        updateApply();
        dialog.exec();
    }

    QWidget *buildTools(const QVector<ConnectionProfile> &profiles) {
        draftDisabledTools_ = preferences_.disabledTools;
        auto *page = new QWidget;
        page->setObjectName("settingsPage");
        auto *layout = new QVBoxLayout(page);
        layout->setContentsMargins(2, 12, 3, 0);
        layout->setSpacing(8);
        auto *filters = new QHBoxLayout;
        auto *search = new TextInput;
        search->setObjectName("mcpCapabilitySearch");
        search->setPlaceholderText("搜索分类、工具集或工具");
        search->setClearButtonEnabled(true);
        search->addAction(quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
        auto *enabled = new CheckBox("仅显示已开启");
        enabled->setObjectName("mcpEnabledOnly");
        filters->addWidget(search, 1);
        filters->addWidget(enabled);
        layout->addLayout(filters);

        auto *body = new QHBoxLayout;
        auto *categories = new QListWidget;
        categories->setObjectName("mcpCapabilityCategories");
        categories->setAccessibleName("MCP 工具分类");
        categories->setFixedWidth(126);
        categories->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        categories->setStyleSheet(
            "QListWidget { background:#f2f6fa; border:1px solid #dbe5ed; border-radius:7px; padding:3px; }"
            "QListWidget::item { padding:7px 5px; border-radius:4px; }"
            "QListWidget::item:selected { color:#194c7c; background:#d8eafb; }"
            "QListWidget::item:hover:!selected { background:#e8f0f7; }");
        body->addWidget(categories);
        auto *list = new QWidget;
        list->setObjectName("settingsPage");
        auto *cards = new QVBoxLayout(list);
        cards->setContentsMargins(1, 0, 6, 0);
        cards->setSpacing(7);
        auto *scroll = preferenceScroll(list);
        auto *actions = new QWidget;
        auto *actionRow = new QHBoxLayout(actions);
        actionRow->setContentsMargins(1, 0, 6, 0);
        auto *categoryTitle = heading({});
        auto *enableCategory = action("启用本分类", Icon::Check);
        auto *disableCategory = action("停用本分类", Icon::Stop);
        enableCategory->setObjectName("mcpEnableCategory");
        disableCategory->setObjectName("mcpDisableCategory");
        actionRow->addWidget(categoryTitle, 1);
        actionRow->addWidget(enableCategory);
        actionRow->addWidget(disableCategory);
        layout->addLayout(body, 1);
        auto *summary = helpLabel();
        layout->addWidget(summary);
        auto *sqlLimits = sqlLimits_ = helpLabel();
        sqlLimits->setObjectName("mcpSqlLimits");
        layout->addWidget(sqlLimits);

        auto *advanced = new QWidget;
        auto *form = new PreferenceForm(advanced);
        audit_ = new PreferenceSwitch("记录工具调用");
        audit_->setChecked(preferences_.audit);
        auditLimit_ = new NumberInput;
        auditLimit_->setRange(10, 500);
        auditLimit_->setValue(preferences_.auditLimit);
        desktop_ = new PreferenceSwitch("允许打开桌面对象、SQL 草稿和管理本地连接");
        desktop_->setChecked(preferences_.desktopControls);
        form->addRow(audit_, "保留调用时间、客户端、工具、连接、耗时和状态。");
        form->addRow("最多保留记录", auditLimit_);
        form->addRow(desktop_, "桌面联动和连接管理工具使用此开关。");
        auto *stack = new QStackedWidget;
        auto *overview = new QWidget;
        auto *overviewLayout = new QVBoxLayout(overview);
        overviewLayout->setContentsMargins(0, 0, 0, 0);
        overviewLayout->addWidget(actions);
        overviewLayout->addWidget(scroll, 1);
        stack->addWidget(overview);
        stack->addWidget(preferenceScroll(advanced));
        body->addWidget(stack, 1);
        connect(audit_, &QCheckBox::toggled, page, [this](bool on) { optionsChanged_ = true; auditLimit_->setEnabled(on); });
        connect(desktop_, &QCheckBox::toggled, page, [this] { optionsChanged_ = true; });
        connect(auditLimit_, qOverload<int>(&QSpinBox::valueChanged), page, [this] { optionsChanged_ = true; });
        auditLimit_->setEnabled(audit_->isChecked());

        QMap<ToolSet, QVector<CapabilityTool>> catalog;
        for (const auto &entry : toolCatalog(workspace_, preferences_.queryStatementLimit)) {
            const auto tool = entry.toObject();
            const auto name = tool.value("name").toString();
            const auto description = tool.value("description").toString();
            catalog[toolGroup(name)].append({name, toolDescription(name, description), description,
                                             tool.value("inputSchema").toObject()});
        }
        struct Card {
            QVector<CapabilityTool> tools;
            QString keywords;
            QFrame *frame;
            QLabel *count;
            PreferenceSwitch *toggle;
            QPushButton *details;
            int category, complete, partial;
        };
        QVector<Card> entries;
        categories->addItem(new QListWidgetItem(quickActionIcon(Icon::Outline, false), "全部工具集"));
        categories->addItem(new QListWidgetItem(quickActionIcon(Icon::Database, false), "数据库"));
        categories->addItem(new QListWidgetItem(quickActionIcon(Icon::Key, false), "文档与缓存"));
        categories->addItem(new QListWidgetItem(quickActionIcon(Icon::Open, false), "桌面工作区"));
        for (const auto &set : toolSets) {
            const auto tools = catalog.value(set.id);
            if (tools.isEmpty()) continue;
            const int category = capabilityCategory(set.id);
            int complete = 0, partial = 0;
            for (const auto &profile : profiles) {
                int supported = 0, scoped = 0;
                for (const auto &tool : tools) {
                    if (!driverScopedTool(tool.id)) continue;
                    ++scoped;
                    supported += supportsCapabilityTool(profile, tool.id);
                }
                complete += supported && supported == scoped;
                partial += supported && supported < scoped;
            }
            auto *card = new QFrame;
            card->setObjectName("preferenceGroup");
            card->setProperty("toolSet", set.title);
            auto *cardLayout = new QGridLayout(card);
            cardLayout->setContentsMargins(11, 8, 11, 8);
            cardLayout->setColumnStretch(0, 1);
            auto *title = new QHBoxLayout;
            auto *symbol = new QLabel;
            symbol->setPixmap(quickActionIcon(set.icon, false).pixmap(17));
            title->addWidget(symbol);
            title->addWidget(heading(set.title));
            if (set.id != ToolSet::Connections)
                title->addWidget(accessBadge("读", "#245771", "#e4eff7"));
            if (set.access >= AgentPermission::DataWrite)
                title->addWidget(accessBadge(set.id == ToolSet::Review ? "审核" : "写", "#755116", "#f8eed9"));
            if (set.highRisk)
                title->addWidget(accessBadge("高权限", "#8a3944", "#fae9eb"));
            title->addStretch();
            cardLayout->addLayout(title, 0, 0);
            auto *count = helpLabel();
            count->setObjectName("mcpCapabilityCount");
            cardLayout->addWidget(helpLabel(set.description), 1, 0, 1, 2);
            auto *toggle = new PreferenceSwitch(QString("切换%1工具集").arg(set.title));
            toggle->setObjectName("mcpToolSetToggle");
            cardLayout->addWidget(toggle, 0, 1, Qt::AlignRight);
            auto *details = action("工具与覆盖范围", Icon::Info);
            details->setObjectName("mcpCapabilityDetails");
            cardLayout->addWidget(details, 2, 1);
            cardLayout->addWidget(count, 2, 0);
            cards->addWidget(card);

            QStringList keywords{set.title, set.description, categories->item(category)->text()};
            for (const auto &tool : tools) keywords << tool.id << tool.description;
            if (set.id == ToolSet::Review) keywords << postgresReviewDdlCoverage();
            entries.append({tools, keywords.join(' '), card, count, toggle, details, category, complete, partial});
            connect(details, &QPushButton::clicked, page,
                    [this, set, tools, profiles] { showToolSet(set, tools, profiles); });
        }
        const int advancedRow = categories->count();
        categories->addItem(new QListWidgetItem(quickActionIcon(Icon::Settings, false), "调用设置"));
        auto *empty = helpLabel("没有符合条件的工具集。");
        cards->addWidget(empty);
        cards->addStretch();

        const auto refresh = [this, entries, enabled, search, categories, stack, advancedRow, empty, summary, sqlLimits,
                              actions, categoryTitle, enableCategory, disableCategory] {
            const int row = categories->currentRow();
            const auto query = search->text().trimmed();
            const bool searching = !query.isEmpty();
            const bool filtering = searching || enabled->isChecked();
            const bool configuring = row == advancedRow && !filtering;
            stack->setCurrentIndex(configuring ? 1 : 0);
            int total = 0, active = 0, shown = 0;
            for (const auto &entry : entries) {
                const int on = int(std::count_if(entry.tools.cbegin(), entry.tools.cend(), [this](const auto &tool) {
                    return !draftDisabledTools_.contains(tool.id);
                }));
                if (row <= 0 || row == entry.category) {
                    total += entry.tools.size();
                    active += on;
                }
                const bool visible = (searching || row <= 0 || row == entry.category) &&
                    (!enabled->isChecked() || on > 0) &&
                    entry.keywords.contains(query, Qt::CaseInsensitive);
                entry.frame->setVisible(visible);
                shown += visible;
                const QSignalBlocker block(entry.toggle);
                entry.toggle->setChecked(on > 0);
                auto status = QString("已开启 %1 / %2").arg(on).arg(entry.tools.size());
                if (std::any_of(entry.tools.cbegin(), entry.tools.cend(), [](const auto &tool) { return driverScopedTool(tool.id); })) {
                    status += QString("   ·   %1 个连接完整支持").arg(entry.complete);
                    if (entry.partial) status += QString("   ·   %1 个部分支持").arg(entry.partial);
                }
                entry.count->setText(status);
            }
            const bool categorized = row > 0 && row < advancedRow && !filtering;
            actions->setVisible(categorized);
            if (categorized) categoryTitle->setText(categories->item(row)->text());
            enableCategory->setEnabled(active < total);
            disableCategory->setEnabled(active > 0);
            empty->setVisible(shown == 0);
            summary->setText(filtering ? QString("符合条件的工具集 %1 个。").arg(shown) :
                QString("已开启 %1 / %2 项工具。连接和数据库授权在「连接授权」中管理。").arg(active).arg(total));
            summary->setVisible(!configuring);
            sqlLimits->setVisible(!configuring && (row <= 0 || row == 1 || searching));
        };
        const auto toggleCategory = [this, entries, categories, refresh](bool on) {
            for (const auto &entry : entries)
                if (entry.category == categories->currentRow())
                    for (const auto &tool : entry.tools) setToolEnabled(tool.id, on);
            refresh();
        };
        connect(enableCategory, &QPushButton::clicked, page, [toggleCategory] { toggleCategory(true); });
        connect(disableCategory, &QPushButton::clicked, page, [toggleCategory] { toggleCategory(false); });
        for (const auto &entry : entries) {
            connect(entry.toggle, &QCheckBox::toggled, page, [this, tools = entry.tools, refresh](bool on) {
                for (const auto &tool : tools) setToolEnabled(tool.id, on);
                refresh();
            });
            connect(entry.details, &QPushButton::clicked, page, refresh);
        }
        connect(categories, &QListWidget::currentRowChanged, page, [categories, search, enabled, scroll, refresh] {
            const QSignalBlocker blockSearch(search);
            const QSignalBlocker blockFilter(enabled);
            search->clear();
            enabled->setChecked(false);
            scroll->verticalScrollBar()->setValue(0);
            refresh();
        });
        connect(search, &QLineEdit::textChanged, page, refresh);
        connect(enabled, &QCheckBox::toggled, page, refresh);
        categories->setCurrentRow(0);
        return page;
    }

    QWidget *buildPermissions(const QVector<ConnectionProfile> &profiles) {
        auto *page = new QWidget;
        page->setObjectName("settingsPage");
        auto *layout = new QVBoxLayout(page);
        layout->setContentsMargins(2, 12, 3, 0);
        auto *defaults = new QFrame;
        defaults->setObjectName("preferenceGroup");
        auto *global = new QVBoxLayout(defaults);
        global->setContentsMargins(12, 8, 12, 8);
        global->addWidget(heading("MCP 全局默认权限"));
        global->addWidget(helpLabel("为继承全局设置的连接和数据库提供默认权限。"));
        auto *permissionRow = new QHBoxLayout;
        auto *defaultPermission = new QButtonGroup(defaults);
        defaultPermission->setObjectName("mcpDefaultPermission");
        for (const auto mode : {AgentPermission::Disabled, AgentPermission::ReadOnly, AgentPermission::DataWrite, AgentPermission::FullAccess}) {
            auto *choice = new PushButton(permissionLabel(mode));
            choice->setObjectName("mcpDefaultPermissionChoice");
            choice->setCheckable(true);
            choice->setChecked(mode == agentDefaultPermission(policy_));
            choice->setStyleSheet(
                "QPushButton { background:#fff; border:1px solid #d3e0eb; border-radius:6px; padding:6px 3px; }"
                "QPushButton:hover { background:#eef5fa; }"
                "QPushButton:checked { color:#194c7c; background:#dcecfb; border-color:#9ec3e1; font-weight:600; }"
                "QPushButton:focus { border-color:#4986b5; }");
            defaultPermission->addButton(choice, int(mode));
            permissionRow->addWidget(choice, 1);
        }
        global->addLayout(permissionRow);
        auto *description = helpLabel();
        global->addWidget(description);
        auto *databaseScopeRow = new QHBoxLayout;
        auto *databaseScope = new Select;
        databaseScope->setObjectName("mcpDefaultDatabaseScope");
        databaseScope->addItem("所有数据库", true);
        databaseScope->addItem("仅连接默认数据库", false);
        databaseScope->setCurrentIndex(agentDefaultAllDatabases(policy_) ? 0 : 1);
        auto *databaseScopeLabel = label("默认数据库范围");
        databaseScopeLabel->setBuddy(databaseScope);
        databaseScopeRow->addWidget(databaseScopeLabel);
        databaseScopeRow->addWidget(databaseScope);
        databaseScopeRow->addStretch();
        global->addLayout(databaseScopeRow);
        global->addWidget(helpLabel("支持切换数据库的连接默认使用此范围。已指定数据库的连接按各自的列表授权。"));
        global->addWidget(permissionGuide());
        layout->addWidget(defaults);
        target_ = label();
        target_->setObjectName("mcpAuthorizationTarget");
        target_->hide();
        layout->addWidget(target_);
        // Keep the filter's original space while the controls float above scrolling rows.
        auto *filterPosition = new QWidget;
        filterPosition->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        layout->addWidget(filterPosition);
        auto *filterBar = new QFrame;
        filterBar->setObjectName("mcpPermissionFilters");
        filterBar->setStyleSheet("QFrame#mcpPermissionFilters { background:#fbfcfe; }");
        auto *filters = new QHBoxLayout(filterBar);
        filters->setContentsMargins(0, 3, 0, 5);
        auto *search = new TextInput;
        permissionSearch_ = search;
        search->setObjectName("mcpConnectionAuthorizationSearch");
        search->setPlaceholderText("搜索连接、数据库或驱动");
        search->setClearButtonEnabled(true);
        search->addAction(quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
        auto *allowed = new CheckBox("仅显示已授权");
        onlyAllowed_ = allowed;
        allowed->setObjectName("mcpAuthorizedConnectionsOnly");
        filters->addWidget(search, 1);
        filters->addWidget(allowed);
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
            auto *scope = action("数据库范围", Icon::Filter);
            scope->setObjectName("mcpConnectionDatabaseScope");
            scope->setMinimumHeight(28);
            grid->addWidget(scope, 0, 2, Qt::AlignVCenter);
            scope->setVisible(agentSupportsDatabaseScopes(profile.driver));
            auto *permission = new Select;
            permission->setAccessibleName(profile.name + " · MCP 权限");
            permission->setObjectName("mcpConnectionPermission");
            permission->setMinimumWidth(105);
            addPermission(permission, AgentPermission::Inherit);
            addPermission(permission, AgentPermission::Disabled);
            if (agentSupportsSchema(profile)) addPermission(permission, AgentPermission::Schema);
            if (agentSupportsQuery(profile)) addPermission(permission, AgentPermission::ReadOnly);
            if (agentSupportsDataWrite(profile)) {
                addPermission(permission, AgentPermission::DataWrite);
                addPermission(permission, AgentPermission::FullAccess);
            }
            permission->setCurrentIndex(qMax(0, permission->findData(int(agentConnectionPermission(policy_, profile)))));
            permission->setEnabled(agentSupportsSchema(profile));
            grid->addWidget(permission, 0, 3);
            auto *effective = label();
            effective->setObjectName("mcpEffectivePermission");
            effective->setProperty("preferenceHelp", true);
            grid->addWidget(effective, 1, 1, 1, 3);
            auto *options = new QHBoxLayout;
            auto *review = new CheckBox("保留旧版单条写入审核", panel);
            review->setVisible(agentSupportsWriteReview(profile));
            review->setChecked(agentWriteReviewAllowed(policy_, profile));
            options->addWidget(review);
            auto *remote = new CheckBox("允许执行受限 SELECT", panel);
            remote->setVisible(agentSupportsRemoteSql(profile.driver));
            remote->setChecked(agentRemoteSqlAllowed(policy_, profile));
            options->addWidget(remote);
            options->addStretch();
            if (agentSupportsWriteReview(profile) || agentSupportsRemoteSql(profile.driver))
                grid->addLayout(options, 2, 1, 1, 3);
            else delete options;
            const int index = int(grants_.size());
            grants_.append({profile, agentDatabaseScopes(policy_, profile), panel, permission, effective, scope, review, remote});
            rows->addWidget(panel);
            connect(scope, &QPushButton::clicked, this, [this, index] {
                auto &row = grants_[index];
                const auto targetDatabase = row.profile.id == connection_ ? database_ : QString{};
                const bool defaultAll = agentDefaultAllDatabases(policy_) &&
                    !(row.profile.driver == DatabaseKind::Redis && row.profile.redis.mode == RedisMode::Cluster);
                if (editAgentDatabaseScopes(this, row.profile.database, agentPermission(policy_, row.profile),
                                           row.scopes, targetDatabase, isRedisFamily(row.profile.driver), defaultAll)) {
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
        layout->addWidget(list);
        layout->addStretch();
        permissionScroll_ = new PermissionScrollArea(page, filterPosition, filterBar);
        QWidget::setTabOrder(defaults->findChild<QToolButton *>("mcpPermissionGuide"), search);
        if (!grants_.isEmpty()) {
            const auto &first = grants_.front();
            QWidget::setTabOrder(allowed, first.scope->isHidden() ? static_cast<QWidget *>(first.permission) : first.scope);
        }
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
        const auto updateDefault = [this, description, refresh] {
            const auto mode = agentDefaultPermission(policy_);
            QString help;
            switch (mode) {
            case AgentPermission::ReadOnly: help = "允许读取结构和驱动支持的只读查询。"; break;
            case AgentPermission::DataWrite: help = "允许查询和范围可控的数据变更，可添加和复制连接。"; break;
            case AgentPermission::FullAccess: help = "还允许清空数据、受支持的结构变更以及删除保存的连接。"; break;
            default: help = "继承此设置的连接暂未授权。"; break;
            }
            description->setText(help);
            refresh();
        };
        connect(defaultPermission, &QButtonGroup::idClicked, this, [this, updateDefault](int id) {
            if (AgentPermission(id) == agentDefaultPermission(policy_)) return;
            setAgentDefaultPermission(policy_, AgentPermission(id));
            grantsChanged_ = true;
            updateDefault();
        });
        connect(databaseScope, qOverload<int>(&QComboBox::currentIndexChanged), page, [this, databaseScope, refresh] {
            setAgentDefaultAllDatabases(policy_, databaseScope->currentData().toBool());
            grantsChanged_ = true;
            refresh();
        });
        connect(search, &QLineEdit::textChanged, page, refresh);
        connect(allowed, &QCheckBox::toggled, page, refresh);
        updateDefault();
        return permissionScroll_;
    }

    void updateGrant(const GrantRow &row) const {
        const auto [selected, requested, permission, limit] = agentConnectionAccess(policy_, row.profile);
        const bool granted = permission != AgentPermission::Disabled;
        const QSignalBlocker reviewBlocker(row.review);
        const QSignalBlocker remoteBlocker(row.remote);
        row.scope->setEnabled(granted);
        const bool legacyReview = selected == AgentPermission::ReadOnly && agentWriteReviewAllowed(policy_, row.profile);
        row.review->setVisible(legacyReview);
        row.review->setChecked(legacyReview);
        row.remote->setVisible(selected == AgentPermission::ReadOnly && agentSupportsRemoteSql(row.profile.driver));
        row.remote->setChecked(agentRemoteSqlAllowed(policy_, row.profile));
        const auto driver = databaseKindName(row.profile.driver);
        const auto configured = selected == AgentPermission::Inherit
            ? QString("全局继承「%1」").arg(permissionLabel(requested))
            : QString("连接设置「%1」").arg(permissionLabel(requested));
        QStringList grants{driver, configured, QString("生效「%1」").arg(permissionLabel(permission))};
        if (permission != requested || limit == AgentAccessLimit::Unsupported)
            grants.append(agentAccessLimitText(limit));
        if (granted) {
            if (!row.scopes.isEmpty())
                grants.append(QString("已指定 %1 个数据库").arg(row.scopes.size()));
            else
                grants.append(agentAllowsAllDatabases(policy_, row.profile) ? "所有数据库" : "连接默认数据库");
        }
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
                               std::function<bool()> &save, const QString &connection, const QString &database,
                               QWidget *parent) {
    auto *page = new McpSettings(runtime, profiles, connection, database, parent);
    save = [page] { return page->save(); };
    return page;
}
namespace {
bool editAgentDatabaseScopes(QWidget *parent, const QString &initial, AgentPermission maximum, QJsonObject &scopes,
                             const QString &target, bool redis, bool defaultAll) {
    Dialog dialog(parent);
    dialog.setWindowTitle("授权数据库范围");
    dialog.setObjectName("mcpDatabaseScopes");
    dialog.resize(540, 390);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(label(defaultAll
        ? "列表为空时允许访问所有数据库。添加数据库后，仅允许访问列表中的数据库。"
        : "可添加允许访问的数据库。列表为空时使用连接配置的初始数据库。"));
    auto *list = new QTreeWidget;
    list->setRootIsDecorated(false);
    list->setHeaderLabels({"数据库", "权限"});
    layout->addWidget(list, 1);
    QJsonObject working = scopes;
    auto *entry = new TextInput;
    entry->setPlaceholderText(redis ? "逻辑库编号，例如 0 或 3" : initial.isEmpty() ? "数据库名称" : initial);
    entry->setMaxLength(256);
    entry->setText(target);
    auto *permission = new Select;
    permission->addItem("继承连接权限", "inherit");
    for (const auto mode : {AgentPermission::Schema, AgentPermission::ReadOnly, AgentPermission::DataWrite, AgentPermission::FullAccess})
        if (mode <= maximum)
            permission->addItem(permissionLabel(mode), agentPermissionKey(mode));
    const auto targetPermission = permission->findData(working.value(target).toString());
    if (targetPermission >= 0) permission->setCurrentIndex(targetPermission);
    auto *add = new PushButton("加入范围");
    auto *remove = new PushButton("移除");
    auto *row = new QHBoxLayout;
    row->addWidget(entry, 1);
    row->addWidget(permission);
    row->addWidget(add);
    row->addWidget(remove);
    layout->addLayout(row);
    auto *validation = helpLabel();
    layout->addWidget(validation);
    auto *buttons = new FormButtons(&dialog);
    layout->addWidget(buttons);
    const auto populate = [&] {
        list->clear();
        for (auto it = working.begin(); it != working.end(); ++it) {
            const auto key = it.value().toString();
            const auto index = permission->findData(key);
            auto *item = new QTreeWidgetItem(list, {it.key(), index >= 0 ? permission->itemText(index) : permissionLabel(maximum)});
            if (it.key() == target) list->setCurrentItem(item);
        }
    };
    populate();
    QObject::connect(add, &QPushButton::clicked, &dialog, [&] {
        auto name = entry->text().trimmed();
        if (redis && !name.isEmpty()) {
            if (name.startsWith("db", Qt::CaseInsensitive)) name.remove(0, 2);
            bool valid = false;
            const int index = name.toInt(&valid);
            if (!valid || index < 0 || QString::number(index) != name) {
                validation->setText("请输入有效的 Redis 逻辑库编号。");
                return;
            }
            const auto first = initial.isEmpty() ? QStringLiteral("0") : initial;
            if (working.isEmpty() && first != name)
                working.insert(first, "inherit");
        }
        if (!name.isEmpty() && (working.contains(name) || working.size() < 64)) {
            validation->clear();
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
}

bool reuseAgentMcpSettings(QWidget *page, const QVector<ConnectionProfile> &profiles, bool checkStore,
                           const QString &connection, const QString &database) {
    auto *settings = static_cast<McpSettings *>(page);
    if (!settings->matches(profiles, checkStore))
        return false;
    settings->locateAuthorization(connection, database);
    return true;
}
