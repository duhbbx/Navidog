#include "main_window.hpp"
#include "navigation_pane.hpp"
#include "components.hpp"
#include "connection_form.hpp"
#include "quesail/dynamodb.hpp"

#include <QFormLayout>
#include <QJsonDocument>
#include <QLineEdit>
#include <QPlainTextEdit>
#include <QLabel>
#include <QTimer>
#include <QUuid>
#include <QVBoxLayout>

namespace {
using Icon=quesail::ui::QuickActionIcon;

QJsonObject itemJson(const QString& text) {
    const auto document=QJsonDocument::fromJson(text.toUtf8());
    if (!document.isObject()) throw std::runtime_error("请输入有效的 DynamoDB 属性 JSON 对象。");
    return document.object();
}

QString jsonText(const QJsonObject& value) {
    return QString::fromUtf8(QJsonDocument(value).toJson(QJsonDocument::Indented));
}
}

void MainWindow::openDynamoActions(const QString& id,const quesail::CatalogNode& node,const QString& operation) {
    const auto profile=databaseToolProfile(id,node);
    if (!profile || profile->driver!=quesail::DatabaseKind::DynamoDb ||
        (profile->readOnly && quesail::dynamoWrites(operation))) return;
    const bool create=operation=="createTable", tableUpdate=operation=="updateTable";
    const bool tableDrop=operation=="deleteTable", insert=operation=="insertItem";
    const bool update=operation=="updateItem", erase=operation=="deleteItem";
    const bool get=operation=="getItem";
    const bool needsExisting=update || erase;
    const bool tableAction=create || tableUpdate || tableDrop;
    auto* dialog=new quesail::ui::Dialog(this);
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setObjectName("dynamoObjectOperation");
    dialog->resize(580,tableAction ? 310 : 510);
    const QMap<QString,QString> titles{{"createTable","新建 DynamoDB 表"},{"updateTable","设置删除保护"},
        {"deleteTable","删除 DynamoDB 表"},{"insertItem","新增 DynamoDB 项目"},{"updateItem","编辑 DynamoDB 项目"},
        {"deleteItem","删除 DynamoDB 项目"},{"getItem","按主键读取项目"}};
    const auto title=titles.value(operation);
    dialog->setWindowTitle(title);
    auto* layout=new QVBoxLayout(dialog);
    layout->addWidget(quesail::ui::connectionForm::iconHeading("database",title,"databaseActionTitle"));
    auto* form=new QFormLayout;
    layout->addLayout(form);
    auto* name=new quesail::ui::TextInput(node.object);
    name->setReadOnly(!create);
    form->addRow("表",name);
    auto* partition=new quesail::ui::TextInput;
    auto* sort=new quesail::ui::TextInput;
    auto* partitionType=new quesail::ui::Select;
    auto* sortType=new quesail::ui::Select;
    for (auto* combo : {partitionType,sortType}) {
        combo->addItem("字符串（S）","S");
        combo->addItem("数值（N）","N");
        combo->addItem("二进制 Base64（B）","B");
    }
    auto keyDefinition=[&](const QString& label,QLineEdit* input,QComboBox* type) {
        auto* row=new QHBoxLayout;
        row->addWidget(input,1);
        row->addWidget(type);
        form->addRow(label,row);
    };
    if (create) {
        keyDefinition("分区键",partition,partitionType);
        keyDefinition("排序键（可选）",sort,sortType);
    } else {
        for (auto* widget : QList<QWidget*>{partition,sort,partitionType,sortType}) {
            widget->setParent(dialog);
            widget->hide();
        }
    }
    auto* protect=new quesail::ui::CheckBox("开启删除保护",dialog);
    if (create || tableUpdate) form->addRow({},protect);
    else protect->hide();
    auto* keyFields=new QFormLayout;
    if (!tableAction && !insert) layout->addLayout(keyFields);
    else delete keyFields;
    auto* confirmation=new quesail::ui::TextInput(dialog);
    if (erase || tableDrop) form->addRow("确认表名",confirmation);
    else confirmation->hide();
    auto* json=new quesail::ui::MultiLineInput(dialog);
    json->setObjectName("dynamoItemJson");
    json->setReadOnly(erase || get);
    json->setPlaceholderText("DynamoDB 类型标记示例：{\"name\": {\"S\": \"Ada\"}, \"count\": {\"N\": \"1\"}}");
    if (!tableAction) layout->addWidget(json,1);
    else json->hide();
    auto* status=new QLabel(dialog);
    status->setWordWrap(true);
    status->setTextFormat(Qt::PlainText);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status);
    auto* actions=new QHBoxLayout;
    layout->addLayout(actions);
    auto* load=new quesail::ui::Button("读取项目","dynamoReadItem",Icon::Views,dialog);
    auto* apply=new quesail::ui::Button(tableDrop || erase ? "删除" : get ? "读取" : "保存","dynamoApply",
                                        tableDrop || erase ? Icon::Remove : Icon::Save,dialog);
    auto* close=new quesail::ui::Button("关闭","dynamoClose",Icon::Close,dialog);
    load->setVisible(needsExisting);
    actions->addWidget(load);
    actions->addStretch();
    actions->addWidget(close);
    actions->addWidget(apply);

    struct State {
        QString session, command;
        quesail::DynamoTable table;
        QList<QLineEdit*> keyFields;
        QJsonObject original;
        bool submitted=false;
    };
    auto state=std::make_shared<State>();
    const auto updateButtons=[=] {
        const bool idle=state->session.isEmpty();
        apply->setEnabled(idle && !state->submitted && (create || !state->table.identity.isEmpty() || get) &&
                          (!needsExisting || !state->original.isEmpty()));
        load->setEnabled(idle && !state->table.keys.isEmpty());
        name->setEnabled(idle);
        protect->setEnabled(idle);
        json->setEnabled(idle);
        for (auto* input : state->keyFields) input->setEnabled(idle);
    };
    const auto keys=[=] {
        QJsonObject key;
        for (qsizetype i=0;i<state->table.keys.size();++i) {
            const auto& item=state->table.keys[i];
            key.insert(item.name,QJsonObject{{item.type,state->keyFields.value(i)->text()}});
        }
        return quesail::dynamoKey(state->table,key);
    };
    const auto send=[this,profile,state,status,updateButtons](const QJsonObject& command) {
        if (!state->session.isEmpty()) return;
        state->session=QUuid::createUuid().toString(QUuid::Id128);
        state->command=command.value("operation").toString();
        quesail::QueryExecutionOptions options;
        options.sessionId=state->session;
        if (!service_.run(*profile,jsonText(command),{5,4*1024*1024,1024*1024},options)) {
            state->session.clear();
            status->setText("当前有任务正在运行，请稍后重试。");
        } else status->setText("正在等待 DynamoDB 响应…");
        updateButtons();
    };
    connect(&service_,&quesail::QueryService::completed,dialog,
            [=,this](const quesail::QueryOutcome& outcome) {
        if (state->session.isEmpty() || outcome.sessionId!=state->session) return;
        service_.disconnectSession(profile->id,profile->database,state->session);
        state->session.clear();
        const auto reply=outcome.result;
        if (reply.cancelled || !reply.error.isEmpty() || reply.cellTruncated) {
            status->setText(reply.cancelled ? "操作已停止。" :
                reply.error.isEmpty() ? "响应超过读取上限，无法核对完整项目。" : reply.error);
            updateButtons();
            return;
        }
        try {
            if (state->command=="describe") {
                const auto definition=itemJson(reply.rows.value(0).value(2).toString());
                state->table=quesail::dynamoTable(node.object,definition);
                protect->setChecked(definition.value("DeletionProtectionEnabled").toBool());
                if (insert) {
                    QJsonObject example;
                    for (const auto& key : state->table.keys)
                        example.insert(key.name,QJsonObject{{key.type,QStringLiteral("")}});
                    json->setPlainText(jsonText(example));
                } else if (!tableAction) {
                    for (const auto& key : state->table.keys) {
                        auto* input=new quesail::ui::TextInput(dialog);
                        keyFields->addRow(key.name+" ("+key.type+")",input);
                        state->keyFields<<input;
                        connect(input,&QLineEdit::textEdited,dialog,[=] {
                            state->original={};
                            json->clear();
                            updateButtons();
                        });
                    }
                }
                status->setText("已读取表主键和当前状态。");
            } else if (state->command=="getItem") {
                state->original={};
                if (!reply.rows.isEmpty()) state->original=itemJson(reply.rows.front().value(2).toString());
                json->setPlainText(state->original.isEmpty() ? QString{} : jsonText(state->original));
                status->setText(state->original.isEmpty() ? "没有找到该主键的项目。" : "已读取当前项目。");
            } else {
                state->submitted=true;
                status->setText(tableAction ? "已提交。当前状态为 "+reply.rows.value(0).value(1).toString()+"。" : "项目操作已完成。");
                if (tableAction) navigation_->queueRefresh(profile->id);
            }
        } catch (const std::exception& error) { status->setText(QString::fromUtf8(error.what())); }
        updateButtons();
    });
    connect(close,&QPushButton::clicked,dialog,[=,this] {
        if (!state->session.isEmpty()) {
            service_.cancelQuery(profile->id,profile->database,state->session);
        } else dialog->close();
    });
    connect(dialog,&QDialog::finished,this,[this,profile,state] {
        if (!state->session.isEmpty()) {
            service_.cancelQuery(profile->id,profile->database,state->session);
            service_.disconnectSession(profile->id,profile->database,state->session);
        }
    });
    connect(load,&QPushButton::clicked,dialog,[=] {
        try {
            state->original={};
            send({{"operation","getItem"},{"table",node.object},{"key",keys()}});
        } catch (const std::exception& error) { status->setText(QString::fromUtf8(error.what())); }
    });
    connect(apply,&QPushButton::clicked,dialog,[=] {
        try {
            QJsonObject request{{"operation",operation},{"table",name->text().trimmed()}};
            if (create) {
                request.insert("partition",QJsonObject{{"name",partition->text().trimmed()},{"type",partitionType->currentData().toString()}});
                if (!sort->text().trimmed().isEmpty())
                    request.insert("sort",QJsonObject{{"name",sort->text().trimmed()},{"type",sortType->currentData().toString()}});
            } else request.insert("tableId",state->table.identity);
            if (create || tableUpdate) request.insert("protectDeletion",protect->isChecked());
            if (insert || update) request.insert("item",itemJson(json->toPlainText()));
            if (get || needsExisting) request.insert("key",keys());
            if (needsExisting) request.insert("original",state->original);
            if (erase || tableDrop) request.insert("confirm",confirmation->text().trimmed());
            quesail::dynamoRequest(request,5,profile->readOnly,state->table);
            send(request);
        } catch (const std::exception& error) { status->setText(QString::fromUtf8(error.what())); }
    });
    if (!create) {
        apply->setEnabled(false);
        load->setEnabled(false);
        QTimer::singleShot(0,dialog,[=] { send({{"operation","describe"},{"table",node.object}}); });
    }
    dialog->show();
}
