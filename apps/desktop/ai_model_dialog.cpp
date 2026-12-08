#include "ai_model_dialog.hpp"
#include "components.hpp"
#include "preferences_widgets.hpp"
#include <QCloseEvent>
#include <QElapsedTimer>
#include <QIntValidator>
#include <QTabWidget>
#include <QTimer>
#include <QFileDialog>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHeaderView>
#include <QListWidget>
#include <QRegularExpression>
#include <QSignalBlocker>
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

constexpr const char *presetIds[] = {"custom", "openai", "anthropic", "gemini", "deepseek", "kimi", "qwen",
    "zhipu", "minimax", "ollama", "openai-compatible", "anthropic-compatible", "codex", "claude-code"};
static_assert(std::size(presets) == std::size(presetIds));

QIcon providerIcon(int index) {
    static const QStringList logos{"", "openai", "anthropic", "gemini", "deepseek", "", "qwen",
        "zhipu", "minimax", "ollama", "openai", "anthropic", "codex", "claude-code"};
    const auto &logo = logos.at(index);
    return logo.isEmpty() ? quickActionIcon(presets[index].icon, false) :
        QIcon(":/ai-providers/" + logo + ".png");
}

class ModelEditorDialog final : public Dialog {
public:
    using Dialog::Dialog;
    void reject() override {}

protected:
    void closeEvent(QCloseEvent *event) override { event->ignore(); }
};

class TokenBudgetInput final : public Select {
public:
    void configure(const QString &defaultLabel, int low, int high, std::initializer_list<int> suggestions) {
        minimum_ = low;
        maximum_ = high;
        setEditable(true);
        setInsertPolicy(QComboBox::NoInsert);
        lineEdit()->setValidator(new QIntValidator(0, high, lineEdit()));
        lineEdit()->setPlaceholderText(defaultLabel);
        addItem(defaultLabel, 0);
        for (const int suggestion : suggestions)
            addItem(QString::number(suggestion), suggestion);
    }

    int value() const {
        const auto text = currentText().trimmed();
        if (text.isEmpty() || text == itemText(0)) return 0;
        bool valid = false;
        const auto number = text.toInt(&valid);
        return valid && (number == 0 || (number >= minimum_ && number <= maximum_)) ? number : -1;
    }

    void setValue(int value) {
        const int index = findData(value);
        setCurrentIndex(index);
        if (index < 0) setEditText(QString::number(value));
    }

private:
    int minimum_ = 0, maximum_ = 0;
};

int presetFor(const AiProfile &entry) {
    for (int i = 0; i < int(std::size(presets)); ++i)
        if (entry.provider == presets[i].kind && entry.providerPreset == QLatin1String(presetIds[i]))
            return i;
    const auto endpoint = aiCompletionEndpoint(entry.endpoint, entry.api);
    for (int i = 1; i < int(std::size(presets)); ++i) {
        const auto &preset = presets[i];
        if (entry.provider != preset.kind)
            continue;
        if (entry.provider != AiProviderKind::Api)
            return i;
        if (*preset.endpoint && preset.api == entry.api && endpoint == aiCompletionEndpoint(preset.endpoint, preset.api))
            return i;
    }
    return 0;
}

