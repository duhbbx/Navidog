#include "ai_model_dialog.hpp"
#include "components.hpp"
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFormLayout>
#include <QRegularExpression>
#include <QSignalBlocker>
#include <QUuid>

using namespace quesail;
using namespace quesail::ui;

QString aiSessionSecretKey(const AiProfile &profile) {
    return profile.id + QChar::Null + aiApiKey(profile.api) + QChar::Null + profile.endpoint;
}

namespace {
class AiModelsPage final : public QWidget {
public:
    AiModelsPage(const QString &path, QHash<QString, AiProfileSecrets> &secrets)
        : workspace(path), sessionSecrets(secrets), form(this) {
        setObjectName("aiModelPreferences");
        setProperty("preferenceTitle", "AI 模型配置");
        setProperty("preferenceDetail", "API 密钥、Claude、Codex、模型接口、重试");
        setFocusProxy(&choose);
        form.setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
        choose.setObjectName("aiModelProfiles");
        auto *profiles = new QHBoxLayout;
        profiles->addWidget(&choose, 1);
        profiles->addWidget(&add);
        profiles->addWidget(&remove);
        form.addRow("模型配置", profiles);

        name.setMaxLength(80);
        endpoint.setObjectName("aiEndpoint");
        key.setObjectName("aiApiKey");
        key.setEchoMode(QLineEdit::Password);
        key.setPlaceholderText("可用 QUESAIL_AI_API_KEY");
        proxy.setPlaceholderText("例如 http://127.0.0.1:7890");
        executable.setPlaceholderText("留空自动查找");
        endpoint.setPlaceholderText("https://api.openai.com/v1");
        provider.addItem("模型 API", int(AiProviderKind::Api));
        provider.addItem("本机 Codex CLI", int(AiProviderKind::Codex));
        provider.addItem("本机 Claude Code", int(AiProviderKind::ClaudeCode));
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
        form.addRow("来源", &provider);
        form.addRow("API 类型", &api);
        form.addRow("接口地址", &endpoint);
        form.addRow("可执行文件", executableRow);
        form.addRow("模型名称", modelRow);
        form.addRow("API 密钥", &key);
        form.addRow(&remember);
        form.addRow("自定义请求头", &headers);
        form.addRow("网络代理", &proxy);
        form.addRow("推理强度", &reasoning);
        form.addRow("Agent 工具轮数", &rounds);
        form.addRow("模型 API 重试次数", &retries);
        form.addRow(&hint);
        form.addRow(&feedback);
        probeButton.setObjectName("aiTestModel");
        form.addRow(&probeButton);

        try { catalog = loadAiProfiles(workspace); } catch (const std::exception &) {
            feedback.setText("无法读取模型配置。");
            setEnabled(false);
        }
        working = catalog;
        if (working.entries.isEmpty()) {
            AiProfile create;
            create.id = QUuid::createUuid().toString(QUuid::Id128);
            create.name = "默认";
            working.entries.append(create);
            working.current = create.id;
        }
        QObject::connect(&choose, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int index) {
            if (!stageFields()) {
                const QSignalBlocker block(&choose);
                choose.setCurrentIndex(loadedIndex);
                return;
            }
            working.current = choose.itemData(index).toString();
            modified = true;
            fill(index);
        });
        QObject::connect(&provider, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) { adjust(); });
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
            if (!loading && (!loadedKey.isEmpty() || hasLoadedHeaders)) {
                loadedKey.clear();
                hasLoadedHeaders = false;
                key.clear();
                headers.clear();
                remember.setChecked(false);
                key.setPlaceholderText("输入新接口的密钥");
            }
        });
        QObject::connect(&add, &QPushButton::clicked, this, [this] {
            if (working.entries.size() >= 40 || !stageFields())
                return;
            AiProfile profile;
            profile.id = QUuid::createUuid().toString(QUuid::Id128);
            profile.name = "模型 " + QString::number(working.entries.size() + 1);
            working.entries.append(profile);
            modified = true;
            populate(profile.id);
        });
        QObject::connect(&remove, &QPushButton::clicked, this, [this] {
            const auto id = working.entries.at(choose.currentIndex()).id;
            removed.append(id);
            changedCredentials.remove(id);
            working.entries.removeAt(choose.currentIndex());
            modified = true;
            if (working.entries.isEmpty()) {
                AiProfile profile;
                profile.id = QUuid::createUuid().toString(QUuid::Id128);
                profile.name = "默认";
                working.entries.append(profile);
            }
            populate({});
            feedback.setText("保存后移除该模型配置。");
        });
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
                modified = true;
                fieldsChanged = true;
            }
        };
        for (auto *input : {&name, &endpoint, &key, &executable, &proxy})
            QObject::connect(input, &QLineEdit::textChanged, this, markChanged);
        for (auto *input : {&provider, &api, &model, &reasoning})
            QObject::connect(input, &QComboBox::currentTextChanged, this, markChanged);
        QObject::connect(&model, &QComboBox::currentTextChanged, this, [this] {
            if (!loading)
                updateReasoning();
        });
        QObject::connect(&headers, &QPlainTextEdit::textChanged, this, markChanged);
        QObject::connect(&remember, &QCheckBox::toggled, this, markChanged);
        QObject::connect(&rounds, qOverload<int>(&QSpinBox::valueChanged), this, markChanged);
        QObject::connect(&retries, qOverload<int>(&QSpinBox::valueChanged), this, markChanged);
        populate(working.current);
    }

    bool save() {
        if (!modified || !isEnabled())
            return true;
        stopProbe();
        if (!removed.isEmpty() && working.entries.size() == 1 && name.text() == "默认" &&
            endpoint.text().isEmpty() && model.currentText().isEmpty() &&
            kind() == AiProviderKind::Api) {
            working.entries.clear();
            working.current.clear();
        } else {
            if (!stageFields())
                return false;
            for (const auto &entry : std::as_const(working.entries)) {
                const bool existed = std::any_of(catalog.entries.cbegin(), catalog.entries.cend(),
                    [&entry](const auto &stored) { return stored.id == entry.id; });
                if (!existed && !validEntry(entry)) {
                    populate(entry.id);
                    validEntry(entry);
                    return false;
                }
            }
        }
        try {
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
            return true;
        } catch (const std::exception &) {
            feedback.setText("无法保存模型配置，请检查工作区写入权限。");
        }

        return false;
    }

