#include "redis_workspace_tools.hpp"
#include "components.hpp"
#include "editor_completion.hpp"
#include "export_paths.hpp"
#include "quesail/redis_commands.hpp"
#include "message_dialog.hpp"
#include "query_session_controller.hpp"
#include "result_model.hpp"
#include "result_grid.hpp"

#include <QDialogButtonBox>
#include <QFontDatabase>
#include <QTabBar>
#include <QHeaderView>
#include <QKeyEvent>
#include <QListWidget>
#include <QScrollBar>
#include <QTableView>
#include <QTextCursor>
#include <algorithm>
#include <utility>

namespace {
using quesail::ui::Button;
using Icon = quesail::ui::QuickActionIcon;

bool sensitiveRedisCommand(const QString &command) {
    const auto parsed = quesail::parseRedisCommand(command);
    const auto verb = parsed.arguments.value(0).toUpper();
    const auto subcommand = parsed.arguments.value(1).toUpper();
    return verb == "AUTH" || verb == "HELLO" || (verb == "ACL" && subcommand == "SETUSER") ||
           (verb == "CONFIG" && subcommand == "SET") || verb == "MIGRATE";
}

QLabel *plainLabel(const QString &text = {}) {
    auto *label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

QTableView *resultsTable(ResultModel *&model, const QString &name) {
    auto *table = new QTableView;
    table->setObjectName(name);
    model = new ResultModel(table);
    table->setModel(model);
    table->setAlternatingRowColors(true);
    table->setEditTriggers(QAbstractItemView::NoEditTriggers);
    table->verticalHeader()->hide();
    table->horizontalHeader()->setStretchLastSection(true);
    return table;
}

quesail::ui::TextInput *textInput(const QString &name, const QString &placeholder, int maximum = 1024) {
    auto *input = new quesail::ui::TextInput;
    input->setObjectName(name);
    input->setPlaceholderText(placeholder);
    input->setAccessibleName(placeholder);
    input->setMaxLength(maximum);
    return input;
}

}
class RedisConsoleInput final : public quesail::ui::TextInput {
public:
    RedisConsoleInput(const quesail::ConnectionProfile &profile, const QString &database, QWidget *host)
        : TextInput(host), completion_([this] { return std::pair{text(), cursorPosition()}; }, this),
          suggestions_(new QListWidget(host)) {
        setObjectName("redisInlineInput");
        setAccessibleName("Redis 命令");
        setPlaceholderText("输入 Redis 命令，回车执行");
        setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
        setMaxLength(32768);
        suggestions_->setObjectName("redisInlineSuggestions");
        suggestions_->setAccessibleName("Redis 命令补全");
        suggestions_->setFont(font());
        suggestions_->setFocusPolicy(Qt::NoFocus);
        suggestions_->hide();
        completion_.setContext(profile.driver, database, {}, false);
        connect(&completion_, &SqlCompletionController::cleared, suggestions_, &QWidget::hide);
        connect(&completion_, &SqlCompletionController::ready, this, [this](const EditorCompletionResult &result) {
            if (!hasFocus() || isReadOnly()) return;
            if (showHint) showHint(result.status);
            candidates_ = result.items;
            suggestions_->clear();
            for (const auto &item : candidates_) suggestions_->addItem(item.label);
            if (candidates_.isEmpty()) {
                suggestions_->hide();
                return;
            }
            suggestions_->setCurrentRow(0);
            const auto anchor = mapTo(parentWidget(), QPoint{});
            const auto height = qMin(anchor.y(), qMin(6, int(candidates_.size())) *
                suggestions_->sizeHintForRow(0) + 2 * suggestions_->frameWidth());
            if (height <= 0) return;
            suggestions_->setGeometry(anchor.x(), anchor.y() - height, width(), height);
            suggestions_->show();
            suggestions_->raise();
        });
        connect(suggestions_, &QListWidget::itemClicked, this, [this](QListWidgetItem *item) {
            acceptSuggestion(suggestions_->row(item));
        });
        connect(this, &QLineEdit::cursorPositionChanged, this, [this] { completion_.invalidate(); });
        connect(this, &QLineEdit::textEdited, this, [this] {
            if (showHint) showHint({});
            QTimer::singleShot(0, this, [this] {
                if (hasFocus() && !isReadOnly()) completion_.request();
            });
        });
        connect(this, &QLineEdit::textChanged, this, [this](const QString &value) {
            if (value.isEmpty()) {
                completion_.invalidate();
                if (showHint) showHint({});
            }
        });
    }

