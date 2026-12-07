#include "main_window.hpp"
#include "components.hpp"
#include "connection_form.hpp"
#include "database_job.hpp"
#include "navigation_pane.hpp"
#include "quesail/nacos_commands.hpp"

#include <QFormLayout>
#include <QJsonDocument>
#include <QLabel>
#include <QVBoxLayout>

void MainWindow::openNacosEditor(const QString& id,const quesail::CatalogNode& node,const QString& operation,
                                const std::function<void()>& refreshed) {
    using namespace quesail;
    using namespace quesail::ui;
    auto profile=databaseToolProfile(id,node);
    if (!profile || profile->driver!=DatabaseKind::Nacos || profile->readOnly) return;
    profile->advanced.initialSql.clear();
    const bool namespaceEditor=operation.endsWith("Namespace");
    const bool create=operation.startsWith("create"),remove=operation.startsWith("delete");
    const auto title=QString(create ? "新建" : remove ? "删除" : "编辑")+(namespaceEditor ? "命名空间" : "配置");
    auto* dialog=new Dialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(title+" · Nacos");
    dialog->resize(650,remove ? 270 : namespaceEditor ? 300 : 520);
    auto* layout=new QVBoxLayout(dialog);
    layout->addWidget(connectionForm::iconHeading(namespaceEditor ? "folder" : "file-code",title,"nacosEditorHeading"));
    auto* form=new QFormLayout;
    layout->addLayout(form);
    auto* space=new TextInput(dialog);
    auto* group=new TextInput(dialog);
    auto* object=new TextInput(dialog);
    auto* name=new TextInput(dialog);
    auto* description=new TextInput(dialog);
    auto* type=new Select(dialog);
    auto* confirmation=new TextInput(dialog);
    auto* content=new MultiLineInput(dialog);
    space->setText(!node.database.isEmpty() ? node.database : !profile->database.isEmpty() ? profile->database :
                   !namespaceEditor ? QString("public") : QString{});
    group->setText(node.schema.isEmpty() ? QString("DEFAULT_GROUP") : node.schema);
    object->setText(create ? QString{} : node.object);
    for (auto* field : {space,group,object}) field->setReadOnly(!create);
    type->addItems({"text","json","xml","yaml","html","properties","toml"});
    type->setCurrentText("text");
    form->addRow("命名空间 ID",space);
    if (!namespaceEditor) {
        form->addRow("组",group);
        form->addRow("配置 ID",object);
    } else {
        group->hide();
        object->hide();
    }
    if (remove) {
        form->addRow("输入完整 ID 以确认",confirmation);
        confirmation->setPlaceholderText(namespaceEditor ? space->text() : object->text());
        name->hide();
        description->hide();
        type->hide();
        content->hide();
    } else {
        if (namespaceEditor) form->addRow("显示名称",name);
        else {
            name->hide();
            form->addRow("格式",type);
        }
        form->addRow("说明",description);
        confirmation->hide();
        if (namespaceEditor) content->hide();
        else {
            content->setPlaceholderText("配置内容");
            layout->addWidget(content,1);
        }
    }
    auto* status=new QLabel(dialog);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status);
    auto* buttons=new QHBoxLayout;
    layout->addLayout(buttons);
    auto* load=new Button("重新读取","nacosReload",QuickActionIcon::Refresh,dialog);
    auto* close=new Button("关闭","nacosClose",QuickActionIcon::Close,dialog);
    auto* apply=new Button(remove ? "删除" : "保存","nacosApply",
                           remove ? QuickActionIcon::Remove : QuickActionIcon::Save,dialog);
    buttons->addWidget(load);
    buttons->addStretch();
    buttons->addWidget(close);
    buttons->addWidget(apply);
    load->setVisible(!create);
    struct State {
        Cancellation active;
        bool loaded=false;
        bool complete=false;
        QString md5,id,modified;
        QString description;
    };
    const auto state=std::make_shared<State>();
    if (create && !namespaceEditor)
        status->setText("提交前会检查同名配置。并发创建时，Nacos 发布接口仍可能覆盖已有配置。");
    const auto refresh=[=] {
        const bool ready=!state->active && !state->complete;
        load->setEnabled(ready);
        content->setEnabled(ready && (create || state->loaded));
        type->setEnabled(ready && (create || state->loaded));
        description->setEnabled(ready && (create || state->loaded));
        name->setEnabled(ready && (create || state->loaded));
        confirmation->setEnabled(ready && state->loaded);
        apply->setEnabled(ready && (create || state->loaded) && !space->text().isEmpty() &&
            (namespaceEditor ? (remove || !name->text().trimmed().isEmpty()) :
             !object->text().isEmpty() && !group->text().isEmpty()) &&
            (!remove || confirmation->text()==(namespaceEditor ? space->text() : object->text())));
    };
    const auto submit=[=,this](bool reading) {
        if (state->active || state->complete) return;
        QJsonObject input{{"operation",reading ? QString(namespaceEditor ? "namespace" : "config") : operation},
                          {"namespaceId",space->text()}};
        if (!namespaceEditor) {
            input["groupName"]=group->text();
            input["dataId"]=object->text();
        }
        if (reading) {
            state->loaded=false;
            confirmation->clear();
        } else {
            if (remove) input["confirm"]=confirmation->text();
            if (namespaceEditor && !remove) {
                input["namespaceName"]=name->text();
                input["namespaceDesc"]=description->text();
            } else if (!namespaceEditor) {
                if (!create) {
                    input["expectedMd5"]=state->md5;
                    input["expectedId"]=state->id;
                    input["expectedModified"]=state->modified;
                }
                if (!remove) {
                    input["content"]=content->toPlainText();
                    input["type"]=type->currentText();
                    if (create || description->text()!=state->description) input["desc"]=description->text();
                }
            }
        }
        try { nacosRequest(*profile,input); }
        catch (const std::exception& error) { status->setText(QString::fromUtf8(error.what())); return; }
        const auto script=QString::fromUtf8(QJsonDocument(input).toJson(QJsonDocument::Compact));
        const auto cancel=state->active=cancellation();
        status->setText(reading ? "正在读取…" : "正在提交…");
        refresh();
        runDatabaseJob(dialog,[profile=*profile,script,cancel] {
            if (cancel->load()) return QueryResult{};
            auto db=connectDatabase(profile);
            return db->execute(script,{2,5*1024*1024,1024*1024},cancel);
        },[=,this](std::optional<QueryResult> result,const QString& error) {
            state->active.reset();
            if (result && result->executionUnknown) {
                state->loaded=false;
                state->complete=create;
                status->setText("服务未确认写入结果，请刷新目录核对。");
                navigation_->queueRefresh(id);
            } else if (!result || result->cancelled || !result->error.isEmpty()) {
                status->setText(!result ? error : result->cancelled ? "操作已停止。" : result->error);
            } else if (reading && !result->truncated && !result->cellTruncated && result->rows.size()==1) {
                const auto row=result->rows.first();
                if (namespaceEditor) {
                    name->setText(row.value(1).toString());
                    description->setText(row.value(2).toString());
                    state->loaded=!remove || (row.value(3).isValid() && row.value(3).toInt()==0);
                    status->setText(state->loaded ? "已读取当前命名空间。" : "仅可删除空命名空间。");
                } else {
                    state->md5=row.value(5).toString();
                    state->id=row.value(6).toString();
                    state->modified=row.value(7).toString();
                    state->loaded=!state->md5.isEmpty() && !state->id.isEmpty() && !state->modified.isEmpty();
                    const auto metadata=QJsonDocument::fromJson(row.value(8).toString().toUtf8()).object();
                    state->description=metadata.value("desc").toString();
                    description->setText(state->description);
                    auto format=row.value(4).toString();
                    if (format.isEmpty()) format="text";
                    if (type->findText(format)<0) type->addItem(format);
                    type->setCurrentText(format);
                    if (!remove) content->setPlainText(row.value(3).toString());
                    status->setText(!state->loaded ? "无法核对当前配置版本。" : remove ?
                        "删除前会核对配置版本。Nacos 删除接口没有原子版本条件。" :
                        "更新使用内容 MD5。如果目标在提交期间被删除，Nacos 可能重新创建配置。");
                }
            } else if (!reading && result->affectedRows==1) {
                navigation_->queueRefresh(id);
                if (refreshed) refreshed();
                dialog->accept();
                return;
            } else status->setText("响应不完整，请重新读取。");
            refresh();
        });
    };
    for (auto* field : {space,group,object,name,confirmation})
        connect(field,&QLineEdit::textChanged,dialog,refresh);
    connect(close,&QPushButton::clicked,dialog,&QDialog::reject);
    connect(load,&QPushButton::clicked,dialog,[=] { submit(true); });
    connect(apply,&QPushButton::clicked,dialog,[=] { submit(false); });
    connect(dialog,&QDialog::finished,dialog,[state] { if (state->active) state->active->store(true); });
    dialog->show();
    refresh();
    if (!create) submit(true);
}
