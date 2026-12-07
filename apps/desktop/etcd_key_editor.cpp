#include "main_window.hpp"
#include "components.hpp"
#include "connection_form.hpp"
#include "database_job.hpp"
#include "navigation_pane.hpp"
#include "navidog/etcd_commands.hpp"

#include <QFormLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QVBoxLayout>

void MainWindow::openEtcdKeyEditor(const QString& id, const navidog::CatalogNode& node,
                                 const QString& change, const std::function<void()>& refreshed) {
    using namespace navidog;
    using namespace navidog::ui;
    auto profile=databaseToolProfile(id,node);
    if (!profile || !isEtcd(profile->driver) || profile->readOnly) return;
    profile->advanced.initialSql.clear();
    const bool legacy=profile->driver==DatabaseKind::EtcdV2;
    const bool directory=change=="createDirectory" || change=="deleteDirectory";
    const bool create=change=="create" || change=="createDirectory";
    const bool remove=change=="delete" || change=="deleteDirectory";
    const bool needsRevision=!create && !directory;
    const auto title=QString(directory ? (create ? "新增目录" : "删除空目录") :
                            create ? "新增键" : remove ? "删除键" : "编辑键");
    auto* dialog=new Dialog(this);
    dialog->setObjectName("etcdKeyEditor");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(title+" · etcd");
    dialog->resize(560,remove ? 270 : 420);
    auto* layout=new QVBoxLayout(dialog);
    layout->addWidget(connectionForm::iconHeading("key-round",title,"etcdKeyTitle"));
    auto* form=new QFormLayout();
    layout->addLayout(form);
    auto* key=new TextInput(dialog);
    key->setObjectName("etcdKeyName");
    key->setReadOnly(!create);
    auto prefix=node.schema.isEmpty() ? profile->database : node.schema;
    if (legacy && (prefix.isEmpty() || !prefix.endsWith('/'))) prefix+='/';
    key->setText(create ? prefix : node.name);
    form->addRow(directory ? "目录" : "键",key);
    auto* keyBase64=new CheckBox("键使用 Base64",dialog);
    auto* confirmation=new TextInput(dialog);
    confirmation->setPlaceholderText(node.name);
    auto* value=new MultiLineInput(dialog);
    value->setObjectName("etcdKeyValue");
    auto* valueBase64=new CheckBox("值使用 Base64",dialog);
    auto* lifetime=new TextInput(dialog);
    if (legacy) lifetime->setPlaceholderText("留空为永久；输入秒数可设置过期时间");
    else lifetime->setPlaceholderText(create ? "留空即不绑定租约" : "留空保留租约，输入 0 解除");
    auto* revision=new QLabel(dialog);
    if (create && !legacy) form->addRow(keyBase64);
    else keyBase64->hide();
    if (needsRevision) form->addRow(legacy ? "修改索引" : "修改 Revision",revision);
    else revision->hide();
    if (remove) {
        form->addRow("输入完整路径以确认",confirmation);
        value->hide();
        valueBase64->hide();
        lifetime->hide();
        layout->addStretch();
    } else {
        confirmation->hide();
        form->addRow(legacy ? "TTL（秒）" : "租约 ID",lifetime);
        if (!legacy) layout->addWidget(valueBase64);
        else valueBase64->hide();
        if (directory) {
            value->hide();
            layout->addStretch();
        } else layout->addWidget(value,1);
    }
    auto* status=new QLabel(dialog);
    status->setWordWrap(true);
    status->setTextFormat(Qt::PlainText);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status);
    auto* actions=new QHBoxLayout;
    layout->addLayout(actions);
    auto* load=new Button("重新读取","etcdLoadKey",QuickActionIcon::Refresh,dialog);
    auto* close=new Button("关闭","etcdCloseEditor",QuickActionIcon::Close,dialog);
    auto* apply=new Button(remove ? "删除" : "保存","etcdSaveKey",
                           remove ? QuickActionIcon::Remove : QuickActionIcon::Save,dialog);
    actions->addWidget(load);
    actions->addStretch();
    actions->addWidget(close);
    actions->addWidget(apply);
    load->setVisible(needsRevision);
    struct State {
        Cancellation active;
        QString revision;
    };
    const auto state=std::make_shared<State>();
    const auto loadValue=[=](const QVariant& column) {
        const auto raw=column.toByteArray();
        const auto text=column.toString();
        const bool binary=column.userType()==QMetaType::QByteArray || raw.contains('\r') ||
            text.contains(QChar(0x2028)) || text.contains(QChar(0x2029));
        valueBase64->setChecked(binary && !legacy);
        value->setPlainText(binary && !legacy ? QString::fromLatin1(raw.toBase64()) : text);
    };
    if (needsRevision && node.tableProperties.contains("etcdRevision")) {
        state->revision=node.tableProperties.value("etcdRevision").toString();
        if (!remove) loadValue(node.tableProperties.value("etcdValue"));
        if (legacy) {
            const auto ttl=node.tableProperties.value("etcdTtl").toString();
            lifetime->setText(ttl);
            if (!ttl.isEmpty() && !remove) status->setText("保存时按填写的 TTL 重新计时。");
        }
    }
    const auto refresh=[=] {
        const bool idle=!state->active;
        key->setEnabled(idle);
        keyBase64->setEnabled(idle);
        const bool loaded=!needsRevision || !state->revision.isEmpty();
        value->setReadOnly(!idle || !loaded);
        valueBase64->setEnabled(idle && loaded);
        lifetime->setEnabled(idle && loaded);
        confirmation->setEnabled(idle && loaded);
        revision->setText(state->revision);
        close->setText(idle ? "关闭" : "停止");
        load->setEnabled(idle);
        apply->setEnabled(idle && !key->text().isEmpty() && loaded &&
                          (!remove || confirmation->text()==node.name));
    };
    const auto submit=[=,this](bool reading) {
        if (state->active) return;
        QJsonObject command;
        if (create) command[keyBase64->isChecked() ? "key_b64" : "key"]=key->text();
        else if (!node.key.isEmpty()) command["key_b64"]=node.key;
        else command["key"]=node.object;
        command["operation"]=reading ? (remove ? "getRevision" : "get") : change;
        if (!reading) {
            if (needsRevision) command["expected_revision"]=state->revision;
            if (remove) command["confirm"]=confirmation->text();
            else {
                if (!directory) command[valueBase64->isChecked() ? "value_b64" : "value"]=value->toPlainText();
                if (!lifetime->text().trimmed().isEmpty())
                    command[legacy ? "ttl" : "lease"]=lifetime->text().trimmed();
            }
            try {
                if (legacy) etcdV2Mutation(*profile,command);
                else etcdV3Mutation(*profile,command);
            }
            catch (const std::exception& error) { status->setText(QString::fromUtf8(error.what())); return; }
        } else {
            state->revision.clear();
            confirmation->clear();
        }
        const auto token=state->active=cancellation();
        status->setText(reading ? "正在读取键…" : "正在提交…");
        refresh();
        runDatabaseJob(dialog,[profile=*profile,command,token] {
            if (token->load()) return QueryResult{};
            auto db=connectDatabase(profile);
            return db->execute(QString::fromUtf8(QJsonDocument(command).toJson(QJsonDocument::Compact)),
                               {2,3*1024*1024,1024*1024},token);
        },[=,this](std::optional<QueryResult> result,const QString& error) {
            state->active.reset();
            if (result && result->executionUnknown) {
                state->revision.clear();
                status->setText("服务未确认写入结果，请重新读取键后再试。");
                navigation_->queueRefresh(id);
            } else if (token->load()) {
                status->setText("操作已停止。");
            } else if (!result || !result->error.isEmpty()) {
                if (!reading) state->revision.clear();
                status->setText(result ? result->error : error);
            } else if (reading && !result->truncated && !result->cellTruncated && result->rows.size()==1) {
                const auto& row=result->rows.front();
                if (legacy && row.value(2).toBool()) status->setText("此路径当前是目录。");
                else {
                    state->revision=row.value(legacy ? 3 : 2).toString();
                    if (!remove) loadValue(row.value(1));
                    if (legacy && !remove) {
                        const auto ttl=row.value(6).toLongLong();
                        lifetime->setText(ttl>0 ? QString::number(ttl) : QString{});
                        status->setText(ttl>0 ? "已读取当前版本。保存时按填写的 TTL 重新计时。" : "已读取当前版本。");
                    } else status->setText("已读取当前版本。");
                }
            } else if (!reading && result->affectedRows==1) {
                navigation_->queueRefresh(id);
                if (refreshed) refreshed();
                dialog->accept();
                return;
            } else {
                status->setText(result->cellTruncated || result->truncated ? "键值超出编辑器读取上限。" : "键不存在。");
            }
            refresh();
        });
    };
    connect(load,&QToolButton::clicked,dialog,[=] { submit(true); });
    connect(apply,&QToolButton::clicked,dialog,[=] { if (apply->isEnabled()) submit(false); });
    connect(close,&QToolButton::clicked,dialog,[=] {
        if (state->active) state->active->store(true);
        else dialog->close();
    });
    connect(key,&QLineEdit::textChanged,dialog,refresh);
    connect(confirmation,&QLineEdit::textChanged,dialog,refresh);
    connect(dialog,&QDialog::finished,dialog,[=] { if (state->active) state->active->store(true); });
    refresh();
    dialog->show();
    if (needsRevision && state->revision.isEmpty()) submit(true);
}