    std::function<void()> execute;
    std::function<void(const QString &)> showHint;
    void remember(const QString &command) {
        if (!sensitiveRedisCommand(command) && (history_.isEmpty() || history_.last() != command)) {
            history_ << command;
            if (history_.size() > 100) history_.removeFirst();
        }
        historyPosition_ = history_.size();
        historyDraft_.clear();
    }
    void setRedisKeys(QVector<QByteArray> keys) { completion_.setRedisKeys(std::move(keys)); }

protected:
    void focusOutEvent(QFocusEvent *event) override {
        completion_.invalidate();
        QLineEdit::focusOutEvent(event);
    }
    void keyPressEvent(QKeyEvent *event) override {
        const auto key = event->key();
        const auto modifiers = event->modifiers();
        const bool enter = key == Qt::Key_Return || key == Qt::Key_Enter;
        if (!isReadOnly()) {
            if (key == Qt::Key_Space && (modifiers & (Qt::ControlModifier | Qt::MetaModifier))) {
                completion_.request(SqlCompletionController::Activation::Manual);
                return;
            }
            if (suggestions_->isVisible() && modifiers == Qt::NoModifier) {
                if (key == Qt::Key_Escape) {
                    completion_.invalidate();
                    return;
                }
                if (enter || key == Qt::Key_Tab) {
                    acceptSuggestion(suggestions_->currentRow());
                    return;
                }
                if (key == Qt::Key_Up || key == Qt::Key_Down) {
                    const int delta = key == Qt::Key_Down ? 1 : -1;
                    suggestions_->setCurrentRow(qBound(0, suggestions_->currentRow() + delta,
                                                      suggestions_->count() - 1));
                    return;
                }
            }
            if ((key == Qt::Key_Up || key == Qt::Key_Down) && modifiers == Qt::NoModifier && !history_.isEmpty()) {
                if (historyPosition_ == history_.size()) historyDraft_ = text();
                const int delta = key == Qt::Key_Up ? -1 : 1;
                historyPosition_ = qBound(0, historyPosition_ + delta, int(history_.size()));
                setText(historyPosition_ == history_.size() ? historyDraft_ : history_.at(historyPosition_));
                return;
            }
            if (enter && execute) {
                execute();
                return;
            }
        }
        QLineEdit::keyPressEvent(event);
    }

private:
    void acceptSuggestion(int index) {
        if (index < 0 || index >= candidates_.size()) return;
        const auto candidate = candidates_.at(index);
        auto contents = text();
        if (candidate.begin < 0 || candidate.end < candidate.begin || candidate.end > contents.size()) return;
        contents.replace(candidate.begin, candidate.end - candidate.begin, candidate.insertText);
        setText(contents);
        setCursorPosition(candidate.begin + candidate.cursor);
        completion_.invalidate();
    }

