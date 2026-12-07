#include "ai_assistant.hpp"
#include "ai_model_dialog.hpp"
#include "quesail/ai_agent.hpp"
#include "quesail/agent_review.hpp"
#include "components.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/ai_completion.hpp"
#include "quesail/local_store.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/ai_skills.hpp"
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QCompleter>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QListView>
#include <QMenu>
#include <QStackedWidget>
#include <QStringListModel>
#include <QTextBlock>
#include <QTextBrowser>
#include <QDir>
#include <QDateTime>
#include <QFileDialog>
#include <QRegularExpression>
#include <QUuid>
#include <QJsonDocument>
#include <QKeySequence>
#include <QLabel>
#include <QSignalBlocker>
#include <QSaveFile>
#include <QScrollArea>
#include <QTabWidget>
#include <QTimer>
#include <QVBoxLayout>
#include <algorithm>

namespace {
using namespace quesail;
using namespace quesail::ui;

QLabel *plainLabel(const QString &text = {}) {
    auto *label = new QLabel(text);
    label->setTextFormat(Qt::PlainText);
    label->setWordWrap(true);
    return label;
}

QString contextTitle(const AiQueryContext &context) {
    QStringList parts;
    const auto database = isFileDatabase(context.driver) ? QFileInfo(context.database).fileName() : context.database;
    for (const auto &part : {context.profileName, database, context.schema})
        if (!part.isEmpty() && !parts.contains(part))
            parts.append(part);
    return parts.join(" / ");
}

bool isMentionable(const MetadataObject &object, const QString &schema) {
    return (schema.isEmpty() || schema == object.schema) &&
        (object.kind == "table" || object.kind == "view" || object.kind == "materializedView" ||
         object.kind == "materialized_view" || object.kind == "foreignTable");
}

QJsonObject schemaContext(const MetadataSnapshotPtr &metadata, const QString &schema,
                          const QStringList &mentions) {
    QJsonArray objects;
    bool truncated = false;
    int charactersLeft = 18000;
    if (!metadata || !metadata->usable())
        return {};
    for (const auto &object : metadata->objects) {
        if (!isMentionable(object, schema) ||
            (!mentions.isEmpty() && !mentions.contains(object.name, Qt::CaseInsensitive) &&
             !mentions.contains(object.schema + '.' + object.name, Qt::CaseInsensitive)))
            continue;
        const auto json = agentMetadataObject(object, true);
        const auto size = QJsonDocument(json).toJson(QJsonDocument::Compact).size();
        if (size > charactersLeft || objects.size() >= 32) {
            truncated = true;
            break;
        }
        charactersLeft -= size;
        objects.append(json);
    }
    return {{"objects", objects}, {"truncated", truncated || !metadata->tablesComplete || !metadata->columnsComplete}};
}

using Icon = QuickActionIcon;

PushButton *iconButton(Icon icon, const QString &label) {
    auto *button = new PushButton(quickActionIcon(icon, false), {});
    button->setProperty("aiIconButton", true);
    button->setIconSize(QSize(16, 16));
    button->setFixedSize(28, 28);
    button->setToolTip(label);
    button->setAccessibleName(label);
    return button;
}

class ChatDocument final : public QTextDocument {
public:
    using QTextDocument::QTextDocument;

protected:
    QVariant loadResource(int, const QUrl &) override { return {}; }
};

class ChatReply final : public QTextBrowser {
public:
    ChatReply() {
        setReadOnly(true);
        setOpenLinks(false);
        setOpenExternalLinks(false);
        setFrameShape(QFrame::NoFrame);
        setDocument(new ChatDocument(this));
        document()->setDocumentMargin(12);
    }

    void render(const QString &markdown) {
        document()->setMarkdown(markdown, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) | QTextDocument::MarkdownNoHTML);
        const auto codeFont = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        for (auto block = document()->begin(); block.isValid(); block = block.next()) {
            const auto format = block.blockFormat();
            if (!format.hasProperty(QTextFormat::BlockCodeFence) && !format.hasProperty(QTextFormat::BlockCodeLanguage))
                continue;
            QTextCursor cursor(block);
            auto codeBlock = format;
            codeBlock.setBackground(palette().brush(QPalette::AlternateBase));
            codeBlock.setLeftMargin(8);
            codeBlock.setNonBreakableLines(false);
            cursor.setBlockFormat(codeBlock);
            cursor.select(QTextCursor::BlockUnderCursor);
            QTextCharFormat code;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
            code.setFontFamilies({codeFont.family()});
#else
            code.setFontFamily(codeFont.family());
#endif
            cursor.mergeCharFormat(code);
        }
    }

protected:
    QVariant loadResource(int, const QUrl &) override { return {}; }
};

class ChatQuestion final : public MultiLineInput {
public:
    explicit ChatQuestion(std::function<QStringList(const QString &)> candidates,
                          std::function<void()> acceptMention)
        : choices(this), completion(this), acceptMention_(std::move(acceptMention)) {
        completion.setModel(&choices);
        completion.setWidget(this);
        completion.setCaseSensitivity(Qt::CaseInsensitive);
        completion.setCompletionMode(QCompleter::UnfilteredPopupCompletion);
        completion.setMaxVisibleItems(7);
        auto *popup = new QListView;
        popup->setObjectName("aiObjectSuggestions");
        popup->setAccessibleName("可引用的表和视图");
        popup->setUniformItemSizes(true);
        completion.setPopup(popup);
        connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this, candidates] {
            const auto token = mentionAtCursor();
            if (!hasFocus() || isReadOnly() || token.isNull()) {
                completion.popup()->hide();
                return;
            }
            const auto matches = candidates(token);
            if (matches.isEmpty()) {
                completion.popup()->hide();
                return;
            }
            choices.setStringList(matches);
            completion.setCompletionPrefix(token);
            auto rect = cursorRect();
            rect.setLeft(0);
            rect.setWidth(viewport()->width());
            completion.complete(rect);
            completion.popup()->setCurrentIndex(completion.completionModel()->index(0, 0));
        });
        connect(&completion, qOverload<const QString &>(&QCompleter::activated), this, &ChatQuestion::applyMention);
    }

protected:
    void keyPressEvent(QKeyEvent *event) override {
        auto *popup = completion.popup();
        if (popup->isVisible() && event->modifiers() == Qt::NoModifier &&
            (event->key() == Qt::Key_Return || event->key() == Qt::Key_Enter || event->key() == Qt::Key_Tab)) {
            const auto selected = popup->currentIndex();
            if (selected.isValid()) {
                applyMention(selected.data().toString());
                event->accept();
                return;
            }
        }
        MultiLineInput::keyPressEvent(event);
    }

private:
    void applyMention(const QString &name) {
        const auto token = mentionAtCursor();
        if (name.isEmpty() || token.isNull())
            return;
        completion.popup()->hide();
        auto cursor = textCursor();
        cursor.setPosition(cursor.position() - token.size(), QTextCursor::KeepAnchor);
        cursor.insertText(name + ' ');
        acceptMention_();
    }

    QString mentionAtCursor() const {
        const auto cursor = textCursor();
        if (cursor.hasSelection())
            return {};
        const auto prefix = cursor.block().text().left(cursor.positionInBlock()).right(256);
        static const QRegularExpression mention(QStringLiteral(R"((?:^|\s)@([\p{L}\p{N}_$.]*)$)"));
        const auto match = mention.match(prefix);
        if (!match.hasMatch())
            return {};
        return match.capturedLength(1) ? match.captured(1) : QStringLiteral("");
    }

    QStringListModel choices;
    QCompleter completion;
    std::function<void()> acceptMention_;
};


}

