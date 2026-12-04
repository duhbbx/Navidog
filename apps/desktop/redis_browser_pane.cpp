#include "redis_browser_pane.hpp"
#include "redis_tools_dialog.hpp"
#include "components.hpp"
#include "navidog/query_service.hpp"
#include "navidog/redis_commands.hpp"
#include "result_model.hpp"

#include <QDialogButtonBox>
#include <QFormLayout>
#include <QFontDatabase>
#include <QMenu>
#include <QHeaderView>
#include <QJsonDocument>
#include <QLabel>
#include <QPushButton>
#include <QSignalBlocker>
#include <QSplitter>
#include <QStackedWidget>
#include <QTableView>
#include <QTreeWidget>
#include <QUuid>
#include <algorithm>
#include <utility>

namespace {
using navidog::ui::Button;
using Icon = navidog::ui::QuickActionIcon;

constexpr int keyLimit = 2000;
constexpr qint64 keyByteLimit = 2 * 1024 * 1024;
constexpr int keyRole = Qt::UserRole;
constexpr int prefixRole = Qt::UserRole + 1;

QString keyLabel(const QByteArray &key) {
    const auto text = QString::fromUtf8(key);
    if (text.isEmpty() || text.toUtf8() != key ||
        std::any_of(text.cbegin(), text.cend(), [](QChar ch) { return ch.category() == QChar::Other_Control; }))
        return navidog::quoteRedisArgument(key);
    return text;
}

QLabel *plainLabel(const QString &text = {}) {
    auto *label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    return label;
}
}

