#include "ai_assistant.hpp"
#include "ai_model_dialog.hpp"
#include "quesail/ai_agent.hpp"
#include "quesail/agent_review.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "message_dialog.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/agent_management.hpp"
#include "quesail/ai_completion.hpp"
#include "quesail/local_store.hpp"
#include "quesail/secret_store.hpp"
#include "quesail/ai_skills.hpp"
#include <QAction>
#include <QAbstractTextDocumentLayout>
#include <QApplication>
#include <QClipboard>
#include <QCompleter>
#include <QCryptographicHash>
#include <QFontDatabase>
#include <QKeyEvent>
#include <QListView>
#include <QScreen>
#include <QMenu>
#include <QStackedWidget>
#include <QStringListModel>
#include <QTextBlock>
#include <QTextBrowser>
#include <QDir>
#include <QDateTime>
#include <QFileDialog>
#include <QFormLayout>
#include <QRegularExpression>
#include <QPointer>
#include <QUuid>
#include <QJsonDocument>
#include <QKeySequence>
#include <QLabel>
#include <QSignalBlocker>
#include <QSaveFile>
#include <QScrollArea>
#include <QScrollBar>
#include <QTextTable>
#include <QtMath>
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

using Icon = QuickActionIcon;

struct SqlCardStatus {
    QString label;
    Icon icon;
    QColor color;
};

SqlCardStatus sqlCardStatus(const QString &state) {
    const QColor success("#107f78"), waiting("#935819"), progress("#236bb4");
    const QColor neutral("#456079"), problem("#a64652");
    if (state == "pending") return {"待审核", Icon::Events, waiting};
    if (state == "ready") return {"等待自动执行", Icon::Run, neutral};
    if (state == "not_run") return {"未执行", Icon::Stop, neutral};
    if (state == "approved" || state == "running") return {"执行处理中", Icon::Refresh, progress};
    if (state == "rejected") return {"已拒绝", Icon::Close, problem};
    if (state == "executed") return {"已执行", Icon::Check, success};
    if (state == "transaction_open") return {"已执行 · 事务待提交", Icon::Check, success};
    if (state == "expired") return {"已过期", Icon::Events, neutral};
    if (state == "failed") return {"执行失败 · 详情见查询页", Icon::Info, problem};
    if (state == "cancelled") return {"已取消", Icon::Stop, neutral};
    if (state == "blocked") return {"无法执行", Icon::Info, problem};
    if (state == "edited") return {"SQL 或连接范围已变化", Icon::Info, waiting};
    if (state == "unknown") return {"执行结果未保存", Icon::Info, neutral};
    return {"申请已不可用", Icon::Info, neutral};
}

QJsonObject reviewRecord(const QString &directory, const QString &id) {
    try {
        for (const auto &entry : agentReviews(localStorePath(directory))) {
            const auto row = entry.toObject();
            if (row.value("id") == id)
                return row;
        }
    } catch (const std::exception &) {}
    return {};
}

void updateSqlCard(QFrame *card, const QString &state, const QString &detail = {}) {
    if (card->property("sqlState").isValid() && card->property("sqlState").toString() == state &&
        card->property("sqlStateDetail").toString() == detail)
        return;
    card->setProperty("sqlState", state);
    card->setProperty("sqlStateDetail", detail);
    const auto status = sqlCardStatus(state);
    auto *label = card->findChild<QLabel *>("aiSqlState");
    label->setText(detail.isEmpty() ? status.label : status.label + " · " + detail);
    label->setStyleSheet(QString("color: %1;").arg(status.color.name()));
    auto *glyph = card->findChild<QLabel *>("aiSqlStateIcon");
    glyph->setPixmap(quickActionIcon(status.icon, false, status.color).pixmap(glyph->size()));
    if (auto *confirm = card->findChild<QPushButton *>("aiSqlConfirm"))
        confirm->setEnabled(state == "pending");
    if (auto *reject = card->findChild<QPushButton *>("aiSqlReject"))
        reject->setEnabled(state == "pending");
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
    if (!metadata || metadata->invalidated)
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
    return {{"objects", objects}, {"cached", !metadata->usable()},
            {"truncated", truncated || !metadata->tablesComplete || !metadata->columnsComplete}};
}

PushButton *iconButton(Icon icon, const QString &label) {
    auto *button = new PushButton(quickActionIcon(icon, false), {});
    button->setProperty("aiIconButton", true);
    button->setIconSize(QSize(16, 16));
    button->setFixedSize(28, 28);
    button->setToolTip(label);
    button->setAccessibleName(label);
    return button;
}

std::optional<QString> editChatText(QWidget *parent, const QString &title, const QString &label,
                                    const QString &value, int limit) {
    Dialog dialog(parent);
    dialog.setWindowTitle(title);
    dialog.setObjectName("aiChatTextDialog");
    auto *layout = new QVBoxLayout(&dialog);
    auto *field = new TextInput;
    field->setObjectName("aiChatTextValue");
    field->setMaxLength(limit);
    field->setText(value);
    auto *caption = plainLabel(label);
    caption->setBuddy(field);
    layout->addWidget(caption);
    layout->addWidget(field);
    auto *buttons = new FormButtons(&dialog);
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    field->setFocus();
    field->selectAll();
    if (dialog.exec() != QDialog::Accepted)
        return std::nullopt;
    return field->text().trimmed();
}

class ChatDocument final : public QTextDocument {
public:
    using QTextDocument::QTextDocument;

protected:
    QVariant loadResource(int, const QUrl &) override { return {}; }
};

bool isSqlFence(const QString &language) {
    static const QStringList dialects{"sql", "sqlite", "postgres", "postgresql", "pgsql", "mysql",
        "mariadb", "tsql", "t-sql", "plsql", "pl/sql", "oracle", "duckdb", "bigquery", "snowflake"};
    return dialects.contains(language);
}

DatabaseKind sqlFenceDialect(const QString &language, DatabaseKind fallback) {
    if (language == "mysql" || language == "mariadb") return DatabaseKind::MySQL;
    if (language == "sqlite") return DatabaseKind::SQLite;
    if (language == "postgres" || language == "postgresql" || language == "pgsql")
        return DatabaseKind::PostgreSQL;
    if (language == "tsql" || language == "t-sql") return DatabaseKind::SQLServer;
    if (language == "plsql" || language == "pl/sql" || language == "oracle") return DatabaseKind::Oracle;
    if (language == "duckdb") return DatabaseKind::DuckDb;
    if (language == "bigquery") return DatabaseKind::BigQuery;
    if (language == "snowflake") return DatabaseKind::Snowflake;
    return fallback;
}

bool isCodeBlock(const QTextBlock &block) {
    return block.isValid() && (block.blockFormat().hasProperty(QTextFormat::BlockCodeFence) ||
                               block.blockFormat().hasProperty(QTextFormat::BlockCodeLanguage));
}

void colorCodeToken(const QTextBlock &block, int offset, int size, const QColor &color) {
    if (size <= 0)
        return;
    QTextCursor cursor(block);
    cursor.setPosition(block.position() + offset);
    cursor.setPosition(cursor.position() + size, QTextCursor::KeepAnchor);
    QTextCharFormat format;
    format.setForeground(color == QColor("#8997a3") ? QColor("#586c7d") : color);
    cursor.mergeCharFormat(format);
}

void highlightSnippet(const QTextBlock &block, const QString &language) {
    static const QStringList scripting{"python", "py", "javascript", "js", "typescript", "ts",
        "bash", "sh", "shell", "zsh"};
    const bool json = language == "json" || language == "jsonc";
    if (!json && !scripting.contains(language))
        return;
    static const QRegularExpression jsonTokens(
        QStringLiteral(R"token(("(?:[^"\\]|\\.)*")|(-?\b\d+(?:\.\d+)?(?:[eE][+-]?\d+)?)|(\b(?:true|false|null)\b))token"));
    static const QRegularExpression scriptTokens(
        QStringLiteral(R"token(("(?:[^"\\]|\\.)*"|'(?:[^'\\]|\\.)*'|`[^`]*`)|(\b\d+(?:\.\d+)?)|(#[^\n]*|//[^\n]*)|(\b(?:and|as|async|await|break|case|catch|class|const|continue|def|do|elif|else|export|fi|for|from|function|if|import|in|let|new|not|null|None|or|return|then|throw|try|var|while|yield|true|false|True|False)\b))token"));
    const auto text = block.text();
    auto matches = (json ? jsonTokens : scriptTokens).globalMatch(text);
    while (matches.hasNext()) {
        const auto match = matches.next();
        QColor color("#315bb0");
        if (match.capturedStart(1) >= 0) {
            const auto key = json && text.mid(match.capturedEnd()).trimmed().startsWith(':');
            color = key ? QColor("#315bb0") : QColor("#247867");
        } else if (match.capturedStart(2) >= 0) {
            color = QColor("#a76932");
        } else if (!json && match.capturedStart(3) >= 0) {
            color = QColor("#586c7d");
        }
        colorCodeToken(block, match.capturedStart(), match.capturedLength(), color);
    }
}

class ChatReply final : public QTextBrowser {
public:
    explicit ChatReply(const QFont &font) {
        setReadOnly(true);
        setUndoRedoEnabled(false);
        setOpenLinks(false);
        setOpenExternalLinks(false);
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setWordWrapMode(QTextOption::WrapAtWordBoundaryOrAnywhere);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setDocument(new ChatDocument(this));
        document()->setDocumentMargin(1);
        setChatFont(font);
        connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
                this, [this](const QSizeF &size) { fitContent(size); });
    }

    void setChatFont(const QFont &font) {
        setFont(font);
        document()->setDefaultFont(font);
    }

    void render(const QString &markdown, DatabaseKind dialect) {
        document()->setMarkdown(markdown, QTextDocument::MarkdownFeatures(QTextDocument::MarkdownDialectGitHub) |
                                        QTextDocument::MarkdownNoHTML);
        QTextCursor changes(document());
        changes.beginEditBlock();
        const auto codeFont = sqlTextFont({}, qMax(10, font().pointSize()));
        QSet<QTextTable *> tables;
        bool continuedComment = false;
        QString lastLanguage;
        for (auto block = document()->begin(); block.isValid(); block = block.next()) {
            QTextCursor cursor(block);
            auto format = block.blockFormat();
            if (auto *table = cursor.currentTable())
                tables.insert(table);
            if (!isCodeBlock(block)) {
                const auto heading = format.headingLevel();
                format.setTopMargin(heading ? (block == document()->begin() ? 1 : 11) : 1);
                format.setBottomMargin(heading ? 5 : cursor.currentTable() ? 1 : 7);
                format.setLineHeight(116, QTextBlockFormat::ProportionalHeight);
                if (format.intProperty(QTextFormat::BlockQuoteLevel) > 0) {
                    format.setBackground(QColor("#edf4fa"));
                    format.setLeftMargin(qMax(8.0, format.leftMargin()));
                }
                cursor.setBlockFormat(format);
                continuedComment = false;
                lastLanguage.clear();
                continue;
            }
            const auto language = format.stringProperty(QTextFormat::BlockCodeLanguage).section(' ', 0, 0).toLower();
            format.setBackground(QColor("#edf3f8"));
            const auto sharesLanguage = [&format](const QTextBlock &neighbor) {
                return isCodeBlock(neighbor) &&
                    neighbor.blockFormat().property(QTextFormat::BlockCodeLanguage) ==
                    format.property(QTextFormat::BlockCodeLanguage);
            };
            format.setTopMargin(sharesLanguage(block.previous()) ? 0 : 8);
            format.setBottomMargin(sharesLanguage(block.next()) ? 0 : 9);
            format.setLineHeight(124, QTextBlockFormat::ProportionalHeight);
            format.setLeftMargin(10);
            format.setRightMargin(8);
            format.setNonBreakableLines(false);
            cursor.setBlockFormat(format);
            cursor.movePosition(QTextCursor::StartOfBlock);
            cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
            QTextCharFormat code;
            code.setFont(codeFont, QTextCharFormat::FontPropertiesSpecifiedOnly);
            code.setForeground(QColor("#193047"));
            cursor.mergeCharFormat(code);
            if (isSqlFence(language)) {
                continuedComment = applySqlBlockColors(block.text(), sqlFenceDialect(language, dialect),
                    lastLanguage == language && continuedComment,
                    [&block](int offset, int size, const QColor &color) { colorCodeToken(block, offset, size, color); });
            } else {
                highlightSnippet(block, language);
                continuedComment = false;
            }
            lastLanguage = language;
        }
        for (auto *table : tables) {
            auto format = table->format();
            format.setBorder(1);
            format.setBorderBrush(QColor("#d4e1eb"));
            format.setBorderStyle(QTextFrameFormat::BorderStyle_Solid);
            format.setBorderCollapse(true);
            format.setCellPadding(5);
            format.setCellSpacing(0);
            format.setTopMargin(3);
            format.setBottomMargin(9);
            table->setFormat(format);
            for (int column = 0; column < table->columns(); ++column) {
                auto cell = table->cellAt(0, column);
                auto header = cell.format();
                header.setBackground(QColor("#e9f1f7"));
                cell.setFormat(header);
            }
        }
        changes.endEditBlock();
        fitContent(document()->documentLayout()->documentSize());
    }

protected:
    QVariant loadResource(int, const QUrl &) override { return {}; }

    void resizeEvent(QResizeEvent *event) override {
        QTextBrowser::resizeEvent(event);
        fitContent(document()->documentLayout()->documentSize());
    }

private:
    void fitContent(const QSizeF &size) {
        const auto target = qMax(fontMetrics().height(), qCeil(size.height()) + 2);
        if (minimumHeight() != target)
            setFixedHeight(target);
    }
};

struct MentionMatches {
    QStringList names;
    QString emptyMessage;
};

class ChatQuestion final : public MultiLineInput {
public:
    explicit ChatQuestion(std::function<MentionMatches(const QString &)> candidates,
                          std::function<void()> acceptMention, QLabel *status)
        : choices(this), completion(this), candidates_(std::move(candidates)), acceptMention_(std::move(acceptMention)),
          status_(status) {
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
        connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this] { refreshMentions(true); });
        connect(this, &QPlainTextEdit::textChanged, this, [this] { refreshMentions(true); });
        connect(&completion, qOverload<const QString &>(&QCompleter::activated), this, &ChatQuestion::applyMention);
    }

    void refreshMentions(bool editorChanged = false) {
        const auto token = mentionAtCursor();
        if (!hasFocus() || isReadOnly() || token.isNull()) {
            completion.popup()->hide();
            status_->hide();
            return;
        }
        const auto found = candidates_(token);
        const auto &matches = found.names;
        status_->setText(found.emptyMessage);
        status_->setVisible(matches.isEmpty() && !found.emptyMessage.isEmpty());
        if (matches == choices.stringList() && token == completion.completionPrefix() && !editorChanged)
            return;
        if (matches.isEmpty()) {
            completion.popup()->hide();
            choices.setStringList({});
            return;
        }
        if (matches != choices.stringList())
            choices.setStringList(matches);
        completion.setCompletionPrefix(token);
        auto rect = cursorRect();
        rect.setLeft(0);
        rect.setWidth(viewport()->width());
        completion.complete(rect);
        completion.popup()->setCurrentIndex(completion.completionModel()->index(0, 0));
    }

protected:
    void focusInEvent(QFocusEvent *event) override {
        MultiLineInput::focusInEvent(event);
        refreshMentions(true);
    }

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
        static const QRegularExpression mention(QStringLiteral(R"((?<!@)@([\p{L}\p{N}_$.]*)$)"));
        const auto match = mention.match(prefix);
        if (!match.hasMatch())
            return {};
        return match.capturedLength(1) ? match.captured(1) : QStringLiteral("");
    }

    QStringListModel choices;
    QCompleter completion;
    std::function<MentionMatches(const QString &)> candidates_;
    std::function<void()> acceptMention_;
    QLabel *status_;
};


}