AiAssistant::AiAssistant(const QString &directory, Context context, Profiles profiles, OpenDraft openDraft,
                         ExecuteReview executeReview, Credentials credentials, QHash<QString, AiProfileSecrets> &sessionSecrets,
                         std::function<void()> modelPreferences, std::function<void()> mcpPreferences, QWidget *parent)
    : QDockWidget("AI 助手", parent), directory_(directory), sessionSecrets_(sessionSecrets),
      modelPreferences_(std::move(modelPreferences)), mcpPreferences_(std::move(mcpPreferences)), context_(std::move(context)),
      profiles_(std::move(profiles)), openDraft_(std::move(openDraft)), executeReview_(std::move(executeReview)),
      credentials_(std::move(credentials)), client_(new AiCompletion(this)),
      agent_(new AiAgent(this)), local_(new AiLocalCli(this)) {
    setObjectName("aiAssistant");
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    auto *pages = new QTabWidget(this);
    pages->setDocumentMode(true);
    pages->addTab(createQuestionPage(), quickActionIcon(Icon::Message, false), "SQL 问答");
    pages->addTab(createToolsPage(), quickActionIcon(Icon::Terminal, false), "本地工具");
    setWidget(pages);
    setMinimumWidth(335);

    sessionId_ = QUuid::createUuid().toString(QUuid::Id128);
    try {
        const auto workspace = localStorePath(directory_);
        models_ = loadAiProfiles(workspace);
        chatPreferences_ = loadAiAssistantPreferences(workspace);
        applyChatFont();
        mode_->setCurrentIndex(chatPreferences_.startInAgent ? 1 : 0);
        loadHistory();
    } catch (const std::exception &) {
        setStatus("部分 AI 本地设置无法读取。");
    }
    refreshModelPicker();
    connect(client_, &AiCompletion::completed, this, &AiAssistant::complete);
    connect(client_, &AiCompletion::failed, this, &AiAssistant::fail);
    connect(client_, &AiCompletion::replied, this, [this](const QJsonObject &message) {
        if (!message.value("tool_calls").toArray().isEmpty())
            fail("问答模式收到了工具调用。请选择只读 Agent 后重试。");
    });
    connect(agent_, &AiAgent::completed, this, &AiAssistant::complete);
    connect(agent_, &AiAgent::failed, this, &AiAssistant::fail);
    connect(local_, &AiLocalCli::completed, this, &AiAssistant::complete);
    connect(local_, &AiLocalCli::failed, this, &AiAssistant::fail);
    const auto retry = [this](int attempt, int delay) {
        const auto text = QString("模型服务暂时不可用 · %1 秒后第 %2 次重试").arg(delay / 1000.0, 0, 'g', 3).arg(attempt);
        setStatus(text);
        trace_->appendPlainText(text);
    };
    connect(client_, &AiCompletion::retryScheduled, this, retry);
    connect(agent_, &AiAgent::retryScheduled, this, retry);
    connect(agent_, &AiAgent::toolFinished, this, [this](const QString &name, const QJsonObject &result) {
        trace_->appendPlainText(name);
        trace_->appendPlainText(QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Indented)));
    });
    connect(local_, &AiLocalCli::toolObserved, this, [this](const QString &name, const QJsonObject &arguments) {
        trace_->appendPlainText(name + "\n" + QString::fromUtf8(QJsonDocument(arguments).toJson(QJsonDocument::Indented)));
    });
    auto *refresh = new QTimer(this);
    refresh->setInterval(650);
    connect(refresh, &QTimer::timeout, this, &AiAssistant::refreshContext);
    connect(this, &QDockWidget::visibilityChanged, this, [this, refresh](bool visible) {
        if (visible) {
            refreshContext();
            refresh->start();
        } else {
            refresh->stop();
        }
    });
    refreshContext();
}

bool AiAssistant::isBusy() const {
    return pending_.has_value();
}

void AiAssistant::complete(const QString &answer) {
    finishTurn(answer);
}

void AiAssistant::finishTurn(const QString &answer, const QString &error) {
    if (!pending_)
        return;
    pending_->answer = answer;
    pending_->error = error;
    pending_->trace = trace_->toPlainText().left(32000);
    turns_.append(std::move(*pending_));
    pending_.reset();
    {
        const QSignalBlocker blocker(history_);
        if (turns_.size() > 50) {
            turns_.removeFirst();
            history_->removeItem(0);
        }
        const auto title = turns_.back().question.simplified();
        history_->addItem((error.isEmpty() ? QString{} : QStringLiteral("未完成 · ")) +
                          (title.size() > 48 ? title.left(48) + QStringLiteral("…") : title));
        history_->setCurrentIndex(turns_.size() - 1);
    }
    history_->setEnabled(true);
    setBusy(false);
    displayTurn(history_->currentIndex());
    if (!error.isEmpty())
        question_->setPlainText(turns_.back().question);
    saveHistory();
}

void AiAssistant::fail(const QString &error) {
    finishTurn({}, error);
}

void AiAssistant::refreshModelPicker() {
    const QSignalBlocker blocker(modelPicker_);
    modelPicker_->clear();
    for (const auto &profile : std::as_const(models_.entries)) {
        auto title = profile.name + QStringLiteral(" · ") + aiProfileProviderLabel(profile);
        if (!profile.model.isEmpty())
            title += QStringLiteral(" · ") + profile.model;
        modelPicker_->addItem(quickActionIcon(profile.provider == AiProviderKind::Api ? Icon::Network : Icon::Terminal, false),
                              title, profile.id);
    }
    if (modelPicker_->count())
        modelPicker_->insertSeparator(modelPicker_->count());
    modelPicker_->addItem(quickActionIcon(Icon::Settings, false), "管理 AI 模型");
    const auto *profile = activeAiProfile(models_);
    modelPicker_->setCurrentIndex(profile ? modelPicker_->findData(profile->id) : 0);
    modelPicker_->setToolTip(modelPicker_->currentText());
    modelPicker_->setEnabled(!isBusy());
}

void AiAssistant::includeEditorSelection(bool fixError) {
    if (isBusy()) {
        setStatus("请等待当前请求结束，或先停止请求。");
        return;
    }
    auto source = context_();
    if (fixError ? source.error.isEmpty() || source.failedSql.isEmpty() : source.selection.isEmpty()) {
        setStatus(fixError ? "当前没有可附加的执行错误。" : "请先在 SQL 编辑器中选择文本。");
        return;
    }
    if (fixError)
        source.selection = std::move(source.failedSql);
    else
        source.error.clear();
    source.failedSql.clear();
    source.result = {};
    editorAttachment_ = std::move(source);
    fixingError_ = fixError;
    includeSelection_->setChecked(false);
    includeError_->setChecked(false);
    includeResultOverride_.reset();
    includeResult_->setChecked(false);
    includeHistory_->setChecked(false);
    if (fixError) {
        mode_->setCurrentIndex(0);
        task_->setCurrentIndex(task_->findText("修复 SQL"));
        if (question_->toPlainText().trimmed().isEmpty())
            question_->setPlainText("请解释这个执行错误，并给出修正后的 SQL 草稿。");
    }
    refreshContext();
    question_->setFocus();
}

AiQueryContext AiAssistant::requestContext() const {
    return editorAttachment_ ? *editorAttachment_ : context_();
}

bool AiAssistant::hasEditorAttachment() const { return editorAttachment_.has_value(); }

void AiAssistant::removeEditorAttachment() {
    editorAttachment_.reset();
    fixingError_ = false;
    includeResultOverride_.reset();
    refreshContext();
}

void AiAssistant::removeFileAndSkill() {
    fileName_.clear();
    fileBody_.clear();
    skillName_.clear();
    skillBody_.clear();
    updateAttachmentSummary();
}

void AiAssistant::loadHistory() {
    const auto workspace = localStorePath(directory_);
    if (!QFileInfo(workspace).isFile() || LocalStore(workspace).document("ai-save-history-v2").value_or("0") != "1")
        return;
    const QSignalBlocker historySignals(history_);
    const QSignalBlocker settingsSignals(keepHistory_);
    keepHistory_->setChecked(true);
    const auto saved = QJsonDocument::fromJson(readWorkspaceSecret(workspace, "ai-history-v2")).array();
    for (const auto &record : saved) {
        const auto row = record.toObject();
        Turn turn;
        turn.context.profileId = row.value("connection").toString();
        turn.context.profileName = row.value("connectionName").toString();
        turn.context.identity = row.value("identity").toString();
        turn.context.database = row.value("database").toString();
        turn.context.schema = row.value("schema").toString();
        turn.modelId = row.value("model").toString();
        turn.session = row.value("session").toString();
        turn.question = row.value("question").toString();
        turn.answer = row.value("answer").toString();
        turn.timestamp = row.value("time").toString();
        turn.error = row.value("error").toString();
        if (turn.question.isEmpty() || (turn.answer.isEmpty() && turn.error.isEmpty()))
            continue;
        history_->addItem((turn.error.isEmpty() ? QString{} : QStringLiteral("未完成 · ")) + turn.question.simplified().left(48));
        turns_.append(std::move(turn));
    }
    history_->setEnabled(!turns_.isEmpty());
    history_->setCurrentIndex(chatPreferences_.restoreLastTurn ? int(turns_.size()) - 1 : -1);
    if (chatPreferences_.restoreLastTurn && !turns_.isEmpty())
        displayTurn(turns_.size() - 1);
}

