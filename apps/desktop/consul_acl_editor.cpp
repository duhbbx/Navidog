#include "main_window.hpp"
#include "components.hpp"
#include "connection_form.hpp"
#include "database_job.hpp"
#include "navigation_pane.hpp"
#include "navidog/consul_acl.hpp"

#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QLabel>
#include <QVBoxLayout>

void MainWindow::openConsulAclEditor(const QString& id,const navidog::CatalogNode& node,const QString& operation) {
    using namespace navidog;
    using namespace navidog::ui;
    auto profile=databaseToolProfile(id,node);
    const auto resource=consulAclResource(node);
    if (!profile || profile->driver!=DatabaseKind::Consul || profile->readOnly || resource.isEmpty()) return;
    profile->advanced.initialSql.clear();
    const bool create=operation=="aclCreate",remove=operation=="aclDelete";
    const auto entity=resource=="token" ? "令牌" : resource=="role" ? "角色" : "策略";
    const auto title=QString(create ? "创建" : remove ? "删除" : "编辑")+entity;
    auto* dialog=new Dialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setWindowTitle(title+" · Consul");
    dialog->resize(585,remove ? 250 : 515);
    auto* layout=new QVBoxLayout(dialog);
    layout->addWidget(connectionForm::iconHeading("shield-check",title,"consulAclEditorHeading"));
    auto* form=new QFormLayout;
    layout->addLayout(form);
    auto* identity=new QLabel(node.object,dialog);
    identity->setTextInteractionFlags(Qt::TextSelectableByMouse);
    if (!create) form->addRow("对象 ID",identity);
    auto* confirmation=new TextInput(dialog);
    confirmation->setPlaceholderText(node.object);
    if (remove) form->addRow("输入对象 ID 以确认",confirmation);
    else confirmation->hide();
    auto* content=new MultiLineInput(dialog);
    content->setPlaceholderText("ACL 属性（JSON）");
    if (remove) content->hide();
    else layout->addWidget(content,1);
    auto* status=new QLabel(dialog);
    status->setWordWrap(true);
    status->setTextFormat(Qt::PlainText);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status);
    auto* issued=new TextInput(dialog);
    issued->setReadOnly(true);
    issued->hide();
    layout->addWidget(issued);
    auto* buttons=new QHBoxLayout;
    layout->addLayout(buttons);
    auto* load=new Button("重新读取","consulAclReload",QuickActionIcon::Refresh,dialog);
    auto* close=new Button("关闭","consulAclClose",QuickActionIcon::Close,dialog);
    auto* apply=new Button(remove ? "删除" : "保存","consulAclApply",
                           remove ? QuickActionIcon::Remove : QuickActionIcon::Save,dialog);
    buttons->addWidget(load);
    buttons->addStretch();
    buttons->addWidget(close);
    buttons->addWidget(apply);
    load->setVisible(!create);
    struct State {
        Cancellation active;
        QString hash;
        bool complete=false;
    };
    const auto state=std::make_shared<State>();
    const auto controls=[=] {
        const bool ready=!state->active && !state->complete;
        load->setEnabled(ready);
        content->setEnabled(ready && (create || !state->hash.isEmpty()));
        confirmation->setEnabled(ready);
        apply->setEnabled(ready && (create || !state->hash.isEmpty()) &&
                          (!remove || confirmation->text()==node.object));
    };
    const auto setProperties=[=](const QJsonObject& properties) {
        content->setPlainText(QString::fromUtf8(QJsonDocument(properties).toJson(QJsonDocument::Indented)));
    };
    if (create) {
        QJsonObject properties;
        if (resource!="token") properties["Name"]="";
        properties["Description"]="";
        if (resource=="policy") properties["Rules"]="";
        else properties["Policies"]=QJsonArray{};
        if (resource=="token") { properties["Roles"]=QJsonArray{}; properties["Local"]=false; }
        setProperties(properties);
    }
    const auto submit=[=,this](bool reading) {
        if (state->active || state->complete) return;
        QJsonObject input{{"operation",reading ? QString("aclGet") : operation},{"resource",resource}};
        if (!create) input["id"]=node.object;
        if (!reading) {
            if (!create) input["expectedHash"]=state->hash;
            if (remove) input["confirm"]=confirmation->text();
            else {
                const auto doc=QJsonDocument::fromJson(content->toPlainText().toUtf8());
                if (!doc.isObject()) { status->setText("请输入一个有效的 JSON 对象。"); return; }
                input["properties"]=doc.object();
            }
        } else {
            state->hash.clear();
            confirmation->clear();
        }
        try { consulAclRequest(*profile,input); }
        catch (const std::exception& error) { status->setText(QString::fromUtf8(error.what())); return; }
        const auto command=QString::fromUtf8(QJsonDocument(input).toJson(QJsonDocument::Compact));
        const auto token=state->active=cancellation();
        status->setText(reading ? "正在读取 ACL 对象…" : "正在提交…");
        controls();
        runDatabaseJob(dialog,[profile=*profile,command,token,reading] {
            if (token->load()) return QueryResult{};
            auto service=connectDatabase(profile);
            const QueryLimits limits{2,3*1024*1024,1024*1024};
            return reading ? service->execute(command,limits,token) : service->executeBound(command,{},limits,token);
        },[=,this](std::optional<QueryResult> result,const QString& error) {
            state->active.reset();
            if (result && result->executionUnknown) {
                state->complete=create;
                state->hash.clear();
                status->setText("服务未确认结果，请刷新目录核对实际状态。");
                navigation_->queueRefresh(id);
            } else if (!result || result->cancelled || !result->error.isEmpty()) {
                status->setText(!result ? error : result->cancelled ? "操作已停止。" : result->error);
            } else if (reading && !result->truncated && !result->cellTruncated && result->rows.size()==1) {
                const auto row=result->rows.first();
                auto properties=QJsonDocument::fromJson(row.value(4).toString().toUtf8()).object();
                state->hash=row.value(3).toString();
                for (const auto* field : {"ID","AccessorID","Hash","Namespace","Partition","AuthMethod","CreateTime",
                                         "ExpirationTTL","ExpirationTime"})
                    properties.remove(field);
                setProperties(properties);
                status->setText(state->hash.isEmpty() ? "服务未返回版本，无法编辑。" :
                    "提交前会重新核对版本。Consul ACL 接口没有原子版本条件。");
            } else if (!reading && result->affectedRows==1) {
                navigation_->queueRefresh(id);
                state->complete=true;
                if (create && resource=="token" && result->columns==QStringList{"新令牌"}) {
                    status->setText("令牌已创建。请复制并妥善保存，关闭窗口后此处不再显示。");
                    issued->setText(result->rows.value(0).value(0).toString());
                    issued->show();
                    issued->setFocus();
                    issued->selectAll();
                } else if (create && resource=="token") {
                    status->setText("令牌已创建，服务未返回新密钥。");
                } else {
                    dialog->accept();
                    return;
                }
            } else {
                status->setText("Consul ACL 响应不完整，请重新读取。");
            }
            controls();
        });
    };
    connect(close,&QPushButton::clicked,dialog,&QDialog::reject);
    connect(load,&QPushButton::clicked,dialog,[=] { submit(true); });
    connect(apply,&QPushButton::clicked,dialog,[=] { submit(false); });
    connect(confirmation,&QLineEdit::textChanged,dialog,controls);
    connect(dialog,&QDialog::finished,dialog,[state] { if (state->active) state->active->store(true); });
    dialog->show();
    controls();
    if (!create) submit(true);
}
