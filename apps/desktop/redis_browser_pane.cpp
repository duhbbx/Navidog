#include "redis_browser_pane.hpp"
#include "redis_tools_dialog.hpp"
#include "redis_value_formats.hpp"
#include "message_dialog.hpp"
#include "redis_workspace_tools.hpp"
#include "components.hpp"
#include "quesail/query_service.hpp"
#include "quesail/redis_commands.hpp"
#include "query_session_controller.hpp"
#include "result_model.hpp"

#include <QActionGroup>
#include <QApplication>
#include <QClipboard>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFontDatabase>
#include <QMenu>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QMouseEvent>
#include <QPersistentModelIndex>
#include <QPushButton>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QStyledItemDelegate>
#include <QSyntaxHighlighter>
#include <QTableView>
#include <QTimer>
#include <QTreeWidget>
#include <QTreeWidgetItemIterator>
#include <algorithm>
#include <utility>

namespace {
using quesail::ui::Button;
using Icon = quesail::ui::QuickActionIcon;

constexpr int keyLimit = 2000;
constexpr qint64 keyByteLimit = 2 * 1024 * 1024;
constexpr int keyRole = Qt::UserRole;
constexpr int prefixRole = Qt::UserRole + 1;
constexpr int prefixSearchColumn = 3;
constexpr int prefixRefreshColumn = 4;
constexpr int deleteColumn = 5;
constexpr int mutationKeyLimit = 200;

class RedisRowActionDelegate final : public QStyledItemDelegate {
public:
    using QStyledItemDelegate::QStyledItemDelegate;

protected:
    void initStyleOption(QStyleOptionViewItem *option, const QModelIndex &index) const override {
        QStyledItemDelegate::initStyleOption(option, index);
        if (!option->state.testFlag(QStyle::State_MouseOver)) {
            option->icon = QIcon{};
            option->features &= ~QStyleOptionViewItem::HasDecoration;
        }
    }
};

class RedisKeyTree final : public quesail::ui::ObjectTree {
public:
    using ObjectTree::ObjectTree;
    std::function<void(QTreeWidgetItem *)> deleteRow;

protected:
    void mousePressEvent(QMouseEvent *event) override {
        const auto index = indexAt(event->pos());
        if (event->button() == Qt::LeftButton && index.column() == deleteColumn) {
            deletePressed_ = true;
            pressedIndex_ = index;
            event->accept();
            return;
        }
        ObjectTree::mousePressEvent(event);
    }

    void mouseDoubleClickEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && indexAt(event->pos()).column() == deleteColumn) {
            event->accept();
            return;
        }
        ObjectTree::mouseDoubleClickEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent *event) override {
        if (event->button() == Qt::LeftButton && std::exchange(deletePressed_, false)) {
            const auto pressed = std::exchange(pressedIndex_, QPersistentModelIndex{});
            if (pressed.isValid() && pressed == indexAt(event->pos()) && deleteRow) {
                QTimer::singleShot(0, this, [this, pressed] {
                    if (pressed.isValid()) deleteRow(itemFromIndex(pressed));
                });
            }
            event->accept();
            return;
        }
        ObjectTree::mouseReleaseEvent(event);
    }

private:
    bool deletePressed_ = false;
    QPersistentModelIndex pressedIndex_;
};

QVector<QByteArray> keysInRows(QList<QTreeWidgetItem *> rows) {
    QVector<QByteArray> keys;
    QSet<QByteArray> seen;
    while (!rows.isEmpty()) {
        auto *item = rows.takeLast();
        const auto data = item->data(0, keyRole);
        if (data.isValid()) {
            const auto key = data.toByteArray();
            if (seen.contains(key)) continue;
            seen.insert(key);
            keys << key;
        } else {
            for (int i = 0; i < item->childCount(); ++i) rows << item->child(i);
        }
    }
    return keys;
}

void addDeleteIcon(QTreeWidgetItem *item, const QPalette &palette, const QString &label) {
    const QColor color(palette.base().color().lightness() < 128 ? "#ff929d" : "#ad3039");
    item->setIcon(deleteColumn, quesail::ui::quickActionIcon(Icon::Remove, false, color));
    item->setToolTip(deleteColumn, label);
    item->setData(deleteColumn, Qt::AccessibleTextRole, label);
}

QString keyLabel(const QByteArray &key) {
    const auto text = QString::fromUtf8(key);
    if (text.isEmpty() || text.toUtf8() != key ||
        std::any_of(text.cbegin(), text.cend(), [](QChar ch) { return ch.category() == QChar::Other_Control; }))
        return quesail::quoteRedisArgument(key);
    return text;
}

QString ttlLabel(qint64 milliseconds) {
    if (milliseconds < 0) return QStringLiteral("永不过期");
    const auto seconds = milliseconds / 1000;
    if (seconds >= 86400) return QString("%1 天 %2 小时").arg(seconds / 86400).arg(seconds / 3600 % 24);
    if (seconds >= 3600) return QString("%1 小时 %2 分钟").arg(seconds / 3600).arg(seconds / 60 % 60);
    if (seconds >= 60) return QString("%1 分 %2 秒").arg(seconds / 60).arg(seconds % 60);
    return seconds ? QString("%1 秒").arg(seconds) : QString("%1 毫秒").arg(milliseconds);
}

QByteArray literalPattern(const QByteArray &text) {
    QByteArray escaped;
    for (const auto ch : text) {
        if (ch == '*' || ch == '?' || ch == '[' || ch == char(0x5c)) escaped += char(0x5c);
        escaped += ch;
    }
    return escaped;
}

Button *iconButton(const QString &text, const QString &name, Icon icon) {
    auto *button = new Button(text, name, icon);
    button->setToolButtonStyle(Qt::ToolButtonIconOnly);
    button->setToolTip(text);
    button->setAccessibleName(text);
    return button;
}