    SqlCompletionController completion_;
    QListWidget *suggestions_;
    QVector<EditorCompletionItem> candidates_;
    QStringList history_;
    QString historyDraft_;
    int historyPosition_ = 0;
};

RedisWorkspaceTools::RedisWorkspaceTools(QWidget *details, const quesail::ConnectionProfile &profile,
                                         quesail::QueryService &service, Resolve resolve,
                                         std::function<void(QVector<QByteArray>)> openExternal, QWidget *parent)
    : QTabWidget(parent), service_(&service), resolve_(std::move(resolve)), profileId_(profile.id),
      database_(profile.database.isEmpty() ? QStringLiteral("0") : profile.database),
      readOnly_(profile.readOnly), standalone_(!details) {
    setObjectName("redisWorkspaceTools");
    setDocumentMode(true);
    for (auto &id : sessions_) id = QuerySessionController::createLocalResultSessionId();
    if (details) addTab(details, quesail::ui::quickActionIcon(Icon::Key, false), "键详情");
    createConsole(profile, std::move(openExternal));
    if (standalone_) tabBar()->hide();
    else {
        createPubSub();
        createSlowLog();
    }
    connect(&service, &quesail::QueryService::completed, this, &RedisWorkspaceTools::completed);
}

RedisWorkspaceTools::~RedisWorkspaceTools() { disconnectSessions(); }

void RedisWorkspaceTools::disconnectSessions() {
    if (!standalone_) disconnectPubSub();
    for (const auto lane : {Console, SlowLog}) {
        if (service_) service_->disconnectSession(profileId_, database_, sessions_[lane]);
        sessions_[lane] = QuerySessionController::createLocalResultSessionId();
        busy_[lane] = false;
    }
}

void RedisWorkspaceTools::openConsole() {
    setCurrentIndex(standalone_ ? 0 : 1);
    input_->setFocus();
}

void RedisWorkspaceTools::runConsole() {
    sendConsole();
}

void RedisWorkspaceTools::setCommandDraft(const QString &draft) {
    if (!draft.contains('\n')) input_->setText(draft);
}

QString RedisWorkspaceTools::commandDraft() const {
    const auto command = input_->text();
    return sensitiveRedisCommand(command) ? QString{} : command;
}

void RedisWorkspaceTools::setKeys(QVector<QByteArray> keys) {
    if (keys_ == keys) return;
    keys_ = std::move(keys);
    input_->setRedisKeys(keys_);
}

bool RedisWorkspaceTools::submit(Lane lane, const QString &command, std::optional<Request> request) {
    if (!service_ || busy_[lane]) return false;
    const auto target = resolve_();
    if (!target) return false;
    return submitResolved(lane, *target, command, std::move(request));
}

bool RedisWorkspaceTools::submitResolved(Lane lane, quesail::ConnectionProfile profile, const QString &command,
                                         std::optional<Request> request, bool confirmedFlush) {
    if (!service_ || busy_[lane]) return false;
    profile.database = database_;
    profile.readOnly |= readOnly_;
    profile.advanced.initialSql.clear();
    quesail::QueryExecutionOptions options;
    options.sessionId = sessions_[lane];
    options.confirmedRedisFlush = confirmedFlush;
    options.redisOperation = std::move(request);
    quesail::QueryLimits limits;
    limits.maxRows = lane==Console ? consoleLimit_->value() : lane==SlowLog ? 500 : 128;
    limits.maxBytes = 2 * 1024 * 1024;
    limits.maxCellBytes = 8192;
    if (!service_->run(profile, command, limits, options)) return false;
    busy_[lane] = true;
    return true;
}

void RedisWorkspaceTools::createConsole(const quesail::ConnectionProfile &profile,
                                        std::function<void(QVector<QByteArray>)> openExternal) {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 2);
    auto *actions = new QHBoxLayout;
    quesail::ui::compactToolbarRow(actions, 0, 0, 0);
    if (readOnly_) actions->addWidget(plainLabel("只读"));
    consoleReplay_=new Button("重新运行", "redisConsoleReplay", Icon::Refresh);
    consoleReplay_->setEnabled(false);
    consoleReplay_->setToolTip("重新运行最近一次可重复的读取命令");
    actions->addWidget(consoleReplay_);
    connect(consoleReplay_,&Button::clicked,this,[this] { executeCommands(replayCommand_); });
    consoleLimit_=new quesail::ui::NumberInput;
    consoleLimit_->setObjectName("redisConsoleRowLimit");
    consoleLimit_->setAccessibleName("每条命令的返回行数上限");
    consoleLimit_->setRange(1,5000);
    consoleLimit_->setValue(128);
    actions->addWidget(plainLabel("行数上限"));
    actions->addWidget(consoleLimit_);
    actions->addStretch();
    if (openExternal) {
        auto *external = new Button("独立标签", "redisExternalConsole", Icon::NewQuery);
        connect(external, &Button::clicked, this, [this, openExternal = std::move(openExternal)] { openExternal(keys_); });
        actions->addWidget(external);
    }
    if (standalone_) {
        auto *batch = new Button("多条命令", "redisConsoleBatch", Icon::Run);
        connect(batch, &Button::clicked, this, [this] {
            if (busy_[Console]) return;
            quesail::ui::Dialog dialog(this);
            dialog.setWindowTitle("运行 Redis 命令");
            dialog.resize(580, 330);
            auto *layout = new QVBoxLayout(&dialog);
            auto *script = new quesail::ui::MultiLineInput;
            script->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
            script->setPlaceholderText("每行一条 Redis 命令");
            layout->addWidget(script, 1);
            auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
            buttons->button(QDialogButtonBox::Ok)->setText("运行");
            layout->addWidget(buttons);
            connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
            connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
            if (dialog.exec() == QDialog::Accepted) executeCommands(script->toPlainText().trimmed());
        });
        actions->addWidget(batch);
    }
    auto *clear = new Button("清屏", "redisClearConsole", Icon::Erase);
    actions->addWidget(clear);
    layout->addLayout(actions);
    console_ = new quesail::ui::MultiLineInput;
    console_->setObjectName("redisInlineConsole");
    console_->setAccessibleName("Redis 命令输出");
    console_->setReadOnly(true);
    console_->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    console_->setMaximumBlockCount(1000);
    console_->setStyleSheet("#redisInlineConsole { background: #152534; color: #deedf6; border: 1px solid #40576a; padding: 6px; }");
    outputTabs_=new QTabWidget;
    outputTabs_->setObjectName("redisConsoleOutputTabs");
    outputTabs_->addTab(console_,"输出");
    auto* resultPage=new QWidget;
    auto* resultLayout=new QVBoxLayout(resultPage);
    resultLayout->setContentsMargins(4,4,4,4);
    auto* resultToolbar=new QHBoxLayout;
    consoleResults_=new quesail::ui::Select;
    consoleResults_->setObjectName("redisConsoleResultPicker");
    consoleResults_->setAccessibleName("Redis 结果集");
    resultToolbar->addWidget(consoleResults_);
    consoleResultStatus_=plainLabel();
    resultToolbar->addWidget(consoleResultStatus_,1);
    resultLayout->addLayout(resultToolbar);
    auto* resultGrid=new quesail::ui::ObjectGrid;
    resultGrid->setObjectName("redisConsoleResultGrid");
    consoleResultModel_=new ResultModel(resultGrid);
    resultGrid->setModel(consoleResultModel_);
    quesail::ui::configureResultGrid(resultGrid);
    resultGrid->setColumnWidth(1,360);
    resultLayout->addWidget(resultGrid,1);
    auto* columns=new Button("字段筛选","redisResultColumns",Icon::Filter);
    connect(columns,&Button::clicked,this,[resultGrid] { quesail::ui::editResultColumns(*resultGrid); });
    resultToolbar->addWidget(columns);
    auto* jump=new Button("跳转列","redisResultJumpColumn",Icon::Search);
    connect(jump,&Button::clicked,this,[resultGrid] { quesail::ui::jumpToResultColumn(*resultGrid); });
    resultToolbar->addWidget(jump);
    auto* exportResult=new Button("导出","redisResultExport",Icon::Export);
    connect(exportResult,&Button::clicked,this,[this, context=quesail::ui::exportContext(profile,database_), driver=profile.driver] {
        const auto index=consoleResults_->currentIndex();
        if (index<0 || index>=resultPages_.size()) return;
        try {
            const auto path=quesail::ui::exportCachedResult(this,resultPages_[index],context,"Redis 命令结果",driver,{});
            if (!path.isEmpty()) consoleResultStatus_->setText("已提交导出任务");
        } catch (const std::exception& error) {
            consoleResultStatus_->setText(QString::fromUtf8(error.what()));
        }
    });
    resultToolbar->addWidget(exportResult);
    outputTabs_->addTab(resultPage,"表格");
    outputTabs_->setTabEnabled(1,false);
    layout->addWidget(outputTabs_,1);
    connect(consoleResults_, qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int index) {
        if (index<0 || index>=resultPages_.size()) {
            consoleResultModel_->setResult({});
            consoleResultStatus_->clear();
            return;
        }
        const auto& result=resultPages_[index];
        consoleResultModel_->setResult(result);
        consoleResultStatus_->setText(QString("%1 行%2").arg(result.rows.size()).arg(
            result.truncated || result.cellTruncated ? " · 已达到输出上限" : ""));
    });
    connect(clear,&Button::clicked,this,[this] {
        console_->clear();
        resultPages_.clear();
        consoleResults_->clear();
        outputTabs_->setTabEnabled(1,false);
    });

    auto *entry = new QHBoxLayout;
    auto *prompt = plainLabel(QString("db%1>").arg(database_));
    prompt->setObjectName("redisInlinePrompt");
    prompt->setFont(console_->font());
    entry->addWidget(prompt);
    auto *editor = new RedisConsoleInput(profile, database_, page);
    input_ = editor;
    editor->execute = [this] { sendConsole(); };
    entry->addWidget(editor, 1);
    consoleRun_ = new Button("运行", "redisInlineRun", Icon::Run);
    consoleStop_ = new Button("停止", "redisInlineStop", Icon::Stop);
    consoleStop_->setEnabled(false);
    connect(consoleRun_, &Button::clicked, this, &RedisWorkspaceTools::sendConsole);
    connect(consoleStop_, &Button::clicked, this, [this] {
        if (service_) service_->cancelQuery(profileId_, database_, sessions_[Console]);
    });
    entry->addWidget(consoleRun_);
    entry->addWidget(consoleStop_);
    layout->addLayout(entry);
    auto *hint = plainLabel();
    hint->setObjectName("redisInlineHint");
    hint->setFont(console_->font());
    hint->setMinimumHeight(hint->fontMetrics().height());
    layout->addWidget(hint);
    editor->showHint = [hint](const QString &detail) {
        hint->setText(detail.startsWith("Redis ") ? QString{} : detail);
    };
    addTab(page, quesail::ui::quickActionIcon(Icon::Terminal, false), "命令行");
}

