#include "main_window.hpp"
#include "components.hpp"
#include "connection_controller.hpp"
#include "editor.hpp"
#include "navigation_pane.hpp"
#include "query_session_controller.hpp"
#include "quesail/background_tasks.hpp"
#include "quesail/kylin_catalog.hpp"
#include <QFormLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <algorithm>

namespace {
using Action=quesail::KylinAction;
using quesail::CatalogNode;
using quesail::KylinTask;

QList<Action> actionsForKylinNode(const CatalogNode& node) {
    if (node.kind=="connection") return {Action::CreateProject};
    if (node.kind=="database") return {Action::LoadSource,Action::DeleteProject};
    if (node.kind=="schema" || node.kind=="tables") return {Action::LoadSource};
    if (node.kind=="table") return {Action::ReloadSource,Action::UnloadSource,Action::SampleSource,
        Action::CreateInternal,Action::InspectTableAccess,Action::SetTableAccess};
    if (node.kind=="views" || node.kind=="kylinLogicalViews") return {Action::CreateView};
    if (node.kind=="kylinLogicalView") return {Action::ReplaceView,Action::DropView};
    if (node.kind=="kylinInternalTable") return {Action::InspectInternalPartitions,Action::EditInternal,
        Action::LoadInternal,Action::TruncateInternal,Action::DropInternal};
    if (node.kind=="kylinProjectAccess") return {Action::AddProjectAccess};
    if (node.kind=="kylinAccess") return {Action::EditProjectAccess,Action::RevokeProjectAccess};
    if (node.kind=="kylinUsers") return {Action::CreateUser};
    if (node.kind=="kylinUser") return {Action::UpdateUser,Action::DeleteUser};
    if (node.kind=="kylinGroups") return {Action::CreateGroup};
    if (node.kind=="kylinGroup") return {Action::DeleteGroup};
    return {};
}

bool readOnlyAction(Action action) {
    return action==Action::InspectTableAccess || action==Action::InspectInternalPartitions;
}

bool destructive(Action action) {
    return QList<Action>{Action::DeleteProject,Action::UnloadSource,Action::DropView,Action::TruncateInternal,
        Action::DropInternal,Action::RevokeProjectAccess,Action::DeleteUser,Action::DeleteGroup}.contains(action);
}

QStringList commaList(const QString& source) {
    QStringList values;
    for (const auto& item:source.split(',',Qt::SkipEmptyParts))
        if (!item.trimmed().isEmpty()) values<<item.trimmed();
    values.removeDuplicates();
    return values;
}

QStringList authorities(const CatalogNode& node) {
    QStringList values;
    for (const auto& role:node.tableProperties.value("authorities").toList()) {
        const auto object=role.toMap();
        values<<(object.isEmpty() ? role.toString() : object.value("authority").toString());
    }
    values.removeAll(QString{});
    return values;
}

QString viewQuery(const CatalogNode& node) {
    auto definition=node.tableProperties.value("created_sql").toString();
    static const QRegularExpression as(R"(\bAS\s+(?=(SELECT|WITH)\b))",QRegularExpression::CaseInsensitiveOption);
    const auto match=as.match(definition);
    return match.hasMatch() ? definition.mid(match.capturedEnd()) : QString{};
}

QString targetOf(const CatalogNode& node) {
    return node.object.isEmpty() ? node.name : node.object;
}

std::optional<quesail::KylinApiRequest> actionDialog(QWidget* owner,const quesail::ConnectionProfile& profile,
                                                  const CatalogNode& node,Action operation) {
    quesail::ui::Dialog dialog(owner);
    const auto title=quesail::kylinActionName(operation);
    dialog.setWindowTitle(title);
    auto* layout=new QVBoxLayout(&dialog);
    auto* header=new QLabel(profile.name+(node.database.isEmpty() ? QString{} : " / "+node.database),&dialog);
    header->setTextFormat(Qt::PlainText);
    layout->addWidget(header);
    auto* form=new QFormLayout;
    layout->addLayout(form);
    KylinTask task{operation,node};
    auto* name=new QLineEdit(&dialog);
    auto* value=new QLineEdit(&dialog);
    auto* password=new QLineEdit(&dialog);
    password->setEchoMode(QLineEdit::Password);
    auto* select=new QComboBox(&dialog);
    auto* extra=new QLineEdit(&dialog);
    auto* toggle=new QCheckBox(&dialog);
    auto* count=new QSpinBox(&dialog);
    auto* sql=new SqlEditor(&dialog);
    for (QWidget* control:QList<QWidget*>{name,value,password,select,extra,toggle,count,sql}) control->hide();
    const auto add=[&](const QString& label,QWidget* widget) { form->addRow(label,widget); widget->show(); };

    if (destructive(operation)) {
        const auto exact=operation==Action::DeleteProject ? node.database : targetOf(node);
        name->setPlaceholderText(exact);
        add("输入完整名称以确认",name);
        if (operation==Action::UnloadSource) add("同时卸载关联对象",toggle);
        if (operation==Action::DropView && node.schema.isEmpty()) {
            value->setText("KYLIN_LOGICAL_VIEW");
            add("逻辑视图 Schema",value);
        }
    } else if (operation==Action::CreateProject) {
        add("项目名称",name);
        add("项目说明",value);
    } else if (operation==Action::LoadSource) {
        if (node.schema.isEmpty()) add("来源 Schema",extra);
        add("来源表名",name);
    } else if (operation==Action::CreateView || operation==Action::ReplaceView) {
        if (operation==Action::CreateView) add("逻辑视图名称",name);
        else sql->setPlainText(viewQuery(node));
        sql->setPlaceholderText("SELECT …");
        sql->setMinimumHeight(160);
        add("查询语句",sql);
    } else if (operation==Action::CreateInternal || operation==Action::EditInternal) {
        select->addItem("Parquet","PARQUET");
        select->addItem("Gluten MergeTree","GLUTEN");
        const auto storage=node.tableProperties.value("storage_type").toString().toUpper();
        if (storage=="GLUTEN" || storage=="CLICKHOUSE") select->setCurrentIndex(1);
        add("存储格式",select);
        value->setText(node.tableProperties.value("time_partition_col").toString());
        add("分区字段",value);
        extra->setText(node.tableProperties.value("date_partition_format").toString());
        add("日期分区格式",extra);
    } else if (operation==Action::SampleSource) {
        count->setRange(10000,20000000);
        count->setValue(10000);
        add("采样行数",count);
    } else if (operation==Action::AddProjectAccess || operation==Action::EditProjectAccess) {
        name->setText(node.kind=="kylinAccess" ? node.name : QString{});
        name->setReadOnly(node.kind=="kylinAccess");
        add("名称",name);
        toggle->setChecked(node.tableProperties.value("type").toString().compare("group",Qt::CaseInsensitive)==0);
        toggle->setEnabled(node.kind!="kylinAccess");
        add("用户组",toggle);
        select->addItems({"READ","OPERATION","MANAGEMENT","ADMINISTRATION"});
        select->setCurrentText(node.detail);
        add("项目权限",select);
    } else if (operation==Action::CreateUser || operation==Action::UpdateUser) {
        name->setText(node.object);
        name->setReadOnly(operation==Action::UpdateUser);
        add("用户名",name);
        if (operation==Action::CreateUser) add("密码",password);
        value->setText(authorities(node).join(", "));
        value->setPlaceholderText("用户组，以逗号分隔");
        add("用户组",value);
        toggle->setChecked(!node.tableProperties.value("disabled").toBool());
        add("启用账号",toggle);
    } else if (operation==Action::InspectTableAccess || operation==Action::SetTableAccess) {
        add("用户或组名称",name);
        add("用户组",toggle);
        if (operation==Action::SetTableAccess) {
            select->addItems({"授予访问","撤销访问"});
            add("访问权限",select);
        }
    } else if (operation==Action::CreateGroup) {
        add("用户组名称",name);
    } else {
        auto* subject=new QLabel(targetOf(node),&dialog);
        subject->setTextFormat(Qt::PlainText);
        form->addRow("对象",subject);
    }
    auto* error=new QLabel(&dialog);
    error->setWordWrap(true);
    error->setTextFormat(Qt::PlainText);
    error->setStyleSheet("color:#be2836");
    layout->addWidget(error);
    auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&dialog);
    buttons->button(QDialogButtonBox::Ok)->setText(title);
    layout->addWidget(buttons);
    std::optional<quesail::KylinApiRequest> request;
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    QObject::connect(buttons,&QDialogButtonBox::accepted,&dialog,[&]{
        task.name=name->text().trimmed();
        if (destructive(operation)) {
            const auto exact=operation==Action::DeleteProject ? node.database : targetOf(node);
            if (task.name!=exact) { error->setText("输入的名称与当前对象不一致。"); return; }
        }
        task.group=operation==Action::RevokeProjectAccess
            ? node.tableProperties.value("type").toString().compare("group",Qt::CaseInsensitive)==0
            : toggle->isChecked();
        task.cascade=operation==Action::UnloadSource && toggle->isChecked();
        task.enabled=operation==Action::SetTableAccess ? select->currentIndex()==0 : toggle->isChecked();
        if (operation==Action::DropView && task.node.schema.isEmpty()) task.node.schema=value->text().trimmed();
        task.value=select->isVisible() ? select->currentText() : value->text();
        task.members=commaList(value->text());
        task.partitionColumns=commaList(value->text());
        if (operation==Action::LoadSource && task.node.schema.isEmpty()) task.node.schema=extra->text().trimmed();
        if (operation==Action::CreateInternal || operation==Action::EditInternal) task.value=select->currentData().toString();
        task.dateFormat=extra->text();
        task.sql=sql->toPlainText();
        task.password=password->text();
        task.rows=count->value();
        try {
            request=quesail::kylinActionRequest(profile,task);
            dialog.accept();
        } catch (const std::exception& issue) {
            error->setText(QString::fromUtf8(issue.what()));
        }
    });
    dialog.resize(480,dialog.sizeHint().height());
    return dialog.exec()==QDialog::Accepted ? request : std::nullopt;
}
}