class RedisJsonHighlight final : public QSyntaxHighlighter {
public:
    RedisJsonHighlight(QObject *owner, bool dark) : QSyntaxHighlighter(owner) {
        formats_[0].setForeground(QColor(dark ? "#90c9f6" : "#19568e"));
        formats_[1].setForeground(QColor(dark ? "#f4a58f" : "#9d371f"));
        formats_[2].setForeground(QColor(dark ? "#9bdbb5" : "#235e43"));
    }

protected:
    void highlightBlock(const QString &line) override {
        static const QRegularExpression tokens(QStringLiteral(
            R"json("(?:[^"\\]|\\.)*"|-?\d+(?:\.\d+)?(?:[eE][+-]?\d+)?|\b(?:true|false|null)\b)json"));
        auto matches = tokens.globalMatch(line);
        while (matches.hasNext()) {
            const auto item = matches.next();
            int format = 2;
            if (line.at(item.capturedStart()) == '"') {
                auto end = item.capturedEnd();
                while (end < line.size() && line.at(end).isSpace()) ++end;
                format = end < line.size() && line.at(end) == ':' ? 0 : 1;
            }
            setFormat(item.capturedStart(), item.capturedLength(), formats_[format]);
        }
    }

private:
    QTextCharFormat formats_[3];
};

QLabel *plainLabel(const QString &text = {}) {
    auto *label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    return label;
}
}

RedisBrowserPane::RedisBrowserPane(const quesail::ConnectionProfile &profile,
                                   quesail::QueryService &service, ResolveProfile resolve,
                                   std::function<void(QVector<QByteArray>)> openConsole, QWidget *parent)
    : WorkspacePane(parent), service_(service), resolveProfile_(std::move(resolve)),
      sessionId_(QuerySessionController::createLocalResultSessionId()) {
    profileId = profile.id;
    targetTitle_ = profile.name;
    readOnly_ = profile.readOnly;
    database = profile.database.isEmpty() ? QStringLiteral("0") : profile.database;
    kind = quesail::WorkspaceTabKind::RedisBrowser;
    setObjectName("redisBrowser");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 10);
    auto *bar = new QHBoxLayout;
    quesail::ui::compactToolbarRow(bar, 0, 0, 0);
    const auto environment = quesail::sshEnvironmentLabel(profile.ssh.environment);
    auto *title = plainLabel(QString("%1 · db%2").arg(profile.name, database) +
                             (environment.isEmpty() ? QString{} : QString("  ·  %1").arg(environment)) +
                             (profile.readOnly ? QStringLiteral("  ·  只读") : QString{}));
    if (profile.ssh.environment == quesail::SshEnvironment::Production)
        title->setStyleSheet(title->palette().window().color().lightness() < 128 ? "color:#ff9b91" : "color:#9c3028");
    auto font = title->font();
    font.setBold(true);
    title->setFont(font);
    bar->addWidget(title, 1);
    auto *console = new Button("命令台", "redisOpenConsole", Icon::Terminal);
    connect(console, &Button::clicked, this, [this] { workspaceTools_->openConsole(); });
    bar->addWidget(console);
    maintenance_ = new Button("维护", "redisMaintenance", Icon::Edit);
    connect(maintenance_, &Button::clicked, this, &RedisBrowserPane::showMaintenance);
    bar->addWidget(maintenance_);
    auto *tools = new Button("Redis 工具", "redisOpenTools", Icon::Settings);
    connect(tools, &Button::clicked, this, [this] {
        openTools(RedisToolsPage::Diagnostics);
    });
    bar->addWidget(tools);
    layout->addLayout(bar);

    auto *splitter = new QSplitter(Qt::Horizontal);
    splitter->setChildrenCollapsible(false);
    splitter->setObjectName("redisBrowserSplitter");
    auto *keyPanel = new QWidget(splitter);
    auto *keyLayout = new QVBoxLayout(keyPanel);
    keyLayout->setContentsMargins(0, 0, 4, 0);
    patternInput_ = new quesail::ui::TextInput;
    patternInput_->setObjectName("redisKeyPattern");
    patternInput_->setAccessibleName("键匹配模式");
    patternInput_->setPlaceholderText("匹配模式，如 user:*");
    patternInput_->setMaxLength(1024);
    auto *search = new QHBoxLayout;
    scope_ = new quesail::ui::Select;
    scope_->setObjectName("redisSearchScope");
    scope_->setAccessibleName("Redis 搜索范围");
    scope_->addItems({"键", "字符串值", "键或字符串值"});
    scope_->setToolTip("值搜索检查字符串的前 4 KiB。集合内容可以在右侧搜索。");
    search->addWidget(scope_);
    search->addWidget(patternInput_, 1);
    scan_ = iconButton("扫描", "redisScanKeys", Icon::Search);
    search->addWidget(scan_);
    keyLayout->addLayout(search);

    auto *filters = new QHBoxLayout;
    keyType_ = new quesail::ui::Select;
    keyType_->setObjectName("redisKeyTypeFilter");
    keyType_->setAccessibleName("键类型");
    keyType_->addItem("全部类型");
    for (const auto &type : QStringList{"string", "hash", "list", "set", "zset", "stream"})
        keyType_->addItem(type.toUpper(), type);
    fuzzy_ = new quesail::ui::CheckBox("模糊");
    fuzzy_->setObjectName("redisFuzzyFilter");
    fuzzy_->setToolTip("按包含的文字匹配键名");
    persistentOnly_ = new quesail::ui::CheckBox("无过期");
    persistentOnly_->setObjectName("redisPersistentFilter");
    persistentOnly_->setToolTip("只显示永不过期的键");
    filters->addWidget(keyType_);
    filters->addWidget(fuzzy_);
    filters->addWidget(persistentOnly_);
    filters->addStretch();
    keyLayout->addLayout(filters);

    auto *toolbar = new QHBoxLayout;
    quesail::ui::compactToolbarRow(toolbar, 0, 0, 0);
    next_ = new Button("续扫", "redisContinueScan", Icon::Next);
    next_->setToolTip("继续扫描当前匹配模式");
    stop_ = iconButton("停止", "redisStopScan", Icon::Stop);
    auto *selectAll = iconButton("全选已加载键", "redisSelectLoadedKeys", Icon::SelectAll);
    auto *grouping = iconButton("分组规则", "redisGroupingRules", Icon::Settings);
    newKey_ = iconButton("新建键", "redisNewKey", Icon::Add);
    treeMode_ = new quesail::ui::CheckBox("前缀树");
    treeMode_->setObjectName("redisPrefixTree");
    toolbar->addWidget(next_);
    toolbar->addWidget(stop_);
    toolbar->addWidget(selectAll);
    toolbar->addWidget(newKey_);
    toolbar->addStretch();
    toolbar->addWidget(treeMode_);
    toolbar->addWidget(grouping);
    keyLayout->addLayout(toolbar);
    connect(grouping, &Button::clicked, this, &RedisBrowserPane::configureGrouping);
    connect(newKey_, &Button::clicked, this, &RedisBrowserPane::createKey);
    connect(selectAll, &Button::clicked, this, [this] { tree_->selectAll(); });

    auto *keyTree = new RedisKeyTree(keyPanel);
    tree_ = keyTree;
    keyTree->deleteRow = [this](QTreeWidgetItem *item) { deleteRow(item); };
    tree_->setObjectName("redisKeyResults");
    tree_->setHeaderLabels({"键", "类型", "TTL", QString{}, QString{}, QString{}});
    tree_->setMouseTracking(true);
    tree_->setSelectionBehavior(QAbstractItemView::SelectRows);
    auto *rowActions = new RedisRowActionDelegate(tree_);
    tree_->setItemDelegateForColumn(prefixRefreshColumn, rowActions);
    tree_->setItemDelegateForColumn(deleteColumn, rowActions);
    tree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
    tree_->header()->setStretchLastSection(false);
    tree_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
    tree_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
    tree_->header()->setSectionResizeMode(2, QHeaderView::ResizeToContents);
    for (const auto column : {prefixSearchColumn, prefixRefreshColumn}) {
        tree_->header()->setSectionResizeMode(column, QHeaderView::Fixed);
        tree_->header()->resizeSection(column, 26);
        tree_->setColumnHidden(column, !treeMode_->isChecked());
    }
    tree_->header()->setSectionResizeMode(deleteColumn, QHeaderView::Fixed);
    tree_->header()->resizeSection(deleteColumn, 26);
    tree_->setColumnHidden(deleteColumn, readOnly_);
    tree_->setUniformRowHeights(true);
    tree_->setAlternatingRowColors(true);
    tree_->setMinimumWidth(175);
    keyLayout->addWidget(tree_, 1);
    auto *detail = new QWidget;
    auto *detailLayout = new QVBoxLayout(detail);
    detailLayout->setContentsMargins(4, 0, 0, 0);
    keyInfo_ = plainLabel("选中键后查看内容和 TTL");
    keyInfo_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    keyInfo_->setWordWrap(true);
    auto keyFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    keyFont.setBold(true);
    keyInfo_->setFont(keyFont);
    auto *detailHeading = new QHBoxLayout;
    detailHeading->addWidget(keyInfo_, 1);
    detailActions_ = new QWidget;
    auto *actions = new QHBoxLayout(detailActions_);
    actions->setContentsMargins(0, 0, 0, 0);
    autoRefresh_ = new QTimer(this);
    auto *refresh = iconButton("刷新所选键", "redisRefreshKey", Icon::Refresh);
    auto *refreshMenu = iconButton("自动刷新间隔", "redisRefreshInterval", Icon::Down);
    auto *intervals = quesail::ui::attachToolbarMenu(refreshMenu);
    auto *intervalGroup = new QActionGroup(intervals);
    intervalGroup->setExclusive(true);
    for (int seconds : {0, 5, 15, 60}) {
        auto *action = intervals->addAction(seconds ? QString("每 %1 秒刷新").arg(seconds) : QStringLiteral("关闭自动刷新"));
        action->setCheckable(true);
        intervalGroup->addAction(action);
        action->setChecked(seconds == 0);
        connect(action, &QAction::triggered, this, [this, seconds] {
            if (seconds) autoRefresh_->start(seconds * 1000);
            else autoRefresh_->stop();
        });
    }
    auto *copyKey = iconButton("复制键名", "redisCopyKey", Icon::Copy);
    auto *copyValue = iconButton("复制值", "redisCopyValue", Icon::Document);
    auto *editKey = iconButton("编辑键值", "redisEditKey", Icon::Edit);
    auto *deleteKey = iconButton("删除键", "redisDeleteKey", Icon::Remove);
    for (auto *button : {refresh, refreshMenu, copyKey, copyValue, editKey, deleteKey}) actions->addWidget(button);
    editKey->setVisible(!readOnly_);
    deleteKey->setVisible(!readOnly_);
    connect(refresh, &Button::clicked, this, [this] { auto page = valuePage_; page.cursor.clear(); readKey(page); });
    connect(autoRefresh_, &QTimer::timeout, this, [this, refresh] {
        if (isVisible() && workspaceTools_->currentIndex() == 0 && refresh->isEnabled()) {
            auto page = valuePage_;
            readKey(page);
        }
    });
    connect(copyKey, &Button::clicked, this, [this] {
        if (selected_) QApplication::clipboard()->setText(keyLabel(*selected_));
    });
    connect(copyValue, &Button::clicked, this, [this] {
        if (selectedType_ == "string") {
            QApplication::clipboard()->setText(formatted_->toPlainText().isEmpty()
                ? model_->result().rows.value(0).value(0).toString() : formatted_->toPlainText());
            return;
        }
        QStringList lines;
        for (const auto &row : model_->result().rows) {
            QStringList cells;
            for (const auto &cell : row) cells << cell.toString();
            lines << cells.join('\t');
        }
        QApplication::clipboard()->setText(lines.join('\n'));
    });
    connect(editKey, &Button::clicked, this, [this] {
        if (selected_) previewChange(quesail::RedisOperation::Edit, {*selected_});
    });
    connect(deleteKey, &Button::clicked, this, [this] {
        if (selected_) previewChange(quesail::RedisOperation::Remove, {*selected_});
    });
    detailHeading->addWidget(detailActions_);
    detailLayout->addLayout(detailHeading);
    keyFacts_ = plainLabel();
    keyFacts_->setObjectName("redisKeyFacts");
    detailLayout->addWidget(keyFacts_);

    valueTools_ = new QWidget;
    auto *valueBar = new QHBoxLayout(valueTools_);
    valueBar->setContentsMargins(0, 0, 0, 0);
    decoding_ = new quesail::ui::Select;
    decoding_->setObjectName("redisValueDecoding");
    decoding_->setAccessibleName("值解码");
    using Decoding = quesail::ui::RedisDecoding;
    decoding_->addItem("无", int(Decoding::None));
    if (quesail::ui::redisCompressionAvailable()) {
        decoding_->addItem("GZip", int(Decoding::Gzip));
        decoding_->addItem("Zlib", int(Decoding::Zlib));
        decoding_->addItem("Deflate", int(Decoding::Deflate));
    }
    decoding_->addItem("Base64", int(Decoding::Base64));
    decoding_->addItem("MessagePack", int(Decoding::MessagePack));
    decoding_->addItem("Protobuf", int(Decoding::Protobuf));
    decoding_->addItem("PHP Serialize", int(Decoding::PhpSerialize));
    decoding_->addItem("Pickle", int(Decoding::Pickle));
    decoding_->addItem("Java Serialized", int(Decoding::JavaSerialized));
    decoding_->setToolTip("Protobuf 按字段号查看。PHP、Pickle 和 Java 支持数据预览，无需加载运行时。");
    valueFormat_ = new quesail::ui::Select;
    valueFormat_->setObjectName("redisValueFormat");
    valueFormat_->setAccessibleName("值视图");
    valueFormat_->addItems({"UTF-8", "ASCII", "Binary", "JSON", "Unicode JSON", "YAML", "XML", "Hex", "Base64"});
    json_ = iconButton("格式化 JSON", "redisFormatJson", Icon::Format);
    json_->setCheckable(true);
    wrapValue_ = new quesail::ui::CheckBox("自动换行");
    wrapValue_->setChecked(true);
    valueBar->addWidget(plainLabel("解码"));
    valueBar->addWidget(decoding_);
    valueBar->addWidget(plainLabel("视图"));
    valueBar->addWidget(valueFormat_);
    valueBar->addWidget(json_);
    valueBar->addStretch();
    valueBar->addWidget(wrapValue_);
    detailLayout->addWidget(valueTools_);

    memberTools_ = new QWidget;
    auto *memberLayout = new QVBoxLayout(memberTools_);
    memberLayout->setContentsMargins(0, 0, 0, 0);
    auto *memberSearchBar = new QHBoxLayout;
    memberSearch_ = new quesail::ui::TextInput;
    memberSearch_->setObjectName("redisMemberSearch");
    memberSearch_->setPlaceholderText("搜索成员");
    memberSearch_->setMaxLength(512);
    auto *findMember = new Button("搜索", "redisFindMember", Icon::Search);
    memberSearchBar->addWidget(memberSearch_, 1);
    memberSearchBar->addWidget(findMember);
    memberLayout->addLayout(memberSearchBar);
    auto *memberActions = new QHBoxLayout;
    memberCount_ = plainLabel();
    memberActions->addWidget(memberCount_, 1);
    memberEntry_ = new QWidget;
    auto *entryLayout = new QHBoxLayout(memberEntry_);
    entryLayout->setContentsMargins(0, 0, 0, 0);
    scoreEntry_ = new quesail::ui::TextInput;
    scoreEntry_->setObjectName("redisNewMemberScore");
    scoreEntry_->setPlaceholderText("分数");
    scoreEntry_->setMaximumWidth(110);
    scoreEntry_->setMaxLength(64);
    memberEntryValue_ = new quesail::ui::TextInput;
    memberEntryValue_->setObjectName("redisNewMemberValue");
    memberEntryValue_->setPlaceholderText("成员");
    memberEntryValue_->setMaximumWidth(210);
    memberAdd_ = new Button("添加", "redisAddMember", Icon::Add);
    entryLayout->addWidget(scoreEntry_);
    entryLayout->addWidget(memberEntryValue_);
    entryLayout->addWidget(memberAdd_);
    memberActions->addWidget(memberEntry_);
    memberLayout->addLayout(memberActions);
    detailLayout->addWidget(memberTools_);
    connect(findMember, &Button::clicked, this, [this] { readKey(memberPage()); });
    connect(memberSearch_, &QLineEdit::returnPressed, findMember, &Button::click);
    connect(memberAdd_, &Button::clicked, this, [this] {
        bool validScore = false;
        scoreEntry_->text().toDouble(&validScore);
        if (!validScore || memberEntryValue_->text().isEmpty()) {
            detailStatus_->setText("请输入有效分数和成员");
            return;
        }
        submitMember(false, memberEntryValue_->text().toUtf8(), scoreEntry_->text().trimmed().toUtf8());
    });

    auto *pageTools = new QHBoxLayout;
    groupsButton_ = new Button("消费者组", "redisStreamGroups", Icon::Users);
    nextValue_ = new Button("下一页", "redisNextValue", Icon::Next);
    pageTools->addWidget(groupsButton_);
    pageTools->addStretch();
    pageTools->addWidget(nextValue_);
    detailLayout->addLayout(pageTools);

    scoreFilters_ = new QWidget;
    auto *scores = new QHBoxLayout(scoreFilters_);
    scores->setContentsMargins(0, 0, 0, 0);
    minimumScore_ = new quesail::ui::TextInput;
    minimumScore_->setAccessibleName("最低 Score");
    minimumScore_->setPlaceholderText("最低 Score");
    minimumScore_->setMaxLength(64);
    maximumScore_ = new quesail::ui::TextInput;
    maximumScore_->setAccessibleName("最高 Score");
    maximumScore_->setPlaceholderText("最高 Score");
    maximumScore_->setMaxLength(64);
    descending_ = new quesail::ui::CheckBox("降序");
    auto *filterScores = new Button("筛选", "redisFilterScores", Icon::Filter);
    scores->addWidget(minimumScore_, 1);
    scores->addWidget(maximumScore_, 1);
    scores->addWidget(descending_);
    scores->addWidget(filterScores);
    scoreFilters_->hide();
    detailLayout->addWidget(scoreFilters_);

    details_ = new QStackedWidget;
    table_ = new QTableView;
    auto *table = table_;
    table->setObjectName("redisKeyDetails");
    table->setContextMenuPolicy(Qt::CustomContextMenu);
    connect(table, &QTableView::customContextMenuRequested, this, &RedisBrowserPane::showMemberMenu);
    table->setAlternatingRowColors(true);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setStretchLastSection(true);
    model_ = new ResultModel(table);
    table->setModel(model_);
    formatted_ = new quesail::ui::MultiLineInput;
    formatted_->setReadOnly(true);
    formatted_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    auto *highlight = new RedisJsonHighlight(formatted_, formatted_->palette().base().color().lightness() < 128);
    highlight->setDocument(nullptr);
    formatted_->setObjectName("redisValueText");
    details_->addWidget(table);
    details_->addWidget(formatted_);
    detailLayout->addWidget(details_, 1);
    detailStatus_ = plainLabel();
    detailStatus_->setObjectName("redisDetailStatus");
    detailStatus_->setMinimumHeight(detailStatus_->fontMetrics().height());
    detailLayout->addWidget(detailStatus_);
    workspaceTools_ = new RedisWorkspaceTools(detail, profile, service_, resolveProfile_, std::move(openConsole), splitter);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({320, 620});
    layout->addWidget(splitter, 1);

    status_ = plainLabel("输入匹配模式或直接扫描当前数据库");
    status_->setObjectName("redisBrowserStatus");
    status_->setWordWrap(true);
    keyLayout->addWidget(status_);
    connect(scan_, &Button::clicked, this, &RedisBrowserPane::startScan);
    connect(patternInput_, &QLineEdit::returnPressed, scan_, &Button::click);
    connect(next_, &Button::clicked, this, [this] { emptyPages_ = 0; readPage(); });
    connect(stop_, &Button::clicked, this, [this] {
        queuedKey_.reset();
        service_.cancelQuery(profileId, database, sessionId_);
        (pending_ == Request::Preview ? detailStatus_ : status_)->setText("正在停止…");
    });
    connect(treeMode_, &QCheckBox::toggled, this, [this](bool enabled) {
        tree_->setColumnHidden(prefixSearchColumn, !enabled);
        tree_->setColumnHidden(prefixRefreshColumn, !enabled);
        rebuildTree();
    });
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) { showKey(item); });
    connect(tree_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem *item, int column) {
        const auto prefix = item->data(0, prefixRole);
        if (!prefix.isValid()) return;
        if (column == prefixSearchColumn) searchPrefix(prefix.toByteArray());
        if (column == prefixRefreshColumn) refreshPrefix(prefix.toByteArray());
    });
    connect(tree_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem *item, int column) {
        if (column == deleteColumn) { deleteRow(item); return; }
        if (item->data(0, keyRole).isValid()) {
            if (pending_ == Request::None && selected_ && *selected_ == item->data(0, keyRole).toByteArray())
                readKey({});
            else
                showKey(item);
            return;
        }
        const auto prefix = item->data(0, prefixRole);
        if (!prefix.isValid()) return;
        if (column == prefixRefreshColumn) refreshPrefix(prefix.toByteArray());
        else searchPrefix(prefix.toByteArray());
    });
    connect(patternInput_, &QLineEdit::textChanged, this, [this] { updateControls(); });
    connect(nextValue_, &Button::clicked, this, [this] {
        auto page = valuePage_;
        page.cursor = valueCursor_;
        readKey(page);
    });
    connect(groupsButton_, &Button::clicked, this, [this] {
        quesail::RedisValuePage page;
        page.streamGroups = !valuePage_.streamGroups;
        readKey(page);
    });
    connect(filterScores, &Button::clicked, this, [this] { readKey(memberPage()); });
    connect(scope_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        fuzzy_->setEnabled(index == 0);
        patternInput_->setPlaceholderText(index == 0 ? "匹配模式，如 user:*" : "输入要搜索的内容");
        updateControls();
    });
    connect(keyType_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { updateControls(); });
    connect(fuzzy_, &QCheckBox::toggled, this, [this] { updateControls(); });
    connect(persistentOnly_, &QCheckBox::toggled, this, [this] { updateControls(); });
    connect(decoding_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] { renderValue(); });
    connect(valueFormat_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, highlight](int index) {
        const auto format = quesail::ui::RedisValueFormat(index);
        const bool json = format == quesail::ui::RedisValueFormat::Json ||
                          format == quesail::ui::RedisValueFormat::UnicodeJson;
        highlight->setDocument(json ? formatted_->document() : nullptr);
        const QSignalBlocker blocker(json_);
        json_->setChecked(json);
        renderValue();
    });
    connect(json_, &Button::toggled, this, [this](bool enabled) {
        valueFormat_->setCurrentIndex(int(enabled ? quesail::ui::RedisValueFormat::Json
                                                  : quesail::ui::RedisValueFormat::Utf8));
    });
    connect(wrapValue_, &QCheckBox::toggled, this, [this](bool wrap) {
        formatted_->setLineWrapMode(wrap ? QPlainTextEdit::WidgetWidth : QPlainTextEdit::NoWrap);
    });
    for (auto *control : {detailActions_, valueTools_, memberTools_, scoreFilters_,
                          static_cast<QWidget *>(groupsButton_), static_cast<QWidget *>(nextValue_)})
        control->hide();

    connect(&service_, &quesail::QueryService::completed, this, [this](quesail::QueryOutcome outcome) {
        if (outcome.sessionId != sessionId_ || pending_ == Request::None) return;
        const auto request = std::exchange(pending_, Request::None);
        auto &result = outcome.result;
        if (request == Request::Preview) {
            const auto key = std::exchange(requestedKey_, std::nullopt);
            const auto next = std::exchange(queuedKey_, std::nullopt);
            if (next && next != key) {
                if (next == selected_) {
                    detailStatus_->clear();
                } else if (!readKeyFor(*next, {})) {
                    detailStatus_->setText("暂时无法读取所选键");
                }
                updateControls();
                return;
            }
            if (result.cancelled || !result.error.isEmpty()) {
                detailStatus_->setText(result.cancelled ? QStringLiteral("已停止") : result.error);
            } else if (key) {
                if (selected_ != key) {
                    minimumScore_->clear();
                    maximumScore_->clear();
                    descending_->setChecked(false);
                    memberSearch_->clear();
                    scoreEntry_->clear();
                    memberEntryValue_->clear();
                }
                selected_ = key;
                valuePage_ = std::move(requestedPage_);
                showDetails(std::move(result));
            }
            updateControls();
            return;
        }
        if (request == Request::Apply && (!result.rows.isEmpty() || !result.cancelled)) {
            showChangeResult(std::move(result));
            updateControls();
            return;
        }
        if (request == Request::RowRemove) {
            finishRowRemoval(std::move(result));
            updateControls();
            return;
        }
        if (request == Request::MemberApply) {
            if (result.affectedRows > 0) {
                memberEntryValue_->clear();
                scoreEntry_->clear();
                readKey(memberPage());
            } else {
                auto message = result.rows.value(0).value(2).toString();
                if (!result.error.isEmpty()) message = result.error;
                detailStatus_->setText(message.isEmpty() ? QStringLiteral("成员未修改，请刷新后重试") : message);
            }
            updateControls();
            return;
        }
        if (request == Request::PrefixRefresh) {
            finishPrefixPage(result);
            updateControls();
            return;
        }
        if (result.cancelled || !result.error.isEmpty()) {
            status_->setText(result.cancelled ? QStringLiteral("已停止") : result.error);
            updateControls();
            return;
        }
        if (request == Request::ChangePreview) {
            updateControls();
            if (preparedChange_) applyPreparedChange(result);
            else confirmChange(result);
            return;
        }
        if (request == Request::Scan) {
            scanned_ = true;
            totalKeys_ = result.redisKeyCount;
            cursor_ = result.redisNextCursor;
            oversized_ |= result.cellTruncated;
            for (const auto &row : std::as_const(result.rows)) {
                const auto key = row.first().toByteArray();
                if (seen_.contains(key)) continue;
                if (keys_.size() >= keyLimit || key.size() > keyByteLimit - keyBytes_) {
                    limited_ = true;
                    break;
                }
                seen_.insert(key);
                keys_.append(key);
                keyMetadata_.insert(key, {row.value(1).toString(), row.value(2)});
                keyBytes_ += key.size();
                addKey(key);
            }
            workspaceTools_->setKeys(keys_.mid(0, 500));
            tree_->headerItem()->setText(0, QString("键 (%1)").arg(keys_.size()));
            const auto progress = totalKeys_ ? QString("已加载 %1 / %2 个键").arg(keys_.size()).arg(*totalKeys_)
                                             : QString("已加载 %1 个键").arg(keys_.size());
            status_->setText(progress +
                (limited_ ? QStringLiteral(" · 已达浏览上限，请缩小匹配范围") :
                 cursor_ == "0" ? QStringLiteral(" · 扫描完成") : QStringLiteral(" · 可以继续扫描")) +
                (oversized_ ? QStringLiteral(" · 已跳过超出长度限制的键") : QString{}));
            updateControls();
            if (result.rows.isEmpty() && cursor_ != "0" && !limited_ && ++emptyPages_ < 4) readPage();
        }
        updateControls();
    });
    updateControls();
}