AiAssistant::AiAssistant(const QString &directory, Context context, Profiles profiles, OpenDraft openDraft,
                         ExecuteReview executeReview, Credentials credentials, QHash<QString, AiProfileSecrets> &sessionSecrets,
                         std::function<void()> modelPreferences, std::function<void()> mcpPreferences, QWidget *parent)
    : QWidget(parent), directory_(directory), sessionSecrets_(sessionSecrets),
      modelPreferences_(std::move(modelPreferences)), mcpPreferences_(std::move(mcpPreferences)), context_(std::move(context)),
      profiles_(std::move(profiles)), openDraft_(std::move(openDraft)), executeReview_(std::move(executeReview)),
      credentials_(std::move(credentials)), client_(new AiCompletion(this)),
      agent_(new AiAgent(this)), local_(new AiLocalCli(this)), renderTimer_(new QTimer(this)), refreshTimer_(new QTimer(this)) {
    setObjectName("aiAssistant");
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->addWidget(createQuestionPage());
    setMinimumWidth(330);
    setDefaultMode();

    sessionId_ = QUuid::createUuid().toString(QUuid::Id128);
    try {
        const auto workspace = localStorePath(directory_);
        models_ = loadAiProfiles(workspace);
        chatPreferences_ = loadAiAssistantPreferences(workspace);
        applyChatFont();
        setDefaultMode();
        loadHistory();
    } catch (const std::exception &) {
        setStatus("部分 AI 本地设置无法读取。");
    }
    refreshModelPicker();
    renderTimer_->setSingleShot(true);
    connect(renderTimer_, &QTimer::timeout, this, &AiAssistant::renderPartialAnswer);
    connect(client_, &AiCompletion::answerDelta, this, &AiAssistant::appendAnswerDelta);
    connect(agent_, &AiAgent::answerDelta, this, &AiAssistant::appendAnswerDelta);
    connect(local_, &AiLocalCli::answerDelta, this, &AiAssistant::appendAnswerDelta);
    connect(agent_, &AiAgent::answerReset, this, &AiAssistant::resetPartialAnswer);
    connect(local_, &AiLocalCli::answerReset, this, &AiAssistant::resetPartialAnswer);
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
        if (name == "quesail_propose_sql" && result.value("state") == "pending")
            attachReview(result.value("id").toString());
    });
    connect(local_, &AiLocalCli::toolObserved, this, [this](const QString &name, const QJsonObject &arguments) {
        trace_->appendPlainText(name + "\n" + QString::fromUtf8(QJsonDocument(arguments).toJson(QJsonDocument::Indented)));
    });
    connect(local_, &AiLocalCli::reviewSubmitted, this, &AiAssistant::attachReview);
    refreshTimer_->setInterval(650);
    connect(refreshTimer_, &QTimer::timeout, this, &AiAssistant::refreshReviewCards);
    connect(refreshTimer_, &QTimer::timeout, this, &AiAssistant::refreshContext);
    refreshContext();
}

void AiAssistant::setDirectExecutor(ExecuteDirect execute) {
    executeDirect_ = std::move(execute);
}

void AiAssistant::showEvent(QShowEvent *event) {
    QWidget::showEvent(event);
    refreshContext();
    refreshReviewCards();
    refreshTimer_->start();
}

void AiAssistant::hideEvent(QHideEvent *event) {
    refreshTimer_->stop();
    QWidget::hideEvent(event);
}

void AiAssistant::setExpanded(bool expanded) {
    expandButton_->setChecked(expanded);
}

void AiAssistant::resizeEvent(QResizeEvent *event) {
    QWidget::resizeEvent(event);
    updateConversationHeader();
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
    renderTimer_->stop();
    if (!answer.isEmpty())
        pending_->answer = answer;
    pending_->error = error;
    pending_->trace = trace_->toPlainText().left(32000);
    const auto directSql = error.isEmpty() && !pending_->directId.isEmpty() ?
        aiExecutableSql(pending_->answer) : QString{};
    if (!pending_->directId.isEmpty() && directSql.isEmpty()) {
        pending_->directState = "not_run";
        if (error.isEmpty())
            pending_->directDetail = "自动执行需要模型单独返回一段完整的 SQL。";
    }
    turns_.append(std::move(*pending_));
    pending_.reset();
    bool evictedFromConversation = false;
    if (turns_.size() > 50) {
        const auto unpinned = std::find_if(turns_.begin(), turns_.end(), [](const Turn &turn) { return !turn.pinned; });
        const auto remove = unpinned == turns_.end() || unpinned == turns_.end() - 1 ? turns_.begin() : unpinned;
        const auto evictedSession = remove->session;
        evictedFromConversation = evictedSession == sessionId_;
        turns_.erase(remove);
        if (!evictedFromConversation && std::none_of(turns_.cbegin(), turns_.cend(),
                [&evictedSession](const auto &turn) { return turn.session == evictedSession; })) {
            manualContexts_.remove(evictedSession);
            displayedReviews_.remove(evictedSession);
        }
    }
    selectedTurn_ = turns_.size() - 1;
    if (pendingCard_) {
        transcriptLayout_->removeWidget(pendingCard_);
        delete pendingCard_;
        pendingCard_ = nullptr;
        pendingReply_ = nullptr;
        streamStatus_ = nullptr;
    }
    if (evictedFromConversation)
        rebuildTranscript();
    else
        appendTranscriptTurn(turns_.back());
    setBusy(false);
    setStatus({});
    if (followTranscript_)
        scrollTranscriptToEnd();
    if (!error.isEmpty())
        question_->setPlainText(turns_.back().question);
    saveHistory();
    if (!directSql.isEmpty()) {
        const auto id = turns_.back().directId;
        const auto context = turns_.back().context;
        setDirectState(id, "running");
        const QPointer<AiAssistant> self(this);
        const auto detail = executeDirect_ ? executeDirect_(context, directSql, [self, id](const QString &state) {
            if (self)
                self->setDirectState(id, state, state == "blocked" ? QString("执行前的目标范围或授权已变化。") : QString{});
        }) : QString("查询执行器暂不可用。");
        if (self && !detail.isEmpty())
            self->setDirectState(id, "blocked", detail);
    }
}

void AiAssistant::fail(const QString &error) {
    finishTurn({}, error);
}

QString AiAssistant::activeModelName(const AiProfile &profile) const {
    return requestModels_.value(profile.id, profile.model);
}

void AiAssistant::refreshModelPicker() {
    const QSignalBlocker blocker(modelPicker_);
    modelPicker_->clear();
    for (const auto &profile : std::as_const(models_.entries)) {
        const auto icon = quickActionIcon(profile.provider == AiProviderKind::Api ? Icon::Network : Icon::Terminal, false);
        const auto provider = profile.name + QStringLiteral(" · ") + aiProfileProviderLabel(profile);
        const auto activeModel = activeModelName(profile);
        const auto model = activeModel.isEmpty() ? QStringLiteral("提供商默认模型") : activeModel;
        const auto group = QStringLiteral("profile/") + profile.id;
        modelPicker_->addTreeItem(icon, provider, provider, group, {});
        modelPicker_->addTreeItem({}, model, model, profile.id, group);
    }
    const auto *profile = activeAiProfile(models_);
    if (profile) {
        modelPicker_->addItem(quickActionIcon(Icon::Edit, false), "手动输入模型 ID", "model/manual");
        if (profile->provider == AiProviderKind::Api && profile->api != AiApi::AnthropicMessages)
            modelPicker_->addItem(quickActionIcon(Icon::Tasks, false), "推理强度", "model/reasoning");
    }
    modelPicker_->addItem(quickActionIcon(Icon::Settings, false), "管理 AI 模型", "model/settings");
    modelPicker_->setCurrentIndex(profile ? modelPicker_->findData(profile->id) : 0);
    modelPicker_->setToolTip(profile ? (profile->name + " · " + modelPicker_->currentText()).toHtmlEscaped() :
                                       QStringLiteral("管理 AI 模型"));
    modelPicker_->setEnabled(!isBusy());
}

void AiAssistant::editModelId() {
    const auto *profile = activeAiProfile(models_);
    if (!profile)
        return;
    const auto id = profile->id;
    const auto model = editChatText(this, "临时模型 ID", "模型 ID（留空恢复配置）", activeModelName(*profile), 200);
    if (model) {
        if (model->isEmpty())
            requestModels_.remove(id);
        else
            requestModels_.insert(id, *model);
    }
    refreshModelPicker();
    refreshContext();
    question_->setFocus();
}

void AiAssistant::editReasoning() {
    const auto *profile = activeAiProfile(models_);
    if (!profile || profile->provider != AiProviderKind::Api || profile->api == AiApi::AnthropicMessages)
        return;
    const auto id = profile->id;
    const auto reasoning = editChatText(this, "临时推理强度", "推理强度（留空恢复配置）",
                                       requestReasoning_.value(id, profile->reasoning), 40);
    if (!reasoning)
        return;
    if (reasoning->isEmpty()) {
        requestReasoning_.remove(id);
    } else if (isAiReasoningLevel(*reasoning)) {
        requestReasoning_.insert(id, *reasoning);
    } else {
        setStatus("请输入模型支持的推理强度。");
    }
}