private:
    AiApi style() const { return AiApi(api.currentData().toInt()); }
    AiProviderKind kind() const { return AiProviderKind(provider.currentData().toInt()); }
    void stopProbe() { probe.cancel(); probeCli.cancel(); }

    QString workspace;
    QHash<QString, AiProfileSecrets> &sessionSecrets;
    QFormLayout form;
    QHBoxLayout *executableRow = nullptr;
    Select choose, provider, api, model, reasoning;
    PushButton add{"新建配置"}, remove{"删除配置"}, discover{"发现模型"}, chooseExecutable{"选择文件"}, probeButton{"测试模型"};
    TextInput name, endpoint, key, executable, proxy;
    MultiLineInput headers;
    CheckBox remember{"加密保存密钥和自定义请求头"};
    NumberInput rounds, retries;
    QLabel hint, feedback;
    AiProfileCatalog catalog, working;
    QStringList removed;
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
        choose.setItemText(loadedIndex, entry.name);
        fieldsChanged = false;
        return true;
    }

    void adjust() {
        const bool local = kind() != AiProviderKind::Api;
        QWidget *fields[]{&api, &endpoint, &key, &headers, &proxy, &reasoning, &retries};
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
        provider.setCurrentIndex(provider.findData(int(entry.provider)));
        api.setCurrentIndex(api.findData(int(entry.api)));
        reasoning.setEditText(entry.reasoning);
        updateReasoning();
        rounds.setValue(entry.rounds);
        retries.setValue(entry.maxRetries);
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
        if (!loadedKey.isEmpty())
            key.setPlaceholderText("留空使用当前配置的密钥");
        QStringList lines;
        for (auto it = entrySecrets.headers.cbegin(); it != entrySecrets.headers.cend(); ++it)
            lines.append(QString::fromLatin1(it.key()) + ": " + QString::fromUtf8(it.value()));
        headers.setPlainText(lines.join("\n"));
        loading = false;
        adjust();
    }

    void populate(const QString &id) {
        const QSignalBlocker block(&choose);
        choose.clear();
        for (const auto &item : std::as_const(working.entries))
            choose.addItem(item.name, item.id);
        choose.setCurrentIndex(std::max(0, choose.findData(id)));
        working.current = choose.currentData().toString();
        fill(choose.currentIndex());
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
        return result;
    }

    bool secretsFor(const AiProfile &entry, bool environment, AiProfileSecrets &result) {
        if (!key.text().trimmed().isEmpty())
            result.key = key.text().trimmed().toUtf8();
        else if (loadedIdentity == aiSessionSecretKey(entry))
            result.key = loadedKey;
        if (result.key.isEmpty() && environment)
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

QWidget *createAiModelsPage(const QString &workspace, QHash<QString, AiProfileSecrets> &secrets,
                            std::function<bool()> &save) {
    auto *page = new AiModelsPage(workspace, secrets);
    save = [page] { return page->save(); };
    return page;
}