bool RedisBrowserPane::run(quesail::QueryExecutionOptions options, Request request) {
    if (pending_ != Request::None) return false;
    auto profile = resolveProfile_();
    if (!profile) return false;
    profile->database = database;
    profile->readOnly |= readOnly_;
    profile->advanced.initialSql.clear(); // The browser uses its own explicitly selected database.
    options.sessionId = sessionId_;
    quesail::QueryLimits limits;
    const bool change = request == Request::ChangePreview || request == Request::Apply || request == Request::RowRemove;
    const bool scan = request == Request::Scan || request == Request::PrefixRefresh;
    limits.maxRows = scan ? 1024 : change ? mutationKeyLimit : 100;
    limits.maxCellBytes = scan ? 4096 : 65536;
    limits.maxBytes = change ? 16 * 1024 * 1024 : keyByteLimit;
    if (!service_.run(*profile, {}, limits, options)) {
        (request == Request::Preview ? detailStatus_ : status_)->setText("连接正忙，请稍后重试");
        return false;
    }
    pending_ = request;
    if (request == Request::Preview) {
        const auto key = options.redisKey;
        const auto generation = ++previewGeneration_;
        QTimer::singleShot(160, this, [this, generation, key] {
            if (pending_ == Request::Preview && previewGeneration_ == generation && requestedKey_ == key)
                detailStatus_->setText("正在读取键…");
        });
    } else {
        status_->setText(request == Request::PrefixRefresh ? "正在刷新前缀…" : request == Request::Scan ? "正在扫描…" :
                         request == Request::Apply || request == Request::RowRemove ? "正在应用 Redis 变更…" : "正在读取键…");
    }
    updateControls();
    return true;
}