bool AiAssistant::agentMode() const {
    const auto id = mode_->currentData().toString();
    return id == "agent" || id.startsWith("agent/");
}

void AiAssistant::setDefaultMode() {
    mode_->setCurrentIndex(mode_->findData(chatPreferences_.startInAgent ? "agent" : "ask"));
}

void AiAssistant::includeEditorSelection(bool fixError) {
    if (isBusy()) {
        setStatus("请等待当前请求结束，或先停止请求。");
        return;
    }
    auto source = context_(false);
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
    if (fixError) {
        mode_->setCurrentIndex(mode_->findData("ask/fix"));
        if (question_->toPlainText().trimmed().isEmpty())
            question_->setPlainText("请解释这个执行错误，并给出修正后的 SQL 草稿。");
    }
    refreshContext();
    question_->setFocus();
}

void AiAssistant::setContextSources(TargetContext target, Namespaces namespaces, RequestObjects requestObjects) {
    targetContext_ = std::move(target);
    namespaces_ = std::move(namespaces);
    requestObjects_ = std::move(requestObjects);
    refreshContext();
}

AiQueryContext AiAssistant::requestContext(bool includeCurrentSql) const {
    if (editorAttachment_) {
        auto context = *editorAttachment_;
        if (targetContext_ && !context.profileId.isEmpty()) {
            const auto live = targetContext_(context.profileId, context.database, context.schema);
            if (live.identity == context.identity)
                context.metadata = live.metadata;
        }
        return context;
    }
    const auto pinned = manualContexts_.constFind(sessionId_);
    if (pinned == manualContexts_.cend())
        return context_(includeCurrentSql);
    if (!targetContext_)
        return {};
    const auto scoped = targetContext_(pinned->profileId, pinned->database, pinned->schema);
    return scoped.identity == pinned->identity ? scoped : AiQueryContext{};
}

void AiAssistant::chooseContext() {
    if (isBusy() || !targetContext_ || !namespaces_)
        return;
    Dialog dialog(this);
    dialog.setObjectName("aiContextDialog");
    dialog.setWindowTitle("AI 对话上下文");
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(18, 16, 18, 14);
    layout->setSpacing(12);
    auto *form = new QFormLayout;
    form->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    form->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
    form->setLabelAlignment(Qt::AlignLeft);
    form->setHorizontalSpacing(18);
    form->setVerticalSpacing(9);
    layout->addLayout(form);
    auto *connections = new ContextSelect;
    connections->setObjectName("aiContextConnection");
    connections->setSearchPlaceholder("搜索连接");
    connections->addItem(quickActionIcon(Icon::Views, false), "跟随当前标签页", QString{});
    auto *databases = new Select;
    databases->setObjectName("aiContextDatabase");
    auto *schemas = new Select;
    schemas->setObjectName("aiContextSchema");
    for (auto *select : {static_cast<Select *>(connections), databases, schemas}) {
        select->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        select->setMinimumContentsLength(22);
        select->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    }
    form->addRow("连接", connections);
    form->addRow("数据库", databases);
    form->addRow("模式", schemas);
    auto *note = plainLabel();
    note->setProperty("aiSecondary", true);
    layout->addWidget(note);
    auto *buttons = new FormButtons(&dialog);
    buttons->button(QDialogButtonBox::Save)->setText("应用到对话");
    layout->addWidget(buttons);

    const auto profiles = profiles_();
    for (const auto &profile : profiles)
        if (profile.driver != DatabaseKind::Ssh &&
            (!isCommandDatabase(profile.driver) || isRedisFamily(profile.driver) || isMongoFamily(profile.driver)))
            connections->addItem(databaseIcon(profile.driver), profile.name, profile.id);
    const auto selectedProfile = [&]() -> const ConnectionProfile * {
        const auto id = connections->currentData().toString();
        const auto match = std::find_if(profiles.cbegin(), profiles.cend(), [&id](const auto &p) { return p.id == id; });
        return match != profiles.cend() && !id.isEmpty() ? &*match : nullptr;
    };
    const auto value = [](const Select *select) {
        return select->currentIndex() >= 0 && select->currentText() == select->itemText(select->currentIndex()) ?
            select->currentData().toString() : select->currentText().trimmed();
    };
    const auto fill = [](Select *select, QStringList choices, const QString &initial, const QString &defaultText, bool file) {
        const QSignalBlocker blocker(select);
        select->clear();
        choices << initial;
        choices.removeAll(QString{});
        choices.removeDuplicates();
        choices.sort(Qt::CaseInsensitive);
        if (!file)
            select->addItem(defaultText, QString{});
        for (const auto &choice : choices)
            select->addItem(file ? QFileInfo(choice).fileName() : choice, choice);
        select->setCurrentIndex(qMax(0, select->findData(initial)));
        if (auto *edit = select->lineEdit())
            edit->setCursorPosition(0);
    };
    const auto active = context_(false);
    const auto pinned = manualContexts_.value(sessionId_);
    const auto seed = pinned.profileId.isEmpty() ? active : pinned;
    QVector<CatalogNode> scopes;
    auto scopesPolicy = QJsonObject{};
    try { scopesPolicy = loadAgentPolicy(localStorePath(directory_)); } catch (const std::exception &) {}
    const auto fillSchemas = [&] {
        const auto *profile = selectedProfile();
        auto database = value(databases);
        if (database.isEmpty() && profile)
            database = profile->database;
        const bool editable = profile && !profile->http.enabled &&
            (usesUpstreamPostgres(profile->driver) || isDistributedPostgres(profile->driver) ||
             profile->driver == DatabaseKind::HighGo || usesSchemaAtConnection(profile->driver) || profile->driver == DatabaseKind::DuckDb ||
             profile->driver == DatabaseKind::SQLServer);
        schemas->setEnabled(editable);
        schemas->setEditable(editable);
        QStringList choices;
        if (editable)
            for (const auto &scope : scopes)
                if (!scope.schema.isEmpty() && (scope.database.isEmpty() || scope.database == database))
                    choices << scope.schema;
        const auto initial = editable && profile->id == seed.profileId && database == seed.database ? seed.schema : QString{};
        fill(schemas, choices, initial, "默认模式", false);
    };
    const auto fillDatabases = [&] {
        const auto *profile = selectedProfile();
        scopes = profile ? namespaces_(profile->id) : QVector<CatalogNode>{};
        const bool file = profile && isFileDatabase(profile->driver);
        const bool editable = profile && !file && !profile->http.enabled && !usesSchemaAtConnection(profile->driver);
        databases->setEnabled(editable);
        databases->setEditable(editable);
        const auto initial = profile ? (profile->id == seed.profileId ? seed.database : profile->database) : QString{};
        QStringList choices;
        if (profile && !file) {
            choices << profile->database;
            if (editable) {
                choices << agentDatabaseScopes(scopesPolicy, *profile).keys();
                for (const auto &scope : scopes)
                    choices << scope.database;
            }
        }
        fill(databases, choices, initial, "连接默认数据库", file);
        fillSchemas();
        note->setText(profile ? "此对话使用选定目标。切换工作区标签页时会保留它。" :
                      "发送时读取活动标签页的连接、数据库和对象。没有活动连接时，可手动选择。");
    };
    connect(databases, &QComboBox::currentTextChanged, &dialog, fillSchemas);
    connect(connections, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, fillDatabases);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connections->setCurrentIndex(qMax(0, connections->findData(pinned.profileId)));
    fillDatabases();
    if (dialog.exec() != QDialog::Accepted)
        return;
    if (const auto *profile = selectedProfile()) {
        auto target = targetContext_(profile->id, value(databases), value(schemas));
        if (target.profileId.isEmpty()) {
            setStatus("所选连接已变化，请重新选择。");
            return;
        }
        target.metadata.reset();
        manualContexts_.insert(sessionId_, std::move(target));
    } else {
        manualContexts_.remove(sessionId_);
    }
    removeEditorAttachment();
    setStatus({});
    if (keepHistory_->isChecked())
        saveHistory();
    question_->setFocus();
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
        turn.modelName = row.value("modelName").toString();
        turn.modelTarget = row.value("modelTarget").toString();
        turn.context.driver = databaseKindFromKey(row.value("driver").toString());
        turn.session = row.value("session").toString();
        if (turn.session.isEmpty())
            turn.session = QUuid::createUuid().toString(QUuid::Id128);
        turn.title = row.value("title").toString().left(80);
        turn.pinned = row.value("pinned").toBool();
        turn.question = row.value("question").toString();
        turn.answer = row.value("answer").toString();
        turn.timestamp = row.value("time").toString();
        turn.error = row.value("error").toString();
        for (const auto &id : row.value("reviews").toArray())
            turn.reviews.append(id.toString());
        turn.directId = row.value("directId").toString();
        turn.directState = row.value("directState").toString();
        turn.directDetail = row.value("directDetail").toString();
        turn.context.executionIdentity = row.value("executionIdentity").toString();
        if (turn.directState == "running")
            turn.directState = "unknown";
        if (turn.directState == "ready")
            turn.directState = "not_run";
        if (turn.question.isEmpty() || (turn.answer.isEmpty() && turn.error.isEmpty() && turn.reviews.isEmpty()))
            continue;
        const auto savedTarget = row.value("manualContext").toObject();
        AiQueryContext target;
        target.profileId = savedTarget.value("connection").toString();
        target.identity = savedTarget.value("identity").toString();
        if (!target.profileId.isEmpty() && !target.identity.isEmpty()) {
            target.database = savedTarget.value("database").toString();
            target.schema = savedTarget.value("schema").toString();
            manualContexts_.insert(turn.session, std::move(target));
        }
        turns_.append(std::move(turn));
    }
    if (chatPreferences_.restoreLastTurn && !turns_.isEmpty())
        displayConversation(turns_.size() - 1);
    else
        updateConversationHeader();
}