void AiAssistant::saveHistory() {
    const auto workspace = localStorePath(directory_);
    try {
        QJsonArray history;
        int budget = 56000;
        if (keepHistory_->isChecked()) {
            for (int index = turns_.size() - 1; index >= 0; --index) {
                const auto &turn = turns_.at(index);
                const auto &context = turn.context;
                const QJsonObject item{{"connection", context.profileId}, {"connectionName", context.profileName},
                    {"identity", context.identity}, {"database", context.database}, {"schema", context.schema},
                    {"model", turn.modelId}, {"session", turn.session}, {"question", turn.question},
                    {"answer", turn.answer.left(18000)}, {"time", turn.timestamp}, {"error", turn.error}};
                const auto size = QJsonDocument(item).toJson(QJsonDocument::Compact).size() + 1;
                if (size > budget)
                    break;
                budget -= size;
                history.prepend(item);
            }
        }
        writeWorkspaceSecret(workspace, "ai-history-v2",
            history.isEmpty() ? QByteArray{} : QJsonDocument(history).toJson(QJsonDocument::Compact));
        LocalStore(workspace).putDocument("ai-save-history-v2", keepHistory_->isChecked() ? "1" : "0");
    } catch (const std::exception &) {
        setStatus("问答历史无法保存到本地加密存储。");
    }
}

void AiAssistant::attachFile() {
    if (isBusy())
        return;
    const auto path = QFileDialog::getOpenFileName(this, "附带 SQL 文件", {}, "SQL (*.sql);;文本 (*.txt)");
    if (path.isEmpty())
        return;
    const QFileInfo info(path);
    QFile file(path);
    if (!info.isFile() || !file.open(QIODevice::ReadOnly)) {
        setStatus("无法读取所选 SQL 文件。");
        return;
    }
    const auto bytes = file.read(16001);
    const auto text = QString::fromUtf8(bytes);
    if (bytes.size() > 16000 || text.toUtf8() != bytes || bytes.contains('\0')) {
        setStatus("请选择 16 KB 以内的 UTF-8 SQL 文件。");
        return;
    }
    fileName_ = info.fileName();
    fileBody_ = text;
    updateAttachmentSummary();
}

void AiAssistant::chooseSkill() {
    if (isBusy())
        return;
    const auto additional = chatPreferences_.useCustomSkillDirectory ? chatPreferences_.skillDirectory : QString{};
    const auto catalog = discoverAiSkills(defaultAiSkillRoots(additional));
    Dialog dialog(this);
    dialog.setWindowTitle("选择 Agent Skill");
    QVBoxLayout layout(&dialog);
    auto *skillPath = plainLabel();
    auto *description = plainLabel();
    Select choices;
    choices.setAccessibleName("Skill");
    PushButton remove("移除所选 Skill");
    FormButtons buttons(&dialog);
    layout.addWidget(skillPath);
    layout.addWidget(&choices);
    layout.addWidget(description);
    layout.addWidget(&remove);
    layout.addWidget(&buttons);
    const auto showDescription = [&] {
        description->setText(choices.currentIndex() < 0 ? "默认目录 ~/.agents/skills 中暂时没有可用 Skill。" :
               catalog.at(choices.currentIndex()).description);
        buttons.button(QDialogButtonBox::Save)->setEnabled(choices.currentIndex() >= 0);
    };
    for (const auto &item : catalog)
        choices.addItem(item.name + " · " + QFileInfo(item.directory).fileName());
    skillPath->setText(additional.isEmpty() ? "搜索默认 Skill 目录" : "附加目录 · " + additional);
    showDescription();
    connect(&choices, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [&](int) { showDescription(); });
    connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(&buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto entry = catalog.at(choices.currentIndex());
        const auto body = readAiSkill(entry);
        if (body.isEmpty() || body.toUtf8().size() > 24000) {
            description->setText("Skill 已不可读或超过 24 KB。");
            return;
        }
        skillName_ = entry.name;
        skillBody_ = body;
        dialog.accept();
    });
    connect(&remove, &QPushButton::clicked, &dialog, [&] {
        skillName_.clear();
        skillBody_.clear();
        dialog.accept();
    });
    if (dialog.exec() == QDialog::Accepted) {
        updateAttachmentSummary();
    }
}

void AiAssistant::exportTurn() {
    const int index = history_->currentIndex();
    if (index < 0 || index >= turns_.size()) {
        setStatus("请选择要导出的问答。");
        return;
    }
    const auto &turn = turns_.at(index);
    const auto target = QFileDialog::getSaveFileName(this, "导出 AI 回复", "quesail-answer.md", "Markdown (*.md)");
    if (target.isEmpty())
        return;
    QSaveFile file(target);
    const auto markdown = QString("# Quesail AI\n\n%1 · %2\n\n%3\n")
        .arg(contextTitle(turn.context), turn.timestamp, turn.error.isEmpty() ? turn.answer : turn.error).toUtf8();
    if (file.open(QIODevice::WriteOnly) && file.write(markdown) == markdown.size() && file.commit())
        setStatus("已导出当前回复。");
    else
        setStatus("无法写入 Markdown 文件。");
}