void RedisBrowserPane::startScan() {
    if (pending_ != Request::None) return;
    pattern_ = patternInput_->text().toUtf8();
    scanOptions_ = {};
    scanOptions_.scope = quesail::RedisScanRequest::Scope(scope_->currentIndex());
    scanOptions_.type = keyType_->currentData().toString().toLatin1();
    scanOptions_.persistentOnly = persistentOnly_->isChecked();
    scanOptions_.includeMetadata = true;
    if (scope_->currentIndex() == 0)
        scanOptions_.pattern = fuzzy_->isChecked() && !pattern_.isEmpty()
            ? '*' + literalPattern(pattern_) + '*' : pattern_;
    else
        scanOptions_.valueContains = pattern_;
    totalKeys_.reset();
    keyMetadata_.clear();
    cursor_ = "0";
    keys_.clear();
    workspaceTools_->setKeys({});
    seen_.clear();
    groups_.clear();
    selected_.reset();
    keyBytes_ = 0;
    emptyPages_ = 0;
    scanned_ = oversized_ = limited_ = false;
    {
        QSignalBlocker blocked(tree_);
        tree_->clear();
        tree_->headerItem()->setText(0, "键");
    }
    clearDetails();
    readPage();
    updateControls();
}

void RedisBrowserPane::readPage() {
    quesail::QueryExecutionOptions options;
    options.redisScan = scanOptions_;
    options.redisScan->cursor = cursor_;
    run(std::move(options), Request::Scan);
}