void RedisWorkspaceTools::sendConsole() {
    executeCommands(input_->text().trimmed());
}

void RedisWorkspaceTools::executeCommands(const QString &command) {
    if (busy_[Console]) return;
    if (command.isEmpty()) return;
    if (command.toUtf8().size() > 65536) {
        appendConsole("命令超过 64 KiB", QColor("#ffc0a9"));
        return;
    }
    using Command = quesail::RedisConsoleCommand;
    const auto lines = command.split('\n');
    bool flushDatabase = false;
    bool flushInstance = false;
    bool canReplay=true;
    for (const auto &line : lines) {
        const auto parsed = quesail::parseRedisCommand(line);
        if (!parsed.error.isEmpty()) {
            appendConsole(parsed.error, QColor("#ffc0a9"));
            return;
        }
        if (!parsed.arguments.isEmpty())
            canReplay &= quesail::isRedisReadCommand(parsed.arguments) &&
                quesail::classifyRedisConsoleCommand(parsed)==Command::Ordinary;
        switch (quesail::classifyRedisConsoleCommand(parsed)) {
        case Command::FlushDatabase: flushDatabase = true; break;
        case Command::FlushInstance: flushInstance = true; break;
        case Command::SwitchDatabase:
        case Command::Ordinary: break;
        }
    }
    const auto target = resolve_();
    if (!target) return;
    const bool needsConfirmation = flushDatabase || flushInstance;
    if (needsConfirmation) {
        if (readOnly_ || target->readOnly) {
            appendConsole("Redis 只读连接不能执行清库。", QColor("#ffc0a9"));
            return;
        }
        QStringList commands;
        if (flushDatabase) commands << "FLUSHDB";
        if (flushInstance) commands << "FLUSHALL";
        const auto node = target->redis.mode == quesail::RedisMode::Cluster
            ? QStringLiteral("集群命令连接所在节点的")
            : target->redis.mode == quesail::RedisMode::Sentinel ? QStringLiteral("当前主节点的") : QString{};
        const auto scope = flushInstance ? QString("清空%1所有逻辑库的键。").arg(node)
                                         : QString("清空%1db%2 中的所有键。").arg(node, database_);
        const auto message = QString("%1（%2:%3）\n%4 将%5\n此操作无法撤销。")
            .arg(target->name, target->host).arg(target->port).arg(commands.join("、"), scope);
        if (quesail::ui::MessageDialog::warning(this, "确认 Redis 清库", message,
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) {
            appendConsole("已取消清库，命令未发送。");
            return;
        }
    }
    if (!submitResolved(Console, *target, command, {}, needsConfirmation)) {
        appendConsole("连接暂不可用，请稍后重试", QColor("#ffc0a9"));
        return;
    }
    replayCommand_=canReplay ? command : QString{};
    consoleReplay_->setEnabled(false);
    QStringList transcript;
    for (const auto &line : lines) {
        if (line.trimmed().isEmpty()) continue;
        const auto parsed = quesail::parseRedisCommand(line);
        const auto verb = parsed.arguments.value(0).toUpper();
        const auto shown = sensitiveRedisCommand(line) ? QString::fromLatin1(verb) + " ••••" : line;
        if (lines.size() == 1) input_->remember(line);
        transcript << QString("db%1> %2").arg(database_, shown);
    }
    appendConsole(transcript.join('\n'), QColor("#91dfcc"));
    input_->clear();
    input_->setReadOnly(true);
    consoleRun_->setEnabled(false);
    consoleStop_->setEnabled(true);
}

void RedisWorkspaceTools::appendConsole(const QString &text, const QColor &color) {
    auto cursor = console_->textCursor();
    cursor.movePosition(QTextCursor::End);
    QTextCharFormat style;
    style.setForeground(color.isValid() ? color : QColor("#deedf6"));
    cursor.insertText(text + '\n', style);
    constexpr int consoleBudget = 512 * 1024;
    const auto excess = console_->document()->characterCount() - consoleBudget;
    if (excess > 0) {
        QTextCursor trim(console_->document());
        trim.setPosition(excess, QTextCursor::KeepAnchor);
        trim.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
        trim.movePosition(QTextCursor::NextCharacter, QTextCursor::KeepAnchor);
        trim.removeSelectedText();
    }
    console_->verticalScrollBar()->setValue(console_->verticalScrollBar()->maximum());
}

void RedisWorkspaceTools::createPubSub() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 2);
    auto *header = new QHBoxLayout;
    pubStatus_ = plainLabel("未连接");
    pubStatus_->setObjectName("redisPubStatus");
    header->addWidget(pubStatus_, 1);
    pubConnect_ = new Button("连接", "redisPubConnect", Icon::Plug);
    header->addWidget(pubConnect_);
    layout->addLayout(header);
    connect(pubConnect_, &Button::clicked, this, [this] {
        if (pubConnected_) disconnectPubSub();
        else requestPubSub(Operation::PubSubOpen);
    });

    auto *channels = new QHBoxLayout;
    channel_ = textInput("redisPubChannel", "频道名称");
    subscribe_ = new Button("订阅频道", "redisSubscribe", Icon::Add);
    channels->addWidget(channel_, 1);
    channels->addWidget(subscribe_);
    layout->addLayout(channels);
    connect(subscribe_, &Button::clicked, this, [this] {
        if (!channel_->text().isEmpty()) requestPubSub(Operation::PubSubSubscribe, channel_->text().toUtf8());
    });
    auto *patterns = new QHBoxLayout;
    pattern_ = textInput("redisPubPattern", "频道模式，如 events:*");
    subscribePattern_ = new Button("订阅模式", "redisSubscribePattern", Icon::Add);
    patterns->addWidget(pattern_, 1);
    patterns->addWidget(subscribePattern_);
    layout->addLayout(patterns);
    connect(subscribePattern_, &Button::clicked, this, [this] {
        if (!pattern_->text().isEmpty()) requestPubSub(Operation::PubSubSubscribe, pattern_->text().toUtf8(), {}, true);
    });

    auto *messagesHeader = new QHBoxLayout;
    messagesHeader->addWidget(plainLabel("收到的消息"), 1);
    auto *clear = new Button("清空", "redisClearMessages", Icon::Erase);
    messagesHeader->addWidget(clear);
    layout->addLayout(messagesHeader);
    layout->addWidget(resultsTable(messages_, "redisMessageResults"), 1);
    messageBuffer_.columns = QStringList{"接收时间", "频道", "模式", "消息"};
    messages_->setResult(messageBuffer_);
    connect(clear, &Button::clicked, this, [this] {
        messageBuffer_.rows.clear();
        messages_->setResult(messageBuffer_);
    });

    auto *send = new QHBoxLayout;
    publishChannel_ = textInput("redisPublishChannel", "发布频道");
    message_ = textInput("redisPublishMessage", "消息内容", 32768);
    publish_ = new Button("发布", "redisPublish", Icon::Run);
    send->addWidget(publishChannel_, 1);
    send->addWidget(message_, 2);
    send->addWidget(publish_);
    layout->addLayout(send);
    connect(publish_, &Button::clicked, this, [this] {
        if (!publishChannel_->text().isEmpty())
            requestPubSub(Operation::PubSubPublish, publishChannel_->text().toUtf8(), message_->text().toUtf8());
    });
    addTab(page, quesail::ui::quickActionIcon(Icon::Network, false), "发布／订阅");
    pubTimer_.setInterval(300);
    connect(&pubTimer_, &QTimer::timeout, this, [this] {
        if (pubConnected_ && !busy_[PubSub]) requestPubSub(Operation::PubSubRead);
    });
    updatePubSubControls();
}

