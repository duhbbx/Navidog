#include "ai_assistant.hpp"
#include "ai_model_dialog.hpp"
#include "agent_mcp_settings.hpp"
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
#include <QDir>
#include <QDateTime>
#include <QFileDialog>
#include <QRegularExpression>
#include <QUuid>
#include <QFormLayout>
#include <QJsonDocument>
#include <QKeySequence>
#include <QLabel>
#include <QProcess>
#include <QSignalBlocker>
#include <QSaveFile>
#include <QScrollArea>
#include <QSettings>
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
    for (const auto &part : {context.profileName, context.database, context.schema})
        if (!part.isEmpty() && !parts.contains(part))
            parts.append(part);
    return parts.join(" / ");
}

QJsonObject schemaContext(const MetadataSnapshotPtr &metadata, const QString &schema,
                          const QStringList &mentions) {
    QJsonArray objects;
    bool truncated = false;
    int charactersLeft = 18000;
    if (!metadata || !metadata->usable())
        return {};
    for (const auto &object : metadata->objects) {
        if ((object.kind != "table" && object.kind != "view" && object.kind != "materializedView" &&
             object.kind != "materialized_view" && object.kind != "foreignTable") ||
            (!schema.isEmpty() && schema != object.schema) ||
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

void setPrimary(QPushButton *button) {
    button->setProperty("primary", true);
}
}

AiAssistant::AiAssistant(const QString &directory, Context context, Profiles profiles, OpenDraft openDraft,
                         ExecuteReview executeReview, Credentials credentials, QHash<QString, AiProfileSecrets> &sessionSecrets,
                         std::function<void()> modelPreferences, QWidget *parent)
    : QDockWidget("AI 助手", parent), directory_(directory), sessionSecrets_(sessionSecrets),
      modelPreferences_(std::move(modelPreferences)), context_(std::move(context)),
      profiles_(std::move(profiles)), openDraft_(std::move(openDraft)), executeReview_(std::move(executeReview)),
      credentials_(std::move(credentials)), client_(new AiCompletion(this)),
      agent_(new AiAgent(this)), local_(new AiLocalCli(this)) {
    setObjectName("aiAssistant");
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    auto *pages = new QTabWidget(this);
    pages->setDocumentMode(true);
    pages->addTab(createQuestionPage(), "SQL 问答");
    pages->addTab(createToolsPage(), "本地工具");
    setWidget(pages);
    setMinimumWidth(335);

    sessionId_ = QUuid::createUuid().toString(QUuid::Id128);
    try {
        const auto workspace = localStorePath(directory_);
        models_ = loadAiProfiles(workspace);
        if (QFileInfo(workspace).isFile()) {
            const auto prompts = QJsonDocument::fromJson(LocalStore(workspace).document("ai-prompts-v2").value_or(QByteArray{})).object();
            globalPrompt_ = prompts.value("global").toString();
            templates_ = prompts.value("templates").toObject();
            allowSkills_->setChecked(prompts.value("autoSkills").toBool());
        }
        loadHistory();
    } catch (const std::exception &) {
        status_->setText("部分 AI 本地设置无法读取。");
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
        status_->setText(text);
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
    saveHistory();
}

void AiAssistant::fail(const QString &error) {
    finishTurn({}, error);
}

void AiAssistant::refreshModelPicker() {
    const QSignalBlocker blocker(modelPicker_);
    modelPicker_->clear();
    for (const auto &profile : std::as_const(models_.entries))
        modelPicker_->addItem(profile.name, profile.id);
    if (const auto *profile = activeAiProfile(models_))
        modelPicker_->setCurrentIndex(modelPicker_->findData(profile->id));
    modelPicker_->setEnabled(!models_.entries.isEmpty() && !isBusy());
}

void AiAssistant::includeEditorSelection(bool fixError) {
    if (isBusy()) {
        status_->setText("请等待当前请求结束，或先停止请求。");
        return;
    }
    auto source = context_();
    if (fixError ? source.error.isEmpty() || source.failedSql.isEmpty() : source.selection.isEmpty()) {
        status_->setText(fixError ? "当前没有可附加的执行错误。" : "请先在 SQL 编辑器中选择文本。");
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
    includeResult_->setChecked(false);
    includeHistory_->setChecked(false);
    if (fixError) {
        mode_->setCurrentIndex(0);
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
    refreshContext();
}

void AiAssistant::removeFileAndSkill() {
    fileName_.clear();
    fileBody_.clear();
    skillName_.clear();
    skillBody_.clear();
    attachmentsLabel_->clear();
    attachmentsLabel_->hide();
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
    history_->setCurrentIndex(turns_.size() - 1);
    if (!turns_.isEmpty())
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
        status_->setText("问答历史无法保存到本地加密存储。");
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
        status_->setText("无法读取所选 SQL 文件。");
        return;
    }
    const auto bytes = file.read(16001);
    const auto text = QString::fromUtf8(bytes);
    if (bytes.size() > 16000 || text.toUtf8() != bytes || bytes.contains('\0')) {
        status_->setText("请选择 16 KB 以内的 UTF-8 SQL 文件。");
        return;
    }
    fileName_ = info.fileName();
    fileBody_ = text;
    attachmentsLabel_->setText(QStringList{fileName_, skillName_}.filter(QRegularExpression(".+")).join(" · "));
    attachmentsLabel_->setVisible(true);
}

void AiAssistant::chooseSkill() {
    if (isBusy())
        return;
    const auto workspace = localStorePath(directory_);
    QString additional;
    try {
        additional = QString::fromUtf8(LocalStore(workspace).document("ai-skill-directory").value_or(QByteArray{}));
    } catch (const std::exception &) {}
    Dialog dialog(this);
    dialog.setWindowTitle("选择 Agent Skill");
    QVBoxLayout layout(&dialog);
    auto *skillPath = plainLabel();
    auto *description = plainLabel();
    Select choices;
    choices.setAccessibleName("Skill");
    PushButton custom("选择附加目录");
    PushButton remove("移除所选 Skill");
    FormButtons buttons(&dialog);
    layout.addWidget(skillPath);
    layout.addWidget(&custom);
    layout.addWidget(&choices);
    layout.addWidget(description);
    layout.addWidget(&remove);
    layout.addWidget(&buttons);
    QVector<AiSkill> catalog;
    const auto showDescription = [&] {
        description->setText(choices.currentIndex() < 0 ? "默认目录 ~/.agents/skills 中暂时没有可用 Skill。" :
               catalog.at(choices.currentIndex()).description);
        buttons.button(QDialogButtonBox::Save)->setEnabled(choices.currentIndex() >= 0);
    };
    const auto reload = [&] {
        const QSignalBlocker block(&choices);
        catalog = discoverAiSkills(defaultAiSkillRoots(additional));
        choices.clear();
        for (const auto &item : std::as_const(catalog))
            choices.addItem(item.name + " · " + QFileInfo(item.directory).fileName());
        skillPath->setText(additional.isEmpty() ? "搜索默认 Skill 目录" : "附加目录 · " + additional);
        showDescription();
    };
    reload();
    connect(&choices, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [&](int) { showDescription(); });
    connect(&custom, &QPushButton::clicked, &dialog, [&] {
        const auto selected = QFileDialog::getExistingDirectory(&dialog, "选择 Skill 目录", additional);
        if (!selected.isEmpty()) {
            additional = selected;
            reload();
        }
    });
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
        try {
            LocalStore(workspace).putDocument("ai-skill-directory", additional.isEmpty() ? QByteArray("") : additional.toUtf8());
        } catch (const std::exception &) {}
        dialog.accept();
    });
    connect(&remove, &QPushButton::clicked, &dialog, [&] {
        skillName_.clear();
        skillBody_.clear();
        dialog.accept();
    });
    if (dialog.exec() == QDialog::Accepted) {
        attachmentsLabel_->setText(QStringList{fileName_, skillName_}.filter(QRegularExpression(".+")).join(" · "));
        attachmentsLabel_->setVisible(!attachmentsLabel_->text().isEmpty());
    }
}

void AiAssistant::exportTurn() {
    const int index = history_->currentIndex();
    if (index < 0 || index >= turns_.size()) {
        status_->setText("请选择要导出的问答。");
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
        status_->setText("已导出当前回复。");
    else
        status_->setText("无法写入 Markdown 文件。");
}

void AiAssistant::showPrompts() {
    if (isBusy())
        return;
    Dialog dialog(this);
    dialog.setWindowTitle("AI 提示词");
    dialog.resize(585, 430);
    QFormLayout form(&dialog);
    MultiLineInput global, body;
    global.setPlainText(globalPrompt_);
    global.setPlaceholderText("数据库命名、时区或团队 SQL 约定");
    Select existing;
    existing.setEditable(true);
    existing.setPlaceholderText("选择模板或输入名称");
    existing.addItems(templates_.keys());
    existing.setCurrentIndex(-1);
    CheckBox automatic("允许 Agent 按需读取授权目录中的 Skill");
    automatic.setChecked(allowSkills_->isChecked());
    form.addRow("全局约定", &global);
    form.addRow("模板名称", &existing);
    form.addRow("模板正文", &body);
    form.addRow(&automatic);
    FormButtons buttons(&dialog);
    PushButton insert("插入提问");
    PushButton remove("删除模板");
    buttons.addButton(&insert, QDialogButtonBox::ActionRole);
    buttons.addButton(&remove, QDialogButtonBox::ActionRole);
    form.addRow(&buttons);
    auto *feedback = plainLabel();
    form.addRow(feedback);
    auto editing = templates_;
    connect(&existing, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [&](int index) {
        if (index >= 0) body.setPlainText(editing.value(existing.itemText(index)).toString());
    });
    connect(&remove, &QPushButton::clicked, &dialog, [&] {
        editing.remove(existing.currentText().trimmed());
        const QSignalBlocker blocker(&existing);
        existing.clear();
        existing.addItems(editing.keys());
        existing.setCurrentIndex(-1);
        body.clear();
    });
    connect(&insert, &QPushButton::clicked, &dialog, [&] {
        if (!body.toPlainText().trimmed().isEmpty()) {
            question_->appendPlainText(body.toPlainText().left(5000));
            dialog.accept();
        }
    });
    connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(&buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        const auto name = existing.currentText().trimmed();
        const auto text = body.toPlainText().trimmed();
        if (global.toPlainText().size() > 5000 || name.size() > 80 || text.size() > 5000 ||
            (name.isEmpty() && !text.isEmpty()) || (editing.size() >= 30 && !name.isEmpty() && !editing.contains(name))) {
            feedback->setText("请填写有效的模板名称。约定和模板最多各 5,000 个字符。");
            return;
        }
        if (!name.isEmpty() && !text.isEmpty())
            editing.insert(name, text);
        const QJsonObject prompts{{"global", global.toPlainText().trimmed()}, {"templates", editing},
                                  {"autoSkills", automatic.isChecked()}};
        try {
            LocalStore(localStorePath(directory_)).putDocument("ai-prompts-v2", QJsonDocument(prompts).toJson(QJsonDocument::Compact));
            globalPrompt_ = global.toPlainText().trimmed();
            templates_ = editing;
            allowSkills_->setChecked(automatic.isChecked());
            dialog.accept();
        } catch (const std::exception &) {
            feedback->setText("无法保存提示词。");
        }
    });
    dialog.exec();
}

QWidget *AiAssistant::createQuestionPage() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 12, 12, 10);
    layout->setSpacing(8);

    auto *modelRow = new QHBoxLayout;
    modelPicker_ = new Select;
    modelPicker_->setObjectName("aiActiveModel");
    modelPicker_->setAccessibleName("AI 模型配置");
    modelPicker_->setPlaceholderText("模型未配置");
    modelPicker_->setMinimumContentsLength(10);
    modelPicker_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    mode_ = new Select;
    mode_->setObjectName("aiMode");
    mode_->setAccessibleName("AI 模式");
    mode_->addItem("问答", false);
    mode_->addItem("只读 Agent", true);
    modelRow->addWidget(modelPicker_, 1);
    modelRow->addWidget(mode_);
    layout->addLayout(modelRow);

    contextLabel_ = plainLabel();
    contextLabel_->setObjectName("aiQueryContext");
    contextLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(contextLabel_);

    auto *historyRow = new QHBoxLayout;
    history_ = new Select;
    history_->setObjectName("aiHistory");
    history_->setAccessibleName("问答记录");
    history_->setPlaceholderText("问答记录");
    history_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    history_->setMinimumContentsLength(16);
    history_->setEnabled(false);
    clear_ = new PushButton("清空");
    clear_->setObjectName("aiClearHistory");
    newChat_ = new PushButton("新对话");
    newChat_->setObjectName("aiNewChat");
    clear_->setToolTip("清空问答记录");
    clear_->setEnabled(false);
    historyRow->addWidget(history_, 1);
    historyRow->addWidget(newChat_);
    historyRow->addWidget(clear_);
    layout->addLayout(historyRow);
    connect(history_, qOverload<int>(&QComboBox::currentIndexChanged), this, &AiAssistant::displayTurn);
    connect(newChat_, &QPushButton::clicked, this, [this] {
        if (isBusy())
            return;
        sessionId_ = QUuid::createUuid().toString(QUuid::Id128);
        includeHistory_->setChecked(false);
        history_->setCurrentIndex(-1);
        question_->clear();
        answer_->clear();
        trace_->clear();
        includeSelection_->setChecked(false);
        includeError_->setChecked(false);
        includeResult_->setChecked(false);
        includeSchema_->setChecked(false);
        removeEditorAttachment();
        removeFileAndSkill();
        draft_.clear();
        openSql_->setEnabled(false);
        question_->setFocus();
    });
    connect(clear_, &QPushButton::clicked, this, [this] {
        if (isBusy())
            return;
        turns_.clear();
        history_->clear();
        history_->setEnabled(false);
        includeHistory_->setChecked(false);
        draft_.clear();
        answer_->clear();
        trace_->clear();
        setBusy(false);
        saveHistory();
        status_->setText("问答记录已清空。");
    });

    answer_ = new MultiLineInput;
    answer_->setObjectName("aiResponse");
    answer_->setAccessibleName("AI 回复");
    answer_->setReadOnly(true);
    answer_->setPlaceholderText("SQL 草稿、解释和优化建议会显示在这里。");
    trace_ = new MultiLineInput;
    trace_->setReadOnly(true);
    trace_->setObjectName("aiToolTrace");
    trace_->setAccessibleName("执行过程");
    trace_->setPlaceholderText("Agent 查询的 SQL、参数和结果会显示在这里。");
    trace_->document()->setMaximumBlockCount(4000);
    auto *resultTabs = new QTabWidget;
    resultTabs->setDocumentMode(true);
    resultTabs->addTab(answer_, "回复");
    resultTabs->addTab(trace_, "执行过程");
    layout->addWidget(resultTabs, 1);

    auto *draftRow = new QHBoxLayout;
    auto *copy = new PushButton("复制回复");
    copy->setEnabled(false);
    openSql_ = new PushButton("打开 SQL 草稿");
    openSql_->setObjectName("aiOpenDraft");
    openSql_->setEnabled(false);
    openSql_->setToolTip("在发出请求时选定的连接下打开新查询页");
    auto *exportReply = new PushButton("导出 Markdown");
    draftRow->addWidget(copy);
    draftRow->addWidget(openSql_);
    draftRow->addWidget(exportReply);
    connect(exportReply, &QPushButton::clicked, this, &AiAssistant::exportTurn);
    draftRow->addStretch();
    layout->addLayout(draftRow);

    question_ = new MultiLineInput;
    question_->setObjectName("aiQuestion");
    question_->setAccessibleName("提问");
    question_->setPlaceholderText("例如：解释选中的 SQL，或编写按天统计的查询。");
    question_->setMaximumHeight(106);
    layout->addWidget(question_);

    auto *attachments = new QVBoxLayout;
    attachments->setSpacing(4);
    includeSelection_ = new CheckBox("附带编辑器选区");
    includeSelection_->setObjectName("aiIncludeSelection");
    includeSchema_ = new CheckBox("附带当前范围的表结构");
    includeSchema_->setObjectName("aiIncludeSchema");
    includeSchema_->setToolTip("使用当前查询编辑器已加载的表结构缓存");
    includeHistory_ = new CheckBox("附带上一轮问答");
    includeHistory_->setObjectName("aiIncludeHistory");
    includeHistory_->setToolTip("发送最近一轮问题和回复，需要与当前连接和模型一致");
    attachments->addWidget(includeSelection_);
    attachments->addWidget(includeSchema_);
    attachments->addWidget(includeHistory_);
    auto *queryInfo = new QHBoxLayout;
    includeError_ = new CheckBox("附带查询错误");
    includeResult_ = new CheckBox("附带结果预览");
    queryInfo->addWidget(includeError_);
    queryInfo->addWidget(includeResult_);
    queryInfo->addStretch();
    attachments->addLayout(queryInfo);
    auto *extra = new QHBoxLayout;
    auto *file = new PushButton("SQL 文件");
    auto *skill = new PushButton("Skill");
    auto *detach = new PushButton("移除附件");
    auto *prompts = new PushButton("提示词");
    allowSkills_ = new CheckBox("按需读取本地 Skill");
    allowSkills_->setToolTip("只读 Agent 可在授权的 Skill 目录内加载指令和文本附件");
    keepHistory_ = new CheckBox("保存问答历史");
    extra->addWidget(file);
    extra->addWidget(skill);
    extra->addWidget(detach);
    extra->addWidget(prompts);
    extra->addStretch();
    extra->addWidget(keepHistory_);
    attachments->addLayout(extra);
    attachments->addWidget(allowSkills_);
    attachmentsLabel_ = plainLabel();
    attachmentsLabel_->hide();
    attachments->addWidget(attachmentsLabel_);
    editorAttachmentRow_ = new QWidget;
    auto *selectionRow = new QHBoxLayout(editorAttachmentRow_);
    selectionRow->setContentsMargins(0, 0, 0, 0);
    editorAttachmentLabel_ = plainLabel();
    editorAttachmentLabel_->setObjectName("aiEditorAttachment");
    auto *removeSelection = new PushButton("移除 SQL 上下文");
    removeSelection->setObjectName("aiRemoveEditorAttachment");
    selectionRow->addWidget(editorAttachmentLabel_, 1);
    selectionRow->addWidget(removeSelection);
    attachments->addWidget(editorAttachmentRow_);
    editorAttachmentRow_->hide();
    connect(removeSelection, &QPushButton::clicked, this, &AiAssistant::removeEditorAttachment);
    connect(file, &QPushButton::clicked, this, &AiAssistant::attachFile);
    connect(prompts, &QPushButton::clicked, this, &AiAssistant::showPrompts);
    connect(skill, &QPushButton::clicked, this, &AiAssistant::chooseSkill);
    connect(detach, &QPushButton::clicked, this, &AiAssistant::removeFileAndSkill);
    connect(keepHistory_, &QCheckBox::toggled, this, [this] { saveHistory(); });
    layout->addLayout(attachments);

    auto *submit = new QHBoxLayout;
    preview_ = new PushButton("预览发送内容");
    preview_->setObjectName("aiPreview");
    stop_ = new PushButton("停止");
    stop_->setEnabled(false);
    stop_->setObjectName("aiStop");
    send_ = new PushButton("发送");
    send_->setObjectName("aiSend");
    setPrimary(send_);
    send_->setToolTip("向当前模型发送问题（Ctrl/⌘ + Enter）");
    submit->addWidget(preview_);
    submit->addStretch();
    submit->addWidget(stop_);
    submit->addWidget(send_);
    layout->addLayout(submit);
    status_ = plainLabel("请在首选项 → AI 配置模型。");
    status_->setObjectName("aiStatus");
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status_);

    connect(modelPicker_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
        if (index < 0)
            return;
        models_.current = modelPicker_->itemData(index).toString();
        try {
            saveAiProfiles(localStorePath(directory_), models_);
        } catch (const std::exception &) {
            status_->setText("无法保存当前模型配置。");
        }
        refreshContext();
    });
    connect(answer_, &QPlainTextEdit::textChanged, this, [this, copy] {
        copy->setEnabled(!answer_->document()->isEmpty());
    });
    connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(answer_->toPlainText()); });
    connect(openSql_, &QPushButton::clicked, this, [this] {
        if (!draft_.isEmpty() && !openDraft_(draftContext_, draft_))
            status_->setText("原连接已更改或不存在。可复制回复中的 SQL，在选定连接后自行打开。");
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
    return page;
}

QWidget *AiAssistant::createToolsPage() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 12, 12, 10);
    layout->setSpacing(10);
    auto *intro = plainLabel("允许支持 MCP 的客户端查看指定连接的结构。独立 CLI 与 Agent Skill 使用同一套授权。");
    layout->addWidget(intro);
    auto *permissions = new PushButton("连接授权");
    permissions->setObjectName("aiToolPermissions");
    auto *install = new PushButton("安装 Agent Skill");
    install->setObjectName("aiInstallSkill");
    layout->addWidget(permissions);
    layout->addWidget(createAgentMcpSettings(directory_, page));
    auto *reviews = new PushButton("审核 SQL");
    layout->addWidget(reviews);
    connect(reviews, &QPushButton::clicked, this, &AiAssistant::showReviews);
    layout->addWidget(install);
    toolsStatus_ = plainLabel();
    toolsStatus_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(toolsStatus_);
    layout->addStretch();
    connect(permissions, &QPushButton::clicked, this, &AiAssistant::showPermissions);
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
        includeResult_->setChecked(false);
        visibleContext_ = scope;
    }
    contextLabel_->setText(text.isEmpty() ? "当前没有 SQL 查询上下文" : text);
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
    includeResult_->setEnabled(!isBusy() && (includeResult_->isChecked() || !context.result.isEmpty()));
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
    answer_->setPlainText(turn.error.isEmpty() ? turn.answer : turn.error);
    trace_->setPlainText(turn.trace);
    answer_->moveCursor(QTextCursor::Start);
    openSql_->setEnabled(!isBusy() && !draft_.isEmpty());
    if (!isBusy()) {
        status_->setText(!turn.error.isEmpty() ? turn.error : draft_.isEmpty() ? "回复完成" : QStringLiteral("SQL 草稿 · %1").arg(
            draftContext_.profileName.isEmpty() ? QStringLiteral("未绑定连接") : contextTitle(draftContext_)));
    }
}