class AiModelsPage final : public QWidget {
public:
    AiModelsPage(const QString &path, QHash<QString, AiProfileSecrets> &secrets)
        : workspace(path), sessionSecrets(secrets), editorDialog(this), form(&editorPage),
          requestForm(&requestPage), budgetForm(&budgetPage) {
        setObjectName("aiModelPreferences");
        setProperty("preferenceTitle", "AI 模型配置");
        setProperty("preferenceDetail", "API 密钥、Claude、Codex、模型接口、重试、查询结果、目标编辑器、Skill 目录、全局指令、Prompt 模板");
        auto *layout = new QVBoxLayout(this);
        layout->setContentsMargins(2, 2, 10, 10);
        layout->addWidget(&overview);
        overview.setObjectName("settingsPage");
        buildOverview();
        setFocusProxy(&profiles);
        editorDialog.setObjectName("aiProfileEditor");
        editorDialog.setWindowFlag(Qt::WindowCloseButtonHint, false);
        editorDialog.setWindowModality(Qt::WindowModal);
        editorDialog.resize(660, 650);
        applyPreferencesTheme(editorDialog);
        editorDialog.setStyleSheet(editorDialog.styleSheet() +
            "QDialog#aiProfileEditor { background:#fbfcfe; }"
            "QTabWidget#aiModelEditorTabs::pane { border:0; border-top:1px solid #dbe5ee; }"
            "QTabWidget#aiModelEditorTabs::tab-bar { alignment:left; }"
            "QTabWidget#aiModelEditorTabs QTabBar::tab { color:#536e84; background:transparent;"
            "border:0; border-bottom:2px solid transparent; padding:7px 14px; margin-right:4px; }"
            "QTabWidget#aiModelEditorTabs QTabBar::tab:selected { color:#165c94; border-bottom-color:#2478b0; }"
            "QTabWidget#aiModelEditorTabs QTabBar::tab:hover { background:#eef5fa; }"
            "QTabWidget#aiModelEditorTabs QTabBar::tab:disabled { color:#879aab; }"
            "QLabel#aiModelFeedback { color:#35516b; padding:3px 4px; }"
            "QPushButton#aiFinishProfile { background:#245b92; border:1px solid #245b92; color:white; "
            "border-radius:6px; min-width:60px; padding:5px 10px; }"
            "QPushButton#aiFinishProfile:focus, QPushButton#aiFinishProfile:hover { background:#1b4f81; }");
        auto *dialogLayout = new QVBoxLayout(&editorDialog);
        dialogLayout->setContentsMargins(16, 10, 16, 12);
        editorTabs.setObjectName("aiModelEditorTabs");
        editorTabs.setDocumentMode(false);
        const auto addEditorTab = [this](QWidget &page, const QString &label) {
            auto *body = new QWidget;
            body->setObjectName("settingsPage");
            auto *rows = new QVBoxLayout(body);
            rows->setContentsMargins(0, 0, 0, 0);
            rows->setSpacing(0);
            page.setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Maximum);
            rows->addWidget(&page);
            rows->addStretch();
            editorTabs.addTab(preferenceScroll(body), label);
        };
        addEditorTab(editorPage, "连接");
        addEditorTab(requestPage, "请求头与代理");
        addEditorTab(budgetPage, "Token 与重试");
        dialogLayout->addWidget(&editorTabs, 1);
        for (auto *sectionForm : {&form, &requestForm, &budgetForm}) {
            sectionForm->parentWidget()->setObjectName("settingsPage");
            sectionForm->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
            sectionForm->setFormAlignment(Qt::AlignLeft | Qt::AlignTop);
            sectionForm->setLabelAlignment(Qt::AlignLeft | Qt::AlignTop);
            sectionForm->setContentsMargins(7, 7, 10, 10);
            sectionForm->setHorizontalSpacing(17);
            sectionForm->setVerticalSpacing(10);
        }
        auto *actions = new QHBoxLayout;
        actions->addWidget(&probeButton);
        actions->addStretch();
        actions->addWidget(&cancelEdit);
        actions->addWidget(&finishEdit);
        dialogLayout->addWidget(&feedback);
        dialogLayout->addLayout(actions);
        section(form, "模型与认证", Icon::Settings);