void RedisWorkspaceTools::requestPubSub(Operation op, QByteArray channel, QByteArray payload, bool pattern) {
    Request request;
    request.operation = op;
    request.field = std::move(channel);
    request.value = std::move(payload);
    request.number = pattern ? 1 : 0;
    if (busy_[PubSub]) {
        if (currentPubOp_ == Operation::PubSubRead && op != Operation::PubSubRead)
            queuedPubSub_ = std::move(request);
        return;
    }
    if (!submit(PubSub, {}, request)) {
        if (op != Operation::PubSubRead) pubStatus_->setText("连接暂不可用，请稍后重试");
        return;
    }
    currentPubOp_ = op;
    updatePubSubControls();
}

void RedisWorkspaceTools::disconnectPubSub() {
    pubTimer_.stop();
    queuedPubSub_.reset();
    if (service_) service_->disconnectSession(profileId_, database_, sessions_[PubSub]);
    sessions_[PubSub] = QuerySessionController::createLocalResultSessionId();
    busy_[PubSub] = false;
    pubConnected_ = false;
    pubStatus_->setText("未连接");
    updatePubSubControls();
}

void RedisWorkspaceTools::updatePubSubControls() {
    const bool opening = busy_[PubSub] && currentPubOp_ == Operation::PubSubOpen;
    const bool actionable = pubConnected_ && (!busy_[PubSub] || currentPubOp_ == Operation::PubSubRead);
    pubConnect_->setText(pubConnected_ ? "断开" : opening ? "连接中" : "连接");
    pubConnect_->setEnabled(!opening);
    subscribe_->setEnabled(actionable);
    subscribePattern_->setEnabled(actionable);
    publish_->setEnabled(actionable && !readOnly_);
    publishChannel_->setEnabled(!readOnly_);
    message_->setEnabled(!readOnly_);
}