QWidget *AiAssistant::createQuestionPage() {
    auto *page = new QWidget(this);
    page->setObjectName("aiConversation");
    page->setStyleSheet(R"(
        QWidget#aiConversation, QWidget#aiReplyPage { background: palette(base); }
        QFrame#aiHeader { border-bottom: 1px solid #dbe5ee; }
        QLabel[aiSecondary="true"] { color: #526c81; }
        QLabel#aiAsked { background: #eaf2f8; color: #18324b; padding: 8px 10px; border-radius: 7px; }
        QLabel#aiStatus { color: #526c81; padding: 0 4px; }
        QFrame#aiComposer { background: #f4f8fb; border: 1px solid #cbdbe8; border-radius: 9px; }
        QPushButton[aiIconButton="true"] { border: 1px solid transparent; border-radius: 5px; background: transparent; padding: 0; }
        QPushButton[aiIconButton="true"]:hover { background: #e1ecf5; }
        QPushButton[aiIconButton="true"]:focus { border-color: #4787b6; }
        QPushButton[aiIconButton="true"]:checked { background: #d8e8f5; }
        QComboBox#aiHistory { background: transparent; }
    )");
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *header = new QFrame;
    header->setObjectName("aiHeader");
    auto *historyRow = new QHBoxLayout(header);
    historyRow->setContentsMargins(9, 5, 9, 5);
    historyRow->setSpacing(3);
    history_ = new Select;
    history_->setObjectName("aiHistory");
    history_->setAccessibleName("问答记录");
    history_->setPlaceholderText("新对话");
    history_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    history_->setMinimumContentsLength(7);
    history_->setEnabled(false);
    copy_ = iconButton(Icon::Copy, "复制 Markdown");
    export_ = iconButton(Icon::Export, "导出 Markdown");
    copy_->setEnabled(false);
    export_->setEnabled(false);
    newChat_ = iconButton(Icon::Add, "新对话");
    newChat_->setObjectName("aiNewChat");
    clear_ = iconButton(Icon::Erase, "清空问答记录");
    clear_->setObjectName("aiClearHistory");
    clear_->setEnabled(false);
    QPushButton *traceButton = iconButton(Icon::Tasks, "显示执行过程");
    traceButton->setObjectName("aiTraceToggle");
    traceButton->setCheckable(true);
    traceButton->hide();
    historyRow->addWidget(history_, 1);
    for (auto *button : {newChat_, clear_, traceButton, export_})
        historyRow->addWidget(button);
    layout->addWidget(header);
    connect(history_, qOverload<int>(&QComboBox::currentIndexChanged), this, &AiAssistant::displayTurn);

    results_ = new QStackedWidget;
    empty_ = new QWidget;
    auto *emptyLayout = new QVBoxLayout(empty_);
    emptyLayout->setContentsMargins(18, 0, 18, 0);
    emptyLayout->setSpacing(9);
    auto *symbol = new QLabel;
    symbol->setPixmap(quickActionIcon(Icon::Message, false).pixmap(32, 32));
    auto *emptyTitle = plainLabel("有什么 SQL 或数据库问题？");
    emptyTitle->setStyleSheet("font-weight:600;");
    auto *emptyHint = plainLabel("可以询问表结构、解释 SQL，或生成查询草稿。");
    emptyHint->setProperty("aiSecondary", true);
    emptyTitle->setAlignment(Qt::AlignHCenter);
    emptyHint->setAlignment(Qt::AlignHCenter);
    emptyLayout->addStretch();
    emptyLayout->addWidget(symbol, 0, Qt::AlignHCenter);
    emptyLayout->addWidget(emptyTitle);
    emptyLayout->addWidget(emptyHint);
    emptyLayout->addStretch();

    replyPage_ = new QWidget;
    replyPage_->setObjectName("aiReplyPage");
    auto *replyLayout = new QVBoxLayout(replyPage_);
    replyLayout->setContentsMargins(10, 10, 10, 6);
    replyLayout->setSpacing(5);
    asked_ = plainLabel();
    asked_->setObjectName("aiAsked");
    asked_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    replyLayout->addWidget(asked_, 0, Qt::AlignRight);
    answer_ = new ChatReply;
    answer_->setObjectName("aiResponse");
    answer_->setAccessibleName("AI 回复");
    answer_->setPlaceholderText("正在等待回复");
    replyLayout->addWidget(answer_, 1);

    openSql_ = new PushButton(quickActionIcon(Icon::NewQuery, false), "打开 SQL 草稿");
    openSql_->setObjectName("aiOpenDraft");
    openSql_->setEnabled(false);
    openSql_->setToolTip("把 SQL 放入与原请求连接、数据库和模式匹配的查询编辑器");
    auto *replyActions = new QWidget;
    auto *replyRow = new QHBoxLayout(replyActions);
    replyRow->setContentsMargins(0, 0, 0, 0);
    replyRow->addWidget(openSql_);
    replyRow->addStretch();
    replyRow->addWidget(copy_);
    replyActions->hide();
    replyLayout->addWidget(replyActions);

    trace_ = new MultiLineInput;
    trace_->setReadOnly(true);
    trace_->setObjectName("aiToolTrace");
    trace_->setAccessibleName("执行过程");
    trace_->document()->setMaximumBlockCount(4000);
    results_->addWidget(empty_);
    results_->addWidget(replyPage_);
    results_->addWidget(trace_);
    layout->addWidget(results_, 1);
    connect(traceButton, &QPushButton::toggled, this, [this](bool shown) {
        results_->setCurrentWidget(shown ? static_cast<QWidget *>(trace_) : replyPage_);
    });
    connect(trace_, &QPlainTextEdit::textChanged, this, [this, traceButton] {
        const bool hasTrace = !trace_->document()->isEmpty();
        traceButton->setVisible(hasTrace);
        if (!hasTrace)
            traceButton->setChecked(false);
    });
    connect(results_, &QStackedWidget::currentChanged, this, [this, traceButton](int) {
        const QSignalBlocker blocker(traceButton);
        traceButton->setChecked(results_->currentWidget() == trace_);
    });
    connect(answer_, &QTextEdit::textChanged, this, [this, replyActions] {
        replyActions->setVisible(!answer_->document()->isEmpty() && !isBusy() && history_->currentIndex() >= 0);
    });
    connect(copy_, &QPushButton::clicked, this, [this] {
        const auto index = history_->currentIndex();
        if (index >= 0 && index < turns_.size()) {
            const auto &turn = turns_.at(index);
            QApplication::clipboard()->setText(turn.error.isEmpty() ? turn.answer : turn.error);
        }
    });
    connect(export_, &QPushButton::clicked, this, &AiAssistant::exportTurn);

    auto *footer = new QWidget;
    auto *footerLayout = new QVBoxLayout(footer);
    footerLayout->setContentsMargins(10, 2, 10, 10);
    footerLayout->setSpacing(4);
    status_ = plainLabel();
    status_->setObjectName("aiStatus");
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    status_->hide();
    footerLayout->addWidget(status_);
    auto *composer = new QFrame;
    composer->setObjectName("aiComposer");
    auto *composerLayout = new QVBoxLayout(composer);
    composerLayout->setContentsMargins(7, 5, 7, 6);
    composerLayout->setSpacing(3);
    auto *scopeRow = new QHBoxLayout;
    scopeRow->setContentsMargins(3, 0, 2, 0);
    scopeRow->setSpacing(5);
    contextIcon_ = new QLabel;
    contextIcon_->setPixmap(quickActionIcon(Icon::Database, false).pixmap(14, 14));
    contextLabel_ = plainLabel();
    contextLabel_->setObjectName("aiQueryContext");
    contextLabel_->setProperty("aiSecondary", true);
    contextLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    scopeRow->addWidget(contextIcon_);
    scopeRow->addWidget(contextLabel_, 1);
    composerLayout->addLayout(scopeRow);

    attachmentsLabel_ = plainLabel();
    attachmentsLabel_->setProperty("aiSecondary", true);
    attachmentsLabel_->hide();
    composerLayout->addWidget(attachmentsLabel_);
    editorAttachmentRow_ = new QWidget;
    auto *selectionRow = new QHBoxLayout(editorAttachmentRow_);
    selectionRow->setContentsMargins(3, 0, 0, 0);
    editorAttachmentLabel_ = plainLabel();
    editorAttachmentLabel_->setObjectName("aiEditorAttachment");
    auto *removeSelection = iconButton(Icon::Close, "移除 SQL 上下文");
    removeSelection->setObjectName("aiRemoveEditorAttachment");
    selectionRow->addWidget(editorAttachmentLabel_, 1);
    selectionRow->addWidget(removeSelection);
    composerLayout->addWidget(editorAttachmentRow_);
    editorAttachmentRow_->hide();
    connect(removeSelection, &QPushButton::clicked, this, &AiAssistant::removeEditorAttachment);

    question_ = new ChatQuestion([this](const QString &prefix) {
        const auto context = requestContext();
        QStringList names;
        if (!context.metadata || !context.metadata->usable())
            return names;
        static const QRegularExpression identifier(QStringLiteral(R"(^[\p{L}\p{N}_$]+(?:\.[\p{L}\p{N}_$]+)?$)"));
        for (const auto &object : context.metadata->objects) {
            if (!isMentionable(object, context.schema))
                continue;
            const auto name = object.schema.isEmpty() ? object.name : object.schema + '.' + object.name;
            if (identifier.match(name).hasMatch() && (name.startsWith(prefix, Qt::CaseInsensitive) ||
                object.name.startsWith(prefix, Qt::CaseInsensitive))) {
                names.append(name);
                if (names.size() >= 30)
                    break;
            }
        }
        names.removeDuplicates();
        names.sort(Qt::CaseInsensitive);
        return names;
    }, [this] { includeSchema_->setChecked(true); });
    question_->setObjectName("aiQuestion");
    question_->setAccessibleName("提问");
    question_->setPlaceholderText("输入问题，或用 @ 引用表和视图");
    question_->setFixedHeight(66);
    question_->setStyleSheet(R"(
        QPlainTextEdit#aiQuestion, QPlainTextEdit#aiQuestion:focus {
            background: palette(base); border: 1px solid transparent; border-radius: 5px; padding: 3px 5px;
        }
        QPlainTextEdit#aiQuestion:focus { border-color: #80aacc; }
    )");
    composerLayout->addWidget(question_);

    const auto stateCheck = [composer](const QString &text) {
        auto *check = new CheckBox(text, composer);
        check->hide();
        return check;
    };
    includeSelection_ = stateCheck("附带编辑器选区");
    includeSelection_->setObjectName("aiIncludeSelection");
    includeSchema_ = stateCheck("附带表结构");
    includeSchema_->setObjectName("aiIncludeSchema");
    includeHistory_ = stateCheck("附带所选问答记录");
    includeHistory_->setObjectName("aiIncludeHistory");
    includeError_ = stateCheck("附带查询错误");
    includeResult_ = stateCheck("附带结果预览（最多 5 行）");
    keepHistory_ = stateCheck("保存问答历史");
    connect(keepHistory_, &QCheckBox::toggled, this, [this] { saveHistory(); });

    auto *commands = new QHBoxLayout;
    commands->setSpacing(4);
    attach_ = iconButton(Icon::Add, "添加上下文与附件");
    attach_->setObjectName("aiAttach");
    auto *addMenu = new QMenu(attach_);
    addMenu->setObjectName("aiContextMenu");
    connect(addMenu, &QMenu::aboutToShow, this, &AiAssistant::refreshContext);
    addMenu->addSection("请求上下文");
    const auto addToggle = [this, addMenu](QCheckBox *state) {
        auto *action = addMenu->addAction(state->text());
        action->setCheckable(true);
        connect(addMenu, &QMenu::aboutToShow, action, [action, state] {
            action->setChecked(state->isChecked());
            action->setEnabled(state->isEnabled());
        });
        connect(action, &QAction::triggered, state, [this, state](bool checked) {
            if (state == includeResult_)
                includeResultOverride_ = checked;
            state->setChecked(checked);
        });
    };
    for (auto *state : {includeSelection_, includeSchema_, includeHistory_, includeError_, includeResult_}) {
        addToggle(state);
        connect(state, &QCheckBox::toggled, this, &AiAssistant::updateAttachmentSummary);
    }
    addMenu->addSeparator();
    addMenu->addAction(quickActionIcon(Icon::Document, false), "附加 SQL 或文本文件", this, &AiAssistant::attachFile);
    addMenu->addAction(quickActionIcon(Icon::Outline, false), "选择 Skill", this, &AiAssistant::chooseSkill);
    auto *detach = addMenu->addAction(quickActionIcon(Icon::Close, false), "移除文件与 Skill", this, &AiAssistant::removeFileAndSkill);
    connect(addMenu, &QMenu::aboutToShow, this, [this, detach] {
        detach->setEnabled(!fileBody_.isEmpty() || !skillBody_.isEmpty());
    });
    addMenu->addSeparator();
    auto *templates = addMenu->addMenu(quickActionIcon(Icon::Outline, false), "场景 Prompt 模板");
    templates->setObjectName("aiUsePromptTemplates");
    connect(addMenu, &QMenu::aboutToShow, this, [this, templates] {
        templates->clear();
        const auto &available = chatPreferences_.templates;
        for (auto it = available.begin(); it != available.end(); ++it) {
            const auto name = it.key();
            auto *action = templates->addAction(name);
            action->setCheckable(true);
            action->setChecked(activeTemplates_.contains(name));
            connect(action, &QAction::triggered, this, [this, name](bool checked) {
                if (checked)
                    activeTemplates_.insert(name);
                else
                    activeTemplates_.remove(name);
                updateAttachmentSummary();
            });
        }
        if (!available.isEmpty())
            templates->addSeparator();
        templates->addAction(quickActionIcon(Icon::Settings, false), "管理提示词", this, [this] { modelPreferences_(); });
    });
    addToggle(keepHistory_);
    connect(attach_, &QPushButton::clicked, this, [this, addMenu] {
        addMenu->ensurePolished();
        auto position = attach_->mapToGlobal(QPoint(0, 0));
        position.ry() -= addMenu->sizeHint().height() + 3;
        addMenu->popup(position);
    });
    commands->addWidget(attach_);

    mode_ = new Select;
    mode_->setObjectName("aiMode");
    mode_->setAccessibleName("AI 模式");
    mode_->addItem(quickActionIcon(Icon::Message, false), "Ask", false);
    mode_->addItem(quickActionIcon(Icon::Automation, false), "Agent", true);
    mode_->setToolTip("Ask 问答 / Agent 只读工具");
    commands->addWidget(mode_);

    task_ = new Select;
    task_->setObjectName("aiTask");
    task_->setAccessibleName("AI 操作");
    task_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    task_->setMinimumContentsLength(6);
    const auto updateTasks = [this] {
        const QSignalBlocker blocker(task_);
        task_->clear();
        task_->addItem("通用问答");
        if (mode_->currentData().toBool()) {
            task_->addItem("查看表结构", "Use authorized read-only metadata tools to inspect the requested table structure.");
            task_->addItem("查询数据", "Use authorized read-only query tools to answer the data question when needed.");
        } else {
            task_->addItem("生成 SQL", "Generate a SQL draft; do not execute it.");
            task_->addItem("解释 SQL", "Explain the SQL, its output and any dialect-specific behavior.");
            task_->addItem("优化 SQL", "Suggest SQL optimizations. Explain assumptions and tradeoffs.");
            task_->addItem("修复 SQL", "Diagnose the reported issue and provide a corrected SQL draft.");
            task_->addItem("转换方言", "Convert the SQL to the target dialect specified by the user.");
        }
    };
    updateTasks();
    connect(mode_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this, updateTasks] {
        updateTasks();
        refreshContext();
    });
    commands->addWidget(task_);
    commands->addStretch();
    preview_ = iconButton(Icon::Views, "预览发送内容");
    preview_->setObjectName("aiPreview");
    stop_ = new PushButton(quickActionIcon(Icon::Stop, false), {});
    stop_->setObjectName("aiStop");
    stop_->setAccessibleName("停止请求");
    stop_->setToolTip("停止请求");
    stop_->setFixedSize(30, 28);
    stop_->setEnabled(false);
    stop_->hide();
    send_ = new PushButton(quickActionIcon(Icon::Up, false, Qt::white), {});
    send_->setObjectName("aiSend");
    send_->setAccessibleName("发送");
    send_->setFixedSize(30, 28);
    send_->setStyleSheet("QPushButton { background:#196ca4; border:1px solid #196ca4; border-radius:7px; padding:0; }"
                        "QPushButton:hover, QPushButton:focus { background:#125984; border-color:#5d9ac7; }"
                        "QPushButton:disabled { background:#879cab; border-color:#879cab; }");
    send_->setToolTip("向当前模型发送问题（Ctrl/⌘ + Enter）");
    commands->addWidget(preview_);
    commands->addWidget(stop_);
    commands->addWidget(send_);
    composerLayout->addLayout(commands);

    auto *modelRow = new QHBoxLayout;
    modelRow->setContentsMargins(2, 0, 0, 0);
    auto *modelLabel = plainLabel("模型");
    modelLabel->setProperty("aiSecondary", true);
    modelPicker_ = new Select;
    modelPicker_->setObjectName("aiActiveModel");
    modelPicker_->setAccessibleName("AI 模型与提供商");
    modelPicker_->setPlaceholderText("选择模型");
    modelPicker_->setMinimumContentsLength(8);
    modelPicker_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    modelLabel->setBuddy(modelPicker_);
    modelRow->addWidget(modelLabel);
    modelRow->addWidget(modelPicker_, 1);
    composerLayout->addLayout(modelRow);
    footerLayout->addWidget(composer);
    layout->addWidget(footer);

    connect(newChat_, &QPushButton::clicked, this, [this] {
        sessionId_ = QUuid::createUuid().toString(QUuid::Id128);
        mode_->setCurrentIndex(chatPreferences_.startInAgent ? 1 : 0);
        task_->setCurrentIndex(0);
        includeHistory_->setChecked(false);
        history_->setCurrentIndex(-1);
        question_->clear();
        showQuestion({});
        trace_->clear();
        includeSelection_->setChecked(false);
        includeError_->setChecked(false);
        includeResultOverride_.reset();
        includeSchema_->setChecked(false);
        activeTemplates_.clear();
        removeEditorAttachment();
        removeFileAndSkill();
        draft_.clear();
        setStatus({});
        setBusy(false);
        question_->setFocus();
    });
    connect(clear_, &QPushButton::clicked, this, [this] {
        turns_.clear();
        history_->clear();
        includeHistory_->setChecked(false);
        draft_.clear();
        showQuestion({});
        trace_->clear();
        setBusy(false);
        saveHistory();
        setStatus("问答记录已清空。");
    });

    connect(modelPicker_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        const auto id = modelPicker_->itemData(index).toString();
        if (id.isEmpty())
            return;
        models_.current = id;
        modelPicker_->setToolTip(modelPicker_->itemText(index));
        try {
            saveAiProfiles(localStorePath(directory_), models_);
        } catch (const std::exception &) {
            setStatus("无法保存当前模型配置。");
        }
        refreshContext();
    });
    connect(modelPicker_, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        if (modelPicker_->itemData(index).toString().isEmpty()) {
            refreshModelPicker();
            modelPreferences_();
        }
    });
    connect(openSql_, &QPushButton::clicked, this, [this] {
        if (!draft_.isEmpty() && !openDraft_(draftContext_, draft_, chatPreferences_.draftTarget)) {
            setStatus("原连接已更改或不存在。可复制回复中的 SQL，在选定连接后自行打开。");
        }
    });
    connect(preview_, &QPushButton::clicked, this, &AiAssistant::showRequestPreview);
    connect(send_, &QPushButton::clicked, this, &AiAssistant::send);
    connect(stop_, &QPushButton::clicked, this, [this] {
        client_->cancel();
        agent_->cancel();
        local_->cancel();
        finishTurn({}, "已停止本次 AI 请求。");
    });
    sendShortcut_ = new QAction(question_);
    sendShortcut_->setShortcut(QKeySequence("Ctrl+Return"));
    sendShortcut_->setShortcutContext(Qt::WidgetShortcut);
    question_->addAction(sendShortcut_);
    connect(sendShortcut_, &QAction::triggered, this, &AiAssistant::send);
    connect(question_, &QPlainTextEdit::textChanged, this, &AiAssistant::refreshSendButton);
    refreshSendButton();
    return page;
}

