#include "ai_model_dialog.hpp"
#include "components.hpp"
#include "preferences_widgets.hpp"
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHeaderView>
#include <QListWidget>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QStackedWidget>
#include <QTreeWidget>
#include <QUuid>

using namespace quesail;
using namespace quesail::ui;

QString aiSessionSecretKey(const AiProfile &profile) {
    return profile.id + QChar::Null + aiApiKey(profile.api) + QChar::Null + profile.endpoint;
}

namespace {
using Icon = QuickActionIcon;

struct Preset {
    const char *title;
    AiApi api;
    const char *endpoint;
    bool key;
    AiProviderKind kind = AiProviderKind::Api;
    Icon icon = Icon::Network;
};

constexpr Preset presets[] = {
    {"自定义接口", AiApi::ChatCompletions, "", true, AiProviderKind::Api, Icon::Settings},
    {"OpenAI", AiApi::OpenAiResponses, "https://api.openai.com/v1/responses", true},
    {"Anthropic (Claude)", AiApi::AnthropicMessages, "https://api.anthropic.com/v1/messages", true},
    {"Gemini", AiApi::ChatCompletions, "https://generativelanguage.googleapis.com/v1beta/openai/chat/completions", true},
    {"DeepSeek", AiApi::ChatCompletions, "https://api.deepseek.com/chat/completions", true},
    {"Kimi (Moonshot)", AiApi::ChatCompletions, "https://api.moonshot.ai/v1/chat/completions", true},
    {"Qwen (DashScope)", AiApi::ChatCompletions, "https://dashscope.aliyuncs.com/compatible-mode/v1/chat/completions", true},
    {"智谱 (GLM)", AiApi::ChatCompletions, "https://open.bigmodel.cn/api/paas/v4/chat/completions", true},
    {"MiniMax", AiApi::ChatCompletions, "https://api.minimax.io/v1/chat/completions", true},
    {"Ollama（本机）", AiApi::ChatCompletions, "http://127.0.0.1:11434/v1/chat/completions", false, AiProviderKind::Api, Icon::Database},
    {"OpenAI 兼容接口", AiApi::ChatCompletions, "", true, AiProviderKind::Api, Icon::Link},
    {"Anthropic 兼容接口", AiApi::AnthropicMessages, "", true, AiProviderKind::Api, Icon::Link},
    {"Codex CLI", AiApi::ChatCompletions, "", false, AiProviderKind::Codex, Icon::Terminal},
    {"Claude Code", AiApi::ChatCompletions, "", false, AiProviderKind::ClaudeCode, Icon::Terminal},
};

int presetFor(const AiProfile &entry) {
    const auto endpoint = aiCompletionEndpoint(entry.endpoint, entry.api);
    for (int i = 1; i < int(std::size(presets)); ++i) {
        const auto &preset = presets[i];
        if (entry.provider != preset.kind)
            continue;
        if (entry.provider != AiProviderKind::Api)
            return i;
        if (*preset.endpoint && preset.api == entry.api && endpoint == QUrl(preset.endpoint))
            return i;
    }
    return 0;
}

class AiModelsPage final : public QWidget {
public:
    AiModelsPage(const QString &path, QHash<QString, AiProfileSecrets> &secrets)
        : workspace(path), sessionSecrets(secrets), form(&editorPage) {
        setObjectName("aiModelPreferences");
        setProperty("preferenceTitle", "AI 模型配置");
        setProperty("preferenceDetail", "API 密钥、Claude、Codex、模型接口、重试、查询结果、目标编辑器、Skill 目录、全局指令、Prompt 模板");
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(2, 2, 10, 10);
        layout->addWidget(&pages);
        overview.setObjectName("settingsPage");
        editorPage.setObjectName("settingsPage");
        pages.setObjectName("aiSettingsStack");
        pages.addWidget(&overview);
        pages.addWidget(&editorPage);
        showPage(overview);
        buildOverview();
        setFocusProxy(&profiles);
        form.setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        form.setContentsMargins(2, 0, 0, 6);
        form.setHorizontalSpacing(18);
        form.setVerticalSpacing(9);
        auto *navigation = new QHBoxLayout;
        navigation->addWidget(&cancelEdit);
        navigation->addStretch();
        navigation->addWidget(&finishEdit);
        form.addRow(navigation);
        section("模型与认证", Icon::Settings);

        name.setMaxLength(80);
        name.setObjectName("aiProfileName");
        endpoint.setObjectName("aiEndpoint");
        key.setObjectName("aiApiKey");
        key.setEchoMode(QLineEdit::Password);
        key.setPlaceholderText("可用 QUESAIL_AI_API_KEY");
        proxy.setPlaceholderText("例如 http://127.0.0.1:7890");
        executable.setPlaceholderText("留空自动查找");
        endpoint.setPlaceholderText("https://api.openai.com/v1");
        for (const auto &preset : presets)
            presetChoice.addItem(quickActionIcon(preset.icon, false), preset.title, int(preset.kind));
        presetChoice.setObjectName("aiProviderPreset");
        presetChoice.setAccessibleName("提供商");
        presetChoice.setMaxVisibleItems(12);
        authentication.addItem("API 密钥或环境变量", true);
        authentication.addItem("无 API 密钥", false);
        authentication.setObjectName("aiAuthentication");
        api.addItem("OpenAI 兼容 Chat Completions", int(AiApi::ChatCompletions));
        api.addItem("OpenAI Responses", int(AiApi::OpenAiResponses));
        api.addItem("Anthropic Messages", int(AiApi::AnthropicMessages));
        model.setObjectName("aiModel");
        model.setEditable(true);
        model.setInsertPolicy(QComboBox::NoInsert);
        model.lineEdit()->setMaxLength(200);
        reasoning.setEditable(true);
        reasoning.setInsertPolicy(QComboBox::NoInsert);
        reasoning.lineEdit()->setMaxLength(40);
        reasoning.setObjectName("aiReasoningLevel");
        reasoning.setToolTip("选择网关为当前模型公布的强度，或手动输入模型支持的值。留空使用模型默认值。");
        headers.setPlaceholderText("X-Header: value");
        headers.setMaximumHeight(62);
        contextLimit.setRange(0, 1000000);
        contextLimit.setSpecialValueText("自动");
        contextLimit.setToolTip("发送前估算输入规模，并为已设置的输出上限预留空间。");
        contextLimit.setObjectName("aiContextTokens");
        outputLimit.setRange(0, 100000);
        outputLimit.setSpecialValueText("接口默认");
        outputLimit.setObjectName("aiOutputTokens");
        rounds.setRange(1, 16);
        retries.setRange(0, 3);
        retries.setObjectName("aiMaxRetries");
        retries.setToolTip("模型 API 请求遇到限流、超时或临时服务错误时的重试次数。0 表示关闭。");
        auto *modelRow = new QHBoxLayout;
        modelRow->addWidget(&model, 1);
        modelRow->addWidget(&discover);
        executableRow = new QHBoxLayout;
        executableRow->addWidget(&executable, 1);
        executableRow->addWidget(&chooseExecutable);
        hint.setTextFormat(Qt::PlainText);
        feedback.setTextFormat(Qt::PlainText);
        feedback.setObjectName("aiModelFeedback");
        hint.setWordWrap(true);
        feedback.setWordWrap(true);
        form.addRow("名称", &name);
        form.addRow("提供商", &presetChoice);
        form.addRow("API 类型", &api);
        form.addRow("接口地址", &endpoint);
        form.addRow("可执行文件", executableRow);
        form.addRow("模型名称", modelRow);
        form.addRow("认证方式", &authentication);
        form.addRow("API 密钥", &key);
        form.addRow(&remember);
        form.addRow("自定义请求头", &headers);
        form.addRow("网络代理", &proxy);
        section("模型预算", Icon::Tasks);
        form.addRow("推理强度", &reasoning);
        form.addRow("估算上下文 Token 上限", &contextLimit);
        form.addRow("最大输出 Token", &outputLimit);
        form.addRow("Agent 工具轮数", &rounds);
        form.addRow("模型 API 重试次数", &retries);
        form.addRow(&hint);
        form.addRow(&feedback);
        probeButton.setObjectName("aiTestModel");
        form.addRow(&probeButton);

        try {
            catalog = loadAiProfiles(workspace);
            assistantPrefs = loadAiAssistantPreferences(workspace);
        } catch (const std::exception &) {
            listFeedback.setText("无法读取 AI 配置。");
            catalogAvailable = false;
        }
        working = catalog;
        fontFamily.setCurrentIndex(qMax(0, fontFamily.findData(assistantPrefs.fontFamily)));
        fontSize.setCurrentIndex(qMax(0, fontSize.findData(assistantPrefs.fontSize)));
        defaultMode.setCurrentIndex(assistantPrefs.startInAgent ? 1 : 0);
        restoreLast.setChecked(assistantPrefs.restoreLastTurn);
        sendResultPreview.setChecked(assistantPrefs.sendResultPreview);
        sendCurrentSql.setChecked(assistantPrefs.sendCurrentSql);
        targetEditor.setCurrentIndex(targetEditor.findData(int(assistantPrefs.draftTarget)));
        customSkillDirectory.setChecked(assistantPrefs.useCustomSkillDirectory);
        skillDirectory.setText(assistantPrefs.skillDirectory);
        updateSkillDirectory();
        autoSkills.setChecked(assistantPrefs.autoSkills);
        defaultRetries.setValue(assistantPrefs.maxRetries.value_or(-1));
        globalPrompt.setPlainText(assistantPrefs.globalPrompt);
        templates = assistantPrefs.templates;
        refreshTemplates();
        QObject::connect(&authentication, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) { adjust(); });
        QObject::connect(&presetChoice, qOverload<int>(&QComboBox::activated), this, [this](int index) {
            if (index == appliedPreset)
                return;
            const auto oldKind = presets[appliedPreset].kind;
            appliedPreset = index;
            const auto &preset = presets[index];
            if (index != 0 || oldKind != AiProviderKind::Api) {
                if (endpoint.text() != preset.endpoint || style() != preset.api || kind() != AiProviderKind::Api) {
                    resetCredentialInputs();
                    model.setEditText({});
                }
                resetDiscoveredModels();
                api.setCurrentIndex(api.findData(int(preset.api)));
                endpoint.setText(preset.endpoint);
                authentication.setCurrentIndex(authentication.findData(preset.key));
            }
            adjust();
        });
        QObject::connect(&api, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
            if (!loading)
                resetDiscoveredModels();
            if (!loading && hasLoadedHeaders) {
                hasLoadedHeaders = false;
                headers.clear();
            }
            adjust();
        });
        QObject::connect(&endpoint, &QLineEdit::textEdited, this, [this](const QString &) {
            resetDiscoveredModels();
            appliedPreset = 0;
            presetChoice.setCurrentIndex(appliedPreset);
            if (!loading && (!loadedKey.isEmpty() || hasLoadedHeaders)) resetCredentialInputs();
        });
        QObject::connect(&add, &QPushButton::clicked, this, [this] {
            if (working.entries.size() >= 40)
                return;
            AiProfile profile;
            profile.id = QUuid::createUuid().toString(QUuid::Id128);
            draftId = profile.id;
            working.entries.append(profile);
            openEditor(int(working.entries.size()) - 1);
            name.setFocus();
        });
        QObject::connect(&remove, &QPushButton::clicked, this, [this] {
            const auto index = selectedProfile();
            if (index < 0) return;
            const auto id = working.entries.at(index).id;
            changedCredentials.remove(id);
            working.entries.removeAt(index);
            modified = true;
            if (working.current == id)
                working.current = working.entries.isEmpty() ? QString{} : working.entries.front().id;
            refreshList();
            listFeedback.setText("保存首选项后删除该配置。");
        });
        QObject::connect(&cancelEdit, &QPushButton::clicked, this, [this] {
            stopProbe();
            if (!draftId.isEmpty()) working.entries.removeAt(loadedIndex);
            draftId.clear();
            fieldsChanged = false;
            showPage(overview);
        });
        QObject::connect(&finishEdit, &QPushButton::clicked, this, [this] { commitEditor(); });
        QObject::connect(&chooseExecutable, &QPushButton::clicked, this, [this] {
            const auto path = QFileDialog::getOpenFileName(this, "选择 AI CLI");
            if (!path.isEmpty())
                executable.setText(path);
        });
        QObject::connect(&probeButton, &QPushButton::clicked, this, [this] {
            stopProbe();
            const auto entry = collect();
            elapsed.start();
            feedback.setText("正在测试…");
            if (entry.provider != AiProviderKind::Api) {
                probeCli.probe(aiCliKind(entry.provider), entry.executable);
                return;
            }
            AiProfileSecrets credentials;
            if (secretsFor(entry, true, credentials)) {
                auto request = aiModelRequest(entry, credentials);
                request.maxRetries = 0;
                probe.send(request, {QJsonObject{{"role", "user"}, {"content", "Reply with OK."}}});
            }
        });
        QObject::connect(&discover, &QPushButton::clicked, this, [this] {
            stopProbe();
            const auto entry = collect();
            AiProfileSecrets credentials;
            if (secretsFor(entry, true, credentials)) {
                feedback.setText("正在读取模型列表…");
                probe.discover(aiModelRequest(entry, credentials));
            }
        });
        QObject::connect(&probe, &AiCompletion::completed, this, [this](const QString &) {
            feedback.setText(QString("模型 %1 回复成功 · %2 ms").arg(model.currentText()).arg(elapsed.elapsed()));
        });
        QObject::connect(&probe, &AiCompletion::modelsReady, this,
                         [this](const QStringList &models, const QMap<QString, QStringList> &levels) {
            const auto typed = model.currentText();
            discoveredLevels = levels;
            model.clear();
            model.addItems(models);
            if (!typed.isEmpty())
                model.setEditText(typed);
            updateReasoning();
            feedback.setText(QString("发现 %1 个模型。").arg(models.size()));
        });
        QObject::connect(&probe, &AiCompletion::failed, &feedback, &QLabel::setText);
        QObject::connect(&probeCli, &AiLocalCli::failed, &feedback, &QLabel::setText);
        QObject::connect(&probeCli, &AiLocalCli::versionReady, this, [this](const QString &version) {
            feedback.setText(QString("CLI 可启动 · %1").arg(version));
        });
        auto markChanged = [this] {
            if (!loading) {
                fieldsChanged = true;
            }
        };
        for (auto *input : {&name, &endpoint, &key, &executable, &proxy})
            QObject::connect(input, &QLineEdit::textChanged, this, markChanged);
        for (auto *input : {&presetChoice, &api, &model, &reasoning, &authentication})
            QObject::connect(input, &QComboBox::currentTextChanged, this, markChanged);
        QObject::connect(&model, &QComboBox::currentTextChanged, this, [this] {
            if (!loading)
                updateReasoning();
        });
        QObject::connect(&headers, &QPlainTextEdit::textChanged, this, markChanged);
        QObject::connect(&remember, &QCheckBox::toggled, this, markChanged);
        QObject::connect(&rounds, qOverload<int>(&QSpinBox::valueChanged), this, markChanged);
        QObject::connect(&retries, qOverload<int>(&QSpinBox::valueChanged), this, markChanged);
        QObject::connect(&contextLimit, qOverload<int>(&QSpinBox::valueChanged), this, markChanged);
        QObject::connect(&outputLimit, qOverload<int>(&QSpinBox::valueChanged), this, markChanged);
        refreshList(working.current);
    }

    ~AiModelsPage() override {
        profiles.disconnect(this);
        templateList.disconnect(this);
    }

    bool save() {
        stopProbe();
        if (pages.currentWidget() == &editorPage && !commitEditor())
            return false;
        AiAssistantPreferences updated;
        updated.fontFamily = fontFamily.currentData().toString();
        updated.fontSize = fontSize.currentData().toInt();
        updated.startInAgent = defaultMode.currentIndex() == 1;
        updated.restoreLastTurn = restoreLast.isChecked();
        updated.sendResultPreview = sendResultPreview.isChecked();
        updated.sendCurrentSql = sendCurrentSql.isChecked();
        updated.draftTarget = AiDraftTarget(targetEditor.currentData().toInt());
        updated.useCustomSkillDirectory = customSkillDirectory.isChecked();
        updated.skillDirectory = skillDirectory.text().trimmed();
        updated.autoSkills = autoSkills.isChecked();
        if (defaultRetries.value() >= 0)
            updated.maxRetries = defaultRetries.value();
        updated.globalPrompt = globalPrompt.toPlainText().trimmed();
        updated.templates = templates;
        if (updated.globalPrompt.size() > 8000) {
            globalPrompt.setFocus();
            return false;
        }
        const bool changedDirectory = updated.skillDirectory != assistantPrefs.skillDirectory ||
            updated.useCustomSkillDirectory != assistantPrefs.useCustomSkillDirectory;
        if (changedDirectory && updated.useCustomSkillDirectory &&
            (!QFileInfo(updated.skillDirectory).isAbsolute() || !QFileInfo(updated.skillDirectory).isDir())) {
            listFeedback.setText("请为自定义 Skill 选择一个可访问的本地目录。");
            skillDirectory.setFocus();
            return false;
        }
        try {
            if (catalogAvailable && !(updated == assistantPrefs)) {
                saveAiAssistantPreferences(workspace, updated);
                assistantPrefs = updated;
            }
            if (!modified)
                return true;
            for (const auto &entry : std::as_const(working.entries)) {
                const auto credentials = changedCredentials.constFind(entry.id);
                if (credentials != changedCredentials.constEnd())
                    saveAiProfileSecrets(workspace, entry, credentials->second ? credentials->first : AiProfileSecrets{});
            }
            saveAiProfiles(workspace, working);
            for (const auto &entry : std::as_const(catalog.entries)) {
                const auto updated = std::find_if(working.entries.cbegin(), working.entries.cend(),
                    [&entry](const auto &candidate) { return candidate.id == entry.id; });
                if (updated == working.entries.cend() || aiSessionSecretKey(*updated) != aiSessionSecretKey(entry)) {
                    saveAiProfileSecrets(workspace, entry, {});
                    sessionSecrets.remove(aiSessionSecretKey(entry));
                }
            }
            for (const auto &entry : std::as_const(working.entries)) {
                const auto credentials = changedCredentials.constFind(entry.id);
                if (credentials != changedCredentials.constEnd())
                    sessionSecrets.insert(aiSessionSecretKey(entry), credentials->first);
            }
            catalog = working;
            modified = false;
            changedCredentials.clear();
            return true;
        } catch (const std::exception &) {
            listFeedback.setText("无法保存 AI 配置，请检查工作区写入权限。");
        }

        return false;
    }