void RedisWorkspaceTools::createSlowLog() {
    auto *page = new QWidget;
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(4, 6, 4, 2);
    auto *actions = new QHBoxLayout;
    quesail::ui::compactToolbarRow(actions, 0, 0, 0);
    actions->addWidget(plainLabel("条数"));
    slowCount_ = new quesail::ui::NumberInput;
    slowCount_->setAccessibleName("慢日志条数");
    slowCount_->setRange(1, 500);
    slowCount_->setValue(100);
    actions->addWidget(slowCount_);
    actions->addStretch();
    slowRun_ = new Button("读取慢日志", "redisLoadSlowLog", Icon::Refresh);
    actions->addWidget(slowRun_);
    layout->addLayout(actions);
    slowStatus_ = plainLabel("按需读取实例的慢日志");
    slowStatus_->setObjectName("redisSlowLogStatus");
    layout->addWidget(slowStatus_);
    layout->addWidget(resultsTable(slowLog_, "redisSlowLogResults"), 1);
    connect(slowRun_, &Button::clicked, this, [this] {
        Request request;
        request.operation = Operation::SlowLog;
        request.number = slowCount_->value();
        if (submit(SlowLog, {}, request)) {
            slowRun_->setEnabled(false);
            slowStatus_->setText("正在读取慢日志…");
        } else {
            slowStatus_->setText("连接暂不可用，请稍后重试");
        }
    });
    addTab(page, quesail::ui::quickActionIcon(Icon::Document, false), "慢日志");
}