QWidget *AiAssistant::createToolsPage() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 12, 12, 10);
    layout->setSpacing(10);
    auto *intro = plainLabel("允许支持 MCP 的客户端查看指定连接的结构。独立 CLI 与 Agent Skill 使用同一套授权。");
    layout->addWidget(intro);
    auto *permissions = new PushButton(quickActionIcon(QuickActionIcon::Plug, false), "MCP 首选项");
    permissions->setObjectName("aiToolPermissions");
    auto *install = new PushButton(quickActionIcon(QuickActionIcon::Import, false), "安装 Agent Skill");
    install->setObjectName("aiInstallSkill");
    layout->addWidget(permissions);
    auto *reviews = new PushButton(quickActionIcon(QuickActionIcon::Protection, false), "审核 SQL");
    layout->addWidget(reviews);
    connect(reviews, &QPushButton::clicked, this, &AiAssistant::showReviews);
    layout->addWidget(install);
    toolsStatus_ = plainLabel();
    toolsStatus_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(toolsStatus_);
    layout->addStretch();
    connect(permissions, &QPushButton::clicked, this, [this] { mcpPreferences_(); });
    connect(install, &QPushButton::clicked, this, [this] {
        try {
            const auto path = installAgentSkill(QDir(QDir::homePath()).filePath(".agents/skills"));
            toolsStatus_->setText(QStringLiteral("Skill 已就绪\n%1").arg(path));
        } catch (const std::exception &error) {
            toolsStatus_->setText(QString::fromUtf8(error.what()));
        }
    });
    return page;
}

