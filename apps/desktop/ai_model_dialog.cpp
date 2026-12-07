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

bool showAiModelDialog(QWidget *parent, const QString &workspace, AiProfileCatalog &catalog,
                       QHash<QString, AiProfileSecrets> &sessionSecrets) {
    Dialog dialog(parent);
    dialog.setWindowTitle("AI 模型设置");
    dialog.resize(595, 510);
    QFormLayout form(&dialog);
    Select choose;
    PushButton add("新建配置");
    PushButton remove("删除配置");
    auto *profiles = new QHBoxLayout;
    profiles->addWidget(&choose, 1);
    profiles->addWidget(&add);
    profiles->addWidget(&remove);
    form.addRow("模型配置", profiles);

    TextInput name, endpoint, key, executable, proxy;
    name.setMaxLength(80);
    endpoint.setObjectName("aiEndpoint");
    key.setObjectName("aiApiKey");
    key.setEchoMode(QLineEdit::Password);
    key.setPlaceholderText("可用 QUESAIL_AI_API_KEY");
    proxy.setPlaceholderText("例如 http://127.0.0.1:7890");
    executable.setPlaceholderText("留空自动查找");
    endpoint.setPlaceholderText("https://api.openai.com/v1");
    Select provider, api, model, reasoning;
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
    reasoning.addItem("模型默认", "");
    for (const auto &level : {QString("low"), QString("medium"), QString("high")})
        reasoning.addItem(level, level);
    MultiLineInput headers;
    headers.setPlaceholderText("X-Header: value");
    headers.setMaximumHeight(62);
    CheckBox remember("加密保存密钥和自定义请求头");
    NumberInput rounds;
    rounds.setRange(1, 16);
    PushButton discover("发现模型");
    auto *modelRow = new QHBoxLayout;
    modelRow->addWidget(&model, 1);
    modelRow->addWidget(&discover);
    auto *executableRow = new QHBoxLayout;
    PushButton chooseExecutable("选择文件");
    executableRow->addWidget(&executable, 1);
    executableRow->addWidget(&chooseExecutable);
    QLabel hint, feedback;
    hint.setTextFormat(Qt::PlainText);
    feedback.setTextFormat(Qt::PlainText);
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
    form.addRow(&hint);
    form.addRow(&feedback);
    FormButtons buttons(&dialog);
    PushButton probeButton("测试模型");
    probeButton.setObjectName("aiTestModel");
    buttons.addButton(&probeButton, QDialogButtonBox::ActionRole);
    form.addRow(&buttons);

    AiProfileCatalog working = catalog;
    QStringList removed;
    if (working.entries.isEmpty()) {
        AiProfile create;
        create.id = QUuid::createUuid().toString(QUuid::Id128);
        create.name = "默认";
        working.entries.append(create);
        working.current = create.id;
    }
    AiCompletion probe;
    AiLocalCli probeCli;
    QElapsedTimer elapsed;
    const auto style = [&] { return AiApi(api.currentData().toInt()); };
    const auto kind = [&] { return AiProviderKind(provider.currentData().toInt()); };
    const auto stopProbe = [&] { probe.cancel(); probeCli.cancel(); };
    auto adjust = [&] {
        const bool local = kind() != AiProviderKind::Api;
        QWidget *fields[]{&api, &endpoint, &key, &headers, &proxy, &reasoning};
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
    };
    QString loadedIdentity;
    QByteArray loadedKey;
    bool hasLoadedHeaders = false;
    bool loading = false;
    auto fill = [&](int index) {
        if (index < 0 || index >= working.entries.size())
            return;
        stopProbe();
        loading = true;
        feedback.clear();
        const auto &entry = working.entries.at(index);
        name.setText(entry.name);
        endpoint.setText(entry.endpoint);
        model.clear();
        model.setEditText(entry.model);
        executable.setText(entry.executable);
        proxy.setText(entry.proxy);
        provider.setCurrentIndex(provider.findData(int(entry.provider)));
        api.setCurrentIndex(api.findData(int(entry.api)));
        reasoning.setCurrentIndex(std::max(0, reasoning.findData(entry.reasoning)));
        rounds.setValue(entry.rounds);
        loadedIdentity = aiSessionSecretKey(entry);
        key.clear();
        headers.clear();
        AiProfileSecrets saved;
        try {
            saved = loadAiProfileSecrets(workspace, entry);
        } catch (const std::exception &) {
            feedback.setText("已保存的模型凭据无法读取，请重新输入。");
        }
        remember.setChecked(!saved.key.isEmpty() || !saved.headers.isEmpty());
        const auto entrySecrets = sessionSecrets.value(loadedIdentity, saved);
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
    };
    const auto populate = [&](const QString &id) {
        const QSignalBlocker block(&choose);
        choose.clear();
        for (const auto &item : std::as_const(working.entries))
            choose.addItem(item.name, item.id);
        choose.setCurrentIndex(std::max(0, choose.findData(id)));
        fill(choose.currentIndex());
    };
    populate(working.current);
    auto collect = [&] {
        auto result = working.entries.at(choose.currentIndex());
        result.name = name.text().trimmed();
        result.model = model.currentText().trimmed();
        result.provider = kind();
        result.api = style();
        result.endpoint = aiCompletionEndpoint(endpoint.text(), style()).toString();
        result.executable = executable.text().trimmed();
        result.reasoning = reasoning.currentData().toString();
        result.proxy = proxy.text().trimmed();
        result.rounds = rounds.value();
        return result;
    };
    auto secretsFor = [&](const AiProfile &entry, bool environment, AiProfileSecrets &result) {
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
    };
    QObject::connect(&choose, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, fill);
    QObject::connect(&provider, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [&](int) { adjust(); });
    QObject::connect(&api, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [&](int) {
        if (!loading && hasLoadedHeaders) {
            hasLoadedHeaders = false;
            headers.clear();
        }
        adjust();
    });
    QObject::connect(&endpoint, &QLineEdit::textEdited, &dialog, [&](const QString &) {
        if (!loading && (!loadedKey.isEmpty() || hasLoadedHeaders)) {
            loadedKey.clear();
            hasLoadedHeaders = false;
            key.clear();
            headers.clear();
            remember.setChecked(false);
            key.setPlaceholderText("输入新接口的密钥");
        }
    });
    QObject::connect(&add, &QPushButton::clicked, &dialog, [&] {
        if (working.entries.size() >= 40)
            return;
        AiProfile profile;
        profile.id = QUuid::createUuid().toString(QUuid::Id128);
        profile.name = "模型 " + QString::number(working.entries.size() + 1);
        working.entries.append(profile);
        populate(profile.id);
    });
    QObject::connect(&remove, &QPushButton::clicked, &dialog, [&] {
        removed.append(working.entries.at(choose.currentIndex()).id);
        working.entries.removeAt(choose.currentIndex());
        if (working.entries.isEmpty()) {
            AiProfile profile;
            profile.id = QUuid::createUuid().toString(QUuid::Id128);
            profile.name = "默认";
            working.entries.append(profile);
        }
        populate({});
        feedback.setText("保存后移除该模型配置。");
    });
    QObject::connect(&chooseExecutable, &QPushButton::clicked, &dialog, [&] {
        const auto path = QFileDialog::getOpenFileName(&dialog, "选择 AI CLI");
        if (!path.isEmpty())
            executable.setText(path);
    });
    QObject::connect(&probeButton, &QPushButton::clicked, &dialog, [&] {
        stopProbe();
        const auto entry = collect();
        elapsed.start();
        feedback.setText("正在测试…");
        if (entry.provider != AiProviderKind::Api) {
            probeCli.probe(aiCliKind(entry.provider), entry.executable);
            return;
        }
        AiProfileSecrets credentials;
        if (secretsFor(entry, true, credentials))
            probe.send(aiModelRequest(entry, credentials),
                       {QJsonObject{{"role", "user"}, {"content", "Reply with OK."}}});
    });
    QObject::connect(&discover, &QPushButton::clicked, &dialog, [&] {
        stopProbe();
        const auto entry = collect();
        AiProfileSecrets credentials;
        if (secretsFor(entry, true, credentials)) {
            feedback.setText("正在读取模型列表…");
            probe.discover(aiModelRequest(entry, credentials));
        }
    });
    QObject::connect(&probe, &AiCompletion::completed, &dialog, [&](const QString &) {
        feedback.setText(QString("模型 %1 回复成功 · %2 ms").arg(model.currentText()).arg(elapsed.elapsed()));
    });
    QObject::connect(&probe, &AiCompletion::modelsReady, &dialog, [&](const QStringList &models) {
        const auto typed = model.currentText();
        model.clear();
        model.addItems(models);
        if (!typed.isEmpty())
            model.setEditText(typed);
        feedback.setText(QString("发现 %1 个模型。").arg(models.size()));
    });
    QObject::connect(&probe, &AiCompletion::failed, &feedback, &QLabel::setText);
    QObject::connect(&probeCli, &AiLocalCli::failed, &feedback, &QLabel::setText);
    QObject::connect(&probeCli, &AiLocalCli::versionReady, &dialog, [&](const QString &version) {
        feedback.setText(QString("CLI 可启动 · %1").arg(version));
    });
    QObject::connect(&buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QObject::connect(&buttons, &QDialogButtonBox::accepted, &dialog, [&] {
        if (!removed.isEmpty() && working.entries.size() == 1 && name.text() == "默认" &&
            endpoint.text().isEmpty() && model.currentText().isEmpty() &&
            kind() == AiProviderKind::Api) {
            working.entries.clear();
            working.current.clear();
        } else {
            const auto entry = collect();
            if (entry.name.isEmpty() || (entry.provider == AiProviderKind::Api &&
                (entry.endpoint.isEmpty() || entry.model.isEmpty())) ||
                (entry.provider != AiProviderKind::Api && aiCliExecutable(aiCliKind(entry.provider), entry.executable).isEmpty())) {
                feedback.setText("请填写名称、接口与模型，或选择可运行的 AI CLI。");
                return;
            }
            const QUrl proxyUrl(entry.proxy, QUrl::StrictMode);
            if (!entry.proxy.isEmpty() && (!proxyUrl.isValid() || proxyUrl.host().isEmpty() ||
                    proxyUrl.port() <= 0 || !proxyUrl.userInfo().isEmpty() || proxyUrl.hasQuery() ||
                    !proxyUrl.path().isEmpty() ||
                    (proxyUrl.scheme() != "http" && proxyUrl.scheme() != "socks5"))) {
                feedback.setText("代理地址请使用 http://主机:端口 或 socks5://主机:端口。");
                return;
            }
            AiProfileSecrets secrets;
            if (!secretsFor(entry, false, secrets))
                return;
            try {
                if (entry.provider == AiProviderKind::Api) {
                    saveAiProfileSecrets(workspace, entry, remember.isChecked() ? secrets : AiProfileSecrets{});
                    sessionSecrets.insert(aiSessionSecretKey(entry), secrets);
                }
                working.entries[choose.currentIndex()] = entry;
                working.current = entry.id;
            } catch (const std::exception &) {
                feedback.setText("模型凭据无法写入本地加密存储。");
                return;
            }
        }
        try {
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
            dialog.accept();
        } catch (const std::exception &) {
            feedback.setText("无法保存模型配置，请检查工作区写入权限。");
        }
    });
    return dialog.exec() == QDialog::Accepted;
}