void RedisBrowserPane::searchPrefix(const QByteArray &prefix) {
    if (pending_ != Request::None) return;
    scope_->setCurrentIndex(0);
    fuzzy_->setChecked(false);
    patternInput_->setText(QString::fromUtf8(literalPattern(prefix) + '*'));
    startScan();
}

void RedisBrowserPane::refreshPrefix(const QByteArray &prefix) {
    if (pending_ != Request::None) return;
    auto &refresh = prefixRefresh_.emplace();
    refresh.prefix = prefix;
    refresh.remainingKeys = keyLimit;
    refresh.remainingBytes = keyByteLimit;
    for (const auto &key : std::as_const(keys_)) {
        if (key.startsWith(prefix)) continue;
        --refresh.remainingKeys;
        refresh.remainingBytes -= key.size();
    }
    readPrefixPage();
}

void RedisBrowserPane::readPrefixPage() {
    quesail::QueryExecutionOptions options;
    options.redisScan = scanOptions_;
    if (options.redisScan->pattern.isEmpty())
        options.redisScan->pattern = literalPattern(prefixRefresh_->prefix) + '*';
    options.redisScan->cursor = prefixRefresh_->cursor;
    if (!run(std::move(options), Request::PrefixRefresh)) prefixRefresh_.reset();
}

void RedisBrowserPane::finishPrefixPage(const quesail::QueryResult &result) {
    if (!prefixRefresh_) return;
    if (result.cancelled || !result.error.isEmpty()) {
        status_->setText(result.cancelled ? QStringLiteral("已停止刷新前缀") : result.error);
        prefixRefresh_.reset();
        return;
    }
    auto &refresh = *prefixRefresh_;
    for (const auto &row : result.rows) {
        const auto key = row.first().toByteArray();
        if (!key.startsWith(refresh.prefix) || refresh.metadata.contains(key)) continue;
        --refresh.remainingKeys;
        refresh.remainingBytes -= key.size();
        if (refresh.remainingKeys < 0 || refresh.remainingBytes < 0) break;
        refresh.metadata.insert(key, {row.value(1).toString(), row.value(2)});
    }
    refresh.cursor = result.redisNextCursor;
    if (result.cellTruncated || refresh.remainingKeys < 0 || refresh.remainingBytes < 0 ||
        (++refresh.pages >= 128 && refresh.cursor != "0")) {
        status_->setText("此前缀超出单次刷新范围，可使用搜索缩小结果。");
        prefixRefresh_.reset();
        return;
    }
    if (refresh.cursor != "0") {
        readPrefixPage();
        return;
    }

    const auto prefix = refresh.prefix;
    keys_.erase(std::remove_if(keys_.begin(), keys_.end(), [&](const QByteArray &key) {
        if (!key.startsWith(prefix)) return false;
        seen_.remove(key);
        keyMetadata_.remove(key);
        keyBytes_ -= key.size();
        return true;
    }), keys_.end());
    auto refreshedKeys = refresh.metadata.keys();
    std::sort(refreshedKeys.begin(), refreshedKeys.end());
    for (const auto &key : std::as_const(refreshedKeys)) {
        keys_ << key;
        seen_.insert(key);
        keyMetadata_.insert(key, refresh.metadata.value(key));
        keyBytes_ += key.size();
    }
    const auto count = refresh.metadata.size();
    prefixRefresh_.reset();
    const bool refreshSelected = selected_ && selected_->startsWith(prefix);
    if (refreshSelected && !seen_.contains(*selected_)) {
        selected_.reset();
        clearDetails();
    }
    rebuildTree();
    tree_->headerItem()->setText(0, QString("键 (%1)").arg(keys_.size()));
    workspaceTools_->setKeys(keys_.mid(0, 500));
    status_->setText(QString("%1 已刷新 · %2 个键").arg(keyLabel(prefix)).arg(count));
    if (refreshSelected && selected_) readKey(valuePage_);
}

void RedisBrowserPane::clearDetails() {
    keyInfo_->setText("选中键后查看内容和 TTL");
    detailStatus_->clear();
    model_->setResult({});
    formatted_->clear();
    keyFacts_->clear();
    for (auto *control : {detailActions_, valueTools_, memberTools_, scoreFilters_,
                          static_cast<QWidget *>(groupsButton_), static_cast<QWidget *>(nextValue_)})
        control->hide();
}

void RedisBrowserPane::rebuildTree() {
    QSignalBlocker blocked(tree_);
    QSet<QByteArray> expanded;
    for (auto it = groups_.cbegin(); it != groups_.cend(); ++it)
        if (it.value()->isExpanded()) expanded.insert(it.key());
    tree_->clear();
    groups_.clear();
    for (const auto &key : std::as_const(keys_)) addKey(key);
    for (const auto &prefix : expanded)
        if (auto *group = groups_.value(prefix)) group->setExpanded(true);
}

QTreeWidgetItem* RedisBrowserPane::addKey(const QByteArray &key) {
    QTreeWidgetItem *parent = nullptr;
    int position = 0;
    if (treeMode_->isChecked() && QString::fromUtf8(key).toUtf8() == key && !key.contains('\0')) {
        for (int depth = 0; depth < 8; ++depth) {
            const int separator = key.indexOf(groupSeparator_, position);
            if (separator < 0 || separator == position) break;
            const auto end = separator + groupSeparator_.size();
            const auto prefix = key.left(end);
            auto *group = groups_.value(prefix);
            if (!group) {
                group = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
                group->setText(0, keyLabel(key.mid(position, end - position)));
                group->setIcon(0, quesail::ui::quickActionIcon(Icon::Folder, false));
                group->setToolTip(0, "双击扫描此前缀");
                group->setIcon(prefixSearchColumn, quesail::ui::quickActionIcon(Icon::Search, false));
                group->setIcon(prefixRefreshColumn, quesail::ui::quickActionIcon(Icon::Refresh, false));
                group->setToolTip(prefixSearchColumn, "搜索此前缀");
                group->setToolTip(prefixRefreshColumn, "刷新此前缀");
                group->setData(prefixSearchColumn, Qt::AccessibleTextRole, "搜索此前缀");
                group->setData(prefixRefreshColumn, Qt::AccessibleTextRole, "刷新此前缀");
                if (!readOnly_) addDeleteIcon(group, tree_->palette(), "删除此前缀下已加载的键");
                group->setData(0, prefixRole, prefix);
                groups_.insert(prefix, group);
            }
            const auto count = group->data(0, Qt::UserRole + 2).toInt() + 1;
            group->setData(0, Qt::UserRole + 2, count);
            group->setText(1, QString::number(count));
            group->setToolTip(1, QString("%1 个已加载键").arg(count));
            parent = group;
            position = end;
        }
    }
    auto *item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
    item->setText(0, keyLabel(position < key.size() ? key.mid(position) : key));
    item->setToolTip(0, keyLabel(key));
    item->setData(0, keyRole, key);
    item->setIcon(0, quesail::ui::quickActionIcon(Icon::Key, false));
    if (!readOnly_) addDeleteIcon(item, tree_->palette(), "删除此键");
    const auto metadata = keyMetadata_.value(key);
    showKeyMetadata(item, metadata.first, metadata.second);
    if (selected_ && *selected_ == key) tree_->setCurrentItem(item);
    return item;
}

void RedisBrowserPane::openKey(const QByteArray& key) {
    if (seen_.contains(key)) {
        for (QTreeWidgetItemIterator it(tree_); *it; ++it) {
            const auto value=(*it)->data(0,keyRole);
            if (value.isValid() && value.toByteArray()==key) {
                tree_->setCurrentItem(*it);
                return;
            }
        }
        return;
    }
    keys_.append(key);
    seen_.insert(key);
    auto* item=addKey(key);
    tree_->setCurrentItem(item);
    tree_->scrollToItem(item);
    workspaceTools_->setKeys(keys_);
    updateControls();
}