void AiAssistant::refreshContext() {
    const auto context = requestContext();
    const auto text = contextTitle(context);
    const auto scope = context.identity + QChar::Null + context.database + QChar::Null + context.schema;
    if (scope != visibleContext_) {
        includeSelection_->setChecked(false);
        includeSchema_->setChecked(false);
        includeHistory_->setChecked(false);
        includeError_->setChecked(false);
        includeResultOverride_.reset();
        visibleContext_ = scope;
    }
    contextLabel_->setText(text.isEmpty() ? "无查询上下文" : text);
    contextLabel_->setToolTip(context.database.toHtmlEscaped());
    contextLabel_->setVisible(!text.isEmpty() || mode_->currentData().toBool());
    contextIcon_->setVisible(!contextLabel_->isHidden());
    editorAttachmentRow_->setVisible(hasEditorAttachment());
    editorAttachmentRow_->setEnabled(!isBusy());
    if (hasEditorAttachment())
        editorAttachmentLabel_->setText((fixingError_ ? QStringLiteral("失败语句与错误") : QStringLiteral("已附加 SQL 选区")) +
            (context.selection.size() > 12000 ? QStringLiteral(" · 已截断至 12,000 字符") : QString{}));
    includeSelection_->setEnabled(!isBusy() && !hasEditorAttachment() && (includeSelection_->isChecked() || !context.selection.isEmpty()));
    includeSchema_->setEnabled(!isBusy() && (includeSchema_->isChecked() || (context.metadata && context.metadata->usable())));
    if (!canAttachHistory(context))
        includeHistory_->setChecked(false);
    includeHistory_->setEnabled(!isBusy() && canAttachHistory(context));
    includeError_->setEnabled(!isBusy() && !fixingError_ && (includeError_->isChecked() || !context.error.isEmpty()));
    includeResult_->setChecked(!context.result.isEmpty() && includeResultOverride_.value_or(chatPreferences_.sendResultPreview));
    includeResult_->setEnabled(!isBusy() && !context.result.isEmpty());
}

bool AiAssistant::canAttachHistory(const AiQueryContext &context) const {
    if (turns_.isEmpty())
        return false;
    const auto *active = activeAiProfile(models_);
    const auto index = history_->currentIndex();
    if (!active || index < 0 || index >= turns_.size())
        return false;
    const auto &last = turns_.at(index);
    return last.error.isEmpty() && last.context.profileId == context.profileId && last.context.identity == context.identity &&
           last.context.database == context.database && last.context.schema == context.schema &&
           last.modelId == active->id &&
           last.question.size() + last.answer.size() <= 16000;
}

void AiAssistant::displayTurn(int index) {
    if (index < 0 || index >= turns_.size())
        return;
    const auto &turn = turns_.at(index);
    sessionId_ = turn.session;
    draft_ = turn.error.isEmpty() ? aiSqlDraft(turn.answer) : QString{};
    draftContext_ = turn.context;
    showQuestion(turn.question);
    if (turn.error.isEmpty())
        static_cast<ChatReply *>(answer_)->render(turn.answer);
    else
        answer_->setPlainText(turn.error);
    trace_->setPlainText(turn.trace);
    copy_->setEnabled(turn.error.isEmpty() && !turn.answer.isEmpty());
    export_->setEnabled(!turn.answer.isEmpty());
    answer_->moveCursor(QTextCursor::Start);
    openSql_->setEnabled(!isBusy() && !draft_.isEmpty());
    if (!isBusy()) {
        setStatus(turn.error.isEmpty() && !draft_.isEmpty() ?
            QStringLiteral("SQL 草稿 · %1").arg(draftContext_.profileName.isEmpty() ?
                QStringLiteral("未绑定连接") : contextTitle(draftContext_)) : QString{});
    }
}

void AiAssistant::reloadModelSettings() {
    try {
        const auto workspace = localStorePath(directory_);
        models_ = loadAiProfiles(workspace);
        chatPreferences_ = loadAiAssistantPreferences(workspace);
        for (auto it = activeTemplates_.begin(); it != activeTemplates_.end();) {
            if (!chatPreferences_.templates.contains(*it))
                it = activeTemplates_.erase(it);
            else
                ++it;
        }
        updateAttachmentSummary();
        applyChatFont();
        refreshModelPicker();
        refreshContext();
    } catch (const std::exception &) {
        if (!isBusy())
            setStatus("无法读取首选项中的 AI 模型配置。");
    }
}