void AiAssistant::saveHistory() {
    const auto workspace = localStorePath(directory_);
    try {
        QJsonArray history;
        int budget = 56000;
        if (keepHistory_->isChecked()) {
            QVector<int> priority;
            priority.reserve(turns_.size());
            for (int index = turns_.size() - 1; index >= 0; --index)
                priority.append(index);
            std::stable_partition(priority.begin(), priority.end(), [this](int index) {
                return turns_.at(index).pinned;
            });
            QMap<int, QJsonObject> records;
            for (const auto index : priority) {
                const auto &turn = turns_.at(index);
                const auto &context = turn.context;
                QJsonObject item{{"connection", context.profileId}, {"connectionName", context.profileName},
                    {"identity", context.identity}, {"database", context.database}, {"schema", context.schema},
                    {"model", turn.modelId}, {"modelName", turn.modelName}, {"modelTarget", turn.modelTarget},
                    {"driver", databaseKindKey(context.driver)}, {"session", turn.session},
                    {"title", turn.title}, {"pinned", turn.pinned}, {"question", turn.question},
                    {"answer", turn.answer.left(18000)}, {"time", turn.timestamp}, {"error", turn.error}};
                if (!turn.reviews.isEmpty())
                    item.insert("reviews", QJsonArray::fromStringList(turn.reviews));
                if (!turn.directId.isEmpty()) {
                    item.insert("directId", turn.directId);
                    item.insert("directState", turn.directState);
                    if (!turn.directDetail.isEmpty())
                        item.insert("directDetail", turn.directDetail);
                    item.insert("executionIdentity", context.executionIdentity);
                    if (!aiSqlDraft(turn.answer, true).isEmpty())
                        item.insert("answer", turn.answer);
                }
                if (const auto pinned = manualContexts_.constFind(turn.session); pinned != manualContexts_.cend())
                    item.insert("manualContext", QJsonObject{{"connection", pinned->profileId}, {"identity", pinned->identity},
                        {"database", pinned->database}, {"schema", pinned->schema}});
                const auto size = QJsonDocument(item).toJson(QJsonDocument::Compact).size() + 1;
                if (size <= budget) {
                    budget -= size;
                    records.insert(index, item);
                }
            }
            for (const auto &record : records)
                history.append(record);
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
    const int index = selectedTurn_;
    if (index < 0 || index >= turns_.size()) {
        setStatus("请选择要导出的问答。");
        return;
    }
    const auto session = turns_.at(index).session;
    const auto target = QFileDialog::getSaveFileName(this, "导出 AI 回复", "quesail-answer.md", "Markdown (*.md)");
    if (target.isEmpty())
        return;
    QSaveFile file(target);
    QString transcript = "# Quesail AI\n\n" + conversationTitle(session) + "\n";
    for (const auto &turn : turns_) {
        if (turn.session == session) {
            const auto reply = turn.error.isEmpty() ? turn.answer :
                turn.answer.isEmpty() ? turn.error : turn.answer + "\n\n" + turn.error;
            transcript += QStringLiteral("\n## %1 · %2\n\n%3\n\n%4\n")
                .arg(contextTitle(turn.context), turn.timestamp, turn.question, reply);
        }
    }
    const auto markdown = transcript.toUtf8();
    if (file.open(QIODevice::WriteOnly) && file.write(markdown) == markdown.size() && file.commit())
        setStatus("已导出当前回复。");
    else
        setStatus("无法写入 Markdown 文件。");
}

QWidget *AiAssistant::createQuestionPage() {
    auto *page = new QWidget(this);
    page->setObjectName("aiConversation");
    page->setStyleSheet(R"(
        QWidget#aiConversation, QScrollArea#aiTranscript, QWidget#aiTranscriptBody,
        QWidget#aiTranscriptTurn, QScrollArea#aiTranscript > QWidget > QWidget { background: palette(base); }
        QTextBrowser#aiResponse, QTextBrowser#aiPendingResponse { background: transparent; color: #193047; border: 0; padding: 0; }
        QWidget#aiTranscriptTurn { border-bottom: 1px solid #e4edf4; }
        QFrame#aiHeader { border-bottom: 1px solid #dbe5ee; }
        QLabel[aiSecondary="true"] { color: #526c81; }
        QLabel#aiAsked { background: #eaf2f8; color: #18324b; padding: 8px 10px; border-radius: 7px; }
        QFrame#aiSqlAction { background: #f4f8fb; border: 1px solid #cbdbe8; border-radius: 8px; }
        QLabel#aiSqlTitle { color: #18324b; font-weight: 600; }
        QPushButton#aiSqlCopy { color: #456079; border: 1px solid transparent; border-radius: 5px;
                               background: transparent; padding: 3px 5px; }
        QPushButton#aiSqlCopy:hover { background: #e1ecf5; }
        QPushButton#aiSqlCopy:focus { border-color: #4787b6; }
        QPushButton#aiSqlConfirm { color: white; background: #196ca4; border: 1px solid #196ca4;
                                  border-radius: 5px; padding: 4px 10px; }
        QPushButton#aiSqlConfirm:hover { background: #125984; }
        QPushButton#aiSqlConfirm:focus { border-color: #72b8e6; }
        QPushButton#aiSqlConfirm:disabled { color: #526c81; background: #e5eef5; border-color: #e5eef5; }
        QPlainTextEdit#aiSqlText { background: palette(base); border: 1px solid #dbe5ee; border-radius: 5px; padding: 4px; }
        QLabel#aiStatus { color: #526c81; padding: 0 4px; }
        QFrame#aiComposer { background: #f4f8fb; border: 1px solid #cbdbe8; border-radius: 9px; }
        QPushButton[aiIconButton="true"] { border: 1px solid transparent; border-radius: 5px; background: transparent; padding: 0; }
        QPushButton[aiIconButton="true"]:hover { background: #e1ecf5; }
        QPushButton[aiIconButton="true"]:focus { border-color: #4787b6; }
        QPushButton[aiIconButton="true"]:checked { background: #d8e8f5; }
        QLabel#aiConversationTitle { color: #18324b; font-weight: 600; }
        QComboBox#aiMode, QComboBox#aiActiveModel { background: #fff; border: 1px solid #cbdbe8; border-radius: 5px; }
        QComboBox#aiMode:focus, QComboBox#aiActiveModel:focus { border-color: #4787b6; }
    )");
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);

    auto *header = new QFrame;
    header->setObjectName("aiHeader");
    auto *historyRow = new QHBoxLayout(header);
    historyRow->setContentsMargins(9, 5, 9, 5);
    historyRow->setSpacing(3);
    conversationTitle_ = plainLabel("新对话");
    conversationTitle_->setObjectName("aiConversationTitle");
    conversationTitle_->setWordWrap(false);
    conversationTitle_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    export_ = iconButton(Icon::Export, "导出对话");
    export_->setEnabled(false);
    newChat_ = iconButton(Icon::NewQuery, "新对话");
    newChat_->setObjectName("aiNewChat");
    historyButton_ = iconButton(Icon::Events, "会话历史");
    historyButton_->setObjectName("aiHistory");
    historyButton_->setEnabled(false);
    clear_ = iconButton(Icon::Remove, "清空对话");
    clear_->setObjectName("aiClearHistory");
    clear_->setEnabled(false);
    expandButton_ = iconButton(Icon::Focus, "展开对话区域");
    expandButton_->setObjectName("aiExpandConversation");
    expandButton_->setCheckable(true);
    QPushButton *traceButton = iconButton(Icon::Tasks, "显示执行过程");
    traceButton->setObjectName("aiTraceToggle");
    traceButton->setCheckable(true);
    traceButton->hide();
    auto *tools = iconButton(Icon::Settings, "AI 工具菜单");
    tools->setObjectName("aiSessionTools");
    auto *toolMenu = new QMenu(tools);
    toolMenu->addAction(quickActionIcon(Icon::Settings, false), "AI 首选项", this, [this] { modelPreferences_(); });
    toolMenu->addAction(quickActionIcon(Icon::Plug, false), "MCP 首选项", this, [this] { mcpPreferences_(); });
    toolMenu->addAction(quickActionIcon(Icon::Protection, false), "在对话中查看待审核 SQL", this, &AiAssistant::showReviews);
    toolMenu->addAction(quickActionIcon(Icon::Import, false), "安装 Agent Skill", this, [this] {
        try {
            const auto path = installAgentSkill(QDir(QDir::homePath()).filePath(".agents/skills"));
            setStatus(QStringLiteral("Skill 已就绪 · %1").arg(path));
        } catch (const std::exception &error) {
            setStatus(QString::fromUtf8(error.what()));
        }
    });
    connect(tools, &QPushButton::clicked, this, [tools, toolMenu] {
        toolMenu->popup(tools->mapToGlobal(QPoint(0, tools->height())));
    });
    historyRow->addWidget(conversationTitle_, 1);
    const QList<QPushButton *> toolbar{export_, newChat_, historyButton_, clear_, expandButton_, traceButton, tools};
    for (auto *button : toolbar)
        historyRow->addWidget(button);
    layout->addWidget(header);
    connect(historyButton_, &QPushButton::clicked, this, &AiAssistant::openHistory);
    connect(expandButton_, &QPushButton::toggled, this, [this](bool expanded) {
        const auto label = expanded ? QStringLiteral("恢复并排布局") : QStringLiteral("展开对话区域");
        expandButton_->setToolTip(label);
        expandButton_->setAccessibleName(label);
        expandButton_->setIcon(quickActionIcon(expanded ? Icon::LayoutBeside : Icon::Focus, false));
        emit expansionChanged(expanded);
    });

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

    transcriptScroll_ = new QScrollArea;
    transcriptScroll_->setObjectName("aiTranscript");
    transcriptScroll_->setAccessibleName("会话记录");
    transcriptScroll_->setWidgetResizable(true);
    transcriptScroll_->setFrameShape(QFrame::NoFrame);
    transcriptScroll_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    auto *transcript = new QWidget;
    transcript->setObjectName("aiTranscriptBody");
    transcriptLayout_ = new QVBoxLayout(transcript);
    transcriptLayout_->setContentsMargins(11, 12, 11, 5);
    transcriptLayout_->setSpacing(15);
    transcriptLayout_->addStretch();
    transcriptScroll_->setWidget(transcript);
    auto *tail = transcriptScroll_->verticalScrollBar();
    connect(tail, &QScrollBar::rangeChanged, this, [this, tail](int, int maximum) {
        if (followTranscript_)
            tail->setValue(maximum);
    });
    connect(tail, &QScrollBar::actionTriggered, this, [this, tail] {
        followTranscript_ = tail->maximum() - tail->sliderPosition() <= 16;
    });
    connect(tail, &QScrollBar::sliderMoved, this, [this, tail](int value) {
        followTranscript_ = tail->maximum() - value <= 16;
    });

    trace_ = new MultiLineInput;
    trace_->setReadOnly(true);
    trace_->setObjectName("aiToolTrace");
    trace_->setAccessibleName("执行过程");
    trace_->document()->setMaximumBlockCount(4000);
    results_->addWidget(empty_);
    results_->addWidget(transcriptScroll_);
    results_->addWidget(trace_);
    layout->addWidget(results_, 1);
    connect(traceButton, &QPushButton::toggled, this, [this](bool shown) {
        results_->setCurrentWidget(shown ? static_cast<QWidget *>(trace_) : transcriptScroll_);
    });
    connect(trace_, &QPlainTextEdit::textChanged, this, [traceButton, this] {
        const bool hasTrace = !trace_->document()->isEmpty();
        traceButton->setVisible(hasTrace);
        if (!hasTrace)
            traceButton->setChecked(false);
    });
    connect(results_, &QStackedWidget::currentChanged, this, [this, traceButton](int) {
        const QSignalBlocker blocker(traceButton);
        traceButton->setChecked(results_->currentWidget() == trace_);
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
    contextPicker_ = new PushButton;
    contextPicker_->setObjectName("aiContextPicker");
    contextPicker_->setFixedHeight(25);
    contextPicker_->setCursor(Qt::PointingHandCursor);
    contextPicker_->setAccessibleName("切换 AI 对话上下文");
    contextPicker_->setToolTip("切换连接、数据库和模式");
    connect(contextPicker_, &QPushButton::clicked, this, &AiAssistant::chooseContext);
    contextLabel_ = plainLabel();
    contextLabel_->setObjectName("aiQueryContext");
    contextLabel_->setProperty("aiSecondary", true);
    contextLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    scopeRow->addWidget(contextPicker_);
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

    auto *mentionStatus = plainLabel();
    mentionStatus->setObjectName("aiMentionStatus");
    mentionStatus->setProperty("aiSecondary", true);
    mentionStatus->hide();
    question_ = new ChatQuestion([this](const QString &prefix) -> MentionMatches {
        const auto context = requestContext();
        if (context.profileId.isEmpty())
            return {{}, "请先选择连接和数据库。"};
        const bool loading = requestObjects_ && (!context.metadata || context.metadata->invalidated) &&
            requestObjects_(context);
        if (!context.metadata || context.metadata->invalidated)
            return {{}, loading ? QString("正在加载当前库的对象") : QString("暂无对象缓存。连接数据库后可引用表和视图。")};
        QStringList names;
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
        return {names, loading ? QString("正在加载当前库的对象") : QString("没有匹配的表或视图。")};
    }, [this] { includeSchema_->setChecked(true); }, mentionStatus);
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
    question_->setProperty("baseChatStyle", question_->styleSheet());
    composerLayout->addWidget(question_);
    composerLayout->addWidget(mentionStatus);

    const auto stateCheck = [composer](const QString &text) {
        auto *check = new CheckBox(text, composer);
        check->hide();
        return check;
    };
    includeSelection_ = stateCheck("附带编辑器选区");
    includeSelection_->setObjectName("aiIncludeSelection");
    includeCurrentSql_ = stateCheck("附带当前 SQL");
    includeCurrentSql_->setObjectName("aiIncludeCurrentSql");
    includeSchema_ = stateCheck("附带表结构");
    includeSchema_->setObjectName("aiIncludeSchema");
    includeHistory_ = stateCheck("附带本会话的近期问答");
    includeHistory_->setObjectName("aiIncludeHistory");
    includeHistory_->setChecked(true);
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
            if (state == includeCurrentSql_)
                includeCurrentSqlOverride_ = checked;
            state->setChecked(checked);
        });
    };
    for (auto *state : {includeSelection_, includeCurrentSql_, includeSchema_, includeHistory_, includeError_, includeResult_}) {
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

    mode_ = new ContextSelect(nullptr, ContextSelect::View::Tree);
    mode_->setObjectName("aiMode");
    mode_->setAccessibleName("问答模式与操作");
    mode_->setSearchPlaceholder("搜索模式和操作");
    mode_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    mode_->setMinimumWidth(116);
    mode_->setMaximumWidth(172);
    mode_->setIconSize({14, 14});
    const auto addMode = [this](Icon icon, const QString &id, const QString &mode, const QString &label,
                                const QString &parent = {}, const QString &instruction = {}) {
        const auto title = mode + " · " + label;
        mode_->addTreeItem(quickActionIcon(icon, false), parent.isEmpty() ? title : label,
                           parent.isEmpty() ? mode : title, id, parent);
        mode_->setItemData(mode_->count() - 1, instruction, Qt::UserRole + 17);
    };
    addMode(Icon::Message, "ask", "Ask", "通用问答");
    addMode(Icon::NewQuery, "ask/generate", "Ask", "生成 SQL", "ask", "Generate a SQL draft; do not execute it.");
    addMode(Icon::Info, "ask/explain", "Ask", "解释 SQL", "ask", "Explain the SQL, its output and dialect-specific behavior.");
    addMode(Icon::Tasks, "ask/optimize", "Ask", "优化 SQL", "ask", "Suggest SQL optimizations; explain assumptions and tradeoffs.");
    addMode(Icon::Repair, "ask/fix", "Ask", "修复 SQL", "ask", "Diagnose the issue and provide a corrected SQL draft.");
    addMode(Icon::Compare, "ask/convert", "Ask", "转换方言", "ask", "Convert the SQL to the requested target dialect.");
    addMode(Icon::Automation, "agent", "Agent", "通用问答");
    addMode(Icon::Tables, "agent/schema", "Agent", "查看表结构", "agent",
            "Use authorized read-only metadata tools to inspect the requested table structure.");
    addMode(Icon::Search, "agent/query", "Agent", "查询数据", "agent",
            "Use authorized read-only query tools to answer the data question when needed.");
    addMode(Icon::Run, "agent/execute", "Agent", "执行只读 SQL", "agent",
            "When the current user message explicitly supplies or asks to run a SQL query, use the authorized "
            "quesail_query tool for one read-only query, then explain its actual result. If the tool or scope "
            "cannot execute the SQL, explain the limitation without claiming execution.");
    addMode(Icon::Protection, "agent/review", "Agent", "申请写入审核", "agent",
            "When the current user explicitly requests a database change, confirm the current target using "
            "quesail_connections, which is bound to the active conversation. Submit related supported changes "
            "in one ordered script using quesail_propose_sql, up to 12 statements when the permission allows it. "
            "Report the pending review instead of claiming the script ran.");
    addMode(Icon::Run, "agent/direct", "Agent", "直接执行 SQL", "agent",
            "For a database change explicitly requested in the latest user message, use the bound database scope "
            "and authorized read tools as needed. Return exactly one fenced sql block with the executable DML or DDL "
            "as the entire final reply, without commentary. Quesail will attempt to run that SQL automatically. "
            "For a request to explain, preview, or generate an example, or if the target is ambiguous, answer in prose "
            "without a fenced SQL block. Do not create a review or claim that SQL already ran.");
    connect(mode_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this] {
        mode_->setToolTip(mode_->currentData().toString() == "agent/direct" ?
            QString("发送后自动执行当前库授权的 SQL。高风险语句遵循查询安全设置。") : mode_->currentText());
        refreshContext();
    });
    commands->addWidget(mode_, 2);

    modelPicker_ = new ContextSelect(nullptr, ContextSelect::View::Tree);
    modelPicker_->setObjectName("aiActiveModel");
    modelPicker_->setAccessibleName("AI 模型与提供商");
    modelPicker_->setSearchPlaceholder("搜索模型和提供商");
    modelPicker_->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    modelPicker_->setMinimumWidth(84);
    for (auto *picker : {mode_, modelPicker_})
        picker->setStyleSheet(picker->styleSheet() +
            "QComboBox { padding: 3px 5px; } QComboBox::drop-down { width: 18px; }");
    commands->addWidget(modelPicker_, 3);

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

    footerLayout->addWidget(composer);
    layout->addWidget(footer);

    connect(newChat_, &QPushButton::clicked, this, &AiAssistant::beginConversation);
    connect(clear_, &QPushButton::clicked, this, [this] { deleteConversation(sessionId_); });
    connect(modelPicker_, qOverload<int>(&QComboBox::activated), this, [this](int index) {
        const auto choice = modelPicker_->itemData(index).toString();
        if (choice == "model/settings") {
            refreshModelPicker();
            modelPreferences_();
            return;
        }
        if (choice == "model/manual" || choice == "model/reasoning") {
            refreshModelPicker();
            if (choice == "model/manual")
                editModelId();
            else
                editReasoning();
            return;
        }
        const auto id = choice.startsWith("profile/") ? choice.mid(8) : choice;
        if (id.isEmpty())
            return;
        models_.current = id;
        try {
            saveAiProfiles(localStorePath(directory_), models_);
        } catch (const std::exception &) {
            setStatus("无法保存当前模型配置。");
        }
        refreshModelPicker();
        refreshContext();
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

void AiAssistant::beginConversation() {
    if (isBusy())
        return;
    if (std::none_of(turns_.cbegin(), turns_.cend(), [this](const auto &turn) { return turn.session == sessionId_; })) {
        manualContexts_.remove(sessionId_);
        displayedReviews_.remove(sessionId_);
    }
    sessionId_ = QUuid::createUuid().toString(QUuid::Id128);
    selectedTurn_ = -1;
    setDefaultMode();
    question_->clear();
    trace_->clear();
    includeHistory_->setChecked(true);
    rebuildTranscript();
    includeSelection_->setChecked(false);
    includeError_->setChecked(false);
    includeResultOverride_.reset();
    includeCurrentSqlOverride_.reset();
    includeSchema_->setChecked(false);
    activeTemplates_.clear();
    removeEditorAttachment();
    removeFileAndSkill();
    setStatus({});
    setBusy(false);
    question_->setFocus();
}

QString AiAssistant::conversationTitle(const QString &session) const {
    for (const auto &turn : turns_) {
        if (turn.session == session)
            return turn.title.isEmpty() ? turn.question.simplified().left(80) : turn.title;
    }
    return QStringLiteral("新对话");
}

void AiAssistant::updateConversationHeader() {
    const auto title = conversationTitle(sessionId_);
    conversationTitle_->setText(conversationTitle_->fontMetrics().elidedText(title, Qt::ElideRight,
        qMax(90, conversationTitle_->width())));
    conversationTitle_->setToolTip(title.toHtmlEscaped());
    historyButton_->setEnabled(!isBusy() && !turns_.isEmpty());
    clear_->setEnabled(!isBusy() && selectedTurn_ >= 0);
    export_->setEnabled(!isBusy() && selectedTurn_ >= 0);
}

void AiAssistant::openHistory() {
    if (isBusy())
        return;
    if (!historyPopup_) {
        historyPopup_ = new QFrame(this, Qt::Popup | Qt::FramelessWindowHint);
        historyPopup_->setObjectName("aiHistoryPopup");
        historyPopup_->setStyleSheet(R"(
            QFrame#aiHistoryPopup { background: #fff; border: 1px solid #cbdbe8; border-radius: 8px; }
            QListWidget { border: 0; background: #fff; }
            QListWidget::item { padding: 6px 7px; border-radius: 4px; }
            QListWidget::item:selected { background: #d8e8f5; color: #18324b; }
        )");
        auto *layout = new QVBoxLayout(historyPopup_);
        layout->setContentsMargins(9, 9, 9, 7);
        layout->setSpacing(5);
        historySearch_ = new TextInput;
        historySearch_->setObjectName("aiHistorySearch");
        historySearch_->setAccessibleName("搜索历史对话");
        historySearch_->setPlaceholderText("搜索历史对话");
        historySearch_->addAction(quickActionIcon(Icon::Search, false), QLineEdit::LeadingPosition);
        layout->addWidget(historySearch_);
        historyList_ = new QListWidget;
        historyList_->setObjectName("aiHistoryList");
        historyList_->setAccessibleName("历史对话");
        historyList_->setWordWrap(true);
        layout->addWidget(historyList_, 1);

        auto *commands = new QHBoxLayout;
        commands->setSpacing(4);
        auto *open = new PushButton("打开");
        auto *pin = new PushButton("置顶");
        auto *rename = iconButton(Icon::Edit, "重命名对话");
        auto *retry = iconButton(Icon::Refresh, "重新编辑问题");
        auto *remove = iconButton(Icon::Remove, "删除对话");
        rename->setObjectName("aiHistoryRename");
        remove->setObjectName("aiHistoryDelete");
        retry->setObjectName("aiHistoryRetry");
        pin->setObjectName("aiHistoryPin");
        const QList<QPushButton *> actions{open, pin, rename, retry, remove};
        commands->addStretch();
        for (auto *action : actions)
            commands->addWidget(action);
        layout->addLayout(commands);

        const auto selectedSession = [this] {
            const auto *item = historyList_->currentItem();
            return item ? item->data(Qt::UserRole).toString() : QString{};
        };
        connect(historyList_, &QListWidget::currentItemChanged, historyPopup_, [actions, pin](QListWidgetItem *item) {
            const bool selected = item && !item->data(Qt::UserRole).toString().isEmpty();
            for (auto *button : actions)
                button->setEnabled(selected);
            pin->setText(selected && item->data(Qt::UserRole + 1).toBool() ? "取消置顶" : "置顶");
        });
        connect(historyList_, &QListWidget::itemActivated, this, [this](QListWidgetItem *item) {
            selectConversation(item->data(Qt::UserRole).toString());
        });
        connect(open, &QPushButton::clicked, this, [this, selectedSession] {
            selectConversation(selectedSession());
        });
        connect(historySearch_, &QLineEdit::textChanged, this, &AiAssistant::updateHistoryItems);
        connect(historySearch_, &QLineEdit::returnPressed, this, [this, selectedSession] {
            selectConversation(selectedSession());
        });
        connect(pin, &QPushButton::clicked, this, [this, selectedSession] {
            pinConversation(selectedSession());
        });
        connect(rename, &QPushButton::clicked, this, [this, selectedSession] {
            renameConversation(selectedSession());
        });
        connect(retry, &QPushButton::clicked, this, [this, selectedSession] {
            reopenQuestion(selectedSession());
        });
        connect(remove, &QPushButton::clicked, this, [this, selectedSession] {
            deleteConversation(selectedSession());
        });
    }
    {
        const QSignalBlocker blocker(historySearch_);
        historySearch_->clear();
    }
    updateHistoryItems();
    const auto available = historyButton_->screen()->availableGeometry();
    const auto rows = qBound(1, historyList_->count(), 6);
    historyPopup_->resize(qMin(qBound(280, width() - 18, 395), available.width()),
                          qMin(78 + 42 * rows, available.height()));
    auto position = historyButton_->mapToGlobal(QPoint(historyButton_->width() - historyPopup_->width(), historyButton_->height() + 3));
    position.setX(qBound(available.left(), position.x(), qMax(available.left(), available.right() - historyPopup_->width() + 1)));
    position.setY(qBound(available.top(), position.y(), qMax(available.top(), available.bottom() - historyPopup_->height() + 1)));
    historyPopup_->move(position);
    historyPopup_->show();
    historySearch_->setFocus(Qt::PopupFocusReason);
}

void AiAssistant::updateHistoryItems() {
    const auto *current = historyList_->currentItem();
    const auto selection = current ? current->data(Qt::UserRole).toString() : sessionId_;
    historyList_->clear();
    const auto search = historySearch_->text().trimmed();
    QSet<QString> seen;
    QVector<const Turn *> latest;
    for (auto it = turns_.crbegin(); it != turns_.crend(); ++it) {
        if (!seen.contains(it->session)) {
            seen.insert(it->session);
            latest.append(&*it);
        }
    }
    std::stable_partition(latest.begin(), latest.end(), [](const Turn *turn) { return turn->pinned; });
    for (const auto *turn : latest) {
        const auto title = conversationTitle(turn->session);
        const auto context = contextTitle(turn->context);
        if (!search.isEmpty() && !title.contains(search, Qt::CaseInsensitive) &&
            !context.contains(search, Qt::CaseInsensitive) &&
            !turn->question.contains(search, Qt::CaseInsensitive))
            continue;
        const auto description = context.isEmpty() ? QStringLiteral("无连接") : context;
        auto *item = new QListWidgetItem(quickActionIcon(turn->error.isEmpty() ? Icon::Message : Icon::Info, false),
                                         (turn->pinned ? QStringLiteral("置顶  ") : QString{}) + title + '\n' + description, historyList_);
        item->setData(Qt::UserRole, turn->session);
        item->setData(Qt::UserRole + 1, turn->pinned);
        item->setToolTip(title.toHtmlEscaped());
        const auto date = QDateTime::fromString(turn->timestamp, Qt::ISODate).toLocalTime();
        item->setData(Qt::AccessibleDescriptionRole, (turn->pinned ? QStringLiteral("已置顶，") : QString{}) +
            (turn->error.isEmpty() ? QString{} : QStringLiteral("未完成，")) + date.toString("yyyy-MM-dd HH:mm"));
        if (selection == turn->session)
            historyList_->setCurrentItem(item);
    }
    if (historyList_->count() && !historyList_->currentItem())
        historyList_->setCurrentRow(0);
    if (!historyList_->count()) {
        auto *empty = new QListWidgetItem("没有匹配的对话", historyList_);
        empty->setFlags(Qt::NoItemFlags);
        historyList_->setCurrentItem(empty);
    }
}

void AiAssistant::selectConversation(const QString &session) {
    if (session.isEmpty() || isBusy())
        return;
    for (int i = turns_.size() - 1; i >= 0; --i) {
        if (turns_.at(i).session != session)
            continue;
        historyPopup_->hide();
        displayConversation(i);
        return;
    }
}

void AiAssistant::renameConversation(const QString &session) {
    if (session.isEmpty() || isBusy())
        return;
    historyPopup_->hide();
    const auto title = editChatText(this, "重命名对话", "对话名称", conversationTitle(session), 80);
    if (!title || title->isEmpty())
        return;
    for (auto &turn : turns_) {
        if (turn.session == session)
            turn.title = *title;
    }
    updateConversationHeader();
    saveHistory();
}

void AiAssistant::pinConversation(const QString &session) {
    const auto entry = std::find_if(turns_.cbegin(), turns_.cend(), [&session](const Turn &turn) { return turn.session == session; });
    if (entry == turns_.cend() || isBusy())
        return;
    const auto pinned = !entry->pinned;
    for (auto &turn : turns_) {
        if (turn.session == session)
            turn.pinned = pinned;
    }
    updateHistoryItems();
    saveHistory();
}

void AiAssistant::deleteConversation(const QString &session) {
    if (session.isEmpty() || isBusy())
        return;
    if (historyPopup_)
        historyPopup_->hide();
    const bool current = sessionId_ == session;
    if (MessageDialog::question(this, current ? "清空对话" : "删除对话",
        QStringLiteral("删除「%1」中的问答记录？").arg(conversationTitle(session)),
        QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    manualContexts_.remove(session);
    displayedReviews_.remove(session);
    for (int i = turns_.size() - 1; i >= 0; --i) {
        if (turns_.at(i).session != session)
            continue;
        turns_.removeAt(i);
        if (i <= selectedTurn_)
            --selectedTurn_;
    }
    if (current)
        beginConversation();
    else
        updateConversationHeader();
    saveHistory();
}

void AiAssistant::reopenQuestion(const QString &session) {
    if (session.isEmpty() || isBusy())
        return;
    const auto entry = std::find_if(turns_.crbegin(), turns_.crend(), [&session](const Turn &turn) { return turn.session == session; });
    if (entry == turns_.crend())
        return;
    historyPopup_->hide();
    beginConversation();
    question_->setPlainText(entry->question);
    setStatus("已恢复问题，请核对模型和连接后发送。");
}

void AiAssistant::refreshContext() {
    const auto context = pending_ ? pending_->context : requestContext();
    auto text = contextTitle(context);
    if (!context.objectName.isEmpty())
        text += QStringLiteral(" / ") + context.objectName;
    const bool manual = manualContexts_.contains(sessionId_);
    const auto scope = context.identity + QChar::Null + context.database + QChar::Null + context.schema;
    if (scope != visibleContext_) {
        includeSelection_->setChecked(false);
        includeSchema_->setChecked(false);
        includeError_->setChecked(false);
        includeResultOverride_.reset();
        includeCurrentSqlOverride_.reset();
        visibleContext_ = scope;
    }
    contextPicker_->setText(hasEditorAttachment() ? "附加来源" : manual ? "指定目标" : "跟随标签页");
    contextPicker_->setIcon(context.driver == DatabaseKind::Unknown ? quickActionIcon(Icon::Database, false) : databaseIcon(context.driver));
    contextPicker_->setIconSize({14, 14});
    contextPicker_->setEnabled(!isBusy() && bool(targetContext_));
    contextLabel_->setText(text.isEmpty() ? (manual ? "目标连接已变化" : "当前标签页无连接") : text);
    contextLabel_->setToolTip(text.toHtmlEscaped());
    editorAttachmentRow_->setVisible(hasEditorAttachment());
    editorAttachmentRow_->setEnabled(!isBusy());
    if (hasEditorAttachment())
        editorAttachmentLabel_->setText((fixingError_ ? QStringLiteral("失败语句与错误") : QStringLiteral("已附加 SQL 选区")) +
            (context.selection.size() > 12000 ? QStringLiteral(" · 已截断至 12,000 字符") : QString{}));
    includeSelection_->setEnabled(!isBusy() && !hasEditorAttachment() && (includeSelection_->isChecked() || !context.selection.isEmpty()));
    includeCurrentSql_->setChecked(!hasEditorAttachment() && context.hasCurrentSql &&
        includeCurrentSqlOverride_.value_or(chatPreferences_.sendCurrentSql));
    includeCurrentSql_->setEnabled(!isBusy() && !hasEditorAttachment() && context.hasCurrentSql);
    includeSchema_->setEnabled(!isBusy() && (includeSchema_->isChecked() || (context.metadata && !context.metadata->invalidated)));
    includeHistory_->setEnabled(!isBusy());
    includeError_->setEnabled(!isBusy() && !fixingError_ && (includeError_->isChecked() || !context.error.isEmpty()));
    includeResult_->setChecked(!context.result.isEmpty() && includeResultOverride_.value_or(chatPreferences_.sendResultPreview));
    includeResult_->setEnabled(!isBusy() && !context.result.isEmpty());
    static_cast<ChatQuestion *>(question_)->refreshMentions();
}

void AiAssistant::displayConversation(int index) {
    if (isBusy() || index < 0 || index >= turns_.size())
        return;
    const auto &turn = turns_.at(index);
    selectedTurn_ = index;
    sessionId_ = turn.session;
    editorAttachment_.reset();
    fixingError_ = false;
    includeCurrentSqlOverride_.reset();
    trace_->setPlainText(turn.trace);
    setStatus({});
    rebuildTranscript();
    updateConversationHeader();
    refreshContext();
}

QWidget *AiAssistant::appendTranscriptTurn(const Turn &turn, bool waiting) {
    auto *entry = new QWidget;
    entry->setObjectName("aiTranscriptTurn");
    auto *layout = new QVBoxLayout(entry);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(7);
    auto *asked = plainLabel(turn.question);
    asked->setObjectName("aiAsked");
    asked->setTextInteractionFlags(Qt::TextSelectableByMouse);
    asked->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    auto *questionRow = new QHBoxLayout;
    questionRow->setContentsMargins(24, 0, 0, 0);
    questionRow->addWidget(asked, 1);
    layout->addLayout(questionRow);

    const bool displayDirectSql = !waiting && turn.error.isEmpty() && !turn.directId.isEmpty();
    const auto executableSql = displayDirectSql ? aiExecutableSql(turn.answer) : QString{};
    const auto directSql = displayDirectSql && executableSql.isEmpty() ?
        aiSqlDraft(turn.answer, true) : executableSql;
    if (waiting) {
        streamStatus_ = plainLabel(agentMode() ? "Agent 正在处理" : "正在等待回复");
        streamStatus_->setProperty("aiSecondary", true);
        layout->addWidget(streamStatus_);
        auto *reply = new ChatReply(chatFont_);
        reply->setObjectName("aiPendingResponse");
        reply->setAccessibleName("正在生成的回复");
        reply->hide();
        pendingReply_ = reply;
        layout->addWidget(reply);
    } else {
        if (executableSql.isEmpty()) {
            auto *reply = new ChatReply(chatFont_);
            reply->setObjectName("aiResponse");
            reply->setAccessibleName(turn.error.isEmpty() ? "AI 回复" : "请求未完成");
            if (!turn.answer.isEmpty())
                reply->render(turn.answer, turn.context.driver);
            else
                reply->setPlainText(turn.error);
            layout->addWidget(reply);
        }
        if (!turn.answer.isEmpty() && !turn.error.isEmpty()) {
            auto *feedback = plainLabel(turn.error);
            feedback->setProperty("aiSecondary", true);
            layout->addWidget(feedback);
        }
        auto *actionRow = new QHBoxLayout;
        actionRow->setContentsMargins(0, 0, 0, 0);
        actionRow->setSpacing(5);
        const auto sql = turn.error.isEmpty() && directSql.isEmpty() ? aiSqlDraft(turn.answer) : QString{};
        if (!sql.isEmpty()) {
            auto *open = new PushButton(quickActionIcon(Icon::NewQuery, false), "打开 SQL 草稿");
            open->setObjectName("aiOpenDraft");
            const auto target = contextTitle(turn.context);
            open->setToolTip(target.isEmpty() ? QStringLiteral("打开未绑定连接的 SQL 草稿") :
                               QStringLiteral("原查询范围 · %1").arg(target).toHtmlEscaped());
            open->setEnabled(!isBusy());
            actionRow->addWidget(open);
            connect(open, &QPushButton::clicked, this, [this, sql, context = turn.context] {
                if (!openDraft_(context, sql, chatPreferences_.draftTarget))
                    setStatus("原连接已更改或不存在。请选择查询连接后粘贴 SQL 草稿。");
            });
        }
        if (!turn.trace.isEmpty()) {
            auto *details = iconButton(Icon::Tasks, "查看此轮执行过程");
            details->setObjectName("aiTurnTrace");
            actionRow->addWidget(details);
            connect(details, &QPushButton::clicked, this, [this, trace = turn.trace] {
                Dialog dialog(this);
                dialog.setWindowTitle("执行过程");
                dialog.resize(640, 460);
                auto *layout = new QVBoxLayout(&dialog);
                auto *content = new MultiLineInput;
                content->setReadOnly(true);
                content->setPlainText(trace);
                layout->addWidget(content, 1);
                auto *done = new PushButton("关闭");
                layout->addWidget(done, 0, Qt::AlignRight);
                connect(done, &QPushButton::clicked, &dialog, &QDialog::accept);
                dialog.exec();
            });
        }
        if (executableSql.isEmpty()) {
            actionRow->addStretch();
            auto *copy = iconButton(Icon::Copy, !turn.answer.isEmpty() ? "复制 Markdown" : "复制错误");
            copy->setObjectName("aiCopyReply");
            connect(copy, &QPushButton::clicked, this, [text = turn.answer.isEmpty() ? turn.error : turn.answer] {
                QApplication::clipboard()->setText(text);
            });
            actionRow->addWidget(copy);
        }
        if (actionRow->isEmpty())
            delete actionRow;
        else
            layout->addLayout(actionRow);
    }
    for (const auto &id : turn.reviews) {
        const auto record = reviewRecord(directory_, id);
        if (!record.isEmpty())
            layout->addWidget(createReviewCard(record));
    }
    if (!directSql.isEmpty()) {
        auto *card = createSqlCard("执行 SQL", contextTitle(turn.context), directSql, turn.context.driver, turn.directId, true);
        card->setToolTip(turn.context.database.toHtmlEscaped());
        updateSqlCard(card, turn.directState, turn.directDetail);
        layout->addWidget(card);
    } else if (!waiting && !turn.directId.isEmpty() && turn.error.isEmpty()) {
        auto *note = plainLabel("本轮没有自动执行 SQL。");
        note->setProperty("aiSecondary", true);
        layout->addWidget(note);
    }
    transcriptLayout_->insertWidget(transcriptLayout_->count() - 1, entry);
    return entry;
}

void AiAssistant::rebuildTranscript() {
    while (transcriptLayout_->count() > 1) {
        auto *item = transcriptLayout_->takeAt(0);
        delete item->widget();
        delete item;
    }
    pendingCard_ = nullptr;
    pendingReply_ = nullptr;
    streamStatus_ = nullptr;
    for (const auto &turn : turns_) {
        if (turn.session == sessionId_)
            appendTranscriptTurn(turn);
    }
    for (const auto &id : displayedReviews_.value(sessionId_)) {
        const auto record = reviewRecord(directory_, id);
        if (!record.isEmpty())
            transcriptLayout_->insertWidget(transcriptLayout_->count() - 1, createReviewCard(record));
    }
    results_->setCurrentWidget(transcriptLayout_->count() > 1 ? static_cast<QWidget *>(transcriptScroll_) : empty_);
    scrollTranscriptToEnd();
}

void AiAssistant::scrollTranscriptToEnd() {
    followTranscript_ = true;
    const auto session = sessionId_;
    QTimer::singleShot(0, transcriptScroll_, [this, session] {
        if (sessionId_ != session || !followTranscript_)
            return;
        transcriptLayout_->activate();
        auto *scroll = transcriptScroll_->verticalScrollBar();
        scroll->setValue(scroll->maximum());
    });
}

void AiAssistant::appendAnswerDelta(const QString &text) {
    if (!pending_ || text.isEmpty() || pending_->answer.size() + text.size() > 1024 * 1024)
        return;
    const bool first = pending_->answer.isEmpty();
    pending_->answer += text;
    if (first)
        renderPartialAnswer();
    else if (!renderTimer_->isActive())
        renderTimer_->start(pending_->answer.size() < 24000 ? 55 : 225);
}

void AiAssistant::resetPartialAnswer() {
    if (!pending_ || !pendingReply_)
        return;
    renderTimer_->stop();
    pending_->answer.clear();
    pendingReply_->hide();
    streamStatus_->setText(agentMode() ? "Agent 正在处理工具结果" : "正在等待回复");
    streamStatus_->show();
}

void AiAssistant::renderPartialAnswer() {
    if (!pending_ || !pendingReply_ || pending_->answer.isEmpty())
        return;
    streamStatus_->hide();
    auto markdown = pending_->answer;
    // Markdown parsers differ on an open fence. Close it only in the preview.
    static const QRegularExpression fence(QStringLiteral(R"(^[ \t]{0,3}(`{3,}|~{3,})([^\n]*)$)"),
                                         QRegularExpression::MultilineOption);
    QString openFence;
    auto lines = fence.globalMatch(markdown);
    while (lines.hasNext()) {
        const auto match = lines.next();
        const auto token = match.captured(1);
        if (openFence.isEmpty())
            openFence = token;
        else if (openFence.front() == token.front() && token.size() >= openFence.size() &&
                 match.captured(2).trimmed().isEmpty())
            openFence.clear();
    }
    if (!openFence.isEmpty())
        markdown += '\n' + openFence;
    static_cast<ChatReply *>(pendingReply_)->render(markdown, pending_->context.driver);
    pendingReply_->show();
    if (followTranscript_)
        scrollTranscriptToEnd();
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
    chatFont_ = QApplication::font();
    if (!chatPreferences_.fontFamily.isEmpty())
        chatFont_.setFamily(chatPreferences_.fontFamily);
    if (chatPreferences_.fontSize)
        chatFont_.setPointSize(chatPreferences_.fontSize);
    auto family = chatFont_.family();
    family.replace('\\', "\\\\").replace('"', "\\\"");
    question_->setStyleSheet(question_->property("baseChatStyle").toString() +
        QString("QPlainTextEdit#aiQuestion { font-family: \"%1\"; font-size: %2pt; }")
            .arg(family).arg(qMax(8, chatFont_.pointSize())));
    question_->document()->setDefaultFont(chatFont_);
    for (auto *browser : transcriptScroll_->findChildren<QTextBrowser *>("aiResponse"))
        static_cast<ChatReply *>(browser)->setChatFont(chatFont_);
}

QFrame *AiAssistant::createSqlCard(const QString &title, const QString &target, const QString &sql,
                                  DatabaseKind driver, const QString &id, bool direct, const QString &reason) {
    auto *card = new QFrame;
    card->setObjectName("aiSqlAction");
    card->setProperty("sqlId", id);
    card->setProperty("direct", direct);
    auto *layout = new QVBoxLayout(card);
    layout->setContentsMargins(10, 9, 10, 9);
    layout->setSpacing(6);
    auto *header = new QHBoxLayout;
    auto *heading = plainLabel(title);
    heading->setObjectName("aiSqlTitle");
    header->addWidget(heading, 1);
    auto *copy = new PushButton(quickActionIcon(Icon::Copy, false), "复制 SQL");
    copy->setObjectName("aiSqlCopy");
    copy->setAccessibleName("复制完整 SQL");
    copy->setToolTip("复制完整 SQL");
    copy->setIconSize(QSize(14, 14));
    auto *restoreCopyLabel = new QTimer(copy);
    restoreCopyLabel->setSingleShot(true);
    restoreCopyLabel->setInterval(1600);
    connect(restoreCopyLabel, &QTimer::timeout, copy, [copy] { copy->setText("复制 SQL"); });
    connect(copy, &QPushButton::clicked, copy, [copy, restoreCopyLabel, sql] {
        QApplication::clipboard()->setText(sql);
        copy->setText("已复制");
        restoreCopyLabel->start();
    });
    header->addWidget(copy);
    layout->addLayout(header);
    for (const auto &text : {target, reason}) {
        if (text.isEmpty())
            continue;
        auto *detail = plainLabel(text);
        detail->setProperty("aiSecondary", true);
        detail->setTextInteractionFlags(Qt::TextSelectableByMouse);
        layout->addWidget(detail);
    }

    auto *script = new MultiLineInput;
    script->setObjectName("aiSqlText");
    script->setAccessibleName("SQL 脚本");
    script->setReadOnly(true);
    installSqlTextAppearance(*script);
    script->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    appendSqlToLog(*script, sql, driver);
    script->moveCursor(QTextCursor::Start);
    script->setFixedHeight(qBound(55, script->fontMetrics().lineSpacing() * script->blockCount() + 20, 156));
    layout->addWidget(script);

    auto *status = new QHBoxLayout;
    status->setSpacing(5);
    auto *glyph = new QLabel;
    glyph->setObjectName("aiSqlStateIcon");
    glyph->setFixedSize(15, 15);
    status->addWidget(glyph, 0, Qt::AlignTop);
    auto *state = plainLabel();
    state->setObjectName("aiSqlState");
    status->addWidget(state, 1);
    layout->addLayout(status);
    if (!direct) {
        auto *actions = new QHBoxLayout;
        actions->addStretch();
        auto *reject = new PushButton("拒绝");
        reject->setObjectName("aiSqlReject");
        actions->addWidget(reject);
        auto *confirm = new PushButton("批准并执行");
        confirm->setObjectName("aiSqlConfirm");
        actions->addWidget(confirm);
        layout->addLayout(actions);
    }
    return card;
}

QFrame *AiAssistant::createReviewCard(const QJsonObject &record) {
    const auto id = record.value("id").toString();
    const auto sql = record.value("sql").toString();
    const auto database = record.value("database").toString();
    const auto schema = record.value("schema").toString();
    const auto target = QStringList{record.value("name").toString(),
        QDir::isAbsolutePath(database) ? QFileInfo(database).fileName() : database, schema}
        .filter(QRegularExpression(".+")).join(" / ");
    const auto profiles = profiles_();
    const auto profile = std::find_if(profiles.cbegin(), profiles.cend(), [&record](const auto &item) {
        return record.value("connection") == item.id;
    });
    const auto driver = profile == profiles.cend() ? DatabaseKind::Unknown : profile->driver;
    auto *card = createSqlCard("SQL 写入申请", target, sql, driver, id, false, record.value("reason").toString());
    card->setToolTip(database.toHtmlEscaped());
    updateSqlCard(card, record.value("state").toString());
    connect(card->findChild<QPushButton *>("aiSqlReject"), &QPushButton::clicked, card, [this, id, sql] {
        try {
            if (authorizeAgentReview(localStorePath(directory_), id, sql, false).isEmpty())
                setStatus("申请状态已变化。");
        } catch (const std::exception &) {
            setStatus("无法更新申请。");
        }
        refreshReviewCards();
    });
    connect(card->findChild<QPushButton *>("aiSqlConfirm"), &QPushButton::clicked, card, [this, card, record] {
        updateSqlCard(card, "approved");
        if (!executeReview_(record))
            setStatus("未运行 SQL。请检查申请状态、连接授权和目标数据库。");
        refreshReviewCards();
    });
    return card;
}

void AiAssistant::attachReview(const QString &id) {
    if (!pending_ || !pending_->requestReview || !pendingCard_ || id.isEmpty() || pending_->reviews.contains(id))
        return;
    const auto row = reviewRecord(directory_, id);
    const auto &context = pending_->context;
    if (row.value("connection") != context.profileId || row.value("database") != context.database ||
        row.value("schema") != context.schema)
        return;
    if (auto imported = displayedReviews_.find(sessionId_);
        imported != displayedReviews_.end() && imported->removeOne(id)) {
        for (auto *card : transcriptScroll_->findChildren<QFrame *>("aiSqlAction")) {
            if (card->property("sqlId") == id && !card->property("direct").toBool()) {
                delete card;
                break;
            }
        }
    }
    pending_->reviews.append(id);
    pendingCard_->layout()->addWidget(createReviewCard(row));
    if (followTranscript_)
        scrollTranscriptToEnd();
}

void AiAssistant::refreshReviewCards() {
    const auto cards = transcriptScroll_->findChildren<QFrame *>("aiSqlAction");
    if (std::none_of(cards.cbegin(), cards.cend(), [](const auto *card) { return !card->property("direct").toBool(); }))
        return;
    try {
        QHash<QString, QString> states;
        for (const auto &entry : agentReviews(localStorePath(directory_))) {
            const auto row = entry.toObject();
            states.insert(row.value("id").toString(), row.value("state").toString());
        }
        for (auto *card : cards)
            if (!card->property("direct").toBool())
                updateSqlCard(card, states.value(card->property("sqlId").toString()));
    } catch (const std::exception &) {}
}

void AiAssistant::setDirectState(const QString &id, const QString &state, const QString &detail) {
    for (auto &turn : turns_) {
        if (turn.directId == id) {
            turn.directState = state;
            turn.directDetail = detail;
            saveHistory();
            break;
        }
    }
    for (auto *card : transcriptScroll_->findChildren<QFrame *>("aiSqlAction"))
        if (card->property("direct").toBool() && card->property("sqlId") == id)
            updateSqlCard(card, state, detail);
}

void AiAssistant::showReviews() {
    bool found = false;
    try {
        for (const auto &entry : agentReviews(localStorePath(directory_))) {
            const auto row = entry.toObject();
            if (row.value("state") != "pending")
                continue;
            const auto id = row.value("id").toString();
            const auto cards = transcriptScroll_->findChildren<QFrame *>("aiSqlAction");
            const auto existing = std::find_if(cards.cbegin(), cards.cend(), [&id](const auto *card) {
                return !card->property("direct").toBool() && card->property("sqlId") == id;
            });
            if (existing == cards.cend()) {
                displayedReviews_[sessionId_].append(id);
                auto *card = createReviewCard(row);
                transcriptLayout_->insertWidget(transcriptLayout_->count() - 1, card);
                results_->setCurrentWidget(transcriptScroll_);
                transcriptScroll_->ensureWidgetVisible(card);
            } else {
                transcriptScroll_->ensureWidgetVisible(*existing);
            }
            found = true;
        }
        setStatus(found ? QString{} : QString("没有待审核的 SQL。"));
    } catch (const std::exception &) {
        setStatus("无法读取写入申请。");
    }
}

namespace {
QString excerptForHistory(const QString &text, int limit) {
    if (text.size() <= limit)
        return text;
    auto head = text.left(limit * 2 / 3);
    auto tail = text.right(limit - head.size());
    if (!head.isEmpty() && head.back().isHighSurrogate())
        head.chop(1);
    if (!tail.isEmpty() && tail.front().isLowSurrogate())
        tail.remove(0, 1);
    return head + "\n[Earlier message excerpt]\n" + tail;
}

QString conversationModelTarget(const AiProfile &profile) {
    const auto target = profile.provider == AiProviderKind::Api ?
        aiCompletionEndpoint(profile.endpoint, profile.api).toString() : profile.executable;
    const auto identity = QString::number(int(profile.provider)) + QChar::Null +
        aiApiKey(profile.api) + QChar::Null + target;
    return QString::fromLatin1(QCryptographicHash::hash(identity.toUtf8(), QCryptographicHash::Sha256).toHex());
}
}

QJsonArray AiAssistant::conversationHistory(const AiQueryContext &context, const AiProfile &profile,
                                            int byteBudget) const {
    QJsonArray history;
    if (byteBudget <= 0)
        return history;
    const auto target = conversationModelTarget(profile);
    std::optional<QHash<QString, QString>> reviewStates;
    for (auto it = turns_.crbegin(); it != turns_.crend() && history.size() < 16; ++it) {
        const auto &prior = *it;
        if (prior.session != sessionId_ || prior.modelId != profile.id || prior.modelTarget != target)
            continue;
        const auto &source = prior.context;
        const bool changedScope = source.profileId != context.profileId || source.identity != context.identity ||
            source.database != context.database || source.schema != context.schema;
        const auto question = changedScope ? QString::fromUtf8(QJsonDocument(QJsonObject{
            {"question", prior.question}, {"historicalDatabaseContext", contextTitle(source)}
        }).toJson(QJsonDocument::Compact)) : prior.question;
        QJsonObject user{{"role", "user"}, {"content", question}};
        auto reply = prior.answer;
        if (!prior.error.isEmpty())
            reply += "\n[The earlier response did not finish.]";
        QJsonArray sqlActions;
        if (!prior.directId.isEmpty() && prior.directState != "ready")
            sqlActions.append(QJsonObject{{"action", "direct_execution"}, {"state", prior.directState}});
        if (!prior.reviews.isEmpty() && !reviewStates) {
            reviewStates.emplace();
            try {
                for (const auto &entry : agentReviews(localStorePath(directory_))) {
                    const auto record = entry.toObject();
                    reviewStates->insert(record.value("id").toString(), record.value("state").toString());
                }
            } catch (const std::exception &) {}
        }
        for (const auto &id : prior.reviews) {
            const auto state = reviewStates->value(id);
            if (!state.isEmpty())
                sqlActions.append(QJsonObject{{"action", "write_review"}, {"state", state}});
        }
        if (!sqlActions.isEmpty())
            reply += "\n\nQuesail desktop SQL status: " + QString::fromUtf8(QJsonDocument(sqlActions).toJson(QJsonDocument::Compact));
        QJsonObject assistant{{"role", "assistant"}, {"content", reply}};
        const auto cost = [&] {
            return QJsonDocument(user).toJson(QJsonDocument::Compact).size() +
                QJsonDocument(assistant).toJson(QJsonDocument::Compact).size() + 2;
        };
        if (cost() > byteBudget) {
            if (byteBudget < 512)
                break;
            // A character can occupy six bytes once JSON-escaped. Leave space for the
            // message envelopes and the excerpt markers before splitting the remaining budget.
            const int limit = (byteBudget - 256) / 6;
            const int questionLimit = qMin<int>(question.size(), limit / 2);
            user.insert("content", excerptForHistory(question, questionLimit));
            assistant.insert("content", excerptForHistory(reply, limit - questionLimit));
        }
        byteBudget -= cost();
        history.prepend(assistant);
        history.prepend(user);
    }
    return history;
}

QJsonArray AiAssistant::messages(const AiQueryContext &context) const {
    QJsonObject input{{"question", question_->toPlainText().trimmed()}};
    if (context.driver != DatabaseKind::Unknown)
        input.insert("dialect", databaseKindName(context.driver));
    if (!context.database.isEmpty())
        input.insert("database", isFileDatabase(context.driver) ? QFileInfo(context.database).fileName() : context.database);
    if (!context.schema.isEmpty())
        input.insert("currentSchema", context.schema);
    if (!context.tabKind.isEmpty())
        input.insert("currentTab", context.tabKind);
    if (!context.objectName.isEmpty())
        input.insert("currentObject", QJsonObject{{"name", context.objectName}, {"kind", context.objectKind}});
    if (includeCurrentSql_->isChecked() && !context.currentSql.trimmed().isEmpty()) {
        auto sql = context.currentSql.left(12000);
        if (!sql.isEmpty() && sql.at(sql.size() - 1).isHighSurrogate())
            sql.chop(1);
        input.insert("currentSql", sql);
        if (sql.size() < context.currentSql.size())
            input.insert("currentSqlTruncated", true);
    }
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
    const bool agent = agentMode();
    if (agent)
        input.insert("todayLocal", QDate::currentDate().toString(Qt::ISODate));
    auto messages = aiAssistantMessages(input, agent);
    const auto task = mode_->currentData(Qt::UserRole + 17).toString();
    if (includeHistory_->isChecked() || !task.isEmpty() || !chatPreferences_.globalPrompt.isEmpty() || !activeTemplates_.isEmpty()) {
        auto system = messages.first().toObject();
        auto content = system.value("content").toString();
        if (includeHistory_->isChecked())
            content += "\nUse earlier turns as conversational context. A historicalDatabaseContext field describes an earlier target. "
                       "Quesail desktop SQL status records what happened after an earlier reply. "
                       "Use only the latest request's database and schema for the current operation.";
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
    if (includeHistory_->isChecked()) {
        if (const auto *profile = activeAiProfile(models_)) {
            int budget = 24000;
            if (profile->contextTokens > 0 && profile->provider == AiProviderKind::Api) {
                const auto requestSize = QJsonDocument(messages).toJson(QJsonDocument::Compact).size();
                const auto available = (profile->contextTokens - profile->outputTokens) * 3 -
                    int(requestSize) - (agent ? 10000 : 1000);
                budget = qMin(budget, available);
            }
            const auto history = conversationHistory(context, *profile, budget);
            for (int i = 0; i < history.size(); ++i)
                messages.insert(i + 1, history.at(i));
        }
    }
    return messages;
}

void AiAssistant::showRequestPreview() {
    Dialog dialog(this);
    dialog.setWindowTitle("预览发送内容");
    dialog.resize(650, 440);
    auto *layout = new QVBoxLayout(&dialog);
    const auto *profile = activeAiProfile(models_);
    layout->addWidget(plainLabel(profile ? profile->name + QStringLiteral(" · ") + activeModelName(*profile) +
        QStringLiteral(" · ") + (profile->provider == AiProviderKind::Api ? profile->endpoint : QStringLiteral("本机 AI CLI")) :
        QStringLiteral("请先配置模型地址")));
    if (agentMode())
        layout->addWidget(plainLabel("只读 Agent 可继续请求当前连接的结构或数据。查询和结果会出现在执行过程。"));
    auto *content = new MultiLineInput;
    content->setAccessibleName("请求内容");
    content->setReadOnly(true);
    const auto request = messages(requestContext(includeCurrentSql_->isChecked()));
    if (request.size() > 2)
        layout->addWidget(plainLabel(QString("随本次请求发送 %1 轮近期问答").arg((request.size() - 2) / 2)));
    for (const auto &part : request)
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
    auto profile = *selected;
    profile.model = activeModelName(profile);
    profile.reasoning = requestReasoning_.value(profile.id, profile.reasoning);
    const auto question = question_->toPlainText().trimmed();
    if (question.isEmpty() || question.size() > 10000) {
        setStatus(question.isEmpty() ? "请输入问题。" : "问题最多可包含 10,000 个字符。");
        question_->setFocus();
        return;
    }
    auto context = requestContext(includeCurrentSql_->isChecked());
    if (manualContexts_.contains(sessionId_) && context.profileId.isEmpty()) {
        setStatus("指定的连接已变化。请重新选择上下文。");
        return;
    }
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
        (includeSchema_->isChecked() && (!context.metadata || context.metadata->invalidated))) {
        setStatus("所选的 SQL 或表结构已不可用。请检查选区和当前连接。");
        return;
    }
    const bool withTools = agentMode();
    const bool requestWriteReview = mode_->currentData().toString() == "agent/review";
    const bool direct = mode_->currentData().toString() == "agent/direct";
    if (withTools && context.profileId.isEmpty()) {
        setStatus("请切到有连接的标签页，或在输入框上方选择 Agent 的目标连接。");
        return;
    }
    const auto workspace = localStorePath(directory_);
    if (withTools) {
        try {
            const auto profiles = profiles_();
            const auto active = std::find_if(profiles.cbegin(), profiles.cend(), [&context](const auto &p) {
                return p.id == context.profileId;
            });
            const auto policy = loadAgentPolicy(workspace);
            const auto permission = active == profiles.cend() ? AgentPermission::Disabled : agentPermission(policy, *active);
            if (permission == AgentPermission::Disabled) {
                setStatus("请在首选项 → MCP → 连接授权中允许读取这个连接。");
                return;
            }
            if (requestWriteReview &&
                (agentReviewPermission(policy, *active, context.database.isEmpty() ? active->database : context.database) == AgentPermission::Disabled ||
                 loadAgentPreferences(workspace).disabledTools.contains("quesail_propose_sql"))) {
                setStatus("请在首选项 → MCP → 连接授权中为当前库启用「数据读写」或「完全访问」，并启用 SQL 审核工具。");
                return;
            }
            if (direct) {
                const auto write = agentReviewPermission(policy, *active, context.database);
                if (write != AgentPermission::DataWrite && write != AgentPermission::FullAccess) {
                    setStatus("直接执行需要为当前库开启「数据读写」或「完全访问」。");
                    return;
                }
            }
            if (mode_->currentData().toString() == "agent/execute") {
                if (!agentAllowsRead(permission)) {
                    setStatus("请在首选项 → MCP → 连接授权中为此连接启用只读查询。");
                    return;
                }
                if (active->driver != DatabaseKind::SQLite && !agentRemoteSqlAllowed(policy, *active)) {
                    const bool supportedServer = active->driver == DatabaseKind::PostgreSQL ||
                        active->driver == DatabaseKind::MySQL || active->driver == DatabaseKind::MariaDB;
                    setStatus(supportedServer ? "请在首选项 → MCP → 连接授权中启用受限 SELECT。" :
                                                "此数据源暂不支持直接执行 SQL。可尝试 Agent 的查询数据操作。");
                    return;
                }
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
    const auto prior = selectedTurn_ >= 0 && turns_.at(selectedTurn_).session == sessionId_ ?
        &turns_.at(selectedTurn_) : nullptr;
    pending_.emplace();
    pending_->context = context;
    pending_->requestReview = requestWriteReview;
    if (direct) {
        pending_->directId = QUuid::createUuid().toString(QUuid::Id128);
        pending_->directState = "ready";
    }
    pending_->modelId = profile.id;
    pending_->modelName = profile.model;
    pending_->modelTarget = conversationModelTarget(profile);
    pending_->session = sessionId_;
    pending_->title = prior ? conversationTitle(sessionId_) : question.simplified().left(80);
    pending_->pinned = prior && prior->pinned;
    pending_->question = question;
    pending_->timestamp = QDateTime::currentDateTime().toString(Qt::ISODate);
    pending_->context.metadata.reset();
    pending_->context.selection.clear();
    pending_->context.currentSql.clear();
    pending_->context.error.clear();
    pending_->context.failedSql.clear();
    pending_->context.result = {};
    question_->clear();
    trace_->clear();
    pendingCard_ = appendTranscriptTurn(*pending_, true);
    results_->setCurrentWidget(transcriptScroll_);
    scrollTranscriptToEnd();
    setStatus({});
    setBusy(true);

    const AgentScope scope = withTools ? AgentScope{context.profileId, context.database, context.schema} : AgentScope{};
    if (profile.provider != AiProviderKind::Api) {
        QString prompt;
        for (const auto &entry : request) {
            const auto message = entry.toObject();
            prompt += message.value("role").toString() + ":\n" + message.value("content").toString() + "\n\n";
        }
        local_->run(aiCliKind(profile.provider), profile.executable, profile.model, prompt, directory_, scope, requestWriteReview, direct);
        return;
    }

    auto model = aiModelRequest(profile, secrets);
    model.stream = true;
    if (chatPreferences_.maxRetries)
        model.maxRetries = *chatPreferences_.maxRetries;
    if (withTools) {
        const auto additional = chatPreferences_.useCustomSkillDirectory ? chatPreferences_.skillDirectory : QString{};
        const auto catalog = chatPreferences_.autoSkills ? discoverAiSkills(defaultAiSkillRoots(additional)) : QVector<AiSkill>{};
        agent_->start(workspace, scope, model, request, profile.rounds, catalog, std::move(runtime), requestWriteReview);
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
    preview_->setEnabled(!busy);
    for (auto *button : transcriptScroll_->findChildren<QPushButton *>("aiOpenDraft"))
        button->setEnabled(!busy);
    question_->setReadOnly(busy);
    mode_->setEnabled(!busy);
    modelPicker_->setEnabled(!busy);
    newChat_->setEnabled(!busy);
    updateConversationHeader();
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

void AiAssistant::updateAttachmentSummary() {
    QStringList attached;
    for (const auto &file : {fileName_, skillName_}) {
        if (!file.isEmpty())
            attached.append(file);
    }
    const QVector<QPair<QCheckBox *, QString>> options{{includeSelection_, "SQL 选区"}, {includeCurrentSql_, "当前 SQL"}, {includeSchema_, "表结构"},
        {includeError_, "查询错误"}, {includeResult_, "结果预览"}};
    for (const auto &option : options) {
        if (option.first->isChecked())
            attached.append(option.second);
    }
    if (!activeTemplates_.isEmpty())
        attached.append(QString("模板 %1").arg(activeTemplates_.size()));
    if (!includeHistory_->isChecked())
        attached.append("本轮不带前文");
    attachmentsLabel_->setText(attached.join(" · "));
    attachmentsLabel_->setVisible(!attached.isEmpty());
}