void RedisBrowserPane::openTools(RedisToolsPage page) {
    openRedisTools(this,service_,profileId,targetTitle_,database,readOnly_,keys_,resolveProfile_,page);
}

void RedisBrowserPane::showKeyMetadata(QTreeWidgetItem *item, const QString &type, const QVariant &ttl) {
    item->setText(1, type.isEmpty() ? QStringLiteral("未知") : type.toUpper());
    auto font = item->font(1);
    font.setBold(!type.isEmpty());
    item->setFont(1, font);
    item->setTextAlignment(1, Qt::AlignCenter);
    item->setToolTip(1, type.isEmpty() ? QStringLiteral("当前连接未返回键类型") : type.toUpper());
    if (ttl.isValid()) item->setText(2, ttlLabel(ttl.toLongLong()));
}

void RedisBrowserPane::showKey(QTreeWidgetItem *item) {
    if (!item || !item->data(0, keyRole).isValid()) return;
    const auto key = item->data(0, keyRole).toByteArray();
    if (pending_ == Request::Preview) {
        if (requestedKey_ && key == *requestedKey_) queuedKey_.reset();
        else queuedKey_ = key;
        return;
    }
    if (selected_ && *selected_ == key) return;
    readKeyFor(key, {});
}

bool RedisBrowserPane::readKey(quesail::RedisValuePage page) {
    return selected_ && readKeyFor(*selected_, std::move(page));
}

bool RedisBrowserPane::readKeyFor(const QByteArray &key, quesail::RedisValuePage page) {
    quesail::QueryExecutionOptions options;
    options.redisKey = key;
    page.stringPreviewBytes = 256 * 1024;
    options.redisValuePage = page;
    if (!run(std::move(options), Request::Preview)) return false;
    requestedKey_ = key;
    requestedPage_ = std::move(page);
    return true;
}

quesail::RedisValuePage RedisBrowserPane::memberPage() const {
    quesail::RedisValuePage page;
    page.memberContains = memberSearch_->text().toUtf8();
    if (selectedType_ == "zset") {
        page.minimumScore = minimumScore_->text().trimmed().toUtf8();
        page.maximumScore = maximumScore_->text().trimmed().toUtf8();
        page.descending = descending_->isChecked();
    }
    return page;
}

void RedisBrowserPane::showDetails(quesail::QueryResult result) {
    selectedType_ = result.redisType;
    auto &metadata = keyMetadata_[*selected_];
    metadata.first = selectedType_;
    if (result.redisTtlMs) metadata.second = *result.redisTtlMs;
    auto *item = tree_->currentItem();
    if (item && item->data(0, keyRole).isValid() && item->data(0, keyRole).toByteArray() == *selected_)
        showKeyMetadata(item, metadata.first, metadata.second);
    keyInfo_->setText(keyLabel(*selected_));
    QStringList facts{result.redisType.toUpper()};
    if (result.redisValueLength)
        facts << QString(result.redisType == "string" ? "%1 字节" : "%1 项").arg(*result.redisValueLength);
    facts << (result.redisTtlMs ? ttlLabel(*result.redisTtlMs) : QStringLiteral("TTL 不可用"));
    keyFacts_->setText(facts.join("   ·   "));
    valueCursor_ = result.redisNextCursor;
    nextValue_->setVisible(!valueCursor_.isEmpty());
    detailActions_->show();
    scoreFilters_->setVisible(result.redisType == "zset");
    groupsButton_->setVisible(result.redisType == "stream");
    groupsButton_->setText(valuePage_.streamGroups ? "查看消息" : "消费者组");
    const bool inspectMembers = result.redisType == "zset" || result.redisType == "hash" ||
                                result.redisType == "set" || result.redisType == "list";
    memberTools_->setVisible(inspectMembers);
    memberEntry_->setVisible(result.redisType == "zset" && !readOnly_);
    memberCount_->setText(QString("本页 %1 项").arg(result.rows.size()) +
                          (result.redisValueLength ? QString(" / 总计 %1 项").arg(*result.redisValueLength) : QString{}));
    valueTools_->setVisible(result.redisType == "string");
    model_->setResult(std::move(result));
    renderValue();
}

void RedisBrowserPane::renderValue() {
    const auto &result = model_->result();
    if (result.redisType != "string") {
        details_->setCurrentIndex(0);
        detailStatus_->setText(result.rows.isEmpty() && !valuePage_.memberContains.isEmpty() ?
            QStringLiteral("本页无匹配成员") : result.cellTruncated ? QStringLiteral("有内容超出单元格预览上限") : QString{});
        return;
    }
    using Decoding = quesail::ui::RedisDecoding;
    const auto decoded = static_cast<Decoding>(decoding_->currentData().toInt());
    const auto view = static_cast<quesail::ui::RedisValueFormat>(valueFormat_->currentIndex());
    auto display = quesail::ui::formatRedisValue(result.redisRawValue, decoded, view);
    if ((decoded != quesail::ui::RedisDecoding::None || view == quesail::ui::RedisValueFormat::Json ||
         view == quesail::ui::RedisValueFormat::UnicodeJson || view == quesail::ui::RedisValueFormat::Yaml ||
         view == quesail::ui::RedisValueFormat::Xml) && (!valuePage_.cursor.isEmpty() || result.truncated))
        display.error = "此视图需要完整的值。可用 UTF-8、Hex 或 Binary 分页查看。";
    if (!display.error.isEmpty()) {
        display.text = quesail::ui::formatRedisValue(result.redisRawValue, quesail::ui::RedisDecoding::None,
                                                     quesail::ui::RedisValueFormat::Utf8).text;
    }
    formatted_->setPlainText(display.text);
    details_->setCurrentIndex(1);
    detailStatus_->setText(!display.error.isEmpty() ? display.error :
                          result.truncated ? QStringLiteral("显示当前字节页") : QString{});
}

QVector<QByteArray> RedisBrowserPane::selectedKeys() const {
    return keysInRows(tree_->selectedItems());
}

void RedisBrowserPane::deleteRow(QTreeWidgetItem *item) {
    if (!item || readOnly_ || pending_ != Request::None) return;
    auto keys = keysInRows({item});
    if (keys.isEmpty()) return;
    if (keys.size() > mutationKeyLimit) {
        status_->setText(QString("一次最多预览 %1 个键，请缩小匹配范围。").arg(mutationKeyLimit));
        return;
    }
    const auto prefix = item->data(0, prefixRole);
    const auto scope = prefix.isValid()
        ? QString("前缀 %1 下已加载的 %2 个键").arg(keyLabel(prefix.toByteArray())).arg(keys.size())
        : QString("键 %1").arg(keyLabel(keys.first()));
    previewChange(quesail::RedisOperation::Remove, std::move(keys), scope);
}

void RedisBrowserPane::finishRowRemoval(quesail::QueryResult result) {
    const auto removed = std::exchange(rowRemovalKeys_, {});
    if (result.cancelled && result.rows.isEmpty()) {
        status_->setText("已停止删除");
        return;
    }
    if (!result.error.isEmpty() || result.cancelled || result.affectedRows != removed.size()) {
        showChangeResult(std::move(result));
        return;
    }
    const QSet<QByteArray> deleted(removed.cbegin(), removed.cend());
    keys_.erase(std::remove_if(keys_.begin(), keys_.end(), [&](const QByteArray &key) {
        if (!deleted.contains(key)) return false;
        seen_.remove(key);
        keyMetadata_.remove(key);
        keyBytes_ -= key.size();
        return true;
    }), keys_.end());
    if (totalKeys_) *totalKeys_ = qMax(qint64(0), *totalKeys_ - result.affectedRows);
    if (selected_ && deleted.contains(*selected_)) {
        selected_.reset();
        clearDetails();
    }
    rebuildTree();
    tree_->headerItem()->setText(0, QString("键 (%1)").arg(keys_.size()));
    workspaceTools_->setKeys(keys_.mid(0, 500));
    status_->setText(QString("已删除 %1 个 Redis 键").arg(result.affectedRows));
}

void RedisBrowserPane::configureGrouping() {
    quesail::ui::Dialog dialog(this);
    dialog.setWindowTitle("Redis 前缀分组");
    auto *layout = new QFormLayout(&dialog);
    auto *separator = new quesail::ui::TextInput;
    separator->setText(QString::fromUtf8(groupSeparator_));
    separator->setMaxLength(8);
    layout->addRow("键名分隔符", separator);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    layout->addRow(buttons);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    if (dialog.exec() == QDialog::Accepted && !separator->text().isEmpty()) {
        groupSeparator_ = separator->text().toUtf8();
        const bool active = treeMode_->isChecked();
        treeMode_->setChecked(true);
        if (active) rebuildTree();
    }
}

