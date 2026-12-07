#include "main_window.hpp"
#include "components.hpp"
#include "connection_form.hpp"
#include "quesail/http_documents.hpp"

#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QUuid>
#include <QVBoxLayout>

void MainWindow::openDocumentEditor(const QString& connectionId,const quesail::CatalogNode& node,const QString& operation) {
    auto profile=databaseToolProfile(connectionId,node);
    if (!profile || !quesail::supportsHttpDocumentEditor(profile->driver,node.kind)) return;
    const bool create=operation=="createDocument", view=operation=="readDocument", erase=operation=="deleteDocument";
    if (profile->readOnly && !view) return;
    profile->advanced.initialSql.clear();
    const auto scope=quesail::httpDocumentScope(profile->driver,node);
    const bool partitioned=profile->driver==quesail::DatabaseKind::CosmosDb;
    const QString title=view?"读取文档":create?"新增文档":erase?"删除文档":"编辑文档";
    using namespace quesail::ui;
    auto* dialog=new Dialog(this);
    dialog->setObjectName("documentEditor");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(title+" · "+node.object);
    dialog->resize(640,520);
    auto* layout=new QVBoxLayout(dialog);
    layout->addWidget(connectionForm::iconHeading("file-json",title,"documentEditorTitle"));
    auto* form=new QFormLayout;
    layout->addLayout(form);
    auto* context=new QLabel(node.object,dialog);
    context->setTextFormat(Qt::PlainText);
    form->addRow("集合",context);
    auto* id=new TextInput(dialog);
    id->setObjectName("documentId");
    form->addRow("文档 ID",id);
    auto* partition=new TextInput(dialog);
    partition->setObjectName("documentPartitionKey");
    partition->setPlaceholderText(R"(["分区键值"])");
    if (partitioned) form->addRow("分区键",partition);
    else partition->hide();
    auto* confirmation=new TextInput(dialog);
    confirmation->setPlaceholderText("输入完整文档 ID");
    if (erase) form->addRow("确认删除",confirmation);
    else confirmation->hide();
    auto* content=new MultiLineInput(dialog);
    content->setObjectName("documentJson");
    content->setPlaceholderText(profile->driver==quesail::DatabaseKind::Firestore ?
        R"({"name": {"stringValue": "示例"}})" : "{}");
    if (create) content->setPlainText("{}");
    content->setReadOnly(view || erase || !create);
    layout->addWidget(content,1);
    auto* status=new QLabel(dialog);
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status);
    auto* actions=new QHBoxLayout;
    layout->addLayout(actions);
    auto* read=new Button("读取","documentRead",QuickActionIcon::Search,dialog);
    auto* save=new Button(erase?"删除":"保存","documentSave",erase?QuickActionIcon::Remove:QuickActionIcon::Save,dialog);
    auto* close=new Button("关闭","documentClose",QuickActionIcon::Close,dialog);
    actions->addWidget(read);
    actions->addStretch();
    actions->addWidget(close);
    actions->addWidget(save);
    read->setVisible(!create);
    save->setVisible(!view);
    struct State { QString session, operation, revision; };
    auto state=std::make_shared<State>();
    const auto refresh=[=] {
        const bool idle=state->session.isEmpty(), loaded=!state->revision.isEmpty();
        id->setEnabled(idle);
        partition->setEnabled(idle);
        confirmation->setEnabled(idle);
        content->setReadOnly(!idle || erase || view || (!create && !loaded));
        close->setText(idle?"关闭":"停止");
        read->setEnabled(idle && !id->text().isEmpty());
        save->setEnabled(idle && !id->text().isEmpty() && (create || loaded) &&
            (!erase || confirmation->text()==id->text()));
    };
    const auto submit=[=,this](const QString& action) {
        if (!state->session.isEmpty()) return;
        try {
            QJsonObject request=scope;
            request["id"]=id->text();
            request["operation"]=action;
            if (partitioned) {
                const auto key=QJsonDocument::fromJson(partition->text().toUtf8());
                if (!key.isArray()) throw std::runtime_error("请输入分区键 JSON 数组。");
                request["partitionKey"]=key.array();
            }
            if (action!="readDocument") {
                if (!create) request["revision"]=state->revision;
                if (!erase) {
                    const auto document=QJsonDocument::fromJson(content->toPlainText().toUtf8());
                    if (!document.isObject()) throw std::runtime_error("请输入有效的 JSON 对象。");
                    request["document"]=document.object();
                }
            }
            state->session=QUuid::createUuid().toString(QUuid::Id128);
            state->operation=action;
            quesail::QueryExecutionOptions options;
            options.sessionId=state->session;
            if (service_.run(*profile,QString::fromUtf8(QJsonDocument(request).toJson(QJsonDocument::Compact)),
                {2,4*1024*1024,2*1024*1024},options)) status->setText("正在等待服务响应…");
            else {
                state->session.clear();
                status->setText("当前有任务正在运行，请稍后重试。");
            }
        } catch (const std::exception& error) { status->setText(QString::fromUtf8(error.what())); }
        refresh();
    };
    const auto invalidate=[=] {
        state->revision.clear();
        confirmation->clear();
        if (!create) content->clear();
        refresh();
    };
    connect(id,&QLineEdit::textChanged,dialog,invalidate);
    connect(partition,&QLineEdit::textChanged,dialog,invalidate);
    connect(confirmation,&QLineEdit::textChanged,dialog,refresh);
    connect(read,&QPushButton::clicked,dialog,[=] { state->revision.clear();submit("readDocument"); });
    connect(save,&QPushButton::clicked,dialog,[=] { if (save->isEnabled()) submit(operation); });
    connect(close,&QPushButton::clicked,dialog,[=,this] {
        if (state->session.isEmpty()) dialog->close();
        else service_.cancelQuery(profile->id,profile->database,state->session);
    });
    connect(dialog,&QDialog::finished,this,[=,this] {
        if (state->session.isEmpty()) return;
        service_.cancelQuery(profile->id,profile->database,state->session);
        service_.disconnectSession(profile->id,profile->database,state->session);
    });
    connect(&service_,&quesail::QueryService::completed,dialog,[=,this](const quesail::QueryOutcome& outcome) {
        if (state->session.isEmpty() || outcome.sessionId!=state->session) return;
        service_.disconnectSession(profile->id,profile->database,state->session);
        state->session.clear();
        const auto& result=outcome.result;
        if (result.cancelled || !result.error.isEmpty() || result.truncated || result.cellTruncated) {
            state->revision.clear();
            status->setText(result.cancelled ? (state->operation=="readDocument"?"读取已停止。":"写入确认未收到，请重新读取文档。") :
                result.error.isEmpty()?"响应超出读取上限。":result.error);
        } else if (state->operation=="readDocument" && result.rows.size()==1) {
            const auto& row=result.rows.front();
            state->revision=row.value(2).toString();
            content->setPlainText(row.value(1).toString());
            status->setText("已读取当前版本。");
        } else if (state->operation!="readDocument" && result.affectedRows==1) {
            dialog->accept();
            return;
        } else {
            state->revision.clear();
            status->setText("服务未确认操作结果。");
        }
        refresh();
    });
    refresh();
    dialog->show();
}