private:
    AiApi style() const { return AiApi(api.currentData().toInt()); }
    AiProviderKind kind() const { return AiProviderKind(presetChoice.currentData().toInt()); }
    void stopProbe() { probe.cancel(); probeCli.cancel(); }

    QString workspace;
    QHash<QString, AiProfileSecrets> &sessionSecrets;
    QStackedWidget pages;
    QWidget overview, editorPage;
    QTreeWidget profiles;
    QFormLayout form;
    QHBoxLayout *executableRow = nullptr;
    int appliedPreset = 0;
    Select api, model, reasoning, presetChoice, authentication, fontFamily, fontSize, defaultMode;
    PushButton add{"新增配置"}, edit{"编辑"}, remove{"删除"}, makeCurrent{"设为当前"},
        finishEdit{"完成编辑"}, cancelEdit{"取消编辑"}, discover{"发现模型"}, chooseExecutable{"选择文件"}, probeButton{"测试模型"};
    TextInput name, endpoint, key, executable, proxy;
    MultiLineInput headers;
    CheckBox remember{"加密保存密钥和自定义请求头"};
    PreferenceSwitch restoreLast, sendCurrentSql, sendResultPreview, customSkillDirectory, autoSkills;
    Select targetEditor;
    TextInput skillDirectory;
    PushButton browseSkillDirectory{quickActionIcon(Icon::Folder, false), "选择目录"};
    NumberInput rounds, retries, contextLimit, outputLimit, defaultRetries;
    MultiLineInput globalPrompt;
    QLabel promptCount, hint, feedback, listFeedback, empty;
    QListWidget templateList;
    PushButton addTemplate{quickActionIcon(Icon::Add, false), "新增模板"},
        editTemplate{quickActionIcon(Icon::Edit, false), "编辑"},
        removeTemplate{quickActionIcon(Icon::Erase, false), "删除"};
    QJsonObject templates;
    AiProfileCatalog catalog, working;
    AiAssistantPreferences assistantPrefs;
    QString draftId;
    AiCompletion probe;
    AiLocalCli probeCli;
    QElapsedTimer elapsed;
    QString loadedIdentity;
    QByteArray loadedKey;
    QHash<QString, QPair<AiProfileSecrets, bool>> changedCredentials;
    QMap<QString, QStringList> discoveredLevels;
    int loadedIndex = -1;
    bool hasLoadedHeaders = false;
    bool loading = false;
    bool modified = false;
    bool fieldsChanged = false;
    bool catalogAvailable = true;

    void section(const QString &title, Icon icon) {
        auto *row = new QWidget;
        auto *layout = new QHBoxLayout(row);
        layout->setContentsMargins(0, 7, 0, 0);
        auto *glyph = new QLabel;
        glyph->setPixmap(quickActionIcon(icon, false).pixmap(17, 17));
        layout->addWidget(glyph);
        auto *heading = new QLabel(title);
        heading->setObjectName("preferenceSection");
        layout->addWidget(heading, 1);
        form.addRow(row);
    }

    void buildOverview() {
        auto *layout = new QVBoxLayout(&overview);
        layout->setContentsMargins(0, 0, 0, 0);
        layout->setSpacing(12);
        auto *toolbar = new QHBoxLayout;
        auto *title = new QLabel("模型配置");
        title->setObjectName("preferenceSection");
        toolbar->addWidget(title, 1);
        for (auto *button : {&makeCurrent, &edit, &remove, &add}) toolbar->addWidget(button);
        layout->addLayout(toolbar);
        const QPair<PushButton *, Icon> buttons[] = {{&add, Icon::Add}, {&edit, Icon::Edit}, {&remove, Icon::Erase},
            {&makeCurrent, Icon::Check}, {&cancelEdit, Icon::Previous}, {&finishEdit, Icon::Check},
            {&discover, Icon::Search}, {&chooseExecutable, Icon::Folder}, {&probeButton, Icon::Run}};
        for (const auto &item : buttons) item.first->setIcon(quickActionIcon(item.second, false));
        add.setProperty("primary", true);
        finishEdit.setProperty("primary", true);
        add.setIcon(quickActionIcon(Icon::Add, false, Qt::white));
        finishEdit.setIcon(quickActionIcon(Icon::Check, false, Qt::white));
        add.setObjectName("aiAddProfile");
        edit.setObjectName("aiEditProfile");
        remove.setObjectName("aiRemoveProfile");
        makeCurrent.setObjectName("aiMakeCurrentProfile");
        finishEdit.setObjectName("aiFinishProfile");
        cancelEdit.setObjectName("aiBackToProfiles");
        profiles.setObjectName("aiProfileList");
        profiles.setAccessibleName("AI 模型配置列表");
        profiles.setHeaderLabels({"配置名称", "提供商 / 接口", "模型", "状态"});
        profiles.setRootIsDecorated(false);
        profiles.setUniformRowHeights(true);
        profiles.setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        profiles.header()->setStretchLastSection(false);
        profiles.header()->setSectionResizeMode(0, QHeaderView::Stretch);
        profiles.header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        profiles.header()->setSectionResizeMode(2, QHeaderView::Stretch);
        profiles.header()->setSectionResizeMode(3, QHeaderView::ResizeToContents);
        layout->addWidget(&profiles);
        empty.setObjectName("aiEmptyProfiles");
        empty.setText("暂无模型配置。新增配置后可在 AI 助手中使用。");
        empty.setAlignment(Qt::AlignCenter);
        empty.setMinimumHeight(92);
        layout->addWidget(&empty);
        listFeedback.setObjectName("aiModelFeedback");
        listFeedback.setWordWrap(true);
        layout->addWidget(&listFeedback);
        auto *options = new QWidget;
        auto *settings = new PreferenceForm(options);
        settings->section("对话偏好");
        fontFamily.addItem("跟随界面字体", QString{});
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const auto families = QFontDatabase::families();
#else
        const auto families = QFontDatabase().families();
#endif
        for (const auto &family : families) fontFamily.addItem(family, family);
        fontSize.addItem("跟随界面", 0);
        for (int size = 10; size <= 24; ++size) fontSize.addItem(QString("%1 pt").arg(size), size);
        defaultMode.addItem(quickActionIcon(Icon::Message, false), "问答");
        defaultMode.addItem(quickActionIcon(Icon::Database, false), "只读 Agent");
        fontFamily.setObjectName("aiChatFont");
        fontSize.setObjectName("aiChatFontSize");
        defaultMode.setObjectName("aiDefaultMode");
        restoreLast.setObjectName("aiRestoreLastTurn");
        settings->addRow("AI 对话字体", &fontFamily);
        settings->addRow("AI 对话字号", &fontSize);
        settings->addRow("新对话默认模式", &defaultMode);
        settings->addRow("打开时恢复最近一轮", &restoreLast, "开启保存问答历史后，重启应用也可恢复。");
        buildAssistantOptions(*settings);
        layout->addWidget(options);
        layout->addStretch();
        connect(&profiles, &QTreeWidget::itemSelectionChanged, this, [this] { updateActions(); });
        connect(&profiles, &QTreeWidget::itemDoubleClicked, this, [this] { openEditor(selectedProfile()); });
        connect(&edit, &QPushButton::clicked, this, [this] { openEditor(selectedProfile()); });
        connect(&makeCurrent, &QPushButton::clicked, this, [this] {
            const auto index = selectedProfile();
            if (index < 0) return;
            working.current = working.entries.at(index).id;
            modified = true;
            refreshList(working.current);
        });
    }

    void buildAssistantOptions(PreferenceForm &settings) {
        settings.section("查询上下文与草稿");
        sendCurrentSql.setObjectName("aiSendCurrentSql");
        sendResultPreview.setObjectName("aiSendResultPreview");
        targetEditor.setObjectName("aiDraftTarget");
        targetEditor.addItem("新建查询标签页", int(AiDraftTarget::NewQuery));
        targetEditor.addItem("匹配的查询编辑器", int(AiDraftTarget::MatchingEditor));
        settings.addRow("默认附带当前 SQL", &sendCurrentSql,
            "使用跟随标签页时，可随请求发送光标所在语句。每次发送前可从附件菜单取消。");
        settings.addRow("默认附带查询结果预览", &sendResultPreview,
            "开启后，发送时附带当前查询结果的前 5 行。每次发送前可从附件菜单取消。");
        settings.addRow("SQL 草稿的目标编辑器", &targetEditor,
            "仅在点击打开草稿时追加到匹配的编辑器末尾。优先使用当前标签页，找不到匹配项时新建标签页。");

        settings.section("Skill 与请求");
        customSkillDirectory.setObjectName("aiCustomSkillDirectory");
        skillDirectory.setObjectName("aiSkillDirectory");
        skillDirectory.setAccessibleName("Skill 目录路径");
        skillDirectory.setPlaceholderText("目录的绝对路径");
        settings.addRow("自定义 Skill 目录", &customSkillDirectory, "在默认的 ~/.agents/skills 之外搜索一个目录。");
        auto *directory = new QWidget;
        auto *directoryRow = new QHBoxLayout(directory);
        directoryRow->setContentsMargins(0, 0, 0, 0);
        directoryRow->addWidget(&skillDirectory, 1);
        directoryRow->addWidget(&browseSkillDirectory);
        settings.addRow("附加目录", directory, {}, true);
        connect(&customSkillDirectory, &QCheckBox::toggled, this, &AiModelsPage::updateSkillDirectory);
        connect(&browseSkillDirectory, &QPushButton::clicked, this, [this] {
            const auto selected = QFileDialog::getExistingDirectory(this, "选择 Skill 目录", skillDirectory.text());
            if (!selected.isEmpty())
                skillDirectory.setText(selected);
        });
        autoSkills.setObjectName("aiAutoSkills");
        settings.addRow("允许 Agent 自动使用 Skills", &autoSkills,
            "API 模式的只读 Agent 可查看 Skill 列表并按需加载指令。");
        defaultRetries.setObjectName("aiGlobalRetries");
        defaultRetries.setRange(-1, aiMaxRequestRetries);
        defaultRetries.setSpecialValueText("按模型配置");
        settings.addRow("API 最大重试次数", &defaultRetries,
            "设置 0–10 次可统一覆盖模型配置。模型默认 2 次，CLI 使用自己的重试策略。");

        settings.section("提示词");
        globalPrompt.setObjectName("aiGlobalPrompt");
        globalPrompt.setMinimumHeight(76);
        globalPrompt.setMaximumHeight(112);
        globalPrompt.setPlaceholderText("例如，使用团队 SQL 命名规范，给出所用方言及关键假设。");
        auto *prompt = new QWidget;
        auto *promptLayout = new QVBoxLayout(prompt);
        promptLayout->setContentsMargins(0, 0, 0, 0);
        promptLayout->addWidget(&globalPrompt);
        promptCount.setObjectName("preferenceHelp");
        promptLayout->addWidget(&promptCount, 0, Qt::AlignRight);
        const auto countPrompt = [this] {
            const auto size = globalPrompt.toPlainText().size();
            promptCount.setText(size <= 8000 ? QString("%1 / 8000").arg(size) : QString("已超出 %1 字符").arg(size - 8000));
        };
        connect(&globalPrompt, &QPlainTextEdit::textChanged, this, countPrompt);
        countPrompt();
        settings.addRow("全局自定义指令", prompt, "自动应用到所有 AI 对话。", true);

        templateList.setObjectName("aiPromptTemplates");
        templateList.setAccessibleName("场景 Prompt 模板");
        templateList.setMinimumHeight(74);
        templateList.setMaximumHeight(120);
        auto *templateControls = new QWidget;
        auto *templatesLayout = new QVBoxLayout(templateControls);
        templatesLayout->setContentsMargins(0, 0, 0, 0);
        templatesLayout->addWidget(&templateList);
        auto *buttons = new QHBoxLayout;
        buttons->addWidget(&addTemplate);
        buttons->addWidget(&editTemplate);
        buttons->addWidget(&removeTemplate);
        buttons->addStretch();
        templatesLayout->addLayout(buttons);
        settings.addRow("场景 Prompt 模板", templateControls, "在助手的附件菜单里选择要加入请求的模板。", true);
        addTemplate.setObjectName("aiAddPromptTemplate");
        editTemplate.setObjectName("aiEditPromptTemplate");
        removeTemplate.setObjectName("aiRemovePromptTemplate");
        connect(&addTemplate, &QPushButton::clicked, this, [this] { editPromptTemplate({}); });
        connect(&editTemplate, &QPushButton::clicked, this, [this] {
            if (const auto *item = templateList.currentItem())
                editPromptTemplate(item->text());
        });
        connect(&templateList, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem *item) {
            editPromptTemplate(item->text());
        });
        connect(&removeTemplate, &QPushButton::clicked, this, [this] {
            if (const auto *item = templateList.currentItem()) {
                templates.remove(item->text());
                refreshTemplates();
            }
        });
        connect(&templateList, &QListWidget::currentRowChanged, this, [this](int row) {
            const auto selected = row >= 0 && !templates.isEmpty();
            editTemplate.setEnabled(selected);
            removeTemplate.setEnabled(selected);
        });
    }

    void updateSkillDirectory() {
        skillDirectory.setEnabled(customSkillDirectory.isChecked());
        browseSkillDirectory.setEnabled(customSkillDirectory.isChecked());
    }

    void refreshTemplates(const QString &selected = {}) {
        templateList.clear();
        if (templates.isEmpty()) {
            auto *placeholder = new QListWidgetItem("暂无模板", &templateList);
            placeholder->setFlags(Qt::NoItemFlags);
        } else {
            templateList.addItems(templates.keys());
            const auto matches = templateList.findItems(selected, Qt::MatchExactly);
            templateList.setCurrentItem(matches.isEmpty() ? templateList.item(0) : matches.front());
        }
        const auto hasTemplate = !templates.isEmpty();
        editTemplate.setEnabled(hasTemplate);
        removeTemplate.setEnabled(hasTemplate);
        addTemplate.setEnabled(templates.size() < 30);
    }

    void editPromptTemplate(const QString &original) {
        Dialog dialog(this);
        dialog.setObjectName("aiPromptTemplateEditor");
        dialog.setWindowTitle(original.isEmpty() ? "新增 Prompt 模板" : "编辑 Prompt 模板");
        dialog.resize(530, 300);
        QFormLayout layout(&dialog);
        TextInput title;
        title.setObjectName("aiPromptTemplateName");
        title.setMaxLength(80);
        title.setText(original);
        MultiLineInput body;
        body.setObjectName("aiPromptTemplateBody");
        body.setPlainText(templates.value(original).toString());
        QLabel message;
        message.setWordWrap(true);
        FormButtons buttons(&dialog);
        layout.addRow("模板名称", &title);
        layout.addRow("指令正文", &body);
        layout.addRow(&message);
        layout.addRow(&buttons);
        connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        connect(&buttons, &QDialogButtonBox::accepted, &dialog, [&] {
            const auto key = title.text().trimmed();
            const auto value = body.toPlainText().trimmed();
            if (key.isEmpty() || value.isEmpty() || value.size() > 5000 || (key != original && templates.contains(key))) {
                message.setText("请填写唯一的模板名称和 5,000 字符以内的指令。");
                return;
            }
            templates.remove(original);
            templates.insert(key, value);
            dialog.accept();
        });
        if (dialog.exec() == QDialog::Accepted)
            refreshTemplates(title.text().trimmed());
    }

    int selectedProfile() const {
        if (const auto *item = profiles.currentItem()) return item->data(0, Qt::UserRole).toInt();
        return -1;
    }

    void updateActions() {
        const auto index = selectedProfile();
        const bool selected = index >= 0 && index < working.entries.size();
        add.setEnabled(catalogAvailable && working.entries.size() < 40);
        edit.setEnabled(selected);
        remove.setEnabled(selected);
        makeCurrent.setEnabled(selected && working.entries.at(index).id != working.current);
    }

    void refreshList(const QString &selected = {}) {
        const QSignalBlocker blocker(&profiles);
        profiles.clear();
        for (int index = 0; index < working.entries.size(); ++index) {
            const auto &entry = working.entries.at(index);
            const bool apiProfile = entry.provider == AiProviderKind::Api;
            const auto source = aiProfileProviderLabel(entry);
            auto *row = new QTreeWidgetItem(&profiles, {entry.name, source, entry.model,
                entry.id == working.current ? QStringLiteral("当前") : QString{}});
            row->setIcon(0, quickActionIcon(apiProfile ? Icon::Network : Icon::Terminal, false));
            if (entry.id == working.current) row->setIcon(3, quickActionIcon(Icon::Check, false));
            row->setData(0, Qt::UserRole, index);
            row->setToolTip(0, entry.name);
            row->setToolTip(2, entry.model);
            row->setSizeHint(0, QSize(0, 32));
            if (entry.id == selected) profiles.setCurrentItem(row);
        }
        if (!profiles.currentItem() && profiles.topLevelItemCount()) profiles.setCurrentItem(profiles.topLevelItem(0));
        profiles.setVisible(profiles.topLevelItemCount() > 0);
        profiles.setVerticalScrollBarPolicy(profiles.topLevelItemCount() > 6 ? Qt::ScrollBarAsNeeded : Qt::ScrollBarAlwaysOff);
        profiles.setFixedHeight(39 + 32 * qMin(6, profiles.topLevelItemCount()));
        empty.setVisible(!profiles.topLevelItemCount());
        updateActions();
    }

    void openEditor(int index) {
        if (index < 0 || index >= working.entries.size()) return;
        fill(index);
        showPage(editorPage);
    }

    void showPage(QWidget &shown) {
        for (auto *page : {&overview, &editorPage})
            page->setSizePolicy(QSizePolicy::Expanding, page == &shown ? QSizePolicy::Preferred : QSizePolicy::Ignored);
        pages.setCurrentWidget(&shown);
        pages.updateGeometry();
    }

    bool commitEditor() {
        fieldsChanged |= !draftId.isEmpty();
        if (!stageFields()) return false;
        const auto id = working.entries.at(loadedIndex).id;
        if (working.current.isEmpty()) working.current = id;
        draftId.clear();
        stopProbe();
        showPage(overview);
        refreshList(id);
        return true;
    }

    void resetCredentialInputs() {
        loadedKey.clear();
        hasLoadedHeaders = false;
        key.clear();
        headers.clear();
        remember.setChecked(false);
        key.setPlaceholderText("输入新接口的密钥");
    }

    bool validEntry(const AiProfile &entry) {
        if (entry.name.isEmpty() || (entry.provider == AiProviderKind::Api &&
            (entry.endpoint.isEmpty() || entry.model.isEmpty())) ||
            (entry.provider != AiProviderKind::Api && aiCliExecutable(aiCliKind(entry.provider), entry.executable).isEmpty())) {
            feedback.setText("请填写名称、接口与模型，或选择可运行的 AI CLI。");
            return false;
        }
        if (!entry.reasoning.isEmpty() && !isAiReasoningLevel(entry.reasoning)) {
            feedback.setText("推理强度应为模型支持的标识或留空。");
            return false;
        }
        const QUrl address(entry.proxy, QUrl::StrictMode);
        if (entry.provider == AiProviderKind::Api && !entry.proxy.isEmpty() &&
            (!address.isValid() || address.host().isEmpty() || address.port() <= 0 || !address.userInfo().isEmpty() ||
             address.hasQuery() || !address.path().isEmpty() || (address.scheme() != "http" && address.scheme() != "socks5"))) {
            feedback.setText("代理地址请使用 http://主机:端口 或 socks5://主机:端口。");
            return false;
        }
        return true;
    }

    bool stageFields() {
        if (!fieldsChanged)
            return true;
        const auto entry = collect();
        if (!validEntry(entry))
            return false;
        AiProfileSecrets secrets;
        if (entry.provider == AiProviderKind::Api && !secretsFor(entry, false, secrets))
            return false;
        changedCredentials.insert(entry.id, {secrets, entry.provider == AiProviderKind::Api && remember.isChecked()});
        working.entries[loadedIndex] = entry;
        modified = true;
        fieldsChanged = false;
        return true;
    }

    void adjust() {
        const bool local = kind() != AiProviderKind::Api;
        QWidget *fields[]{&api, &endpoint, &key, &headers, &proxy, &reasoning, &retries,
            &authentication, &contextLimit, &outputLimit, &rounds};
        for (auto *field : fields) {
            field->setVisible(!local);
            if (auto *label = form.labelForField(field))
                label->setVisible(!local);
        }
        executable.setVisible(local);
        chooseExecutable.setVisible(local);
        if (auto *label = form.labelForField(executableRow))
            label->setVisible(local);
        discover.setVisible(!local);
        key.setEnabled(authentication.currentData().toBool());
        remember.setVisible(!local);
        reasoning.setEnabled(style() != AiApi::AnthropicMessages);
        hint.setText(local ? "使用本机 CLI 已有的登录。在查询模式下只提供绑定到当前数据库的只读工具。" :
            "API 密钥可加密保存。HTTPS 地址和本机 HTTP 地址均可用。");
    }

    QString currentReasoning() const {
        const auto current = reasoning.currentText().trimmed();
        return current == "模型默认" ? QString{} : current;
    }

    void updateReasoning() {
        const auto value = currentReasoning();
        const QSignalBlocker blocker(&reasoning);
        reasoning.clear();
        reasoning.addItem("模型默认");
        reasoning.addItems(discoveredLevels.value(model.currentText().trimmed(), QStringList{"low", "medium", "high"}));
        if (!value.isEmpty())
            reasoning.setEditText(value);
    }

    void resetDiscoveredModels() {
        stopProbe();
        discoveredLevels.clear();
        const auto value = model.currentText();
        const QSignalBlocker blocker(&model);
        model.clear();
        model.setEditText(value);
        updateReasoning();
    }

    void fill(int index) {
        if (index < 0 || index >= working.entries.size())
            return;
        stopProbe();
        loading = true;
        loadedIndex = index;
        fieldsChanged = false;
        feedback.clear();
        const auto &entry = working.entries.at(index);
        name.setText(entry.name);
        endpoint.setText(entry.endpoint);
        model.clear();
        model.setEditText(entry.model);
        discoveredLevels.clear();
        executable.setText(entry.executable);
        proxy.setText(entry.proxy);
        api.setCurrentIndex(api.findData(int(entry.api)));
        reasoning.setEditText(entry.reasoning);
        updateReasoning();
        rounds.setValue(entry.rounds);
        retries.setValue(entry.maxRetries);
        contextLimit.setValue(entry.contextTokens);
        outputLimit.setValue(entry.outputTokens);
        authentication.setCurrentIndex(authentication.findData(entry.sendApiKey));
        appliedPreset = presetFor(entry);
        presetChoice.setCurrentIndex(appliedPreset);
        loadedIdentity = aiSessionSecretKey(entry);
        key.clear();
        headers.clear();
        AiProfileSecrets saved;
        try {
            saved = loadAiProfileSecrets(workspace, entry);
        } catch (const std::exception &) {
            feedback.setText("已保存的模型凭据无法读取，请重新输入。");
        }
        const auto changed = changedCredentials.constFind(entry.id);
        remember.setChecked(changed != changedCredentials.constEnd() ? changed->second :
            !saved.key.isEmpty() || !saved.headers.isEmpty());
        const auto entrySecrets = changed != changedCredentials.constEnd() ? changed->first :
            sessionSecrets.value(loadedIdentity, saved);
        loadedKey = entrySecrets.key;
        hasLoadedHeaders = !entrySecrets.headers.isEmpty();
        key.setPlaceholderText("可用 QUESAIL_AI_API_KEY");
        if (!loadedKey.isEmpty())
            key.setPlaceholderText("留空使用当前配置的密钥");
        QStringList lines;
        for (auto it = entrySecrets.headers.cbegin(); it != entrySecrets.headers.cend(); ++it)
            lines.append(QString::fromLatin1(it.key()) + ": " + QString::fromUtf8(it.value()));
        headers.setPlainText(lines.join("\n"));
        loading = false;
        adjust();
    }

    AiProfile collect() const {
        auto result = working.entries.at(loadedIndex);
        result.name = name.text().trimmed();
        result.model = model.currentText().trimmed();
        result.provider = kind();
        result.api = style();
        result.endpoint = aiCompletionEndpoint(endpoint.text(), style()).toString();
        result.executable = executable.text().trimmed();
        result.reasoning = kind() == AiProviderKind::Api && style() != AiApi::AnthropicMessages ? currentReasoning() : QString{};
        result.proxy = proxy.text().trimmed();
        result.rounds = rounds.value();
        result.maxRetries = retries.value();
        result.contextTokens = contextLimit.value();
        result.outputTokens = outputLimit.value();
        result.sendApiKey = authentication.currentData().toBool();
        return result;
    }

    bool secretsFor(const AiProfile &entry, bool environment, AiProfileSecrets &result) {
        if (entry.sendApiKey && !key.text().trimmed().isEmpty())
            result.key = key.text().trimmed().toUtf8();
        else if (entry.sendApiKey && loadedIdentity == aiSessionSecretKey(entry))
            result.key = loadedKey;
        if (entry.sendApiKey && result.key.isEmpty() && environment)
            result.key = qgetenv("QUESAIL_AI_API_KEY");
        for (const auto &line : headers.toPlainText().split('\n', Qt::SkipEmptyParts)) {
            const auto colon = line.indexOf(':');
            const auto header = line.left(colon).trimmed();
            static const QRegularExpression validName("^[A-Za-z0-9-]{1,80}$");
            if (colon <= 0 || !validName.match(header).hasMatch() || result.headers.size() >= 12) {
                feedback.setText("自定义请求头请按每行一个 Header: value 填写，最多 12 项。");
                return false;
            }
            result.headers.insert(header.toLatin1(), line.mid(colon + 1).trimmed().toUtf8());
        }
        return true;
    }

};
}

QString aiProfileProviderLabel(const AiProfile &profile) {
    const auto preset = presetFor(profile);
    if (preset)
        return QString::fromUtf8(presets[preset].title);
    switch (profile.api) {
        case AiApi::OpenAiResponses: return QStringLiteral("兼容 OpenAI Responses");
        case AiApi::AnthropicMessages: return QStringLiteral("兼容 Anthropic");
        case AiApi::ChatCompletions: return QStringLiteral("兼容 OpenAI Chat");
    }
    return QStringLiteral("自定义接口");
}

QWidget *createAiModelsPage(const QString &workspace, QHash<QString, AiProfileSecrets> &secrets,
                            std::function<bool()> &save) {
    auto *page = new AiModelsPage(workspace, secrets);
    save = [page] { return page->save(); };
    return page;
}