void RedisBrowserPane::createKey() {
    if (readOnly_ || pending_ != Request::None) return;
    quesail::ui::Dialog dialog(this);
    dialog.setWindowTitle("新建 Redis 键");
    dialog.resize(480, 320);
    auto *form = new QFormLayout(&dialog);
    auto *key = new quesail::ui::TextInput;
    key->setObjectName("redisCreateKeyName");
    key->setMaxLength(1024);
    auto *type = new quesail::ui::Select;
    type->addItems({"String", "Hash", "List", "Set", "ZSet", "Stream"});
    auto *field = new quesail::ui::TextInput;
    auto *score = new quesail::ui::TextInput;
    auto *value = new quesail::ui::MultiLineInput;
    form->addRow("键名", key);
    form->addRow("类型", type);
    form->addRow("字段", field);
    form->addRow("分数", score);
    form->addRow("初始值", value);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    form->addRow(buttons);
    const auto refresh = [=] {
        const int kind = type->currentIndex();
        const bool needsField = kind == 1 || kind == 5;
        form->labelForField(field)->setVisible(needsField);
        field->setVisible(needsField);
        form->labelForField(score)->setVisible(kind == 4);
        score->setVisible(kind == 4);
        bool validScore = false;
        score->text().toDouble(&validScore);
        buttons->button(QDialogButtonBox::Save)->setEnabled(!key->text().isEmpty() &&
            (!needsField || !field->text().isEmpty()) && (kind != 4 || validScore));
    };
    connect(type, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, refresh);
    for (auto *input : {key, field, score}) connect(input, &QLineEdit::textChanged, &dialog, refresh);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    refresh();
    if (dialog.exec() != QDialog::Accepted) return;
    quesail::QueryExecutionOptions options;
    auto &request = options.redisOperation.emplace();
    request.operation = quesail::RedisOperation::Create;
    request.editKind = quesail::RedisEditKind(type->currentIndex());
    request.keys = {key->text().toUtf8()};
    request.field = field->text().toUtf8();
    request.value = value->toPlainText().toUtf8();
    request.score = score->text().trimmed().toUtf8();
    run(std::move(options), Request::Apply);
}

void RedisBrowserPane::showMemberMenu(const QPoint &point) {
    const auto index = table_->indexAt(point);
    if (!index.isValid() || pending_ != Request::None) return;
    const auto &result = model_->result();
    const auto member = result.redisMembers.value(index.row());
    const auto cell = index.data(Qt::UserRole).toString();
    const bool zset = selectedType_ == "zset";
    const bool removable = zset || selectedType_ == "set" || selectedType_ == "hash";
    const auto score = zset ? result.rows.value(index.row()).value(1).toString() : QString{};
    QMenu menu(this);
    menu.addAction("查看完整预览", this, [this, cell] {
        quesail::ui::Dialog dialog(this);
        dialog.setWindowTitle("Redis 成员预览");
        dialog.resize(540, 310);
        auto *layout = new QVBoxLayout(&dialog);
        auto *text = new quesail::ui::MultiLineInput;
        text->setReadOnly(true);
        text->setPlainText(cell);
        layout->addWidget(text);
        dialog.exec();
    });
    menu.addAction("复制单元格", this, [cell] { QApplication::clipboard()->setText(cell); });
    if (!readOnly_ && member && zset) {
        menu.addAction("编辑分数", this, [this, member, score] {
            quesail::ui::Dialog dialog(this);
            dialog.setWindowTitle("编辑 ZSet 成员");
            auto *layout = new QFormLayout(&dialog);
            layout->addRow("成员", plainLabel(keyLabel(*member)));
            auto *input = new quesail::ui::TextInput;
            input->setText(score);
            input->setMaxLength(64);
            layout->addRow("分数", input);
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
            layout->addRow(buttons);
            connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            if (dialog.exec() == QDialog::Accepted) {
                bool ok = false;
                input->text().toDouble(&ok);
                if (ok) submitMember(false, *member, input->text().trimmed().toUtf8());
                else detailStatus_->setText("请输入有效分数");
            }
        });
    }
    if (!readOnly_ && member && removable) {
        menu.addAction("删除成员", this, [this, member] {
            if (quesail::ui::MessageDialog::question(this, "删除 Redis 成员",
                    QString("删除成员 %1？").arg(keyLabel(*member)), QMessageBox::Yes | QMessageBox::Cancel,
                    QMessageBox::Cancel) == QMessageBox::Yes)
                submitMember(true, *member);
        });
    }
    menu.exec(table_->viewport()->mapToGlobal(point));
}

void RedisBrowserPane::submitMember(bool remove, QByteArray member, QByteArray score) {
    if (!selected_ || readOnly_ || pending_ != Request::None) return;
    using Op = quesail::RedisOperation;
    using Kind = quesail::RedisEditKind;
    previewChange(remove ? Op::RemoveMember : Op::Edit, {*selected_});
    if (pending_ != Request::ChangePreview) return;
    preparedChange_ = true;
    change_.editKind = selectedType_ == "hash" ? Kind::HashField :
                       selectedType_ == "set" ? Kind::SetMember : Kind::SortedMember;
    if (remove) change_.field = std::move(member);
    else {
        change_.value = std::move(member);
        change_.score = std::move(score);
    }
}

void RedisBrowserPane::applyPreparedChange(const quesail::QueryResult &result) {
    preparedChange_ = false;
    if (result.truncated || result.redisSnapshots.size() != 1) {
        detailStatus_->setText("键快照不完整，请刷新后重试");
        return;
    }
    change_.entries = result.redisSnapshots;
    quesail::QueryExecutionOptions options;
    options.redisOperation = std::exchange(change_, {});
    run(std::move(options), Request::MemberApply);
}

void RedisBrowserPane::showMaintenance() {
    using Op = quesail::RedisOperation;
    QMenu menu(this);
    const auto *item = tree_->currentItem();
    const auto active = item ? item->data(0, keyRole) : QVariant{};
    const auto selected = selected_ && active.isValid() && active.toByteArray() == *selected_
        ? QVector<QByteArray>{*selected_} : QVector<QByteArray>{};
    auto *edit = menu.addAction("编辑所选键", this, [this, selected] { previewChange(Op::Edit, selected); });
    edit->setEnabled(!selected.isEmpty() && QStringList{"string", "hash", "list", "set", "zset", "stream"}.contains(selectedType_));
    menu.addAction("修改所选键 TTL", this, [this, selected] { previewChange(Op::Expire, selected); })
        ->setEnabled(!selected.isEmpty());
    menu.addAction("删除所选键", this, [this, selected] { previewChange(Op::Remove, selected); })
        ->setEnabled(!selected.isEmpty());

    const auto marked = selectedKeys();
    if (marked.size() > 1 && marked.size() <= mutationKeyLimit) {
        menu.addSeparator();
        menu.addAction("批量修改所选 TTL", this, [this, marked] { previewChange(Op::Expire, marked); });
        menu.addAction("删除所选键", this, [this, marked] { previewChange(Op::Remove, marked); });
    }
    const auto prefix = pattern_.endsWith('*') ? pattern_.chopped(1) : QByteArray{};
    const bool completePrefix = scanOptions_.scope == quesail::RedisScanRequest::Scope::Key &&
        scanOptions_.pattern == pattern_ && scanOptions_.type.isEmpty() && !scanOptions_.persistentOnly &&
        scope_->currentIndex() == 0 && !fuzzy_->isChecked() && keyType_->currentIndex() == 0 && !persistentOnly_->isChecked() && scanned_ && cursor_ == "0" && !limited_ && !oversized_ &&
        !keys_.isEmpty() && keys_.size() <= mutationKeyLimit && pattern_ == patternInput_->text().toUtf8() &&
        !prefix.isEmpty() && !prefix.contains('*') && !prefix.contains('?') && !prefix.contains('[') && !prefix.contains(char(0x5c));
    if (completePrefix) {
        const auto frozen = keys_;
        menu.addSeparator();
        menu.addAction("批量修改此前缀 TTL", this, [this, frozen] { previewChange(Op::Expire, frozen); });
        menu.addAction("删除此前缀的键", this, [this, frozen] { previewChange(Op::Remove, frozen); });
    }
    menu.exec(maintenance_->mapToGlobal(QPoint(0, maintenance_->height())));
}

void RedisBrowserPane::previewChange(quesail::RedisOperation operation, QVector<QByteArray> keys, QString rowScope) {
    if (readOnly_ || keys.isEmpty() || pending_ != Request::None) return;
    preparedChange_ = false;
    rowRemovalScope_ = std::move(rowScope);
    change_ = {};
    change_.operation = operation;
    change_.keys = std::move(keys);
    quesail::QueryExecutionOptions options;
    options.redisOperation = quesail::RedisOperationRequest{};
    options.redisOperation->operation = quesail::RedisOperation::Snapshot;
    options.redisOperation->keys = change_.keys;
    run(std::move(options), Request::ChangePreview);
}