void RedisWorkspaceTools::completed(const quesail::QueryOutcome &outcome) {
    const auto found = std::find(sessions_.cbegin(), sessions_.cend(), outcome.sessionId);
    if (found == sessions_.cend()) return;
    const auto lane = Lane(found - sessions_.cbegin());
    busy_[lane] = false;
    const auto &result = outcome.result;
    if (lane == Console) {
        input_->setReadOnly(false);
        consoleRun_->setEnabled(true);
        consoleStop_->setEnabled(false);
        consoleReplay_->setEnabled(!replayCommand_.isEmpty());
        resultPages_.clear();
        consoleResults_->clear();
        bool limited=false;
        for (const auto &part : outcome.results) {
            if (!part.error.isEmpty()) continue;
            limited|=part.truncated || part.cellTruncated;
            if (!part.columns.isEmpty()) resultPages_<<part;
            for (const auto &row : part.rows) {
                const auto value = row.value(1);
                appendConsole(value.isNull() ? QStringLiteral("(nil)") : value.toString(),
                    row.value(2).toString()=="error" ? QColor("#ff9b91") : QColor{});
            }
        }
        for (qsizetype index=0;index<resultPages_.size();++index)
            consoleResults_->addItem(QString("结果 %1").arg(index+1));
        consoleResults_->setVisible(resultPages_.size()>1);
        outputTabs_->setTabEnabled(1,!resultPages_.isEmpty());
        if (result.cancelled || !result.error.isEmpty())
            appendConsole(result.cancelled ? QStringLiteral("已停止") : result.error, QColor("#ff9b91"));
        else if (limited || result.truncated || result.cellTruncated)
            appendConsole("已达到输出上限");
        if (currentIndex() == (standalone_ ? 0 : 1)) input_->setFocus();
        return;
    }
    if (lane == SlowLog) {
        slowRun_->setEnabled(true);
        slowLog_->setResult(result);
        slowStatus_->setText(result.error.isEmpty() ? QString("共 %1 条").arg(result.rows.size()) : result.error);
        return;
    }
    const auto op = currentPubOp_;
    if (!result.rows.isEmpty()) {
        messageBuffer_.rows += result.rows;
        const auto extra = messageBuffer_.rows.size() - 200;
        if (extra > 0) messageBuffer_.rows.remove(0, extra);
        messages_->setResult(messageBuffer_);
    }
    if (outcome.sessionClosed || result.cancelled || (op == Operation::PubSubRead && !result.error.isEmpty()) ||
        (op == Operation::PubSubSubscribe && result.error.contains("已断开"))) {
        disconnectPubSub();
    } else if (result.error.isEmpty()) {
        if (op == Operation::PubSubOpen) {
            pubConnected_ = true;
            pubStatus_->setText("已连接");
        } else if (op == Operation::PubSubSubscribe) {
            pubStatus_->setText("已订阅");
            if (!pubTimer_.isActive()) pubTimer_.start();
        } else if (op == Operation::PubSubPublish) {
            pubStatus_->setText(QString("已发布 · %1 个接收者").arg(result.affectedRows));
        }
    }
    if (!result.error.isEmpty()) pubStatus_->setText(result.error);
    updatePubSubControls();
    if (const auto queued = std::exchange(queuedPubSub_, std::nullopt))
        requestPubSub(queued->operation, queued->field, queued->value, queued->number == 1);
}