void MainWindow::appendKylinActions(QMenu& menu,const QString& id,const CatalogNode& node,bool enabled,
                                    const std::function<void()>& refreshSearch) {
    if (node.kind=="kylinLogicalView" || node.kind=="kylinInternalTable") {
        auto relation=node;
        relation.kind=node.kind=="kylinLogicalView" ? "view" : "table";
        if (!relation.schema.isEmpty() && !relation.object.isEmpty())
            menu.addAction("打开查询草稿",this,[this,id,relation] {
                newQuery("SELECT * FROM "+quesail::kylinQualifiedName(relation)+" LIMIT 100;",
                    id,relation.database,quesail::WorkspaceTabKind::Query);
            });
    }
    if (node.kind=="kylinInternalTables") {
        for (const bool drop:{false,true}) {
            auto* entry=menu.addAction(drop ? "批量删除内部表" : "批量清空内部表",this,
                [this,id,node,drop]{startKylinInternalBulk(id,node,drop);});
            entry->setEnabled(enabled);
        }
        menu.addSeparator();
    }
    const auto available=actionsForKylinNode(node);
    for (const auto operation:available) {
        if ((operation==Action::ReplaceView || operation==Action::DropView) &&
            node.tableProperties.value("created_project").toString().compare(node.database,Qt::CaseInsensitive)!=0)
            continue;
        const auto title=quesail::kylinActionName(operation);
        auto* action=menu.addAction(title,this,[this,id,node,operation,title,refreshSearch] {
            const auto target=connectionController_->authenticatedProfile(id);
            if (!target || (target->readOnly && !readOnlyAction(operation)) ||
                target->driver!=quesail::DatabaseKind::Kylin) return;
            const auto request=actionDialog(this,*target,node,operation);
            if (!request) return;
            if (operation==Action::DeleteProject) querySessions_->disconnectDatabase(id,node.database);
            QString rejection;
            const auto job=tasks_->submit({title,target->name,"kylin:"+id,{}},
                [profile=*target,request=*request,node,operation](const quesail::TaskContext& task) {
                    quesail::TaskResult result;
                    try {
                        const auto response=quesail::callKylinApi(profile,request,task.cancel);
                        if (operation==Action::InspectTableAccess) {
                            QJsonObject selected;
                            for (const auto& entry:response.toArray()) {
                                const auto schema=entry.toObject();
                                if (schema.value("database_name").toString().compare(node.schema,Qt::CaseInsensitive)!=0) continue;
                                for (const auto& item:schema.value("tables").toArray()) {
                                    const auto detail=item.toObject();
                                    if (detail.value("table_name").toString().compare(node.object,Qt::CaseInsensitive)==0)
                                        selected=detail;
                                }
                            }
                            result.payload=QString::fromUtf8(QJsonDocument(selected).toJson(QJsonDocument::Indented));
                        } else if (operation==Action::InspectInternalPartitions) {
                            const auto page=response.toObject();
                            result.payload=QString::fromUtf8(QJsonDocument(page.value("value").toArray()).toJson(QJsonDocument::Indented));
                            result.detail=QString("已显示 %1/%2 个内部表分区。")
                                .arg(page.value("value").toArray().size()).arg(page.value("total_size").toInt());
                        }
                        if (operation==Action::LoadSource && !response.toObject().value("failed").toArray().isEmpty())
                            throw std::runtime_error("Kylin 未能注册所选来源表。");
                        result.detail=response.isString() ? response.toString().left(1000) : QString{};
                        if (result.detail.isEmpty()) result.detail="Kylin 已接受操作";
                    } catch (const std::exception& issue) {
                        if (task.cancel->load()) result.cancelled=true;
                        else result.error=QString::fromUtf8(issue.what());
                    }
                    return result;
                },&rejection);
            if (job.isEmpty()) { showError("无法启动 Kylin 操作",rejection); return; }
            auto* scope=new QObject(this);
            connect(tasks_,&quesail::BackgroundTasks::finished,scope,
                [this,scope,job,id,node,title,refreshSearch,operation](const QString& finished,const quesail::TaskResult& result) {
                    if (finished!=job) return;
                    scope->deleteLater();
                    if (result.cancelled) { status_->setText(title+"已停止"); return; }
                    if (!result.error.isEmpty()) { showError(title+"失败",result.error); return; }
                    if (readOnlyAction(operation)) {
                        quesail::ui::Dialog detail(this);
                        detail.setWindowTitle(title+" · "+node.object);
                        auto* layout=new QVBoxLayout(&detail);
                        if (!result.detail.isEmpty()) layout->addWidget(new QLabel(result.detail,&detail));
                        auto* permissions=new QPlainTextEdit(&detail);
                        permissions->setReadOnly(true);
                        const auto report=result.payload.toString().trimmed();
                        permissions->setPlainText(report=="{}" ? QString("服务端未返回该表的权限记录。") : report);
                        layout->addWidget(permissions);
                        auto* close=new QDialogButtonBox(QDialogButtonBox::Close,&detail);
                        connect(close,&QDialogButtonBox::rejected,&detail,&QDialog::reject);
                        layout->addWidget(close);
                        detail.resize(560,360);
                        detail.exec();
                        return;
                    }
                    service_.invalidateMetadata(id,node.database,true);
                    navigation_->queueRefresh(id);
                    navigation_->scheduleRefresh();
                    if (refreshSearch) refreshSearch();
                    status_->setText(title+"已提交");
                });
        });
        action->setEnabled(enabled || (readOnlyAction(operation) && !service_.busy()));
    }
    if (!available.isEmpty()) menu.addSeparator();
}

