#include "components.hpp"
#include "connection_form.hpp"
#include "database_job.hpp"
#include "main_window.hpp"
#include "navigation_pane.hpp"
#include "quesail/zookeeper_commands.hpp"

#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QVBoxLayout>

void MainWindow::openZooKeeperEditor(const QString &id, const quesail::CatalogNode &node, const QString &operation,
                                     const std::function<void()> &refreshed) {
    using namespace quesail;
    using namespace quesail::ui;
    auto profile = databaseToolProfile(id, node);
    if (!profile || profile->driver != DatabaseKind::ZooKeeper || profile->readOnly)
        return;
    profile->advanced.initialSql.clear();
    const bool create = operation == "create", remove = operation == "delete", aclEdit = operation == "setAcl";
    const bool confirm = remove || aclEdit;
    const auto title = QString(create ? "新建节点" : remove ? "删除空节点" : aclEdit ? "编辑节点 ACL" : "编辑节点数据");
    auto *dialog = new Dialog(this);
    dialog->setObjectName("zookeeperNodeEditor");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(title + " · ZooKeeper");
    dialog->resize(600, remove ? 275 : 480);
    auto *layout = new QVBoxLayout(dialog);
    layout->addWidget(connectionForm::iconHeading("settings-2", title, "zookeeperEditorHeading"));
    auto *form = new QFormLayout;
    layout->addLayout(form);
    auto *path = new TextInput(dialog);
    path->setObjectName("zookeeperEditorPath");
    const auto base = node.object.isEmpty() ? profile->database : node.object;
    path->setText(create ? (base.isEmpty() || base == "/" ? QString("/") : base + '/') : node.object);
    path->setReadOnly(!create);
    form->addRow("节点路径", path);
    auto *version = new QLabel(dialog);
    if (!create)
        form->addRow(aclEdit ? "ACL 版本" : "数据版本", version);
    else
        version->hide();
    auto *mode = new Select(dialog);
    mode->addItem("持久节点", "persistent");
    mode->addItem("持久顺序节点", "persistentSequential");
    if (create)
        form->addRow("节点模式", mode);
    else
        mode->hide();
    auto *confirmation = new TextInput(dialog);
    if (confirm) {
        confirmation->setPlaceholderText(node.object);
        form->addRow("输入完整路径以确认", confirmation);
    } else
        confirmation->hide();
    auto *content = new MultiLineInput(dialog);
    content->setObjectName("zookeeperEditorContent");
    auto *encoding = new Select(dialog);
    encoding->addItem("文本", "data");
    encoding->addItem("Base64", "data_b64");
    encoding->addItem("NULL", "null");
    auto *acl = new MultiLineInput(dialog);
    acl->setObjectName("zookeeperEditorAcl");
    acl->setPlaceholderText("[{\"scheme\":\"world\",\"id\":\"anyone\",\"permissions\":31}]");
    if (create) {
        acl->setFixedHeight(74);
        form->addRow("ACL", acl);
        acl->setToolTip(profile->user.isEmpty() ? "留空允许任何人读写。" : "留空仅授予当前认证身份。");
    } else if (!aclEdit)
        acl->hide();
    if (aclEdit) {
        encoding->hide();
        content->hide();
        layout->addWidget(acl, 1);
    } else if (remove) {
        encoding->hide();
        content->hide();
        layout->addStretch();
    } else {
        form->addRow("数据编码", encoding);
        layout->addWidget(content, 1);
    }
    auto *status = new QLabel(dialog);
    status->setTextFormat(Qt::PlainText);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    status->setWordWrap(true);
    layout->addWidget(status);
    auto *row = new QHBoxLayout;
    layout->addLayout(row);
    auto *load = new Button("重新读取", "zookeeperEditorLoad", QuickActionIcon::Refresh, dialog);
    auto *stop = new Button("关闭", "zookeeperEditorClose", QuickActionIcon::Close, dialog);
    auto *save = new Button(remove ? "删除" : "保存", "zookeeperEditorApply",
                            remove ? QuickActionIcon::Remove : QuickActionIcon::Save, dialog);
    row->addWidget(load);
    row->addStretch();
    row->addWidget(stop);
    row->addWidget(save);
    load->setVisible(!create);
    struct State {
        Cancellation active;
        int version = -1;
        int childCount = 0;
        QString creation;
    };
    const auto state = std::make_shared<State>();
    const auto setContent = [=](const QVariant &value) {
        if (!value.isValid() || value.isNull()) {
            encoding->setCurrentIndex(2);
            content->clear();
            return;
        }
        const auto data = value.toByteArray();
        const auto text = QString::fromUtf8(data);
        const bool binary = text.toUtf8() != data || data.contains('\0') || data.contains('\r') ||
                            text.contains(QChar(0x2028)) || text.contains(QChar(0x2029));
        encoding->setCurrentIndex(binary ? 1 : 0);
        content->setPlainText(binary ? QString::fromLatin1(data.toBase64()) : text);
    };
    if (!create && !aclEdit && node.tableProperties.contains("zooDataVersion")) {
        state->version = node.tableProperties.value("zooDataVersion").toInt();
        state->childCount = node.tableProperties.value("zooChildCount").toInt();
        state->creation = node.tableProperties.value("zooCreationZxid").toString();
        if (!remove)
            setContent(node.tableProperties.value("zooData"));
    }
    const auto refresh = [=] {
        const bool idle = !state->active;
        const bool loaded = create || state->version >= 0;
        path->setEnabled(idle);
        mode->setEnabled(idle);
        encoding->setEnabled(idle && loaded);
        content->setReadOnly(!idle || !loaded || encoding->currentData() == "null");
        acl->setReadOnly(!idle || !loaded);
        confirmation->setEnabled(idle && loaded);
        load->setEnabled(idle);
        stop->setText(idle ? "关闭" : "停止");
        version->setText(state->version >= 0 ? QString::number(state->version) : QString{});
        save->setEnabled(idle && loaded && !path->text().isEmpty() &&
                         (!confirm || confirmation->text() == path->text()) && (!remove || state->childCount == 0));
    };
    const auto submit = [=, this](bool reading) {
        if (state->active)
            return;
        const auto readOperation = remove ? "stat" : aclEdit ? "acl" : "get";
        QJsonObject input{{"operation", reading ? QString(readOperation) : operation}, {"path", path->text()}};
        if (!reading) {
            if (!create)
                input["version"] = state->version;
            if (!state->creation.isEmpty())
                input["creation_zxid"] = state->creation;
            if (confirm)
                input["confirm"] = confirmation->text();
            if (create)
                input["mode"] = mode->currentData().toString();
            if (create || operation == "set") {
                const auto field = encoding->currentData().toString();
                if (field == "null")
                    input["data"] = QJsonValue(QJsonValue::Null);
                else
                    input[field] = content->toPlainText();
            }
            if (aclEdit || (create && !acl->toPlainText().trimmed().isEmpty())) {
                const auto parsed = QJsonDocument::fromJson(acl->toPlainText().toUtf8());
                if (!parsed.isArray()) {
                    status->setText("ACL 需要 JSON 数组。");
                    return;
                }
                input["acl"] = parsed.array();
            }
        }
        const auto command = QString::fromUtf8(QJsonDocument(input).toJson(QJsonDocument::Compact));
        try {
            parseZooKeeperCommand(*profile, command);
        } catch (const std::exception &error) {
            status->setText(QString::fromUtf8(error.what()));
            return;
        }
        if (reading) {
            state->version = -1;
            confirmation->clear();
        }
        const auto token = state->active = cancellation();
        status->setText(reading ? "正在读取节点…" : "正在提交…");
        refresh();
        runDatabaseJob(
            dialog,
            [profile = *profile, command, token] {
                if (token->load())
                    return QueryResult{};
                auto service = connectDatabase(profile);
                return service->execute(command, {65, 4 * 1024 * 1024, 1024 * 1024}, token);
            },
            [=, this](std::optional<QueryResult> result, const QString &error) {
                state->active.reset();
                if (result && result->executionUnknown) {
                    state->version = -1;
                    status->setText("服务未确认写入结果，请重新读取节点。");
                    navigation_->queueRefresh(id);
                } else if (token->load()) {
                    status->setText("操作已停止。");
                } else if (!result || !result->error.isEmpty()) {
                    if (!reading)
                        state->version = -1;
                    status->setText(result ? result->error : error);
                } else if (!reading && result->affectedRows == 1) {
                    navigation_->queueRefresh(id);
                    if (refreshed)
                        refreshed();
                    status_->setText(title + " · " + result->rows.value(0).value(0).toString());
                    dialog->accept();
                    return;
                } else if (reading && !result->rows.isEmpty() && !result->truncated && !result->cellTruncated) {
                    const auto &first = result->rows.front();
                    state->version = first.value(aclEdit ? 3 : remove ? 1 : 2).toInt();
                    state->childCount = remove ? first.value(2).toInt() : 0;
                    state->creation = first.value(aclEdit ? 4 : remove ? 5 : 4).toString();
                    if (aclEdit) {
                        QJsonArray entries;
                        for (const auto &entry : result->rows)
                            entries.append(QJsonObject{{"scheme", entry.value(0).toString()},
                                                       {"id", entry.value(1).toString()},
                                                       {"permissions", entry.value(2).toInt()}});
                        acl->setPlainText(QString::fromUtf8(QJsonDocument(entries).toJson(QJsonDocument::Indented)));
                    } else if (!remove)
                        setContent(first.value(1));
                    status->setText(remove && state->childCount > 0 ? "节点有子项，请先处理子节点。"
                                                                    : "已读取当前版本。");
                } else
                    status->setText("读取结果不完整，请刷新后再试。");
                refresh();
            });
    };
    connect(path, &QLineEdit::textChanged, dialog, refresh);
    connect(confirmation, &QLineEdit::textChanged, dialog, refresh);
    connect(encoding, QOverload<int>::of(&QComboBox::currentIndexChanged), dialog, [=] { refresh(); });
    connect(load, &QToolButton::clicked, dialog, [=] { submit(true); });
    connect(save, &QToolButton::clicked, dialog, [=] {
        if (save->isEnabled())
            submit(false);
    });
    connect(stop, &QToolButton::clicked, dialog, [=] {
        if (state->active)
            state->active->store(true);
        else
            dialog->close();
    });
    connect(dialog, &QDialog::finished, dialog, [=] {
        if (state->active)
            state->active->store(true);
    });
    refresh();
    dialog->show();
    if (!create && state->version < 0)
        submit(true);
}
