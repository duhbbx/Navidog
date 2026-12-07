#include "ai_assistant.hpp"
#include "components.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/ai_completion.hpp"
#include "quesail/local_store.hpp"
#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QDir>
#include <QFormLayout>
#include <QJsonDocument>
#include <QKeySequence>
#include <QLabel>
#include <QProcess>
#include <QSignalBlocker>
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

QJsonObject schemaContext(const MetadataSnapshotPtr &metadata, const QString &schema) {
    QJsonArray objects;
    bool truncated = false;
    int charactersLeft = 18000;
    if (!metadata || !metadata->usable())
        return {};
    for (const auto &object : metadata->objects) {
        if ((object.kind != "table" && object.kind != "view" && object.kind != "materializedView" &&
             object.kind != "materialized_view" && object.kind != "foreignTable") ||
            (!schema.isEmpty() && schema != object.schema))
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
                         QWidget *parent)
    : QDockWidget("AI 助手", parent), directory_(directory), context_(std::move(context)),
      profiles_(std::move(profiles)), openDraft_(std::move(openDraft)), client_(new AiCompletion(this)) {
    setObjectName("aiAssistant");
    setAllowedAreas(Qt::LeftDockWidgetArea | Qt::RightDockWidgetArea);
    auto *pages = new QTabWidget(this);
    pages->setDocumentMode(true);
    pages->addTab(createQuestionPage(), "SQL 问答");
    pages->addTab(createToolsPage(), "本地工具");
    setWidget(pages);
    setMinimumWidth(335);

    QSettings settings;
    endpoint_ = settings.value("ai/endpoint").toString();
    model_ = settings.value("ai/model").toString();

    connect(client_, &AiCompletion::completed, this, [this](const QString &answer) {
        if (!pending_)
            return;
        pending_->answer = answer;
        turns_.append(std::move(*pending_));
        pending_.reset();
        {
            const QSignalBlocker blocker(history_);
            if (turns_.size() > 10) {
                turns_.removeFirst();
                history_->removeItem(0);
            }
            const auto title = turns_.back().question.simplified();
            history_->addItem(title.size() > 48 ? title.left(48) + QStringLiteral("…") : title);
            history_->setCurrentIndex(turns_.size() - 1);
        }
        history_->setEnabled(true);
        setBusy(false);
        displayTurn(history_->currentIndex());
    });
    connect(client_, &AiCompletion::failed, this, [this](const QString &error) {
        pending_.reset();
        setBusy(false);
        status_->setText(error);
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

QWidget *AiAssistant::createQuestionPage() {
    auto *page = new QWidget(this);
    auto *layout = new QVBoxLayout(page);
    layout->setContentsMargins(12, 12, 12, 10);
    layout->setSpacing(8);

    auto *modelRow = new QHBoxLayout;
    modelLabel_ = plainLabel();
    auto *modelSettings = new PushButton("模型设置");
    modelSettings->setObjectName("aiModelSettings");
    modelRow->addWidget(modelLabel_, 1);
    modelRow->addWidget(modelSettings);
    layout->addLayout(modelRow);

    contextLabel_ = plainLabel();
    contextLabel_->setObjectName("aiQueryContext");
    contextLabel_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(contextLabel_);

    auto *historyRow = new QHBoxLayout;
    history_ = new Select;
    history_->setObjectName("aiHistory");
    history_->setAccessibleName("本次运行的问答记录");
    history_->setPlaceholderText("本次运行的问答");
    history_->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    history_->setMinimumContentsLength(16);
    history_->setEnabled(false);
    auto *clear = new PushButton("清空");
    clear->setToolTip("清空本次运行的问答");
    clear->setEnabled(false);
    historyRow->addWidget(history_, 1);
    historyRow->addWidget(clear);
    layout->addLayout(historyRow);
    connect(history_, qOverload<int>(&QComboBox::currentIndexChanged), this, &AiAssistant::displayTurn);
    connect(client_, &AiCompletion::completed, clear, [clear] { clear->setEnabled(true); });
    connect(clear, &QPushButton::clicked, this, [this, clear] {
        turns_.clear();
        history_->clear();
        history_->setEnabled(false);
        includeHistory_->setChecked(false);
        draft_.clear();
        answer_->clear();
        clear->setEnabled(false);
        setBusy(client_->active());
        if (!client_->active())
            status_->setText("问答记录已清空。");
    });

    answer_ = new MultiLineInput;
    answer_->setObjectName("aiResponse");
    answer_->setAccessibleName("AI 回复");
    answer_->setReadOnly(true);
    answer_->setPlaceholderText("SQL 草稿、解释和优化建议会显示在这里。");
    layout->addWidget(answer_, 1);

    auto *draftRow = new QHBoxLayout;
    auto *copy = new PushButton("复制回复");
    copy->setEnabled(false);
    openSql_ = new PushButton("打开 SQL 草稿");
    openSql_->setObjectName("aiOpenDraft");
    openSql_->setEnabled(false);
    openSql_->setToolTip("在发出请求时选定的连接下打开新查询页");
    draftRow->addWidget(copy);
    draftRow->addWidget(openSql_);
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
    status_ = plainLabel("请先配置模型。");
    status_->setObjectName("aiStatus");
    status_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status_);

    connect(modelSettings, &QPushButton::clicked, this, &AiAssistant::showModelSettings);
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
        pending_.reset();
        setBusy(false);
        status_->setText("已停止等待模型回复。");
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
    auto *configType = new Select;
    configType->setAccessibleName("MCP 客户端配置格式");
    configType->addItem("通用 MCP（JSON）", false);
    configType->addItem("Codex（TOML）", true);
    auto *config = new PushButton("复制 MCP 配置");
    config->setObjectName("aiCopyMcpConfig");
    auto *install = new PushButton("安装 Agent Skill");
    install->setObjectName("aiInstallSkill");
    layout->addWidget(permissions);
    auto *configRow = new QHBoxLayout;
    configRow->addWidget(configType, 1);
    configRow->addWidget(config);
    layout->addLayout(configRow);
    layout->addWidget(install);
    toolsStatus_ = plainLabel("授权后，将配置加入支持 stdio 的 MCP 客户端。");
    toolsStatus_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(toolsStatus_);
    layout->addStretch();
    connect(permissions, &QPushButton::clicked, this, &AiAssistant::showPermissions);
    connect(config, &QPushButton::clicked, this, [this, configType] {
        const auto executable = agentExecutable();
        if (executable.isEmpty()) {
            toolsStatus_->setText("找不到 quesail-cli。请使用包含 CLI 的安装包。");
            return;
        }
        const auto configText = configType->currentData().toBool() ? agentCodexConfig(executable, directory_) :
            QString::fromUtf8(QJsonDocument(agentClientConfig(executable, directory_)).toJson(QJsonDocument::Indented));
        QApplication::clipboard()->setText(configText);
        toolsStatus_->setText("已复制 MCP 配置。请粘贴到客户端的 MCP 设置。");
    });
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
    const auto context = context_();
    const auto text = contextTitle(context);
    const auto scope = context.identity + QChar::Null + context.database + QChar::Null + context.schema;
    if (scope != visibleContext_) {
        includeSelection_->setChecked(false);
        includeSchema_->setChecked(false);
        includeHistory_->setChecked(false);
        visibleContext_ = scope;
    }
    modelLabel_->setText(model_.isEmpty() ? "模型未配置" : model_);
    contextLabel_->setText(text.isEmpty() ? "当前没有 SQL 查询上下文" : text);
    includeSelection_->setEnabled(!client_->active() && (includeSelection_->isChecked() || !context.selection.isEmpty()));
    includeSchema_->setEnabled(!client_->active() && (includeSchema_->isChecked() || (context.metadata && context.metadata->usable())));
    if (!canAttachHistory(context))
        includeHistory_->setChecked(false);
    includeHistory_->setEnabled(!client_->active() && canAttachHistory(context));
}

bool AiAssistant::canAttachHistory(const AiQueryContext &context) const {
    if (turns_.isEmpty())
        return false;
    const auto &last = turns_.back();
    return last.context.profileId == context.profileId && last.context.identity == context.identity &&
           last.context.database == context.database && last.context.schema == context.schema &&
           last.endpoint == endpoint_ && last.model == model_ &&
           last.question.size() + last.answer.size() <= 16000;
}

void AiAssistant::displayTurn(int index) {
    if (index < 0 || index >= turns_.size())
        return;
    const auto &turn = turns_.at(index);
    draft_ = aiSqlDraft(turn.answer);
    draftContext_ = turn.context;
    answer_->setPlainText(turn.answer);
    answer_->moveCursor(QTextCursor::Start);
    openSql_->setEnabled(!client_->active() && !draft_.isEmpty());
    if (!client_->active()) {
        status_->setText(draft_.isEmpty() ? "回复完成" : QStringLiteral("SQL 草稿 · %1").arg(
            draftContext_.profileName.isEmpty() ? QStringLiteral("未绑定连接") : contextTitle(draftContext_)));
    }
}

void AiAssistant::showModelSettings() {
    Dialog dialog(this);
    dialog.setWindowTitle("AI 模型设置");
    auto *layout = new QFormLayout(&dialog);
    auto *endpoint = new TextInput(endpoint_);
    endpoint->setObjectName("aiEndpoint");
    endpoint->setPlaceholderText("https://api.openai.com/v1");
    auto *model = new TextInput(model_);
    model->setObjectName("aiModel");
    auto *key = new TextInput;
    key->setObjectName("aiApiKey");
    key->setEchoMode(QLineEdit::Password);
    key->setPlaceholderText("本次运行有效，也可使用 QUESAIL_AI_API_KEY");
    auto *hint = plainLabel("支持 OpenAI 兼容的 Chat Completions。可填写 HTTPS 地址，或本机模型的 HTTP 地址。");
    layout->addRow(hint);
    layout->addRow("接口地址", endpoint);
    layout->addRow("模型名称", model);
    layout->addRow("API 密钥", key);
    auto *feedback = plainLabel();
    layout->addRow(feedback);
    auto *buttons = new FormButtons(&dialog);
    auto *test = new PushButton("测试模型");
    test->setObjectName("aiTestModel");
    buttons->addButton(test, QDialogButtonBox::ActionRole);
    layout->addRow(buttons);
    AiCompletion probe(&dialog);
    const auto effectiveKey = [&] {
        if (!key->text().isEmpty())
            return key->text().trimmed().toUtf8();
        if (!sessionKey_.isEmpty() && aiCompletionEndpoint(endpoint->text()) == aiCompletionEndpoint(endpoint_))
            return sessionKey_;
        return qgetenv("QUESAIL_AI_API_KEY");
    };
    const auto check = [&] {
        if (!aiCompletionEndpoint(endpoint->text()).isEmpty() && !model->text().trimmed().isEmpty() &&
            model->text().trimmed().size() <= 200)
            return true;
        feedback->setText("请填写有效的接口地址与模型名称。");
        return false;
    };
    connect(test, &QPushButton::clicked, &dialog, [&] {
        if (!check())
            return;
        test->setEnabled(false);
        feedback->setText("正在向模型发送测试消息…");
        probe.send(aiCompletionEndpoint(endpoint->text()), model->text().trimmed(), effectiveKey(),
                   QJsonArray{QJsonObject{{"role", "user"}, {"content", "Reply with OK."}}});
    });
    connect(&probe, &AiCompletion::completed, &dialog, [&](const QString &) {
        feedback->setText("已收到模型回复。");
        test->setEnabled(true);
    });
    connect(&probe, &AiCompletion::failed, &dialog, [&](const QString &message) {
        feedback->setText(message);
        test->setEnabled(true);
    });
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (check())
            dialog.accept();
    });
    if (dialog.exec() != QDialog::Accepted)
        return;
    const auto normalized = aiCompletionEndpoint(endpoint->text());
    if (normalized != aiCompletionEndpoint(endpoint_))
        sessionKey_.clear();
    if (!key->text().isEmpty())
        sessionKey_ = key->text().trimmed().toUtf8();
    endpoint_ = normalized.toString();
    model_ = model->text().trimmed();
    QSettings settings;
    settings.setValue("ai/endpoint", endpoint_);
    settings.setValue("ai/model", model_);
    if (!client_->active())
        status_->setText("模型配置已保存。");
    refreshContext();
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
    struct Row { ConnectionProfile profile; QLabel *label; Select *permission; };
    QVector<Row> rows;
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
        form->addRow(label, permission);
        rows.append({profile, label, permission});
    }
    connect(search, &QLineEdit::textChanged, &dialog, [&rows](const QString &text) {
        for (const auto &row : rows) {
            const bool displayed = row.label->text().contains(text.trimmed(), Qt::CaseInsensitive);
            row.label->setVisible(displayed);
            row.permission->setVisible(displayed);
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
        for (const auto &row : rows)
            setAgentPermission(grants, row.profile, AgentPermission(row.permission->currentData().toInt()));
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

QJsonArray AiAssistant::messages(const AiQueryContext &context) const {
    QJsonObject input{{"question", question_->toPlainText().trimmed()}};
    if (context.driver != DatabaseKind::Unknown)
        input.insert("dialect", databaseKindName(context.driver));
    if (includeSelection_->isChecked() && !context.selection.isEmpty())
        input.insert("selectedSql", context.selection.left(16000));
    if (includeSchema_->isChecked()) {
        const auto schema = schemaContext(context.metadata, context.schema);
        if (!schema.isEmpty())
            input.insert("schema", schema);
    }
    auto messages = aiAssistantMessages(input);
    if (includeHistory_->isChecked() && canAttachHistory(context)) {
        const auto &prior = turns_.back();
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
    const auto url = aiCompletionEndpoint(endpoint_);
    layout->addWidget(plainLabel(url.isEmpty() ? QStringLiteral("请先配置模型地址") : url.toDisplayString()));
    auto *content = new MultiLineInput;
    content->setAccessibleName("请求内容");
    content->setReadOnly(true);
    for (const auto &part : messages(context_()))
        content->appendPlainText(part.toObject().value("content").toString());
    content->moveCursor(QTextCursor::Start);
    layout->addWidget(content);
    auto *close = new PushButton("关闭");
    layout->addWidget(close, 0, Qt::AlignRight);
    connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.exec();
}

void AiAssistant::send() {
    if (client_->active())
        return;
    refreshContext();
    if (model_.isEmpty() || endpoint_.isEmpty()) {
        showModelSettings();
        return;
    }
    const auto question = question_->toPlainText().trimmed();
    if (question.isEmpty() || question.size() > 10000) {
        status_->setText(question.isEmpty() ? "请输入问题。" : "问题最多可包含 10,000 个字符。");
        question_->setFocus();
        return;
    }
    auto context = context_();
    if (includeSelection_->isChecked() && context.selection.size() > 16000) {
        status_->setText("SQL 选区超过 16,000 个字符，请缩小选区。");
        return;
    }
    if ((includeSelection_->isChecked() && context.selection.isEmpty()) ||
        (includeSchema_->isChecked() && (!context.metadata || !context.metadata->usable()))) {
        status_->setText("所选的 SQL 或表结构已不可用。请检查选区和当前连接。");
        return;
    }
    pending_ = Turn{context, endpoint_, model_, question, {}};
    pending_->context.metadata.reset();
    pending_->context.selection.clear();
    status_->setText("正在等待模型回复…");
    setBusy(true);
    client_->send(aiCompletionEndpoint(endpoint_), model_,
        sessionKey_.isEmpty() ? qgetenv("QUESAIL_AI_API_KEY") : sessionKey_, messages(context));
}

void AiAssistant::setBusy(bool busy) {
    send_->setEnabled(!busy);
    sendShortcut_->setEnabled(!busy);
    stop_->setEnabled(busy);
    preview_->setEnabled(!busy);
    openSql_->setEnabled(!busy && !draft_.isEmpty());
    question_->setReadOnly(busy);
    refreshContext();
    if (busy) {
        includeSelection_->setEnabled(false);
        includeSchema_->setEnabled(false);
        includeHistory_->setEnabled(false);
    }
}