void AiAssistant::applyChatFont() {
    auto family = chatPreferences_.fontFamily;
    family.replace('\\', "\\\\").replace('"', "\\\"");
    QString rules;
    if (!family.isEmpty()) rules += QString("font-family: \"%1\";").arg(family);
    if (chatPreferences_.fontSize) rules += QString("font-size: %1pt;").arg(chatPreferences_.fontSize);
    const auto setFont = [&rules](auto *area, const QString &selector) {
        if (!area->property("baseChatStyle").isValid()) area->setProperty("baseChatStyle", area->styleSheet());
        const auto base = area->property("baseChatStyle").toString();
        area->setStyleSheet(rules.isEmpty() ? base : base + QString("%1#%2 {%3}").arg(selector, area->objectName(), rules));
        area->document()->setDefaultFont(area->font());
    };
    setFont(question_, "QPlainTextEdit");
    setFont(answer_, "QTextBrowser");
}

void AiAssistant::showReviews() {
    const auto workspace = localStorePath(directory_);
    Dialog dialog(this);
    dialog.resize(700, 510);
    dialog.setWindowTitle("审核 MCP SQL 请求");
    QVBoxLayout layout(&dialog);
    Select queue;
    queue.setAccessibleName("写入申请");
    auto *scope = plainLabel();
    auto *reason = plainLabel();
    auto *status = plainLabel();
    MultiLineInput sql;
    sql.setReadOnly(true);
    layout.addWidget(&queue);
    layout.addWidget(scope);
    layout.addWidget(reason);
    layout.addWidget(&sql, 1);
    layout.addWidget(status);
    auto *actions = new QHBoxLayout;
    PushButton refresh("刷新");
    PushButton reject("拒绝申请");
    PushButton approve("批准并执行");
    PushButton close("关闭");
    actions->addWidget(&refresh);
    actions->addStretch();
    actions->addWidget(&reject);
    actions->addWidget(&approve);
    actions->addWidget(&close);
    layout.addLayout(actions);
    QJsonArray records;
    QJsonObject current;
    const auto show = [&] {
        current = queue.currentIndex() < 0 ? QJsonObject{} : records.at(queue.currentIndex()).toObject();
        scope->setText(QStringList{current.value("name").toString(), current.value("database").toString(),
                                  current.value("schema").toString()}.filter(QRegularExpression(".+")).join(" / "));
        reason->setText(current.value("reason").toString());
        sql.setPlainText(current.value("sql").toString());
        approve.setEnabled(current.value("state") == "pending");
        reject.setEnabled(approve.isEnabled());
    };
    const auto reload = [&] {
        const QSignalBlocker blocker(&queue);
        queue.clear();
        try { records = agentReviews(workspace); }
        catch (const std::exception &) { status->setText("无法读取写入申请。"); }
        for (const auto &entry : std::as_const(records)) {
            const auto row = entry.toObject();
            const auto state = row.value("state").toString();
            QString description = state;
            if (state == "pending") description = "待审核";
            else if (state == "approved") description = "已批准";
            else if (state == "rejected") description = "已拒绝";
            else if (state == "executed") description = "已执行";
            else if (state == "transaction_open") description = "语句已执行，事务待提交";
            else if (state == "expired") description = "已过期";
            else if (state == "failed") description = "执行失败";
            else if (state == "cancelled") description = "已取消";
            else if (state == "edited") description = "已编辑";
            queue.addItem(description + " · " + row.value("name").toString());
        }
        if (records.isEmpty())
            status->setText("暂无写入申请。可在连接授权中允许指定连接接收申请。");
        show();
    };
    connect(&queue, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [&](int) { show(); });
    connect(&refresh, &QPushButton::clicked, &dialog, reload);
    connect(&close, &QPushButton::clicked, &dialog, &QDialog::accept);
    connect(&reject, &QPushButton::clicked, &dialog, [&] {
        try {
            authorizeAgentReview(workspace, current.value("id").toString(), current.value("sql").toString(), false);
            reload();
            status->setText("已拒绝写入申请。");
        } catch (const std::exception &) {
            status->setText("无法更新申请。");
        }
    });
    connect(&approve, &QPushButton::clicked, &dialog, [&] {
        const auto draft = current;
        dialog.accept();
        if (!executeReview_(draft))
            toolsStatus_->setText("未提交 SQL。请检查申请状态、连接授权和目标数据库。");
        else
            toolsStatus_->setText("已送入原连接的查询页。执行结果可在查询页或审核记录中查看。");
    });
    reload();
    dialog.exec();
}

QJsonArray AiAssistant::messages(const AiQueryContext &context) const {
    QJsonObject input{{"question", question_->toPlainText().trimmed()}};
    if (context.driver != DatabaseKind::Unknown)
        input.insert("dialect", databaseKindName(context.driver));
    if (!context.database.isEmpty() && !isFileDatabase(context.driver))
        input.insert("database", context.database);
    if (!context.schema.isEmpty())
        input.insert("currentSchema", context.schema);
    if ((hasEditorAttachment() || includeSelection_->isChecked()) && !context.selection.isEmpty()) {
        auto sql = context.selection.left(hasEditorAttachment() ? 12000 : 16000);
        if (!sql.isEmpty() && sql.at(sql.size() - 1).isHighSurrogate())
            sql.chop(1);
        input.insert("selectedSql", sql);
        if (sql.size() < context.selection.size())
            input.insert("selectedSqlTruncated", true);
    }
    QStringList mentions;
    static const QRegularExpression mention(QStringLiteral(R"(@([\p{L}\p{N}_$]+(?:\.[\p{L}\p{N}_$]+)?))"));
    auto tags = mention.globalMatch(question_->toPlainText());
    while (tags.hasNext() && mentions.size() < 16)
        mentions.append(tags.next().captured(1));
    if (includeSchema_->isChecked()) {
        const auto schema = schemaContext(context.metadata, context.schema, mentions);
        if (!schema.isEmpty())
            input.insert("schema", schema);
    }
    if (!mentions.isEmpty())
        input.insert("mentionedTables", QJsonArray::fromStringList(mentions));
    if ((fixingError_ || includeError_->isChecked()) && !context.error.isEmpty())
        input.insert("queryError", context.error);
    if (includeResult_->isChecked() && !context.result.isEmpty())
        input.insert("resultPreview", context.result);
    if (!fileBody_.isEmpty())
        input.insert("attachedSqlFile", QJsonObject{{"name", fileName_}, {"text", fileBody_}});
    if (!skillBody_.isEmpty())
        input.insert("selectedSkill", QJsonObject{{"name", skillName_}, {"instructions", skillBody_}});
    const bool agent = mode_->currentData().toBool();
    if (agent)
        input.insert("todayLocal", QDate::currentDate().toString(Qt::ISODate));
    auto messages = aiAssistantMessages(input, agent);
    const auto task = task_->currentData().toString();
    if (!task.isEmpty() || !chatPreferences_.globalPrompt.isEmpty() || !activeTemplates_.isEmpty()) {
        auto system = messages.first().toObject();
        auto content = system.value("content").toString();
        if (!task.isEmpty())
            content += "\nSelected operation, subject to the preceding scope and tool rules:\n" + task;
        if (!chatPreferences_.globalPrompt.isEmpty())
            content += "\nUser SQL conventions, subject to the preceding scope and tool rules:\n" + chatPreferences_.globalPrompt;
        for (auto it = chatPreferences_.templates.begin(); it != chatPreferences_.templates.end(); ++it) {
            if (activeTemplates_.contains(it.key()))
                content += "\nUser-selected template " + it.key() + ", subject to the preceding rules:\n" + it.value().toString();
        }
        system.insert("content", content);
        messages.replace(0, system);
    }
    if (includeHistory_->isChecked() && canAttachHistory(context)) {
        const auto &prior = turns_.at(history_->currentIndex());
        messages.insert(1, QJsonObject{{"role", "user"}, {"content", prior.question}});
        messages.insert(2, QJsonObject{{"role", "assistant"}, {"content", prior.answer}});
    }
    return messages;
}