        name.setMaxLength(80);
        name.setObjectName("aiProfileName");
        endpoint.setObjectName("aiEndpoint");
        key.setObjectName("aiApiKey");
        key.setEchoMode(QLineEdit::Password);
        key.setPlaceholderText("可用 QUESAIL_AI_API_KEY");
        remember.setObjectName("aiRememberCredentials");
        remember.setToolTip("勾选后将密钥和自定义请求头加密保存到本机。取消勾选时，仅本次运行可用。");
        proxy.setPlaceholderText("例如 http://127.0.0.1:7890");
        executable.setPlaceholderText("留空自动查找");
        endpoint.setPlaceholderText("https://api.openai.com/v1");
        for (int index = 0; index < int(std::size(presets)); ++index)
            presetChoice.addItem(providerIcon(index), presets[index].title, int(presets[index].kind));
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
        contextLimit.configure("自动", 1, aiMaxContextTokens, {8192, 16384, 32768, 65536, 128000, 256000, 1000000});
        contextLimit.setObjectName("aiContextTokens");
        outputLimit.configure("接口默认", aiMinOutputTokens, aiMaxOutputTokens, {256, 1024, 4096, 8192, 16384, 32768, 65536});
        outputLimit.setObjectName("aiOutputTokens");
        rounds.setRange(1, aiMaxToolRounds);
        rounds.setObjectName("aiToolRounds");
        retries.setRange(0, aiMaxRequestRetries);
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
        feedback.setAccessibleName("模型配置操作结果");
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
        form.addRow(&hint);
        section(requestForm, "请求设置", Icon::Network);
        requestForm.addRow("自定义请求头", &headers);
        configureHelp(headersHelp, "模型发现、连接测试、对话和 Agent 请求都会携带这些请求头。值可能包含敏感信息。");
        requestForm.addRow(QString{}, &headersHelp);
        requestForm.addRow("网络代理", &proxy);
        section(budgetForm, "生成预算", Icon::Tasks);
        budgetForm.addRow("推理强度", &reasoning);
        budgetForm.addRow("上下文预算", &contextLimit);
        configureHelp(contextHelp, "单位为 token。留空或选择自动，由应用估算。本地或自定义模型可手动填写服务商公布的上限。");
        budgetForm.addRow(QString{}, &contextHelp);
        budgetForm.addRow("最大输出 Token", &outputLimit);
        configureHelp(outputHelp, "可选的单配置输出上限，会发送给服务商。范围为 256–1,000,000 token。配置推理强度时，发送的上限至少为 8,192 token。");
        budgetForm.addRow(QString{}, &outputHelp);
        section(budgetForm, "执行与重试", Icon::Refresh);
        budgetForm.addRow("Agent 工具轮数", &rounds);
        budgetForm.addRow("模型 API 重试次数", &retries);
        probeButton.setObjectName("aiTestModel");
        discoveryTimer.setSingleShot(true);
        discoveryTimer.setInterval(650);
        connect(&discoveryTimer, &QTimer::timeout, this, [this] { fetchModels(true); });