RedisConsolePane::RedisConsolePane(const quesail::ConnectionProfile &profile, quesail::QueryService &service,
                                   RedisWorkspaceTools::Resolve resolve, QWidget *parent)
    : WorkspacePane(parent) {
    setObjectName("redisConsolePane");
    kind = quesail::WorkspaceTabKind::RedisConsole;
    profileId = profile.id;
    database = profile.database.isEmpty() ? QStringLiteral("0") : profile.database;
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(12, 8, 12, 8);
    tools_ = new RedisWorkspaceTools(nullptr, profile, service, std::move(resolve), {}, this);
    layout->addWidget(tools_);
}

QJsonObject RedisConsolePane::sessionState() const {
    return {{"kind", "redisConsole"}, {"profileId", profileId}, {"database", database},
            {"commandDraft", tools_->commandDraft()}};
}

void RedisConsolePane::focusCommand() { tools_->openConsole(); }
void RedisConsolePane::runCommand() { tools_->runConsole(); }
void RedisConsolePane::setDraft(const QString &draft) { tools_->setCommandDraft(draft); }
void RedisConsolePane::setKeys(QVector<QByteArray> keys) { tools_->setKeys(std::move(keys)); }
void RedisConsolePane::disconnect() { tools_->disconnectSessions(); }