void MainWindow::startKylinInternalBulk(const QString& id,const CatalogNode& scope,bool drop) {
    const auto profile=connectionController_->authenticatedProfile(id);
    if (!profile || profile->driver!=quesail::DatabaseKind::Kylin || profile->readOnly || scope.database.isEmpty()) return;
    using quesail::KylinApiRequest;
    using quesail::TaskContext;
    using quesail::TaskResult;
    const auto title=drop ? QString("批量删除内部表") : QString("批量清空内部表");
    const auto project=scope.database;
    const auto list=[saved=*profile,project](const quesail::Cancellation& cancel) {
        return quesail::kylinApiList(saved,{"internal_tables"},{{"project",project}},cancel,1000);
    };
    QString rejection;
    const auto reader=tasks_->submit({"读取 Kylin 内部表",project,"kylin:"+id,{}},
        [list](const TaskContext& task) {
            TaskResult result;
            result.payload=QJsonDocument(list(task.cancel)).toJson(QJsonDocument::Compact);
            result.detail="已读取内部表目录";
            return result;
        },&rejection);
    if (reader.isEmpty()) { showError("无法读取 Kylin 内部表",rejection); return; }
    auto* loader=new QObject(this);
    connect(tasks_,&quesail::BackgroundTasks::finished,loader,
        [this,loader,reader,list,id,profile=*profile,project,title,drop](const QString& completed,const TaskResult& loaded) {
            if (completed!=reader) return;
            loader->deleteLater();
            if (loaded.cancelled) return;
            if (!loaded.error.isEmpty()) { showError("读取 Kylin 内部表失败",loaded.error); return; }
            const auto rows=QJsonDocument::fromJson(loaded.payload.toByteArray()).array();
            if (rows.isEmpty()) { status_->setText("项目内没有已注册的内部表"); return; }
            quesail::ui::Dialog preview(this);
            preview.setWindowTitle(title+" · "+project);
            auto* layout=new QVBoxLayout(&preview);
            auto* entries=new QListWidget(&preview);
            for (const auto& row:rows) {
                const auto item=row.toObject();
                const auto schema=item.value("database_name").toString();
                const auto table=item.value("table_name").toString();
                const auto key=item.value("uuid").toString();
                if (schema.isEmpty() || table.isEmpty() || key.isEmpty()) continue;
                auto* rowItem=new QListWidgetItem(schema+'.'+table,entries);
                rowItem->setData(Qt::UserRole,QStringList{schema,table,key});
                rowItem->setCheckState(Qt::Unchecked);
            }
            if (!entries->count()) { showError(title,"服务端未返回可核验身份的内部表。"); return; }
            layout->addWidget(entries);
            auto* label=new QLabel("选中目标表，输入项目名称以确认。操作逐表提交。",&preview);
            label->setWordWrap(true);
            layout->addWidget(label);
            auto* confirm=new QLineEdit(&preview);
            confirm->setPlaceholderText(project);
            layout->addWidget(confirm);
            auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel,&preview);
            auto* apply=buttons->button(QDialogButtonBox::Ok);
            apply->setText(title);
            apply->setEnabled(false);
            layout->addWidget(buttons);
            const auto checked=[&]{
                QList<QStringList> selection;
                for (int index=0;index<entries->count();++index) {
                    const auto* row=entries->item(index);
                    if (row->checkState()==Qt::Checked) selection<<row->data(Qt::UserRole).toStringList();
                }
                return selection;
            };
            const auto update=[&] { apply->setEnabled(confirm->text()==project && !checked().isEmpty()); };
            connect(confirm,&QLineEdit::textChanged,&preview,update);
            connect(entries,&QListWidget::itemChanged,&preview,update);
            connect(buttons,&QDialogButtonBox::accepted,&preview,&QDialog::accept);
            connect(buttons,&QDialogButtonBox::rejected,&preview,&QDialog::reject);
            preview.resize(480,460);
            if (preview.exec()!=QDialog::Accepted || confirm->text()!=project) return;
            const auto selected=checked();
            if (selected.isEmpty()) return;
            QString blocked;
            const auto writer=tasks_->submit({title,project,"kylin:"+id,{}},
                [list,profile,project,selected,title,drop](const TaskContext& task) {
                    TaskResult result;
                    QHash<QString,QStringList> current;
                    for (const auto& row:list(task.cancel)) {
                        const auto item=row.toObject();
                        current.insert(item.value("uuid").toString(),
                            {item.value("database_name").toString(),item.value("table_name").toString()});
                    }
                    QVector<KylinApiRequest> requests;
                    for (const auto& identity:selected) {
                        if (current.value(identity[2])!=identity.mid(0,2))
                            throw std::runtime_error("Kylin 内部表的目录身份已变化。请重新选择。");
                        CatalogNode node;
                        node.kind="kylinInternalTable";
                        node.database=project;
                        node.schema=identity[0];
                        node.object=identity[1];
                        requests<<quesail::kylinActionRequest(profile,{drop ? Action::DropInternal : Action::TruncateInternal,node});
                    }
                    int applied=0;
                    for (const auto& request:requests) {
                        if (task.cancel->load()) break;
                        try {
                            quesail::callKylinApi(profile,request,task.cancel);
                            ++applied;
                        } catch (const std::exception& issue) {
                            result.error=QString("已提交 %1/%2 项。%3").arg(applied).arg(requests.size()).arg(QString::fromUtf8(issue.what()));
                            break;
                        }
                        if (task.report) task.report({applied,requests.size(),quesail::TaskUnit::Items,title});
                    }
                    result.payload=applied;
                    result.cancelled=task.cancel->load();
                    result.detail=QString("已提交 %1/%2 项").arg(applied).arg(requests.size());
                    return result;
                },&blocked);
            if (writer.isEmpty()) { showError("无法提交 Kylin 操作",blocked); return; }
            auto* monitor=new QObject(this);
            connect(tasks_,&quesail::BackgroundTasks::finished,monitor,
                [this,monitor,writer,id,project,title](const QString& finished,const TaskResult& result) {
                    if (finished!=writer) return;
                    monitor->deleteLater();
                    if (result.payload.toInt()>0) {
                        service_.invalidateMetadata(id,project,true);
                        navigation_->queueRefresh(id);
                        navigation_->scheduleRefresh();
                    }
                    if (!result.error.isEmpty() && !result.cancelled) showError(title+"失败",result.error);
                    else status_->setText(title+" · "+result.detail);
                });
        });
}