RedisBrowserPane::RedisBrowserPane(const navidog::ConnectionProfile &profile,
                                   navidog::QueryService &service, ResolveProfile resolve,
                                   std::function<void(QVector<QByteArray>)> openConsole, QWidget *parent)
    : WorkspacePane(parent), service_(service), resolveProfile_(std::move(resolve)),
      sessionId_(QUuid::createUuid().toString(QUuid::WithoutBraces)) {
    profileId = profile.id;
    targetTitle_ = profile.name;
    readOnly_ = profile.readOnly;
    database = profile.database.isEmpty() ? QStringLiteral("0") : profile.database;
    kind = navidog::WorkspaceTabKind::RedisBrowser;
    setObjectName("redisBrowser");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 10, 12, 10);
    auto *bar = new QHBoxLayout;
    const auto environment = navidog::sshEnvironmentLabel(profile.ssh.environment);
    auto *title = plainLabel(QString("%1 · db%2").arg(profile.name, database) +
                             (environment.isEmpty() ? QString{} : QString("  ·  %1").arg(environment)) +
                             (profile.readOnly ? QStringLiteral("  ·  只读") : QString{}));
    if (profile.ssh.environment == navidog::SshEnvironment::Production)
        title->setStyleSheet(title->palette().window().color().lightness() < 128 ? "color:#ff9b91" : "color:#9c3028");
    auto font = title->font();
    font.setBold(true);
    title->setFont(font);
    bar->addWidget(title, 1);
    auto *console = new Button("命令台", "redisOpenConsole", Icon::Terminal);
    connect(console, &Button::clicked, this, [this, openConsole = std::move(openConsole)] {
        openConsole(keys_.mid(0, 500));
    });
    bar->addWidget(console);
    maintenance_ = new Button("维护…", "redisMaintenance", Icon::Edit);
    connect(maintenance_, &Button::clicked, this, &RedisBrowserPane::showMaintenance);
    bar->addWidget(maintenance_);
    auto *tools = new Button("Redis 工具…", "redisOpenTools", Icon::Settings);
    connect(tools, &Button::clicked, this, [this] {
        openRedisTools(this, service_, profileId, targetTitle_, database, readOnly_, keys_, resolveProfile_);
    });
    bar->addWidget(tools);
    layout->addLayout(bar);

    auto *toolbar = new QHBoxLayout;
    patternInput_ = new navidog::ui::TextInput;
    patternInput_->setObjectName("redisKeyPattern");
    patternInput_->setAccessibleName("键匹配模式");
    patternInput_->setPlaceholderText("匹配模式，如 user:*");
    patternInput_->setMaxLength(1024);
    toolbar->addWidget(patternInput_, 1);
    scan_ = new Button("扫描", "redisScanKeys", Icon::Search);
    next_ = new Button("继续扫描", "redisContinueScan", Icon::Next);
    stop_ = new Button("停止", "redisStopScan", Icon::Stop);
    treeMode_ = new navidog::ui::CheckBox("前缀树");
    treeMode_->setObjectName("redisPrefixTree");
    for (auto *button : {scan_, next_, stop_}) toolbar->addWidget(button);
    toolbar->addWidget(treeMode_);
    layout->addLayout(toolbar);

    auto *splitter = new QSplitter(Qt::Horizontal);
    splitter->setChildrenCollapsible(false);
    splitter->setObjectName("redisBrowserSplitter");
    tree_ = new QTreeWidget(splitter);
    tree_->setObjectName("redisKeyResults");
    tree_->setHeaderLabels({"键"});
    tree_->setUniformRowHeights(true);
    tree_->setAlternatingRowColors(true);
    tree_->setMinimumWidth(175);
    auto *detail = new QWidget(splitter);
    auto *detailLayout = new QVBoxLayout(detail);
    detailLayout->setContentsMargins(4, 0, 0, 0);
    auto *heading = new QHBoxLayout;
    keyInfo_ = plainLabel("选中键后查看内容和 TTL");
    keyInfo_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    keyInfo_->setWordWrap(true);
    heading->addWidget(keyInfo_, 1);
    json_ = new Button("格式化 JSON", "redisFormatJson", Icon::Format);
    json_->setCheckable(true);
    base64_ = new Button("解码 Base64", "redisDecodeBase64", Icon::Document);
    base64_->setCheckable(true);
    groupsButton_ = new Button("消费者组", "redisStreamGroups", Icon::Users);
    nextValue_ = new Button("下一页", "redisNextValue", Icon::Next);
    for (auto *control : {json_, base64_, groupsButton_, nextValue_}) {
        control->hide();
        heading->addWidget(control);
    }
    detailLayout->addLayout(heading);

    scoreFilters_ = new QWidget;
    auto *scores = new QHBoxLayout(scoreFilters_);
    scores->setContentsMargins(0, 0, 0, 0);
    minimumScore_ = new navidog::ui::TextInput;
    minimumScore_->setAccessibleName("最低 Score");
    minimumScore_->setPlaceholderText("最低 Score");
    minimumScore_->setMaxLength(64);
    maximumScore_ = new navidog::ui::TextInput;
    maximumScore_->setAccessibleName("最高 Score");
    maximumScore_->setPlaceholderText("最高 Score");
    maximumScore_->setMaxLength(64);
    descending_ = new navidog::ui::CheckBox("降序");
    auto *filterScores = new Button("筛选", "redisFilterScores", Icon::Filter);
    scores->addWidget(minimumScore_, 1);
    scores->addWidget(maximumScore_, 1);
    scores->addWidget(descending_);
    scores->addWidget(filterScores);
    scoreFilters_->hide();
    detailLayout->addWidget(scoreFilters_);

    details_ = new QStackedWidget;
    auto *table = new QTableView;
    table->setObjectName("redisKeyDetails");
    table->setAlternatingRowColors(true);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->horizontalHeader()->setStretchLastSection(true);
    model_ = new ResultModel(table);
    table->setModel(model_);
    formatted_ = new navidog::ui::MultiLineInput;
    formatted_->setReadOnly(true);
    formatted_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    details_->addWidget(table);
    details_->addWidget(formatted_);
    detailLayout->addWidget(details_, 1);
    splitter->setStretchFactor(1, 1);
    splitter->setSizes({320, 620});
    layout->addWidget(splitter, 1);

    status_ = plainLabel("输入匹配模式或直接扫描当前数据库");
    status_->setObjectName("redisBrowserStatus");
    status_->setWordWrap(true);
    layout->addWidget(status_);
    connect(scan_, &Button::clicked, this, &RedisBrowserPane::startScan);
    connect(patternInput_, &QLineEdit::returnPressed, scan_, &Button::click);
    connect(next_, &Button::clicked, this, [this] { emptyPages_ = 0; readPage(); });
    connect(stop_, &Button::clicked, this, [this] {
        service_.cancelQuery(profileId, database, sessionId_);
        status_->setText("正在停止…");
    });
    connect(treeMode_, &QCheckBox::toggled, this, &RedisBrowserPane::rebuildTree);
    connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *item) { showKey(item); });
    connect(tree_, &QTreeWidget::itemActivated, this, [this](QTreeWidgetItem *item) {
        if (pending_ != Request::None) return;
        if (item->data(0, keyRole).isValid()) {
            selected_.reset();
            showKey(item);
            return;
        }
        if (!item->data(0, prefixRole).isValid()) return;
        const auto prefix = item->data(0, prefixRole).toByteArray();
        QByteArray pattern;
        for (const char ch : prefix) {
            if (ch == '\\' || ch == '[' || ch == '?' || ch == '*') pattern += '\\';
            pattern += ch;
        }
        patternInput_->setText(QString::fromUtf8(pattern + '*'));
        startScan();
    });
    connect(patternInput_, &QLineEdit::textChanged, this, [this] { updateControls(); });
    connect(nextValue_, &Button::clicked, this, [this] {
        auto page = valuePage_;
        page.cursor = valueCursor_;
        readKey(page);
    });
    connect(groupsButton_, &Button::clicked, this, [this] {
        navidog::RedisValuePage page;
        page.streamGroups = !valuePage_.streamGroups;
        readKey(page);
    });
    connect(filterScores, &Button::clicked, this, [this] {
        navidog::RedisValuePage page;
        page.minimumScore = minimumScore_->text().trimmed().toUtf8();
        page.maximumScore = maximumScore_->text().trimmed().toUtf8();
        page.descending = descending_->isChecked();
        readKey(page);
    });
    connect(json_, &Button::toggled, this, [this](bool enabled) {
        if (enabled) {
            const QSignalBlocker block(base64_);
            base64_->setChecked(false);
            formatted_->setPlainText(jsonText_);
        }
        details_->setCurrentIndex(enabled || base64_->isChecked() ? 1 : 0);
    });
    connect(base64_, &Button::toggled, this, [this](bool enabled) {
        if (enabled) {
            const QSignalBlocker block(json_);
            json_->setChecked(false);
            formatted_->setPlainText(decodedText_);
        }
        details_->setCurrentIndex(enabled || json_->isChecked() ? 1 : 0);
    });

    connect(&service_, &navidog::QueryService::completed, this, [this](navidog::QueryOutcome outcome) {
        if (outcome.sessionId != sessionId_ || pending_ == Request::None) return;
        const auto request = std::exchange(pending_, Request::None);
        auto &result = outcome.result;
        if (request == Request::Apply && (!result.rows.isEmpty() || !result.cancelled)) {
            showChangeResult(std::move(result));
            updateControls();
            return;
        }
        if (result.cancelled || !result.error.isEmpty()) {
            if (request == Request::Preview) selected_.reset();
            status_->setText(result.cancelled ? QStringLiteral("已停止") : result.error);
            updateControls();
            return;
        }
        if (request == Request::ChangePreview) {
            updateControls();
            confirmChange(result);
            return;
        }
        if (request == Request::Preview) {
            showDetails(std::move(result));
        } else {
            scanned_ = true;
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
                keyBytes_ += key.size();
                addKey(key);
            }
            status_->setText(QString("找到 %1 个键").arg(keys_.size()) +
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

bool RedisBrowserPane::run(navidog::QueryExecutionOptions options, Request request) {
    if (pending_ != Request::None) return false;
    auto profile = resolveProfile_();
    if (!profile) return false;
    profile->database = database;
    profile->advanced.initialSql.clear(); // The browser uses its own explicitly selected database.
    options.sessionId = sessionId_;
    navidog::QueryLimits limits;
    const bool change = request == Request::ChangePreview || request == Request::Apply;
    limits.maxRows = request == Request::Scan ? 1024 : change ? 200 : 100;
    limits.maxCellBytes = request == Request::Scan ? 4096 : 65536;
    limits.maxBytes = change ? 16 * 1024 * 1024 : keyByteLimit;
    if (!service_.run(*profile, {}, limits, options)) {
        status_->setText("连接正忙，请稍后重试");
        return false;
    }
    pending_ = request;
    status_->setText(request == Request::Scan ? "正在扫描…" :
                     request == Request::Apply ? "正在应用 Redis 变更…" : "正在读取键…");
    updateControls();
    return true;
}

void RedisBrowserPane::startScan() {
    if (pending_ != Request::None) return;
    pattern_ = patternInput_->text().toUtf8();
    cursor_ = "0";
    keys_.clear();
    seen_.clear();
    groups_.clear();
    selected_.reset();
    keyBytes_ = 0;
    emptyPages_ = 0;
    scanned_ = oversized_ = limited_ = false;
    {
        QSignalBlocker blocked(tree_);
        tree_->clear();
    }
    keyInfo_->setText("选中键后查看内容和 TTL");
    model_->setResult({});
    for (auto *button : {json_, base64_, groupsButton_, nextValue_}) button->hide();
    json_->setChecked(false);
    base64_->setChecked(false);
    scoreFilters_->hide();
    readPage();
    updateControls();
}

void RedisBrowserPane::readPage() {
    navidog::QueryExecutionOptions options;
    options.redisScan = navidog::RedisScanRequest{cursor_, pattern_};
    run(std::move(options), Request::Scan);
}

void RedisBrowserPane::rebuildTree() {
    QSignalBlocker blocked(tree_);
    tree_->clear();
    groups_.clear();
    for (const auto &key : std::as_const(keys_)) addKey(key);
}

void RedisBrowserPane::addKey(const QByteArray &key) {
    QTreeWidgetItem *parent = nullptr;
    int position = 0;
    if (treeMode_->isChecked() && QString::fromUtf8(key).toUtf8() == key && !key.contains('\0')) {
        for (int depth = 0; depth < 8; ++depth) {
            const int separator = key.indexOf(':', position);
            if (separator < 0 || separator == position) break;
            const auto prefix = key.left(separator + 1);
            auto *group = groups_.value(prefix);
            if (!group) {
                group = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
                group->setText(0, keyLabel(key.mid(position, separator - position + 1)));
                group->setIcon(0, navidog::ui::quickActionIcon(Icon::Folder, false));
                group->setToolTip(0, "双击扫描此前缀");
                group->setData(0, prefixRole, prefix);
                groups_.insert(prefix, group);
            }
            parent = group;
            position = separator + 1;
        }
    }
    auto *item = parent ? new QTreeWidgetItem(parent) : new QTreeWidgetItem(tree_);
    item->setText(0, keyLabel(position < key.size() ? key.mid(position) : key));
    item->setToolTip(0, keyLabel(key));
    item->setData(0, keyRole, key);
    if (selected_ && *selected_ == key) tree_->setCurrentItem(item);
}

void RedisBrowserPane::showKey(QTreeWidgetItem *item) {
    if (!item || !item->data(0, keyRole).isValid()) return;
    auto key = item->data(0, keyRole).toByteArray();
    if (selected_ && *selected_ == key) return;
    const auto before = selected_;
    selected_ = std::move(key);
    if (!readKey({})) { selected_ = before; return; }
    selectedType_.clear();
    keyInfo_->setText(keyLabel(*selected_));
    minimumScore_->clear();
    maximumScore_->clear();
    descending_->setChecked(false);
    groupsButton_->hide();
    scoreFilters_->hide();
    model_->setResult({});
}

bool RedisBrowserPane::readKey(navidog::RedisValuePage page) {
    if (!selected_) return false;
    navidog::QueryExecutionOptions options;
    options.redisKey = selected_;
    options.redisValuePage = page;
    if (!run(std::move(options), Request::Preview)) return false;
    valuePage_ = std::move(page);
    valueCursor_.clear();
    json_->setChecked(false);
    base64_->setChecked(false);
    json_->hide();
    base64_->hide();
    nextValue_->hide();
    return true;
}

void RedisBrowserPane::showDetails(navidog::QueryResult result) {
    selectedType_ = result.redisType;
    QString ttl = "TTL 不可用";
    if (result.redisTtlMs)
        ttl = *result.redisTtlMs == -1 ? QStringLiteral("永久") : QString("TTL %1 ms").arg(*result.redisTtlMs);
    keyInfo_->setText(QString("%1 · %2 · %3").arg(keyLabel(*selected_), result.redisType, ttl));
    status_->setText(result.truncated || result.cellTruncated ? QStringLiteral("已显示限量预览") : QString{});
    valueCursor_ = result.redisNextCursor;
    nextValue_->setVisible(!valueCursor_.isEmpty());
    scoreFilters_->setVisible(result.redisType == "zset");
    groupsButton_->setVisible(result.redisType == "stream");
    groupsButton_->setText(valuePage_.streamGroups ? "查看消息" : "消费者组");
    if (result.redisType == "string" && valuePage_.cursor.isEmpty() &&
        !result.cellTruncated && !result.truncated && !result.rows.isEmpty()) {
        const auto raw = result.rows.first().first().toString().toUtf8();
        const auto document = QJsonDocument::fromJson(raw);
        if (!document.isNull()) {
            jsonText_ = QString::fromUtf8(document.toJson(QJsonDocument::Indented));
            json_->show();
        }
        const auto decoded = QByteArray::fromBase64Encoding(raw, QByteArray::AbortOnBase64DecodingErrors);
        if (decoded && !decoded.decoded.isEmpty() && decoded.decoded.toBase64() == raw) {
            decodedText_ = keyLabel(decoded.decoded);
            base64_->show();
        }
    }
    model_->setResult(std::move(result));
}

void RedisBrowserPane::showMaintenance() {
    using Op = navidog::RedisOperation;
    QMenu menu(this);
    const auto selected = selected_ ? QVector<QByteArray>{*selected_} : QVector<QByteArray>{};
    auto *edit = menu.addAction("编辑所选键…", this, [this, selected] { previewChange(Op::Edit, selected); });
    edit->setEnabled(!selected.isEmpty() && QStringList{"string", "hash", "list", "set", "zset", "stream"}.contains(selectedType_));
    menu.addAction("修改所选键 TTL…", this, [this, selected] { previewChange(Op::Expire, selected); })
        ->setEnabled(!selected.isEmpty());
    menu.addAction("删除所选键…", this, [this, selected] { previewChange(Op::Remove, selected); })
        ->setEnabled(!selected.isEmpty());

    const auto prefix = pattern_.endsWith('*') ? pattern_.chopped(1) : QByteArray{};
    const bool completePrefix = scanned_ && cursor_ == "0" && !limited_ && !oversized_ &&
        !keys_.isEmpty() && keys_.size() <= 200 && pattern_ == patternInput_->text().toUtf8() &&
        !prefix.isEmpty() && !prefix.contains('*') && !prefix.contains('?') && !prefix.contains('[') && !prefix.contains(char(0x5c));
    if (completePrefix) {
        const auto frozen = keys_;
        menu.addSeparator();
        menu.addAction("批量修改此前缀 TTL…", this, [this, frozen] { previewChange(Op::Expire, frozen); });
        menu.addAction("删除此前缀的键…", this, [this, frozen] { previewChange(Op::Remove, frozen); });
    }
    menu.exec(maintenance_->mapToGlobal(QPoint(0, maintenance_->height())));
}

void RedisBrowserPane::previewChange(navidog::RedisOperation operation, QVector<QByteArray> keys) {
    if (readOnly_ || keys.isEmpty() || pending_ != Request::None) return;
    change_ = {};
    change_.operation = operation;
    change_.keys = std::move(keys);
    navidog::QueryExecutionOptions options;
    options.redisOperation = navidog::RedisOperationRequest{};
    options.redisOperation->operation = navidog::RedisOperation::Snapshot;
    options.redisOperation->keys = change_.keys;
    run(std::move(options), Request::ChangePreview);
}

void RedisBrowserPane::confirmChange(const navidog::QueryResult &result) {
    using Op = navidog::RedisOperation;
    using Kind = navidog::RedisEditKind;
    if (result.truncated || result.redisSnapshots.isEmpty()) {
        status_->setText("键快照不完整。请缩小操作范围或刷新后重试。");
        return;
    }
    navidog::ui::Dialog dialog(this);
    dialog.setWindowTitle(change_.operation == Op::Edit ? "编辑 Redis 键"
                          : change_.operation == Op::Expire ? "修改 Redis TTL" : "确认删除 Redis 键");
    dialog.resize(645, 430);
    auto *layout = new QVBoxLayout(&dialog);
    auto *header = plainLabel(QString("%1 · db%2 · %3 个键已预览").arg(targetTitle_).arg(database)
                                                                  .arg(result.redisSnapshots.size()));
    header->setWordWrap(true);
    layout->addWidget(header);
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
    auto *field = new navidog::ui::TextInput;
    auto *score = new navidog::ui::TextInput;
    auto *value = new navidog::ui::MultiLineInput;
    auto *ttl = new navidog::ui::NumberInput;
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
    navidog::QueryExecutionOptions options;
    options.redisOperation = std::exchange(change_, {});
    run(std::move(options), Request::Apply);
}

void RedisBrowserPane::showChangeResult(navidog::QueryResult result) {
    const auto applied = result.affectedRows;
    status_->setText(result.error.isEmpty() ? QString("已应用 %1 个 Redis 变更").arg(applied) : result.error);
    navidog::ui::Dialog dialog(this);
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
    if (applied > 0) {
        selected_.reset();
        selectedType_.clear();
        model_->setResult({});
        keyInfo_->setText("数据已更新，请重新选择键或扫描");
    }
}

void RedisBrowserPane::updateControls() {
    const bool ready = pending_ == Request::None;
    maintenance_->setEnabled(ready && !readOnly_);
    scan_->setEnabled(ready);
    next_->setEnabled(ready && scanned_ && cursor_ != "0" && !limited_ &&
                      patternInput_->text().toUtf8() == pattern_);
    nextValue_->setEnabled(ready && !valueCursor_.isEmpty());
    groupsButton_->setEnabled(ready);
    scoreFilters_->setEnabled(ready);
    stop_->setEnabled(!ready);
    patternInput_->setEnabled(ready);
    tree_->setEnabled(ready);
    treeMode_->setEnabled(ready);
}

QJsonObject RedisBrowserPane::sessionState() const {
    return {{"kind", "redisBrowser"}, {"profileId", profileId}, {"database", database},
            {"pattern", patternInput_->text()}, {"prefixTree", treeMode_->isChecked()}};
}

void RedisBrowserPane::restoreView(const QJsonObject &data) {
    patternInput_->setText(data["pattern"].toString());
    treeMode_->setChecked(data["prefixTree"].toBool());
}

void RedisBrowserPane::disconnect() {
    service_.disconnectSession(profileId, database, sessionId_);
    pending_ = Request::None;
}