void RedisBrowserPane::confirmChange(const quesail::QueryResult &result) {
    using Op = quesail::RedisOperation;
    using Kind = quesail::RedisEditKind;
    const auto rowScope = std::exchange(rowRemovalScope_, {});
    if (result.truncated || result.redisSnapshots.isEmpty()) {
        status_->setText("键快照不完整。请缩小操作范围或刷新后重试。");
        return;
    }
    quesail::ui::Dialog dialog(this);
    dialog.setWindowTitle(change_.operation == Op::Edit ? "编辑 Redis 键"
                          : change_.operation == Op::Expire ? "修改 Redis TTL" : "确认删除 Redis 键");
    dialog.resize(645, 430);
    auto *layout = new QVBoxLayout(&dialog);
    auto *header = plainLabel(QString("%1 · db%2 · %3 个键已预览").arg(targetTitle_).arg(database)
                                                                  .arg(result.redisSnapshots.size()));
    header->setWordWrap(true);
    layout->addWidget(header);
    if (!rowScope.isEmpty()) {
        auto *scope = plainLabel(QString("删除范围为%1。").arg(rowScope));
        scope->setWordWrap(true);
        layout->addWidget(scope);
    }
    if (result.redisSnapshots.size() != change_.keys.size())
        layout->addWidget(plainLabel("已过期或消失的键将跳过。"));
    auto *table = new QTableView;
    auto *preview = new ResultModel(table);
    preview->setResult(result);
    table->setModel(preview);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(table, 1);

    auto *form = new QFormLayout;
    auto *field = new quesail::ui::TextInput;
    auto *score = new quesail::ui::TextInput;
    auto *value = new quesail::ui::MultiLineInput;
    auto *ttl = new quesail::ui::NumberInput;
    field->hide();
    score->hide();
    value->hide();
    ttl->hide();
    if (change_.operation == Op::Edit) {
        if (selectedType_ == "hash") { change_.editKind = Kind::HashField; form->addRow("字段", field); field->show(); }
        else if (selectedType_ == "list") { change_.editKind = Kind::ListItem; form->addRow("元素索引", field); field->show(); }
        else if (selectedType_ == "set") change_.editKind = Kind::SetMember;
        else if (selectedType_ == "zset") { change_.editKind = Kind::SortedMember; form->addRow("Score", score); score->show(); }
        else if (selectedType_ == "stream") { change_.editKind = Kind::StreamEntry; form->addRow("消息字段", field); field->show(); }
        value->setPlaceholderText("输入要保存的新值");
        form->addRow(selectedType_ == "set" || selectedType_ == "zset" ? "添加成员" :
                     selectedType_ == "stream" ? "追加消息值" : "新值", value);
        value->show();
    } else if (change_.operation == Op::Expire) {
        ttl->setRange(0, 365 * 24 * 60 * 60);
        ttl->setSpecialValueText("永久");
        ttl->setValue(300);
        form->addRow("剩余秒数", ttl);
        ttl->show();
    }
    if (form->rowCount()) layout->addLayout(form);
    else delete form;
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Apply | QDialogButtonBox::Cancel);
    auto *apply = buttons->button(QDialogButtonBox::Apply);
    apply->setText(change_.operation == Op::Remove ? "删除预览的键" : "应用变更");
    if (change_.operation == Op::Remove) {
        apply->setAutoDefault(false);
        buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    }
    if (change_.operation == Op::Edit) {
        apply->setEnabled(false);
        connect(value, &QPlainTextEdit::textChanged, &dialog, [apply] { apply->setEnabled(true); });
    }
    connect(apply, &QPushButton::clicked, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    // Controls are parented even when their corresponding form row is unused.
    for (QWidget *control : {static_cast<QWidget *>(field), static_cast<QWidget *>(score),
                             static_cast<QWidget *>(value), static_cast<QWidget *>(ttl)})
        if (!control->parent()) control->setParent(&dialog);

    if (dialog.exec() != QDialog::Accepted) return;
    change_.entries = result.redisSnapshots;
    change_.field = field->text().toUtf8();
    change_.value = value->toPlainText().toUtf8();
    change_.score = score->text().trimmed().toUtf8();
    change_.number = ttl->value() == 0 ? -1 : qint64(ttl->value()) * 1000;
    quesail::QueryExecutionOptions options;
    options.redisOperation = std::exchange(change_, {});
    if (rowScope.isEmpty()) {
        run(std::move(options), Request::Apply);
    } else {
        rowRemovalKeys_.clear();
        rowRemovalKeys_.reserve(result.redisSnapshots.size());
        for (const auto &snapshot : result.redisSnapshots) rowRemovalKeys_ << snapshot.key;
        if (!run(std::move(options), Request::RowRemove)) rowRemovalKeys_.clear();
    }
}

void RedisBrowserPane::showChangeResult(quesail::QueryResult result) {
    const auto applied = result.affectedRows;
    status_->setText(result.error.isEmpty() ? QString("已应用 %1 个 Redis 变更").arg(applied) : result.error);
    quesail::ui::Dialog dialog(this);
    dialog.setWindowTitle("Redis 变更结果");
    dialog.resize(650, 390);
    auto *layout = new QVBoxLayout(&dialog);
    auto *caption = plainLabel(status_->text());
    caption->setWordWrap(true);
    layout->addWidget(caption);
    auto *table = new QTableView;
    auto *model = new ResultModel(table);
    model->setResult(std::move(result));
    table->setModel(model);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setStretchLastSection(true);
    layout->addWidget(table, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    layout->addWidget(buttons);
    dialog.exec();
    if (applied > 0) startScan();
}

void RedisBrowserPane::updateControls() {
    const bool ready = pending_ == Request::None;
    maintenance_->setEnabled(ready && !readOnly_);
    scan_->setEnabled(ready);
    next_->setEnabled(ready && scanned_ && cursor_ != "0" && !limited_ &&
                      patternInput_->text().toUtf8() == pattern_ && scanOptions_.scope == quesail::RedisScanRequest::Scope(scope_->currentIndex()) &&
                      scanOptions_.type == keyType_->currentData().toString().toLatin1() &&
                      scanOptions_.persistentOnly == persistentOnly_->isChecked() &&
                      (!pattern_.size() || scope_->currentIndex() != 0 ||
                       scanOptions_.pattern == (fuzzy_->isChecked() ? '*' + literalPattern(pattern_) + '*' : pattern_)));
    const auto *item = tree_->currentItem();
    const auto active = item ? item->data(0, keyRole) : QVariant{};
    const bool currentDetails = ready && selected_ && active.isValid() && active.toByteArray() == *selected_;
    nextValue_->setEnabled(currentDetails && !valueCursor_.isEmpty());
    groupsButton_->setEnabled(currentDetails);
    scoreFilters_->setEnabled(currentDetails);
    detailActions_->setEnabled(currentDetails);
    memberTools_->setEnabled(currentDetails);
    newKey_->setEnabled(ready && !readOnly_);
    scope_->setEnabled(ready);
    keyType_->setEnabled(ready);
    fuzzy_->setEnabled(ready && scope_->currentIndex() == 0);
    persistentOnly_->setEnabled(ready);
    stop_->setEnabled(!ready);
    patternInput_->setEnabled(ready);
    tree_->setEnabled(ready || pending_ == Request::Preview);
    treeMode_->setEnabled(ready);
}

QJsonObject RedisBrowserPane::sessionState() const {
    return {{"kind", "redisBrowser"}, {"profileId", profileId}, {"database", database},
            {"pattern", patternInput_->text()}, {"prefixTree", treeMode_->isChecked()},
            {"searchScope", scope_->currentIndex()}, {"keyType", keyType_->currentIndex()},
            {"fuzzy", fuzzy_->isChecked()}, {"persistentOnly", persistentOnly_->isChecked()},
            {"groupSeparator", QString::fromUtf8(groupSeparator_)}};
}

void RedisBrowserPane::restoreView(const QJsonObject &data) {
    patternInput_->setText(data["pattern"].toString());
    scope_->setCurrentIndex(qBound(0, data["searchScope"].toInt(), scope_->count() - 1));
    keyType_->setCurrentIndex(qBound(0, data["keyType"].toInt(), keyType_->count() - 1));
    fuzzy_->setChecked(data["fuzzy"].toBool());
    persistentOnly_->setChecked(data["persistentOnly"].toBool());
    groupSeparator_ = data["groupSeparator"].toString(":").left(8).toUtf8();
    if (groupSeparator_.isEmpty()) groupSeparator_ = ":";
    treeMode_->setChecked(data["prefixTree"].toBool());
}

void RedisBrowserPane::disconnect() {
    workspaceTools_->disconnectSessions();
    queuedKey_.reset();
    requestedKey_.reset();
    prefixRefresh_.reset();
    service_.disconnectSession(profileId, database, sessionId_);
    pending_ = Request::None;
}