        QObject::connect(&authentication, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) { adjust(); });
        connect(&authentication, qOverload<int>(&QComboBox::activated), this, [this] {
            stopProbe();
            scheduleDiscovery();
        });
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
            scheduleDiscovery();
        });
        QObject::connect(&api, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) {
            if (!loading)
                resetDiscoveredModels();
            if (!loading && hasLoadedHeaders) {
                hasLoadedHeaders = false;
                headers.clear();
            }
            adjust();
            scheduleDiscovery();
        });
        QObject::connect(&endpoint, &QLineEdit::textEdited, this, [this](const QString &) {
            resetDiscoveredModels();
            if (const auto entered = aiCompletionEndpoint(endpoint.text(), style());
                !discoveryIdentity.isEmpty() && discoveryIdentity != entered) resetCredentialInputs();
            scheduleDiscovery();
        });
        connect(&key, &QLineEdit::textEdited, this, [this] { stopProbe(); scheduleDiscovery(); });
        QObject::connect(&headers, &QPlainTextEdit::textChanged, this, [this] {
            if (!loading) { stopProbe(); scheduleDiscovery(); }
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
            editorDialog.done(QDialog::Rejected);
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
        connect(&discover, &QPushButton::clicked, this, [this] { fetchModels(false); });
        QObject::connect(&probe, &AiCompletion::completed, this, [this](const QString &) {
            feedback.setText(QString("模型 %1 回复成功 · %2 ms").arg(model.currentText()).arg(elapsed.elapsed()));
        });
        QObject::connect(&probe, &AiCompletion::modelsReady, this,
                         [this](const QStringList &models, const QMap<QString, QStringList> &levels,
                                const QMap<QString, int> &limits) {
            const auto typed = model.currentText();
            discoveredLevels = levels;
            discoveredBudgets = limits;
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
        connect(&model, &QComboBox::currentTextChanged, this, [this] {
            if (!loading) updateReasoning();
        });
        reload();
    }

    ~AiModelsPage() override {
        profiles.disconnect(this);
        templateList.disconnect(this);
    }

    void reload() {
        catalogAvailable = true;
        try {
            catalog = loadAiProfiles(workspace);
            assistantPrefs = loadAiAssistantPreferences(workspace);
        } catch (const std::exception &) {
            catalogAvailable = false;
        }
        reset();
    }

    void reset() {
        stopProbe();
        resetCredentialInputs();
        resetDiscoveredModels();
        proxy.clear();
        loadedIndex = -1;
        loadedIdentity.clear();
        draftId.clear();
        modified = false;
        listFeedback.setText(catalogAvailable ? QString{} : QStringLiteral("无法读取 AI 配置。"));
        working = catalog;
        fontFamily.setCurrentIndex(qMax(0, fontFamily.findData(assistantPrefs.fontFamily)));
        fontSize.setCurrentIndex(qMax(0, fontSize.findData(assistantPrefs.fontSize)));
        density.setCurrentIndex(density.findData(int(assistantPrefs.density)));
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
        sqlStatements.setValue(assistantPrefs.sqlStatementLimit);
        sqlBytes.setValue(assistantPrefs.sqlByteLimit);
        globalPrompt.setPlainText(assistantPrefs.globalPrompt);
        templates = assistantPrefs.templates;
        refreshTemplates();
        refreshList(working.current);
    }

    bool save() {
        if (editorDialog.isVisible()) {
            editorDialog.raise();
            return false;
        }
        AiAssistantPreferences updated;
        updated.fontFamily = fontFamily.currentData().toString();
        updated.fontSize = fontSize.currentData().toInt();
        updated.density = AiChatDensity(density.currentData().toInt());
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
        updated.sqlStatementLimit = sqlStatements.value();
        updated.sqlByteLimit = sqlBytes.value();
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
            saveAiProfiles(workspace, working);
            for (const auto &entry : std::as_const(catalog.entries)) {
                const auto updated = std::find_if(working.entries.cbegin(), working.entries.cend(),
                    [&entry](const auto &candidate) { return candidate.id == entry.id; });
                if (updated == working.entries.cend() || aiSessionSecretKey(*updated) != aiSessionSecretKey(entry)) {
                    saveAiProfileSecrets(workspace, entry, {});
                    sessionSecrets.remove(aiSessionSecretKey(entry));
                }
            }
            catalog = working;
            modified = false;
            return true;
        } catch (const std::exception &) {
            listFeedback.setText("无法保存 AI 配置，请检查工作区写入权限。");
        }

        return false;
    }

private:
    AiApi style() const { return AiApi(api.currentData().toInt()); }
    AiProviderKind kind() const { return AiProviderKind(presetChoice.currentData().toInt()); }
    void stopProbe() {
        discoveryTimer.stop();
        probe.cancel();
        probeCli.cancel();
    }

    static void configureHelp(QLabel &label, const QString &text) {
        label.setText(text);
        label.setObjectName("preferenceHelp");
        label.setWordWrap(true);
    }

    void scheduleDiscovery() {
        if (!loading && editorDialog.isVisible() && kind() == AiProviderKind::Api)
            discoveryTimer.start();
    }

    void fetchModels(bool automatic) {
        stopProbe();
        const auto entry = collect();
        if (entry.provider != AiProviderKind::Api || entry.endpoint.isEmpty()) return;
        AiProfileSecrets credentials;
        if (!secretsFor(entry, !automatic, credentials)) return;
        if (automatic && entry.sendApiKey && credentials.key.isEmpty()) {
            feedback.setText("输入此提供商的 API 密钥后会自动获取模型。");
            return;
        }
        discoveryIdentity = QUrl(entry.endpoint);
        feedback.setText("正在读取模型列表…");
        probe.discover(aiModelRequest(entry, credentials));
    }

    QString workspace;
    QHash<QString, AiProfileSecrets> &sessionSecrets;
    ModelEditorDialog editorDialog;
    QTabWidget editorTabs;
    QWidget overview, editorPage, requestPage, budgetPage;
    QTreeWidget profiles;
    QFormLayout form, requestForm, budgetForm;
    QHBoxLayout *executableRow = nullptr;
    int appliedPreset = 0;
    Select api, model, reasoning, presetChoice, authentication, fontFamily, fontSize, density, defaultMode;
    PushButton add{"新增配置"}, edit{"编辑"}, remove{"删除"}, makeCurrent{"设为当前"},
        finishEdit{"保存"}, cancelEdit{"取消"}, discover{"发现模型"}, chooseExecutable{"选择文件"}, probeButton{"测试模型"};
    TextInput name, endpoint, key, executable, proxy;
    MultiLineInput headers;
    CheckBox remember{"加密保存密钥与请求头（重启后可用）"};
    PreferenceSwitch restoreLast, sendCurrentSql, sendResultPreview, customSkillDirectory, autoSkills;
    Select targetEditor;
    TextInput skillDirectory;
    PushButton browseSkillDirectory{quickActionIcon(Icon::Folder, false), "选择目录"};
    NumberInput rounds, retries, defaultRetries, sqlStatements, sqlBytes;
    TokenBudgetInput contextLimit, outputLimit;
    QLabel headersHelp, contextHelp, outputHelp;
    QTimer discoveryTimer;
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
    QUrl discoveryIdentity;
    QByteArray loadedKey;
    QMap<QString, QStringList> discoveredLevels;
    QMap<QString, int> discoveredBudgets;
    int loadedIndex = -1;
    bool hasLoadedHeaders = false;
    bool loading = false;
    bool modified = false;
    bool catalogAvailable = true;

    static void section(QFormLayout &form, const QString &title, Icon icon) {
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
        discover.setObjectName("aiDiscoverModels");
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
        density.addItem("密集", int(AiChatDensity::Dense));
        density.addItem("紧凑", int(AiChatDensity::Compact));
        density.addItem("适中", int(AiChatDensity::Medium));
        density.addItem("宽松", int(AiChatDensity::Relaxed));
        defaultMode.addItem(quickActionIcon(Icon::Message, false), "问答");
        defaultMode.addItem(quickActionIcon(Icon::Database, false), "只读 Agent");
        fontFamily.setObjectName("aiChatFont");
        fontSize.setObjectName("aiChatFontSize");
        density.setObjectName("aiChatDensity");
        defaultMode.setObjectName("aiDefaultMode");
        restoreLast.setObjectName("aiRestoreLastTurn");
        settings->addRow("AI 对话字体", &fontFamily);
        settings->addRow("AI 对话字号", &fontSize);
        settings->addRow("AI 对话密度", &density);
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

        settings.section("AI 执行与 SQL 审核");
        sqlStatements.setObjectName("aiSqlStatementLimit");
        sqlStatements.setRange(1, maxAiSqlStatements);
        sqlStatements.setSuffix(" 条");
        settings.addRow("每批语句上限", &sqlStatements, "适用于 AI 自动执行和常规 SQL 审核。旧版审核授权仍限单条。");
        sqlBytes.setObjectName("aiSqlByteLimit");
        sqlBytes.setRange(1, maxAiSqlBytes);
        sqlBytes.setSuffix(" 字节");
        settings.addRow("每批脚本大小上限", &sqlBytes, "以 UTF-8 编码后的字节数计算。");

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
            QString("设置 0–%1 次可统一覆盖模型配置。模型默认 2 次，CLI 使用自己的重试策略。")
                .arg(aiMaxRequestRetries));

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
            const auto source = aiProfileProviderLabel(entry);
            auto *row = new QTreeWidgetItem(&profiles, {entry.name, source, entry.model,
                entry.id == working.current ? QStringLiteral("当前") : QString{}});
            row->setIcon(0, providerIcon(presetFor(entry)));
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
        editorDialog.setWindowTitle(draftId.isEmpty() ? "编辑模型配置" : "新增模型配置");
        editorTabs.setCurrentIndex(0);
        editorDialog.open();
        name.setFocus();
    }

    bool commitEditor() {
        const auto entry = collect();
        if (!validEntry(entry)) return false;
        AiProfileSecrets secrets;
        if (entry.provider == AiProviderKind::Api && !secretsFor(entry, false, secrets))
            return false;
        auto next = catalog;
        auto existing = std::find_if(next.entries.begin(), next.entries.end(),
            [&entry](const auto &saved) { return saved.id == entry.id; });
        std::optional<AiProfile> previous;
        if (existing == next.entries.end()) next.entries.append(entry);
        else {
            previous = *existing;
            *existing = entry;
        }
        if (next.current.isEmpty()) next.current = entry.id;
        try {
            saveAiProfiles(workspace, next);
            try {
                saveAiProfileSecrets(workspace, entry,
                    entry.provider == AiProviderKind::Api && remember.isChecked() ? secrets : AiProfileSecrets{});
            } catch (const std::exception &) {
                saveAiProfiles(workspace, catalog);
                throw;
            }
        } catch (const std::exception &) {
            feedback.setText("无法保存模型配置，请检查工作区写入权限。");
            return false;
        }
        if (previous && aiSessionSecretKey(*previous) != aiSessionSecretKey(entry)) {
            sessionSecrets.remove(aiSessionSecretKey(*previous));
            try { saveAiProfileSecrets(workspace, *previous, {}); } catch (const std::exception &) {}
        }
        sessionSecrets.insert(aiSessionSecretKey(entry), secrets);
        catalog = std::move(next);
        working.entries[loadedIndex] = entry;
        if (working.current.isEmpty()) working.current = entry.id;
        draftId.clear();
        stopProbe();
        editorDialog.done(QDialog::Accepted);
        refreshList(entry.id);
        listFeedback.setText("模型配置已保存。");
        return true;
    }

    void resetCredentialInputs() {
        const QSignalBlocker headerSignals(&headers);
        discoveryIdentity.clear();
        loadedKey.clear();
        hasLoadedHeaders = false;
        key.clear();
        headers.clear();
        key.setPlaceholderText("输入新接口的密钥");
    }

    bool validEntry(const AiProfile &entry) {
        if (entry.name.isEmpty() || (entry.provider == AiProviderKind::Api &&
            (entry.endpoint.isEmpty() || entry.model.isEmpty())) ||
            (entry.provider != AiProviderKind::Api && aiCliExecutable(aiCliKind(entry.provider), entry.executable).isEmpty())) {
            feedback.setText("请填写名称、接口与模型，或选择可运行的 AI CLI。");
            return false;
        }
        if (entry.contextTokens < 0 || entry.outputTokens < 0) {
            feedback.setText("请使用自动或接口默认，或输入范围内的 token 数。");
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

    void adjust() {
        const bool local = kind() != AiProviderKind::Api;
        editorTabs.setTabEnabled(1, !local);
        editorTabs.setTabEnabled(2, !local);
        QWidget *fields[]{&api, &endpoint, &key, &authentication};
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
            "HTTPS 地址和本机 HTTP 地址均可用。取消勾选时，凭据仅在本次运行中可用。");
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
        discoveredBudgets.clear();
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
        feedback.clear();
        const auto &entry = working.entries.at(index);
        name.setText(entry.name);
        endpoint.setText(entry.endpoint);
        model.clear();
        model.setEditText(entry.model);
        discoveredLevels.clear();
        discoveredBudgets.clear();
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
        discoveryIdentity = QUrl(entry.endpoint);
        key.clear();
        headers.clear();
        AiProfileSecrets saved;
        try {
            saved = loadAiProfileSecrets(workspace, entry);
        } catch (const std::exception &) {
            feedback.setText("已保存的模型凭据无法读取，请重新输入。");
        }
        const auto entrySecrets = sessionSecrets.value(loadedIdentity, saved);
        const bool savedCredentials = !saved.key.isEmpty() || !saved.headers.isEmpty();
        const bool sessionCredentials = !entrySecrets.key.isEmpty() || !entrySecrets.headers.isEmpty();
        remember.setChecked(savedCredentials || !sessionCredentials);
        loadedKey = entrySecrets.key;
        hasLoadedHeaders = !entrySecrets.headers.isEmpty();
        key.setPlaceholderText("可用 QUESAIL_AI_API_KEY");
        if (!loadedKey.isEmpty())
            key.setPlaceholderText(!saved.key.isEmpty() ? "已加密保存，留空保留密钥" : "本次运行可用，留空保留密钥");
        QStringList lines;
        for (auto it = entrySecrets.headers.cbegin(); it != entrySecrets.headers.cend(); ++it)
            lines.append(QString::fromLatin1(it.key()) + ": " + QString::fromUtf8(it.value()));
        headers.setPlainText(lines.join("\n"));
        loading = false;
        adjust();
    }

    AiProfile collect() const {
        auto result = working.entries.at(loadedIndex);
        const auto previousModel = result.model;
        const auto previousEndpoint = result.endpoint;
        result.name = name.text().trimmed();
        result.model = model.currentText().trimmed();
        result.provider = kind();
        result.providerPreset = QString::fromLatin1(presetIds[appliedPreset]);
        result.api = style();
        result.endpoint = aiCompletionEndpoint(endpoint.text(), style()).toString();
        result.executable = executable.text().trimmed();
        result.reasoning = kind() == AiProviderKind::Api && style() != AiApi::AnthropicMessages ? currentReasoning() : QString{};
        result.proxy = proxy.text().trimmed();
        result.rounds = rounds.value();
        result.maxRetries = retries.value();
        result.contextTokens = contextLimit.value();
        result.outputTokens = outputLimit.value();
        result.discoveredContextTokens = discoveredBudgets.value(result.model,
            previousModel == result.model && previousEndpoint == result.endpoint ? result.discoveredContextTokens : 0);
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

QIcon aiProfileProviderIcon(const AiProfile &profile) {
    return providerIcon(presetFor(profile));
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

void reloadAiModelsPage(QWidget *page) {
    static_cast<AiModelsPage *>(page)->reload();
}

void endAiModelsSession(QWidget *page) {
    static_cast<AiModelsPage *>(page)->reset();
}