void AiAssistant::showRequestPreview() {
    Dialog dialog(this);
    dialog.setWindowTitle("预览发送内容");
    dialog.resize(650, 440);
    auto *layout = new QVBoxLayout(&dialog);
    const auto *profile = activeAiProfile(models_);
    layout->addWidget(plainLabel(profile ? profile->name + QStringLiteral(" · ") +
        (profile->provider == AiProviderKind::Api ? profile->endpoint : QStringLiteral("本机 AI CLI")) :
        QStringLiteral("请先配置模型地址")));
    if (mode_->currentData().toBool())
        layout->addWidget(plainLabel("只读 Agent 可继续请求当前连接的结构或数据。查询和结果会出现在执行过程。"));
    auto *content = new MultiLineInput;
    content->setAccessibleName("请求内容");
    content->setReadOnly(true);
    for (const auto &part : messages(requestContext()))
        content->appendPlainText(part.toObject().value("content").toString());
    content->moveCursor(QTextCursor::Start);
    layout->addWidget(content);
    auto *close = new PushButton("关闭");
    layout->addWidget(close, 0, Qt::AlignRight);
    connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.exec();
}

void AiAssistant::send() {
    if (isBusy())
        return;
    refreshContext();
    const auto *selected = activeAiProfile(models_);
    if (!selected) {
        modelPreferences_();
        return;
    }
    const auto profile = *selected;
    const auto question = question_->toPlainText().trimmed();
    if (question.isEmpty() || question.size() > 10000) {
        setStatus(question.isEmpty() ? "请输入问题。" : "问题最多可包含 10,000 个字符。");
        question_->setFocus();
        return;
    }
    auto context = requestContext();
    if (hasEditorAttachment() && !context.profileId.isEmpty()) {
        const auto connections = profiles_();
        const auto anchor = std::find_if(connections.cbegin(), connections.cend(), [&context](const auto &profile) {
            return profile.id == context.profileId &&
                (metadataIdentity(profile) + QChar::Null + profile.database) == context.identity;
        });
        if (anchor == connections.cend()) {
            setStatus("附件来源的连接已变更。请移除附件或从新的查询标签重新附加。");
            return;
        }
    }
    if (includeSelection_->isChecked() && context.selection.size() > 16000) {
        setStatus("SQL 选区超过 16,000 个字符，请缩小选区。");
        return;
    }
    if ((includeSelection_->isChecked() && context.selection.isEmpty()) ||
        (includeSchema_->isChecked() && (!context.metadata || !context.metadata->usable()))) {
        setStatus("所选的 SQL 或表结构已不可用。请检查选区和当前连接。");
        return;
    }
    const bool withTools = mode_->currentData().toBool();
    if (withTools && context.profileId.isEmpty()) {
        setStatus("只读 Agent 需要当前查询标签页绑定数据库连接。");
        return;
    }
    const auto workspace = localStorePath(directory_);
    if (withTools) {
        try {
            const auto profiles = profiles_();
            const auto active = std::find_if(profiles.cbegin(), profiles.cend(), [&context](const auto &p) {
                return p.id == context.profileId;
            });
            if (active == profiles.cend() || agentPermission(loadAgentPolicy(workspace), *active) == AgentPermission::Disabled) {
                setStatus("请在首选项 → MCP → 连接授权中允许读取这个连接。");
                return;
            }
        } catch (const std::exception &) {
            setStatus("无法读取当前连接的 AI 授权。");
            return;
        }
    }
    AiProfileSecrets secrets;
    try {
        const auto id = aiSessionSecretKey(profile);
        secrets = profile.provider != AiProviderKind::Api ? AiProfileSecrets{} :
                   sessionSecrets_.contains(id) ? sessionSecrets_.value(id) : loadAiProfileSecrets(workspace, profile);
    } catch (const std::exception &) {
        setStatus("无法读取模型凭据，请在模型设置重新输入。");
        return;
    }
    if (secrets.key.isEmpty())
        secrets.key = qgetenv("QUESAIL_AI_API_KEY");
    std::optional<ConnectionProfile> runtime;
    if (withTools && profile.provider == AiProviderKind::Api) {
        runtime = credentials_(context.profileId);
        if (!runtime) {
            setStatus("当前连接需要认证，或已在认证期间变化。");
            return;
        }
    }
    const auto request = messages(context);
    if (canAttachHistory(context) && includeHistory_->isChecked())
        sessionId_ = turns_.at(history_->currentIndex()).session;
    else
        sessionId_ = QUuid::createUuid().toString(QUuid::Id128);
    pending_ = Turn{context, profile.id, sessionId_, question, {}, QDateTime::currentDateTime().toString(Qt::ISODate), {}, {}};
    pending_->context.metadata.reset();
    pending_->context.selection.clear();
    pending_->context.error.clear();
    pending_->context.failedSql.clear();
    pending_->context.result = {};
    question_->clear();
    showQuestion(question);
    trace_->clear();
    setStatus(withTools ? "只读 Agent 正在处理…" : "正在等待模型回复…");
    setBusy(true);

    const AgentScope scope = withTools ? AgentScope{context.profileId, context.database, context.schema} : AgentScope{};
    if (profile.provider != AiProviderKind::Api) {
        QString prompt;
        for (const auto &entry : request)
            prompt += entry.toObject().value("content").toString() + "\n\n";
        local_->run(aiCliKind(profile.provider), profile.executable, profile.model, prompt, directory_, scope);
        return;
    }

    auto model = aiModelRequest(profile, secrets);
    if (chatPreferences_.maxRetries)
        model.maxRetries = *chatPreferences_.maxRetries;
    if (withTools) {
        const auto additional = chatPreferences_.useCustomSkillDirectory ? chatPreferences_.skillDirectory : QString{};
        const auto catalog = chatPreferences_.autoSkills ? discoverAiSkills(defaultAiSkillRoots(additional)) : QVector<AiSkill>{};
        agent_->start(workspace, scope, model, request, profile.rounds, catalog, std::move(runtime));
    } else {
        client_->send(model, request);
    }
}

void AiAssistant::setBusy(bool busy) {
    refreshSendButton();
    send_->setVisible(!busy);
    stop_->setVisible(busy);
    stop_->setEnabled(busy);
    attach_->setEnabled(!busy);
    task_->setEnabled(!busy);
    preview_->setEnabled(!busy);
    openSql_->setEnabled(!busy && !draft_.isEmpty());
    question_->setReadOnly(busy);
    mode_->setEnabled(!busy);
    modelPicker_->setEnabled(!busy);
    history_->setEnabled(!busy && !turns_.isEmpty());
    newChat_->setEnabled(!busy);
    clear_->setEnabled(!busy && !turns_.isEmpty());
    refreshContext();
}

void AiAssistant::setStatus(const QString &message) {
    status_->setText(message);
    status_->setVisible(!message.isEmpty());
}

void AiAssistant::refreshSendButton() {
    const auto available = !isBusy() && !question_->toPlainText().trimmed().isEmpty();
    send_->setEnabled(available);
    sendShortcut_->setEnabled(available);
}

void AiAssistant::showQuestion(const QString &question) {
    const auto excerpt = question.simplified();
    asked_->setText(excerpt.size() > 220 ? excerpt.left(220) + QStringLiteral("…") : excerpt);
    asked_->setToolTip(question != asked_->text() ? question.toHtmlEscaped() : QString{});
    answer_->clear();
    copy_->setEnabled(false);
    export_->setEnabled(false);
    results_->setCurrentWidget(question.isEmpty() ? empty_ : replyPage_);
}

void AiAssistant::updateAttachmentSummary() {
    QStringList attached;
    for (const auto &file : {fileName_, skillName_}) {
        if (!file.isEmpty())
            attached.append(file);
    }
    const QVector<QPair<QCheckBox *, QString>> options{{includeSelection_, "SQL 选区"}, {includeSchema_, "表结构"},
        {includeHistory_, "上一轮问答"}, {includeError_, "查询错误"}, {includeResult_, "结果预览"}};
    for (const auto &option : options) {
        if (option.first->isChecked())
            attached.append(option.second);
    }
    if (!activeTemplates_.isEmpty())
        attached.append(QString("模板 %1").arg(activeTemplates_.size()));
    attachmentsLabel_->setText(attached.join(" · "));
    attachmentsLabel_->setVisible(!attached.isEmpty());
}