void AiAssistant::reloadModelSettings() {
    try {
        models_ = loadAiProfiles(localStorePath(directory_));
        refreshModelPicker();
        refreshContext();
        if (!isBusy() && status_->text() == "请在首选项 → AI 配置模型。" && activeAiProfile(models_))
            status_->clear();
    } catch (const std::exception &) {
        if (!isBusy())
            status_->setText("无法读取首选项中的 AI 模型配置。");
    }
}

void AiAssistant::showPermissions() {
    const auto workspace = localStorePath(directory_);
    QJsonObject policy;
    try {
        policy = loadAgentPolicy(workspace);
    } catch (const std::exception &) {
        toolsStatus_->setText("现有授权无法读取。重新保存会替换授权配置。");
    }
    Dialog dialog(this);
    dialog.setWindowTitle("MCP 与 CLI 连接授权");
    dialog.resize(560, 420);
    auto *layout = new QVBoxLayout(&dialog);
    layout->addWidget(plainLabel("连接默认关闭。开启只读查询后，本机 MCP 客户端可以读取该连接返回的数据。"));
    auto *area = new QScrollArea;
    area->setWidgetResizable(true);
    auto *content = new QWidget;
    auto *form = new QFormLayout(content);
    auto *search = new TextInput;
    search->setPlaceholderText("搜索连接名称");
    layout->addWidget(search);
    struct Row { ConnectionProfile profile; QLabel *label; Select *permission; QPushButton *scope; QCheckBox *review; QCheckBox *remoteSql; };
    QVector<Row> rows;
    QHash<QString, QJsonObject> databaseScopes;
    const auto profiles = profiles_();
    if (profiles.isEmpty())
        form->addRow(plainLabel("先创建一个数据库连接。"));
    for (const auto &profile : profiles) {
        auto *permission = new Select;
        permission->addItem("关闭", int(AgentPermission::Disabled));
        if (agentSupportsSchema(profile))
            permission->addItem("仅结构", int(AgentPermission::Schema));
        if (agentSupportsQuery(profile))
            permission->addItem("只读查询", int(AgentPermission::ReadOnly));
        permission->setCurrentIndex(permission->findData(int(agentPermission(policy, profile))));
        permission->setEnabled(permission->count() > 1);
        if (!permission->isEnabled())
            permission->setToolTip("当前驱动或隧道暂不提供本地 AI 工具访问");
        auto *label = plainLabel(QStringLiteral("%1 · %2").arg(profile.name, databaseKindName(profile.driver)));
        permission->setAccessibleName(label->text());
        auto *controls = new QHBoxLayout;
        controls->addWidget(permission, 1);
        auto *scope = new PushButton("数据库范围");
        scope->setVisible(agentSupportsDatabaseScopes(profile.driver));
        scope->setEnabled(permission->currentData().toInt() != int(AgentPermission::Disabled));
        controls->addWidget(scope);
        auto *review = new CheckBox("允许申请写入");
        review->setChecked(agentWriteReviewAllowed(policy, profile));
        review->setVisible(agentSupportsWriteReview(profile));
        review->setEnabled(permission->currentData().toInt() == int(AgentPermission::ReadOnly));
        const bool remoteSelect = profile.driver == DatabaseKind::MySQL || profile.driver == DatabaseKind::MariaDB ||
                                  profile.driver == DatabaseKind::PostgreSQL;
        auto *remoteSql = new CheckBox("受限 SELECT");
        remoteSql->setToolTip("允许 AI 读取通过校验的服务器 SELECT，包括普通表的 JOIN 和聚合");
        remoteSql->setChecked(agentRemoteSqlAllowed(policy, profile));
        remoteSql->setVisible(remoteSelect);
        remoteSql->setEnabled(permission->currentData().toInt() == int(AgentPermission::ReadOnly));
        auto *flags = new QHBoxLayout;
        flags->addWidget(review);
        flags->addWidget(remoteSql);
        auto *field = new QVBoxLayout;
        field->addLayout(controls);
        field->addLayout(flags);
        form->addRow(label, field);
        rows.append({profile, label, permission, scope, review, remoteSql});
        connect(permission, qOverload<int>(&QComboBox::currentIndexChanged), remoteSql, [permission, remoteSql](int) {
            remoteSql->setEnabled(permission->currentData().toInt() == int(AgentPermission::ReadOnly));
        });
        connect(permission, qOverload<int>(&QComboBox::currentIndexChanged), review, [permission, review](int) {
            review->setEnabled(permission->currentData().toInt() == int(AgentPermission::ReadOnly));
        });
        databaseScopes.insert(profile.id, agentDatabaseScopes(policy, profile));
        connect(permission, qOverload<int>(&QComboBox::currentIndexChanged), scope, [permission, scope](int) {
            scope->setEnabled(permission->currentData().toInt() != int(AgentPermission::Disabled));
        });
        connect(scope, &QPushButton::clicked, &dialog, [&, profile, permission] {
            editAgentDatabaseScopes(&dialog, profile.database,
                permission->currentData().toInt() == int(AgentPermission::ReadOnly), databaseScopes[profile.id]);
        });
    }
    connect(search, &QLineEdit::textChanged, &dialog, [&rows](const QString &text) {
        for (const auto &row : rows) {
            const bool displayed = row.label->text().contains(text.trimmed(), Qt::CaseInsensitive);
            row.label->setVisible(displayed);
            row.permission->setVisible(displayed);
            row.scope->setVisible(displayed && agentSupportsDatabaseScopes(row.profile.driver));
            row.review->setVisible(displayed && agentSupportsWriteReview(row.profile));
            row.remoteSql->setVisible(displayed && (row.profile.driver == DatabaseKind::MySQL ||
                row.profile.driver == DatabaseKind::MariaDB || row.profile.driver == DatabaseKind::PostgreSQL));
        }
    });
    area->setWidget(content);
    layout->addWidget(area, 1);
    auto *feedback = plainLabel();
    layout->addWidget(feedback);
    auto *buttons = new FormButtons(&dialog);
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        QJsonObject grants;
        for (const auto &row : rows) {
            setAgentPermission(grants, row.profile, AgentPermission(row.permission->currentData().toInt()));
            setAgentDatabaseScopes(grants, row.profile, databaseScopes.value(row.profile.id));
            setAgentWriteReview(grants, row.profile, row.review->isChecked());
            setAgentRemoteSql(grants, row.profile, row.remoteSql->isChecked());
        }
        try {
            saveAgentPolicy(workspace, grants);
            toolsStatus_->setText(QStringLiteral("已保存 %1 个连接授权。").arg(grants.size()));
            dialog.accept();
        } catch (const std::exception &) {
            feedback->setText("无法保存连接授权，请检查 Quesail 工作区的写入权限。");
        }
    });
    dialog.exec();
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
    if (!globalPrompt_.isEmpty()) {
        auto system = messages.first().toObject();
        system.insert("content", system.value("content").toString() +
            "\nUser SQL conventions, subject to the preceding scope and tool rules:\n" + globalPrompt_);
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
        status_->setText(question.isEmpty() ? "请输入问题。" : "问题最多可包含 10,000 个字符。");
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
            status_->setText("附件来源的连接已变更。请移除附件或从新的查询标签重新附加。");
            return;
        }
    }
    if (includeSelection_->isChecked() && context.selection.size() > 16000) {
        status_->setText("SQL 选区超过 16,000 个字符，请缩小选区。");
        return;
    }
    if ((includeSelection_->isChecked() && context.selection.isEmpty()) ||
        (includeSchema_->isChecked() && (!context.metadata || !context.metadata->usable()))) {
        status_->setText("所选的 SQL 或表结构已不可用。请检查选区和当前连接。");
        return;
    }
    const bool withTools = mode_->currentData().toBool();
    if (withTools && context.profileId.isEmpty()) {
        status_->setText("只读 Agent 需要当前查询标签页绑定数据库连接。");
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
                status_->setText("请在本地工具 → 连接授权中允许读取这个连接。");
                return;
            }
        } catch (const std::exception &) {
            status_->setText("无法读取当前连接的 AI 授权。");
            return;
        }
    }
    AiProfileSecrets secrets;
    try {
        const auto id = aiSessionSecretKey(profile);
        secrets = profile.provider != AiProviderKind::Api ? AiProfileSecrets{} :
                   sessionSecrets_.contains(id) ? sessionSecrets_.value(id) : loadAiProfileSecrets(workspace, profile);
    } catch (const std::exception &) {
        status_->setText("无法读取模型凭据，请在模型设置重新输入。");
        return;
    }
    if (secrets.key.isEmpty())
        secrets.key = qgetenv("QUESAIL_AI_API_KEY");
    std::optional<ConnectionProfile> runtime;
    if (withTools && profile.provider == AiProviderKind::Api) {
        runtime = credentials_(context.profileId);
        if (!runtime) {
            status_->setText("当前连接需要认证，或已在认证期间变化。");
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
    trace_->clear();
    status_->setText(withTools ? "只读 Agent 正在处理…" : "正在等待模型回复…");
    setBusy(true);

    const AgentScope scope = withTools ? AgentScope{context.profileId, context.database, context.schema} : AgentScope{};
    if (profile.provider != AiProviderKind::Api) {
        QString prompt;
        for (const auto &entry : request)
            prompt += entry.toObject().value("content").toString() + "\n\n";
        local_->run(aiCliKind(profile.provider), profile.executable, profile.model, prompt, directory_, scope);
    } else if (withTools) {
        QVector<AiSkill> catalog;
        if (allowSkills_->isChecked()) {
            QString additional;
            try {
                additional = QString::fromUtf8(LocalStore(workspace).document("ai-skill-directory").value_or(QByteArray{}));
            } catch (const std::exception &) {}
            catalog = discoverAiSkills(defaultAiSkillRoots(additional));
        }
        agent_->start(workspace, scope, aiModelRequest(profile, secrets), request, profile.rounds, catalog, std::move(runtime));
    } else {
        client_->send(aiModelRequest(profile, secrets), request);
    }
}

void AiAssistant::setBusy(bool busy) {
    send_->setEnabled(!busy);
    sendShortcut_->setEnabled(!busy);
    stop_->setEnabled(busy);
    preview_->setEnabled(!busy);
    openSql_->setEnabled(!busy && !draft_.isEmpty());
    question_->setReadOnly(busy);
    mode_->setEnabled(!busy);
    modelPicker_->setEnabled(!busy && !models_.entries.isEmpty());
    history_->setEnabled(!busy && !turns_.isEmpty());
    newChat_->setEnabled(!busy);
    clear_->setEnabled(!busy && !turns_.isEmpty());
    refreshContext();
    if (busy) {
        includeSelection_->setEnabled(false);
        includeSchema_->setEnabled(false);
        includeHistory_->setEnabled(false);
        includeError_->setEnabled(false);
        includeResult_->setEnabled(false);
    }
}
