#include "quesail/postgres_routine.hpp"
#include "quesail/package_design.hpp"
#include "quesail/routine_design.hpp"
#include "quesail/jdbc_routine_call.hpp"
#include "quesail/vendor_routines.hpp"
#include "result_grid.hpp"
#include "result_model.hpp"
#include "database_job.hpp"
#include "database_action_form.hpp"
#include <QVersionNumber>
#include <QRegularExpression>
#include "quesail/trigger_design.hpp"
#include "quesail/sequence_design.hpp"
#include "quesail/native_wire_profiles.hpp"
#include "sequence_dialog.hpp"
#include "main_window.hpp"
#include "quesail/database_tools.hpp"
#include "metadata_controller.hpp"
#include "source_pane.hpp"
#include "debug_pane.hpp"
#include "data_pane.hpp"
#include "table_pane.hpp"
#include "editor.hpp"
#include "components.hpp"
#include "object_dialogs.hpp"
#include "navigation_pane.hpp"
#include "workspace_tabs.hpp"
#include <QUuid>
#include <QTabWidget>
#include <QTreeWidget>
#include <QLineEdit>
#include "message_dialog.hpp"
#include <QLabel>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QStackedWidget>
#include <QSignalBlocker>
#include <QPushButton>
#include <QTimer>
#include <QScrollArea>
#include <algorithm>
SourcePane *MainWindow::createSourcePane(const quesail::ConnectionProfile &profile,
                                       const quesail::CatalogNode &node, bool existing, bool asTab) {
    auto *pane = new SourcePane(profile, node, existing);
    pane->setSqlTools(*editorSqlTools_);
    connect(pane, &SourcePane::formatRequested, this, [this, pane] { formatWorkspaceEditor(pane); });
    connect(pane, &SourcePane::saveRequested, this, [this, pane] { saveSource(pane); });
    connect(pane, &SourcePane::compileRequested, this, [this, pane] {
        if (pane->loaded && pane->baseline.exists && !pane->dirty())
            changeObject(pane->profileId, pane->baseline.node, quesail::CatalogObjectChange::Compile);
    });
    connect(pane, &SourcePane::propertiesRequested, this, [this, pane] {
        if (pane->loaded && pane->baseline.exists)
            showObjectProperties(pane->profileId, pane->baseline.node);
    });
    connect(pane, &SourcePane::materializedViewRevisionRequested, this, [this, pane] {
        if (service_.busy() || workspaceCloseFlow_ || !pane->loaded || pane->needsReload)
            return;
        namespace ui=quesail::ui;
        ui::Dialog dialog(this);
        dialog.setWindowTitle("另存物化视图新版");
        dialog.setObjectName("materializedViewRevisionDialog");
        auto* form=new QFormLayout(&dialog);
        auto* name=new ui::TextInput;
        name->setText(pane->baseline.node.object.left(25)+"_v2");
        name->selectAll();
        form->addRow("新版名称",name);
        auto* status=new QLabel;
        status->setTextFormat(Qt::PlainText);
        status->setWordWrap(true);
        form->addRow(status);
        auto* buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
        buttons->button(QDialogButtonBox::Ok)->setText("打开新版草稿");
        buttons->button(QDialogButtonBox::Cancel)->setText("取消");
        form->addRow(buttons);
        connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        quesail::SourceDefinition draft;
        connect(buttons,&QDialogButtonBox::accepted,&dialog,[&] {
            try {
                draft=quesail::materializedViewRevisionDraft(pane->profile,pane->baseline,name->text().trimmed());
                if (auto* current=findSourceEditor(pane->profileId,draft.node,true)) {
                    focusSourceEditor(current);
                    dialog.reject();
                    return;
                }
                dialog.accept();
            } catch (const std::exception& error) {
                status->setText(QString::fromUtf8(error.what()));
            }
        });
        if (dialog.exec()==QDialog::Accepted)
            createSourcePane(pane->profile,draft.node,false)->acceptDefinition(draft);
    });
    connect(pane, &SourcePane::packageSplitRequested, this, [this, pane] {
        openPackageSplit(pane->profileId, pane->baseline.node);
    });
    connect(pane, &SourcePane::reloadRequested, this, [this, pane] {
        if (pane->dirty()) {
            quesail::ui::MessageDialog dialog(QMessageBox::Question, "重新读取定义",
                "重新读取会丢弃尚未保存的本地修改。", QMessageBox::Discard | QMessageBox::Cancel, this);
            dialog.button(QMessageBox::Discard)->setText("放弃并重新读取");
            if (dialog.exec() != QMessageBox::Discard) return;
        }
        loadSource(pane);
    });
    connect(pane, &SourcePane::stopRequested, this, [this] { service_.cancel(); });
    connect(pane, &SourcePane::callRequested, this, [this, pane] { callSource(pane); });
    connect(pane, &SourcePane::traceCallRequested, this, [this, pane] { callSource(pane, true); });
    connect(pane, &SourcePane::queryRequested, this, [this,pane] {
        if(service_.busy() || !pane->query->isEnabled() || !quesail::isSourceRelation(pane->node.kind))return;
        newQuery("SELECT * FROM "+quesail::tableQualifiedName(pane->profile,pane->baseline.node)+";",
            pane->profileId,pane->database,quesail::WorkspaceTabKind::Query,pane->node.schema);
    });
    connect(pane, &SourcePane::debugRequested, this, [this, pane] {
        if (pane->debugging()) return;
        if (quesail::isGenericJdbc(pane->profile.driver) && quesail::genericJdbcPostgresObject(pane->node)) {
            callSource(pane,true);
            return;
        }
        if (auto target = databaseToolProfile(pane->profileId, pane->baseline.node))
            pane->startDebugger(*target);
    });
    connect(pane, &SourcePane::debugQueryRequested, this, [this, pane](const QString &sql) {
        newQuery(sql, pane->profileId, pane->database, quesail::WorkspaceTabKind::Query, pane->node.schema);
    });
    connect(pane, &SourcePane::draftChanged, this, [this, pane] {
        auto *workspace = sourceWorkspace(pane);
        if (const int index = tabs_->indexOf(workspace); index >= 0) {
            auto *split = dynamic_cast<PackageSplitPane *>(workspace);
            tabs_->setTabText(index, split ? split->tabTitle() : pane->tabTitle());
        }
    });
    connect(pane, &SourcePane::mysqlTestCopyRequested, this, [this, pane] { chooseMySqlDebugCopy(pane); });
    pane->setBusy(service_.busy());
    if (asTab)
        addSourceTab(pane);
    metadata_->updateContext(*pane);
    return pane;
}

void MainWindow::addSourceTab(SourcePane *pane) {
    tabs_->setCurrentIndex(addWorkspaceTab(pane, pane->tabTitle(), quesail::ui::objectIcon(pane->node.kind)));
}

void MainWindow::focusSourceEditor(SourcePane *pane) {
    auto *workspace = sourceWorkspace(pane);
    tabs_->setCurrentWidget(workspace);
    if (auto *split = dynamic_cast<PackageSplitPane *>(workspace))
        split->selectEditor(pane);
}

SourcePane *MainWindow::findSourceEditor(const QString &id, const quesail::CatalogNode &node,
                                         bool includeDraft) const {
    for (int i = 0; i < tabs_->count(); ++i)
        for (auto *pane : sourceEditors(tabs_->widget(i)))
            if (pane->profileId == id && (pane->baseline.exists || includeDraft) &&
                pane->node.kind == node.kind && pane->node.database == node.database &&
                pane->node.schema == node.schema && pane->node.object == node.object &&
                (quesail::isPackageObject(node.kind) || pane->node.key == node.key) && pane->node.tableProperties.value("packageName")==node.tableProperties.value("packageName"))
                return pane;
    return nullptr;
}

PackageSplitPane *MainWindow::addPackageSplitTab(SourcePane *spec, SourcePane *body, bool restored) {
    bool pinned = false;
    for (auto *source : {spec, body})
        if (const int index = tabs_->indexOf(source); index >= 0) {
            pinned |= tabs_->isPinned(index);
            if (tabs_->isPinned(index))
                tabs_->setPinned(index, false);
            tabs_->removeTab(tabs_->indexOf(source));
        }
    auto *split = new PackageSplitPane(spec, body, restored);
    const int index = addWorkspaceTab(split, split->tabTitle(), quesail::ui::objectIcon("package"));
    if (pinned)
        tabs_->setPinned(index, true);
    tabs_->setCurrentWidget(split);
    connect(split->detachButton, &QToolButton::clicked, this, [this, split] {
        if (service_.busy() || workspaceCloseFlow_)
            return;
        const int index = tabs_->indexOf(split);
        const bool pinned = tabs_->isPinned(index);
        auto *active = split->activeEditor();
        tabs_->removeTab(index);
        for (auto *source : {split->spec, split->body}) {
            source->setPackageSplitMode(false);
            addSourceTab(source);
        }
        if (pinned)
            tabs_->setPinned(tabs_->indexOf(active), true);
        focusSourceEditor(active);
        active->editor->setFocus();
        split->deleteLater();
    });
    return split;
}

void MainWindow::restoreSourceTab(const quesail::ConnectionProfile &profile, const QJsonObject &state) {
    const auto restore = [this, &profile](const QJsonObject &part, bool asTab) -> SourcePane * {
        const auto value = part["node"].toObject();
        quesail::CatalogNode node;
        node.kind = value["kind"].toString();
        node.object = node.name = value["object"].toString();
        node.database = value["database"].toString();
        node.schema = value["schema"].toString();
        node.key = value["key"].toString();
        node.detail = value["detail"].toString();
        node.tableProperties=value["tableProperties"].toObject().toVariantMap();
        auto *pane = createSourcePane(profile, node, part["exists"].toBool(), asTab);
        pane->restoreState(part);
        return pane;
    };
    if (state["kind"].toString() == "source") {
        restore(state, true);
        return;
    }
    const auto spec = state["spec"].toObject();
    const auto body = state["body"].toObject();
    const auto headNode = spec["node"].toObject();
    const auto bodyNode = body["node"].toObject();
    if (headNode["kind"].toString() != "packageSpec" || bodyNode["kind"].toString() != "packageBody" ||
        headNode["object"].toString().isEmpty() || headNode["object"] != bodyNode["object"] ||
        headNode["database"] != bodyNode["database"] || headNode["schema"] != bodyNode["schema"] ||
        spec["profileId"].toString() != profile.id || body["profileId"].toString() != profile.id) {
        for (const auto &part : {spec, body})
            if (part["kind"].toString() == "source" && part["profileId"].toString() == profile.id)
                restore(part, true);
        return;
    }
    auto *headEditor = restore(spec, false);
    auto *bodyEditor = restore(body, false);
    addPackageSplitTab(headEditor, bodyEditor, true)->restoreLayout(state);
}

void MainWindow::chooseMySqlDebugCopy(SourcePane *pane) {
    if (!pane || !pane->debugger || pane->debugging() || !pane->loaded || pane->dirty())
        return;
    quesail::ui::Dialog dialog(this);
    dialog.setWindowTitle("选择测试库");
    auto *form = new QFormLayout(&dialog);
    auto *profile = new quesail::ui::Select;
    auto *database = new quesail::ui::TextInput;
    profile->addItem("请选择测试连接");
    for (const auto &p : profiles_)
        if (p.driver == pane->profile.driver && !p.readOnly && !p.http.enabled)
            profile->addItem(quesail::ui::connectionListIcon(p.driver),
                             p.name + " · " + p.host + ":" + QString::number(p.port), p.id);
    form->addRow("测试连接", profile);
    database->setMaxLength(64);
    database->setPlaceholderText("已有的测试数据库名称");
    form->addRow("测试数据库", database);
    auto *help = new QLabel("请选择测试环境。副本会执行例程中的 SQL，并使用测试库中的对象。"
                            "非事务表写入和触发器外部副作用无法通过回滚撤销。");
    help->setWordWrap(true);
    form->addRow(help);
    auto *confirmed = new quesail::ui::CheckBox("我确认这是可以写入的测试环境");
    form->addRow(confirmed);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    auto *check = buttons->button(QDialogButtonBox::Ok);
    check->setText("检查测试库");
    auto update = [=] {
        check->setEnabled(profile->currentIndex() > 0 && !database->text().trimmed().isEmpty() &&
                          confirmed->isChecked());
    };
    connect(profile, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, [this, profile, database, confirmed, update](int) {
        const auto id = profile->currentData().toString();
        for (const auto &p : profiles_)
            if (p.id == id) {
                database->setText(p.database);
                break;
            }
        confirmed->setChecked(false);
        update();
    });
    connect(database, &QLineEdit::textChanged, &dialog, [=] {
        confirmed->setChecked(false);
        update();
    });
    connect(confirmed, &QCheckBox::toggled, &dialog, update);
    connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    form->addRow(buttons);
    update();
    if (dialog.exec() != QDialog::Accepted)
        return;
    quesail::CatalogNode testDatabase;
    testDatabase.kind = "database";
    testDatabase.name = testDatabase.database = database->text().trimmed();
    if (auto target = databaseToolProfile(profile->currentData().toString(), testDatabase))
        pane->debugger->activateMySqlTestCopy(std::move(*target));
}

void MainWindow::openSource(QTreeWidgetItem* item, bool existing) {
    if (!item) return;
    auto node = item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>();
    if (!existing && (node.kind == "views" || node.kind == "materializedViews" ||
                      node.kind == "functions" || node.kind == "procedures" || node.kind == "triggers" || node.kind == "sequences" || node.kind=="packages" || node.kind=="tdRsmas" ||
                      node.kind=="streamSources" || node.kind=="streamSinks"))
        node.kind.chop(1);
    openSource(item->data(0, Qt::UserRole).toString(), std::move(node), existing);
}

void MainWindow::openSource(const QString& id, quesail::CatalogNode node, bool existing) {
    if (service_.busy() || workspaceCloseFlow_) return;
    if(node.kind=="package")node.kind="packageSpec";
    const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                      [&](const auto& entry) { return entry.id == id; });
    if(profile!=profiles_.cend() && existing && quesail::isRoutineObject(node.kind) &&
       (!quesail::supportsSourceDesign(profile->driver,node) ||
        (profile->driver==quesail::DatabaseKind::Teradata && node.tableProperties.value("teradataRoutineMetadataOnly").toBool())) &&
       quesail::supportsObjectProperties(profile->driver,node.kind)) {
        showObjectProperties(id,node);return;
    }
    if (profile == profiles_.cend() || (!quesail::supportsSourceDesign(profile->driver, node) &&
        !((profile->driver==quesail::DatabaseKind::OpenGauss || profile->driver==quesail::DatabaseKind::GaussDb) && existing && quesail::isRoutineObject(node.kind)))) return;
    if (quesail::isGenericJdbc(profile->driver) && profile->http.enabled) return;
    if (existing && node.kind == "materializedView" &&
        quesail::genericJdbcViewDialect(node)!=quesail::DatabaseKind::PostgreSQL &&
        !quesail::supportsMaterializedViewRevision(profile->driver) &&
        profile->driver != quesail::DatabaseKind::QuestDb && profile->driver!=quesail::DatabaseKind::GBase8s && !quesail::isStreamingSql(profile->driver) &&
        profile->driver != quesail::DatabaseKind::ClickHouse && profile->driver!=quesail::DatabaseKind::Snowflake && profile->driver!=quesail::DatabaseKind::DatabricksSql &&
        !quesail::isDistributedPostgres(profile->driver) &&
        !quesail::usesPostgresCatalogDdl(profile->driver) && !quesail::usesStandardMySqlDialect(profile->driver)) {
        showObjectProperties(id, node);
        return;
    }
    if (existing) {
        if (auto *pane = findSourceEditor(id, node, node.kind == "packageBody")) {
            focusSourceEditor(pane);
            if (!pane->loaded && !pane->loading)
                loadSource(pane);
            return;
        }
    } else {
        if (profile->readOnly || profile->http.enabled) return;
        if(node.kind=="trigger" && node.object!=node.name)node.key=node.object;
        if(node.kind!="packageBody")node.object = quesail::isPackageObject(node.kind)?"new_package":node.kind=="sequence" ? "new_sequence" : node.kind=="trigger" ? "new_trigger" : node.kind == "view" ? "new_view" : node.kind == "materializedView" ? "new_materialized_view" :
                      node.kind == "function" ? "new_function" : node.kind=="tdRsma" ? "new_rsma" :
                      node.kind=="streamSource" ? "new_source" : node.kind=="streamSink" ? "new_sink" : "new_procedure";
        if (node.kind != "packageBody" &&
            (quesail::usesOracleSql(quesail::routineSqlKind(profile->driver)) ||
             profile->driver==quesail::DatabaseKind::Dameng || profile->driver==quesail::DatabaseKind::Db2 ||
             profile->driver==quesail::DatabaseKind::H2))
            node.object = node.object.toUpper();
        if (profile->driver==quesail::DatabaseKind::IoTDb && !profile->iotdbTable && node.kind=="view")
            node.object=node.database+".views.new_view";
        node.name = node.object;
        if(node.kind!="trigger")node.key.clear();
        node.detail.clear();
        if (node.schema.isEmpty() && (quesail::usesPostgresTriggers(profile->driver) || (quesail::isSourceRelation(node.kind) && quesail::usesPostgresCompatibleSql(profile->driver)))) node.schema = "public";
        if (node.kind=="view" && node.schema.isEmpty() && profile->driver == quesail::DatabaseKind::H2) node.schema = "PUBLIC";
        if (node.kind=="view" && node.schema.isEmpty() && (profile->driver == quesail::DatabaseKind::SQLite || profile->driver == quesail::DatabaseKind::DuckDb)) node.schema = "main";
        if (node.schema.isEmpty() && profile->driver == quesail::DatabaseKind::SQLServer) node.schema = "dbo";
    }
    if(node.kind=="sequence" && !existing){
        try{quesail::sequenceTemplate(*profile,node);}catch(const std::exception& e){showError("无法新建序列",QString::fromUtf8(e.what()));return;}
    }
    auto* pane = createSourcePane(*profile, node, existing);
    if (existing) loadSource(pane);
}
void MainWindow::loadSource(SourcePane* pane) {
    if (service_.busy() || workspaceCloseFlow_ || sourceWorkspace(pane)->property("closingWorkspace").toBool()) return;
    auto profile=std::find_if(profiles_.begin(),profiles_.end(),[pane](const auto& p){return p.id==pane->profileId;});
    if(profile==profiles_.end() || !promptPassword(*profile))return;
    pane->profile=*profile;
    if(!pane->database.isEmpty() && pane->profile.driver!=quesail::DatabaseKind::SQLite &&
       !quesail::usesOracleSql(pane->profile.driver))pane->profile.database=pane->database;
    if(!service_.sourceDefinition(pane->profile,pane->baseline.node,pane->requestId))return;
    pane->loading=true;
    pane->saving=false;
    sourcePane_=pane;
    refreshWorkspaceActivity();
    pane->message->setText("正在读取完整定义和参数…");
}
void MainWindow::saveSource(SourcePane* pane) {
    if (service_.busy() || workspaceCloseFlow_ || sourceWorkspace(pane)->property("closingWorkspace").toBool() || !pane->loaded || pane->needsReload)
        return;
    const auto node = pane->desiredNode();
    if (node.object.isEmpty()) {
        showError("对象名称为空", "请先填写对象名称");
        return;
    }
    const QPointer<SourcePane> guarded(pane);
    const bool replacesGreatSql = pane->profile.driver == quesail::DatabaseKind::GreatSql &&
        QVersionNumber::fromString(pane->profile.serverVersion) >= QVersionNumber(8,0,32);
    if (pane->baseline.exists && !replacesGreatSql && (quesail::isMySqlFamily(pane->profile.driver) || quesail::routineSqlKind(pane->profile.driver)==quesail::DatabaseKind::MySQL) && (quesail::isRoutineObject(node.kind) || node.kind=="trigger") &&
        quesail::ui::MessageDialog::question(this, node.kind=="trigger"?"重建触发器":"重建 MySQL 例程",
            node.kind=="trigger"?"保存会先核对原定义和执行顺序，再删除并重建触发器。重建期间触发器会短暂不可用；失败时会尝试恢复原定义和顺序。继续保存？":
            "保存会先核对原定义和授权，再删除并重建例程。失败时会尝试恢复，重建期间例程会短暂不可用。继续保存？",
            QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
        return;
    if(pane->baseline.exists && node.kind=="trigger" &&
       (pane->profile.driver==quesail::DatabaseKind::H2 || pane->profile.driver==quesail::DatabaseKind::H2Legacy || pane->profile.driver==quesail::DatabaseKind::Db2) &&
       quesail::ui::MessageDialog::question(this,"修改触发器",quesail::triggerDesignHint(pane->profile.driver)+"\n继续保存？",QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes)return;
    if (pane->baseline.exists && node.kind=="materializedView" && pane->profile.driver==quesail::DatabaseKind::Oscar &&
        quesail::ui::MessageDialog::question(this,"重建物化视图",
            "保存会在可串行化事务内核对并重建物化视图，同时重新计算数据。存在依赖或设置变化时会取消。继续保存？",
            QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)!=QMessageBox::Yes)
        return;
    if (!guarded) return;
    const auto target = databaseToolProfile(pane->profileId, node);
    if (!target || !guarded || sourceWorkspace(pane)->property("closingWorkspace").toBool() ||
        !service_.saveSource(*target, pane->baseline, node, pane->editor->toPlainText(), false, pane->requestId))
        return;
    pane->profile = *target;
    pane->saving = true;
    pane->loading = false;
    sourcePane_ = pane;
    refreshWorkspaceActivity();
    pane->message->setText("正在保存对象定义…");
}
void MainWindow::showObjectProperties(const QString& id, const quesail::CatalogNode& node) {
    if (service_.busy()) return;
    const auto target = databaseToolProfile(id, node);
    if (!target || !quesail::supportsObjectProperties(target->driver, node.kind)) return;
    auto* dialog = new quesail::ui::ObjectDetailsDialog(*target, node, this);
    const auto request = QUuid::createUuid().toString(QUuid::Id128);
    connect(&service_, &quesail::QueryService::objectDetailsCompleted, dialog,
            [dialog, request](const QString& done, const quesail::CatalogObjectDetails& details) {
                if (done == request) dialog->showDetails(details);
            });
    if (!service_.objectDetails(*target, node, request)) {
        dialog->deleteLater();
        return;
    }
    refreshWorkspaceActivity();
    dialog->show();
}

void MainWindow::materializedViewSettingsDialog(const QString& id, const quesail::CatalogNode& node) {
    using Change = quesail::CatalogObjectChange;
    namespace ui = quesail::ui;
    namespace appearance = ui::databaseActionForm;
    if (service_.busy() || workspaceCloseFlow_) return;
    const auto profile = databaseToolProfile(id, node);
    if (!profile || profile->readOnly || profile->http.enabled) return;
    const auto changes = quesail::materializedViewSettings(profile->driver,node);
    if (node.kind != "materializedView" || changes.isEmpty()) return;

    class SettingsDialog final : public ui::Dialog {
    public:
        using ui::Dialog::Dialog;
        bool saving = false;
        void reject() override { if (!saving) ui::Dialog::reject(); }
    } dialog(this);
    dialog.setObjectName("materializedViewSettingsDialog");
    dialog.setProperty("databaseAction", true);
    dialog.setWindowTitle("设置物化视图");
    dialog.resize(620, 442);
    auto* layout = appearance::layout(dialog, "设置物化视图", node.schema + " / " + node.object, "sliders-horizontal");
    auto* form = ui::connectionForm::section(layout, "设置", "database");
    auto* option = new ui::Select;
    option->setObjectName("materializedViewSetting");
    for (const auto change : changes)
        option->addItem(quesail::materializedViewSettingName(change), int(change));
    form->addRow("属性", option);
    auto* inputs = new QStackedWidget;
    auto* name = new ui::TextInput;
    name->setObjectName("materializedViewSettingName");
    auto* comment = new ui::MultiLineInput;
    comment->setObjectName("materializedViewSettingComment");
    comment->setMaximumHeight(82);
    auto* choice = new ui::Select;
    choice->setObjectName("materializedViewSettingChoice");
    inputs->addWidget(name);
    inputs->addWidget(comment);
    inputs->addWidget(choice);
    form->addRow("值", inputs);
    auto* preview = appearance::sqlPreview(layout, profile->driver, "materializedViewSettingsSql");
    auto* status = appearance::message("正在读取当前设置…");
    status->setObjectName("materializedViewSettingsStatus");
    layout->addWidget(status);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel);
    auto* apply = buttons->button(QDialogButtonBox::Save);
    apply->setText("保存修改");
    apply->setObjectName("applyMaterializedViewSettings");
    apply->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setText("取消");
    layout->addWidget(buttons);
    connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);

    QVariantMap current;
    bool loading = true;
    const auto selected = [=] { return static_cast<Change>(option->currentData().toInt()); };
    const auto value = [=] {
        if (inputs->currentWidget() == choice) return choice->currentData().toString();
        if (inputs->currentWidget() == comment) return comment->toPlainText();
        return name->text().trimmed();
    };
    const auto rebuild = [&] {
        apply->setEnabled(false);
        preview->clear();
        if (loading) return;
        const auto property = selected();
        const auto target = value();
        try {
            auto previewNode = node;
            if (current.contains("refreshInterval"))
                previewNode.tableProperties["refreshInterval"] = current.value("refreshInterval");
            preview->setPlainText(quesail::catalogObjectChangeSql(*profile, previewNode, property, target) + ";");
            const bool existingSchedule = current.contains("scheduleId") || current.value("multipleSchedules").toBool();
            const bool canCreateSchedule = property != Change::CreateMaterializedViewSchedule ||
                (current.value("scheduleVisible").toBool() && !existingSchedule);
            apply->setEnabled(!dialog.saving && canCreateSchedule &&
                (target != current.value(quesail::materializedViewSettingKey(property)).toString() ||
                 (property == Change::SetMaterializedViewRefreshInterval && current.value("refreshMode") == "NO")));
        } catch (const std::exception& error) {
            preview->setPlaceholderText(QString::fromUtf8(error.what()));
        }
    };
    const auto populate = [&] {
        const QSignalBlocker blockName(name), blockComment(comment), blockChoice(choice);
        const auto property = selected();
        const auto prior = current.value(quesail::materializedViewSettingKey(property)).toString();
        choice->clear();
        if (property == Change::SetContinuousAggregateMode) {
            choice->addItem("仅已物化数据","true");
            choice->addItem("实时聚合","false");
        } else if (property == Change::SetMaterializedViewRefreshMethod) {
            if (profile->driver != quesail::DatabaseKind::YashanDb) choice->addItem("快速（FAST）", "FAST");
            choice->addItem("完全（COMPLETE）", "COMPLETE");
            choice->addItem("强制（FORCE）", "FORCE");
            if (quesail::usesSchemaOnlyJdbc(profile->driver)) choice->addItem("从不刷新", "NEVER");
        } else if (property == Change::SetMaterializedViewRefreshMode) {
            if (profile->driver==quesail::DatabaseKind::Redshift) {
                choice->addItem("自动刷新","YES");
                choice->addItem("手动刷新","NO");
            } else if (usesTranswarpWarehouse(profile->driver)) {
                choice->addItem("立即（IMMEDIATE）","IMMEDIATE");
                choice->addItem("延迟（DEFERRED）","DEFERRED");
            } else {
                choice->addItem("按需（ON DEMAND）", "DEMAND");
                choice->addItem("提交时（ON COMMIT）", "COMMIT");
            }
        } else if (property == Change::SetMaterializedViewRewrite) {
            if (profile->driver!=quesail::DatabaseKind::Oscar) choice->addItem("启用", "Y");
            choice->addItem("禁用", "N");
        } else if (property == Change::SetMaterializedViewNestedRefresh) {
            choice->addItem("独立刷新", "INDIVIDUAL");
            choice->addItem("级联非一致刷新", "INCONSISTENT");
            choice->addItem("级联一致刷新", "CONSISTENT");
        } else if (property == Change::SetMaterializedViewTaskState) {
            if (profile->driver == quesail::DatabaseKind::PolarDbX) {
                const auto id = current.value("scheduleId").toString();
                if (id.isEmpty()) choice->addItem("无可操作的定时刷新任务",QString{});
                else {
                    choice->addItem("暂停定时刷新","PAUSE:"+id);
                    choice->addItem("恢复定时刷新","CONTINUE:"+id);
                }
            } else {
                choice->addItem("暂停定时刷新", "STOP");
                choice->addItem("恢复定时刷新", "RESTART");
            }
        } else if (property == Change::SetMaterializedViewLogging) {
            choice->addItem("记录日志", "LOGGING");
            choice->addItem("最少日志", "NOLOGGING");
        }
        if (choice->count()) {
            inputs->setCurrentWidget(choice);
            choice->setCurrentIndex(choice->findData(prior));
        } else if (property == Change::SetMaterializedViewComment) {
            inputs->setCurrentWidget(comment);
            comment->setPlainText(prior);
        } else {
            inputs->setCurrentWidget(name);
            name->setText(prior);
            name->setPlaceholderText(property == Change::SetMaterializedViewParallel
                ? (profile->driver == quesail::DatabaseKind::OceanBaseOracle ? "正整数" : "正整数或 DEFAULT")
                : property == Change::CreateMaterializedViewSchedule ? "Quartz Cron，例如 0 0 3 * * ?"
                : property == Change::SetMaterializedViewRefreshInterval ? "60–86400 或 DEFAULT" : QString{});
        }
        rebuild();
    };
    connect(option, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, populate);
    connect(choice, qOverload<int>(&QComboBox::currentIndexChanged), &dialog, rebuild);
    connect(comment, &QPlainTextEdit::textChanged, &dialog, rebuild);
    connect(name, &QLineEdit::textChanged, &dialog, rebuild);
    const auto details = QUuid::createUuid().toString(QUuid::Id128);
    connect(&service_, &quesail::QueryService::objectDetailsCompleted, &dialog,
            [&](const QString& request, const quesail::CatalogObjectDetails& result) {
        if (request != details) return;
        current = result.settings;
        loading = false;
        if (current.isEmpty())
            status->setText(QString("未读取到当前设置。%1").arg(result.error));
        else
            status->clear();
        status->setVisible(!status->text().isEmpty());
        populate();
        refreshWorkspaceActivity();
    });
    const auto save = QUuid::createUuid().toString(QUuid::Id128);
    connect(apply, &QPushButton::clicked, &dialog, [&] {
        auto target = node;
        if (current.contains("refreshInterval"))
            target.tableProperties["refreshInterval"] = current.value("refreshInterval");
        if (!service_.changeObject(*profile, target, selected(), save, value())) {
            status->setText("请等待当前数据库操作完成。");
            status->show();
            return;
        }
        dialog.saving = true;
        option->setEnabled(false);
        inputs->setEnabled(false);
        buttons->setEnabled(false);
        status->setText("正在保存设置…");
        status->show();
        refreshWorkspaceActivity();
    });
    connect(&service_, &quesail::QueryService::objectChangeCompleted, &dialog,
            [&](const QString& request, const quesail::CatalogObjectChangeResult& result) {
        if (request != save) return;
        dialog.saving = false;
        if (result.applied) {
            status_->setText("物化视图设置已保存");
            navigation_->queueRefresh(id);
            dialog.accept();
        } else {
            option->setEnabled(true);
            inputs->setEnabled(true);
            buttons->setEnabled(true);
            status->setText(result.cancelled ? QString("操作已停止，请刷新目录核对状态。") : result.error);
            status->show();
            rebuild();
        }
        refreshWorkspaceActivity();
    });
    rebuild();
    if (!service_.objectDetails(*profile, node, details))
        return;
    dialog.exec();
}

void MainWindow::changeObject(const QString& id, const quesail::CatalogNode& node,
                              quesail::CatalogObjectChange change) {
    using Change = quesail::CatalogObjectChange;
    if (service_.busy() || workspaceCloseFlow_) return;
    const auto saved = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                    [&](const auto& profile) { return profile.id == id; });
    if (saved == profiles_.cend()) return;
    const auto previewProfile = quesail::scopeDatabase(*saved, node);
    const auto matches = [id, node, driver = previewProfile.driver](const SourcePane& pane) {
        const auto& stable = pane.baseline.node;
        return (pane.baseline.exists || (quesail::isPackageObject(stable.kind) && quesail::isPackageObject(node.kind))) && pane.profileId == id && (stable.kind == node.kind || (quesail::isPackageObject(stable.kind) && quesail::isPackageObject(node.kind) && (node.kind!="packageBody" || stable.kind=="packageBody"))) &&
            stable.database == node.database && stable.schema == node.schema && stable.object == node.object &&
            ((!quesail::usesNativePostgres(driver) && !quesail::genericJdbcPostgresObject(node)) || !quesail::isRoutineObject(node.kind) ||
             stable.key == node.key);
    };
    const auto hasDirtyDraft = [&] {
        for (int i = 0; i < tabs_->count(); ++i) {
            auto* widget = tabs_->widget(i);
            for (auto *pane : sourceEditors(widget))
                if (matches(*pane) && pane->dirty())
                    return true;
            if (auto* pane = qobject_cast<DataPane*>(widget); pane && pane->matchesTable(id,node) && pane->dirty())
                return true;
            if (auto* pane = qobject_cast<TablePane*>(widget); pane && pane->matchesTable(id,node) && pane->dirty())
                return true;
        }
        return false;
    };
    if (change != Change::Compile && change != Change::RefreshMaterializedView && hasDirtyDraft()) {
        showError("还有未保存的定义", "请先处理此对象的定义草稿。");
        return;
    }
    try {
        QString newName;
        if (change==Change::Rename) {
            const auto chosen = quesail::ui::chooseObjectName(this,previewProfile,node);
            if (!chosen) return;
            newName = *chosen;
        }
        const auto submit = [&](quesail::ui::ObjectDropFinished finished) -> bool {
            const auto target = databaseToolProfile(id, node);
            if (!target || service_.busy() || workspaceCloseFlow_ || target->driver != previewProfile.driver ||
                (change != Change::Compile && change != Change::RefreshMaterializedView && hasDirtyDraft()))
                return false;
            const auto request = QUuid::createUuid().toString(QUuid::Id128);
            if (!service_.changeObject(*target, node, change, request, newName)) return false;
            auto completion = std::make_shared<QMetaObject::Connection>();
            *completion = connect(&service_, &quesail::QueryService::objectChangeCompleted, this,
                [this, request, completion, change, id, node, matches, newName, finished = std::move(finished), driver = target->driver](const QString& done, const quesail::CatalogObjectChangeResult& result) {
                    if (done != request) return;
                    disconnect(*completion);
                    if (result.applied || result.cancelled) navigation_->queueRefresh(id);
                    if(change==Change::RefreshMaterializedView && (result.applied || result.cancelled))
                        for(int i=0;i<tabs_->count();++i)if(auto* data=qobject_cast<DataPane*>(tabs_->widget(i));data && data->matchesTable(id,node))data->invalidateTable();
                    if (result.cancelled) status_->setText("操作已停止，正在刷新目录核对");
                    else if (!result.error.isEmpty()) {
                        status_->setText(change==Change::RefreshMaterializedView ? "刷新数据失败" : change==Change::Compile ? "编译失败" : change==Change::Rename ? "重命名失败" : change==Change::EnableTrigger || change==Change::DisableTrigger ? "触发器状态修改失败" : "删除失败");
                        if (!finished) showError(status_->text(), result.error +
                                  (result.diagnostics.isEmpty() ? QString{} : "\n" + result.diagnostics));
                    } else if (change == Change::Compile) {
                        status_->setText(driver==quesail::DatabaseKind::SQLServer
                            ? "已标记，下次运行时重新编译" :
                            driver==quesail::DatabaseKind::Db2 ? (node.kind=="packageBody" ? "Db2 包体已重新编译" : "Db2 对象已通过重验证") :
                            (quesail::usesUpstreamPostgres(driver) || driver==quesail::DatabaseKind::YugabyteDb) ?
                                "服务器已验证例程定义" :
                            (driver==quesail::DatabaseKind::IvorySql || driver==quesail::DatabaseKind::OpenGauss) ? "服务器已验证定义" :
                            driver==quesail::DatabaseKind::PolarDbPostgres && !quesail::isPackageObject(node.kind) &&
                                !quesail::isPackageMember(node) ? "服务器已处理例程定义" : "服务器已编译对象");
                        if (!result.diagnostics.isEmpty()) showError("服务器编译信息", result.diagnostics);
                    } else if(result.applied && (change==Change::EnableTrigger || change==Change::DisableTrigger)){status_->setText(change==Change::EnableTrigger?"触发器已启用":"触发器已禁用");
                    } else if(result.applied && change==Change::RefreshMaterializedView){
                        status_->setText("物化视图数据已刷新，数据页请重新读取");
                    } else if (result.applied) {
                        for (int i = tabs_->count() - 1; i >= 0; --i) {
                            auto* pane = tabs_->widget(i);
                            const auto sources = sourceEditors(pane);
                            const bool sourceMatches = std::any_of(sources.cbegin(), sources.cend(),
                                [&](auto *source) { return matches(*source); });
                            const bool matchingDraft = std::any_of(sources.cbegin(), sources.cend(),
                                [&](auto *source) { return matches(*source) && source->dirty(); });
                            auto* data = qobject_cast<DataPane*>(pane);
                            auto *split = dynamic_cast<PackageSplitPane *>(pane);
                            if (split && node.kind == "packageBody" && sourceMatches && !matchingDraft) {
                                split->clearDeletedBody();
                            } else if ((sourceMatches && !matchingDraft) ||
                                (data && quesail::isSourceRelation(node.kind) && data->matchesTable(id, node) && !data->dirty())) {
                                tabs_->removeTab(i);
                                pane->deleteLater();
                            } else if (change==Change::Rename) {
                                if (data && data->matchesTable(id,node)) data->invalidateTable();
                                if (auto* table = qobject_cast<TablePane*>(pane); table && table->matchesTable(id,node))
                                    table->invalidateTable();
                            }
                        }
                        status_->setText(change==Change::Rename ? "已重命名为 " + newName : QString("对象已删除"));
                        if (tabs_->count() == 0) newQuery();
                    }
                    refreshWorkspaceActivity();
                    if (finished) finished(result);
                    emit queryFinished();
                });
            refreshWorkspaceActivity();
            status_->setText(change==Change::RefreshMaterializedView ? "正在刷新物化视图数据…" : change==Change::Compile ? "正在编译对象…" : change==Change::Rename ? "正在重命名对象…" : change==Change::EnableTrigger ? "正在启用触发器…" : change==Change::DisableTrigger ? "正在禁用触发器…" : "正在删除对象…");
            return true;
        };
        if (change == Change::Drop || change == Change::DropCascade) {
            const auto preview = quesail::catalogObjectChangeSql(previewProfile, node, change);
            quesail::ui::confirmObjectDrop(this, previewProfile, node, change, preview, submit);
        } else {
            if (change != Change::Rename &&
                !(previewProfile.driver==quesail::DatabaseKind::Trino && change==Change::Compile))
                quesail::catalogObjectChangeSql(previewProfile, node, change);
            submit({});
        }
    } catch (const std::exception& error) {
        showError("无法操作对象", QString::fromUtf8(error.what()));
    }
}

void MainWindow::dropSource(QTreeWidgetItem* item) {
    if (item) changeObject(item->data(0, Qt::UserRole).toString(),
        item->data(0, Qt::UserRole + 2).value<quesail::CatalogNode>(), quesail::CatalogObjectChange::Drop);
}
namespace {
void showRoutineCall(QWidget* parent, const quesail::ConnectionProfile& connection,
                     const quesail::SourceDefinition& definition, bool trace, const QString& trialSql = {}) {
    namespace ui = quesail::ui;
    using Mode = quesail::JdbcRoutineArgumentMode;
    ui::Dialog dialog(parent);
    const bool mysql = quesail::supportsNativeMySqlRoutineCall(connection.driver);
    const bool sqlServer = connection.driver==quesail::DatabaseKind::SQLServer;
    const bool postgresJdbc = quesail::isGenericJdbc(connection.driver) && quesail::genericJdbcPostgresObject(definition.node);
    const bool postgres = postgresJdbc || quesail::usesTypedPgwireValues(connection.driver) || quesail::usesPostgresJdbcBindings(connection.driver);
    const bool db2 = connection.driver==quesail::DatabaseKind::Db2;
    const bool teradata = connection.driver==quesail::DatabaseKind::Teradata;
    const bool trinoTrial = trace && connection.driver==quesail::DatabaseKind::Trino;
    dialog.setObjectName(mysql ? "mysqlRoutineCall" : sqlServer ? "sqlServerRoutineCall" :
        postgres ? "postgresRoutineCall" : db2 ? "db2RoutineCall" : "jdbcRoutineCall");
    dialog.setWindowTitle(QString(trinoTrial ? "试跑函数草稿 " : trace ? "跟踪调用 " : "调用 ") + ((mysql || teradata) ? definition.node.database : definition.node.schema) + "." + definition.node.object);
    dialog.resize(800, 620);
    auto* layout = new QVBoxLayout(&dialog);
    auto* note = new QLabel("调用使用独立会话并自动提交。文本无需加引号，二进制值使用十六进制。");
    if (sqlServer) note->setText(note->text()+" 有声明默认值的输入参数可选择默认值。");
    if (postgres) note->setText(note->text()+" 可省略末尾带默认值的参数。重载例程需要全部输入参数。");
    if (db2) note->setText(note->text()+" Db2 调用使用已选择的签名，需要填写全部输入参数。");
    if (trinoTrial) {
        note->setText("在独立会话中以当前账号权限试跑草稿。参数类型须与原函数一致，文本无需加引号，二进制值使用十六进制。");
    } else if (trace) {
        const auto hint = postgresJdbc ? " 此次调用会收集服务器发回的 NOTICE 和 WARNING。" :
            connection.driver == quesail::DatabaseKind::Redshift
            ? " 此次调用将读取 Redshift 的查询诊断及本次存储过程消息。"
            : quesail::supportsJdbcRoutineTrace(connection.driver)
                ? " 此次调用将收集同一会话中由 DBMS_OUTPUT.PUT_LINE 记录的输出。"
                : " 此次调用会返回服务器会话跟踪。";
        note->setText(note->text()+hint);
    }
    note->setWordWrap(true);
    layout->addWidget(note);
    auto* form = new QWidget;
    auto* fields = new QFormLayout(form);
    struct Input { ui::Select* mode; ui::TextInput* value; };
    QHash<int,Input> inputs;
    for (int row = 0; row < definition.parameters.size(); ++row) {
        const auto& parameter = definition.parameters[row];
        auto* label = new QLabel(parameter.name + " · " + parameter.detail);
        label->setTextFormat(Qt::PlainText);
        if (!quesail::jdbcRoutineInput(parameter)) {
            fields->addRow(label,new QLabel("输出参数"));
            continue;
        }
        auto* controls = new QWidget;
        auto* inputLayout = new QHBoxLayout(controls);
        inputLayout->setContentsMargins(0,0,0,0);
        auto* mode = new ui::Select;
        mode->addItem("值",int(Mode::Value));
        mode->addItem("NULL",int(Mode::Null));
        if (connection.driver != quesail::DatabaseKind::MySQL && !db2 && parameter.tableProperties.value("defaulted").toBool()) {
            mode->addItem("默认值",int(Mode::Default));
            mode->setCurrentIndex(sqlServer || postgres ? 1 : 2);
        } else mode->setCurrentIndex(1);
        auto* value = new ui::TextInput;
        value->setAccessibleName(parameter.name);
        value->setEnabled(false);
        inputLayout->addWidget(mode);
        inputLayout->addWidget(value,1);
        fields->addRow(label,controls);
        inputs.insert(row,{mode,value});
    }
    auto* scroll = new QScrollArea;
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setWidgetResizable(true);
    scroll->setWidget(form);
    scroll->setMaximumHeight(225);
    scroll->setVisible(!definition.parameters.isEmpty());
    layout->addWidget(scroll);
    auto* preview = new SqlEditor;
    preview->setReadOnly(true);
    preview->setSqlToolsEnabled(false,false);
    preview->setHighlightDialect(mysql ? quesail::sql::compiler::Dialect::MySQL :
        sqlServer ? quesail::sql::compiler::Dialect::SQLServer : postgres ? quesail::sql::compiler::Dialect::PostgreSQL :
        db2 ? quesail::sql::compiler::Dialect::Db2 : trinoTrial ? quesail::sql::compiler::Dialect::Trino :
        quesail::sql::compiler::Dialect::Oracle);
    preview->setMaximumHeight(100);
    layout->addWidget(preview);
    auto* results = new QTabWidget;
    results->setObjectName(mysql ? "mysqlRoutineResults" : sqlServer ? "sqlServerRoutineResults" :
        postgres ? "postgresRoutineResults" : db2 ? "db2RoutineResults" : "damengRoutineResults");
    results->hide();
    layout->addWidget(results,1);
    auto* status = new QLabel;
    status->setTextFormat(Qt::PlainText);
    status->setWordWrap(true);
    status->setTextInteractionFlags(Qt::TextSelectableByMouse);
    layout->addWidget(status);
    layout->addStretch();
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Close);
    auto* run = buttons->addButton("执行调用",QDialogButtonBox::ActionRole);
    auto* stop = buttons->addButton("停止",QDialogButtonBox::ActionRole);
    run->setAutoDefault(false);
    stop->setAutoDefault(false);
    stop->setEnabled(false);
    layout->addWidget(buttons);
    QObject::connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);

    QHash<int,quesail::JdbcRoutineArgument> current;
    quesail::Cancellation token;
    const auto update = [&] {
        for (auto it = inputs.cbegin(); it != inputs.cend(); ++it) {
            const auto mode = Mode(it->mode->currentData().toInt());
            it->value->setEnabled(mode == Mode::Value && !token);
            current.insert(it.key(),{mode,it->value->text()});
        }
        try {
            if (trinoTrial) {
                auto draft=definition;
                draft.sql=trialSql;
                preview->setPlainText(quesail::trinoRoutineTrialSql(draft));
                quesail::jdbcRoutineCall(connection.driver,definition,current);
            } else preview->setPlainText(mysql ? quesail::mysqlRoutineCallSql(connection.driver,definition,current) :
                sqlServer ? quesail::sqlServerRoutineCallSql(definition,current) :
                postgres ? quesail::postgresRoutineCallSql(definition,current) :
                quesail::jdbcRoutineCall(connection.driver,definition,current).sql);
            if (!token) status->clear();
            run->setEnabled(!token);
        } catch (const std::exception& e) {
            preview->clear();
            status->setText(QString::fromUtf8(e.what()));
            run->setEnabled(false);
        }
    };
    for (const auto& input : inputs) {
        QObject::connect(input.mode,qOverload<int>(&QComboBox::currentIndexChanged),&dialog,update);
        QObject::connect(input.value,&QLineEdit::textChanged,&dialog,update);
    }
    QObject::connect(stop,&QPushButton::clicked,&dialog,[&] {
        if (token) token->store(true);
        stop->setEnabled(false);
        status->setText("正在停止调用…");
    });
    QObject::connect(run,&QPushButton::clicked,&dialog,[&] {
        if (token) return;
        token=quesail::cancellation();
        run->setEnabled(false);
        stop->setEnabled(true);
        form->setEnabled(false);
        status->setText("正在执行例程…");
        while (results->count()) {
            auto* page=results->widget(0);
            results->removeTab(0);
            page->deleteLater();
        }
        results->hide();
        runDatabaseJob(&dialog,[connection,definition,parameters=current,cancel=token,mysql,sqlServer,postgres,trace,trialSql] {
            if (mysql) return quesail::executeMySqlRoutine(connection,definition,parameters,cancel);
            if (sqlServer) return quesail::executeSqlServerRoutine(connection,definition,parameters,cancel);
            if (postgres) return quesail::executePostgresRoutine(connection,definition,parameters,cancel,trace);
            return quesail::executeJdbcRoutine(connection,definition,parameters,cancel,trace,trialSql);
        },[&](std::optional<quesail::QueryResult> result,const QString& error) {
            const bool cancelled=token && token->load();
            token.reset();
            form->setEnabled(true);
            stop->setEnabled(false);
            update();
            if (cancelled || (result && result->cancelled)) {
                status->setText("调用已停止，请核对例程的执行结果。");
                return;
            }
            if (!result || (!trace && !result->error.isEmpty())) {
                status->setText(result ? result->error : error);
                return;
            }
            const auto callError=result->error;
            bool clipped = false;
            const auto append = [&](quesail::QueryResult part) {
                clipped |= part.truncated || part.cellTruncated;
                if (part.columns.isEmpty()) return;
                const bool traceResult = trace && part.columns.value(0) == "会话跟踪";
                auto* grid = new ui::ObjectGrid;
                auto* model = new ResultModel(grid);
                model->setResult(std::move(part));
                grid->setModel(model);
                ui::configureResultGrid(grid);
                results->addTab(grid, traceResult ? "会话跟踪" : "结果 " + QString::number(results->count()+1));
            };
            auto more = std::move(result->moreResults);
            append(std::move(*result));
            for (auto& part : more) append(std::move(part));
            results->setVisible(results->count() > 0);
            if (trace && postgres && results->count())
                results->setTabText(results->count()-1, "会话跟踪");
            status->setText(!callError.isEmpty() ? callError :
                clipped ? "调用完成，部分结果超过缓存上限。" : "调用完成。");
        });
    });
    update();
    dialog.exec();
    if (token) token->store(true);
}

QString prepareOracleCall(QWidget* parent, const quesail::ConnectionProfile& profile,
                          const quesail::SourceDefinition& routine) {
    namespace ui = quesail::ui;
    ui::Dialog dialog(parent);
    dialog.setObjectName("oracleRoutineCall");
    dialog.setWindowTitle(QString("调用 %1.%2").arg(routine.node.schema, routine.node.object));
    dialog.resize(730, 550);
    auto* layout = new QVBoxLayout(&dialog);
    auto* note = new QLabel("填写 SQL 值或表达式。文本值使用单引号，留空传入 NULL。");
    note->setWordWrap(true);
    layout->addWidget(note);

    auto* form = new QWidget;
    auto* fields = new QFormLayout(form);
    fields->setFieldGrowthPolicy(QFormLayout::AllNonFixedFieldsGrow);
    QHash<int, ui::TextInput*> inputs;
    for (int i = 0; i < routine.parameters.size(); ++i) {
        const auto& parameter = routine.parameters[i];
        auto* label = new QLabel(parameter.name + " · " + parameter.detail);
        label->setTextFormat(Qt::PlainText);
        if (!quesail::oracleRoutineInput(parameter)) {
            fields->addRow(label, new QLabel("调用后返回"));
            continue;
        }
        auto* input = new ui::TextInput;
        input->setAccessibleName(parameter.name);
        input->setPlaceholderText("NULL");
        if (parameter.tableProperties.value("defaulted").toBool()) {
            input->setText("DEFAULT");
            input->setToolTip("DEFAULT 使用例程声明的默认值");
        }
        label->setBuddy(input);
        fields->addRow(label, input);
        inputs.insert(i, input);
    }
    if (!routine.parameters.isEmpty()) {
        auto* scroll = new QScrollArea;
        scroll->setWidget(form);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setMaximumHeight(210);
        layout->addWidget(scroll);
    } else {
        form->setParent(&dialog);
        form->hide();
    }

    auto* preview = new SqlEditor;
    preview->setSqlToolsEnabled(false, false);
    preview->setHighlightDialect(quesail::sql::compiler::Dialect::Oracle);
    preview->setReadOnly(true);
    layout->addWidget(preview, 1);
    auto* feedback = new QLabel;
    feedback->setTextFormat(Qt::PlainText);
    feedback->setWordWrap(true);
    layout->addWidget(feedback);
    auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
    auto* open = buttons->button(QDialogButtonBox::Ok);
    open->setText("在查询中打开");
    layout->addWidget(buttons);
    QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, &QDialog::accept);
    QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
    QString sql;
    const auto update = [&] {
        QHash<int, QString> values;
        for (auto it = inputs.cbegin(); it != inputs.cend(); ++it) values.insert(it.key(), it.value()->text());
        try {
            sql = quesail::oracleRoutineCallSql(profile, routine, values);
            feedback->clear();
        } catch (const std::exception& error) {
            sql.clear();
            feedback->setText(QString::fromUtf8(error.what()));
        }
        preview->setPlainText(sql);
        open->setEnabled(!sql.isEmpty());
    };
    for (auto* input : inputs)
        QObject::connect(input, &QLineEdit::textChanged, &dialog, update);
    update();
    return dialog.exec() == QDialog::Accepted ? sql : QString{};
}
}

void MainWindow::callSource(SourcePane* pane, bool trace) {
    const bool trinoTrial = trace && pane->profile.driver==quesail::DatabaseKind::Trino;
    if (tabs_->indexOf(pane) < 0 ||
        (trinoTrial ? !pane->canTrialTrinoDraft() : !pane->run->isEnabled())) return;
    const auto& node = pane->baseline.node;
    if (quesail::isSourceRelation(node.kind)) {
        QTreeWidgetItem item;
        item.setData(0, Qt::UserRole, pane->profileId);
        item.setData(0, Qt::UserRole + 2, QVariant::fromValue(node));
        openObject(&item, false);
        return;
    }
    if ((quesail::isGenericJdbc(pane->profile.driver) && quesail::genericJdbcPostgresObject(node)) ||
        quesail::usesSchemaOnlyJdbc(pane->profile.driver) || pane->profile.driver==quesail::DatabaseKind::SunDb ||
        pane->profile.driver==quesail::DatabaseKind::Oscar || pane->profile.driver==quesail::DatabaseKind::XuguDb ||
        pane->profile.driver==quesail::DatabaseKind::Redshift || pane->profile.driver==quesail::DatabaseKind::Trino ||
        pane->profile.driver==quesail::DatabaseKind::Db2 ||
        (pane->profile.driver==quesail::DatabaseKind::Teradata && node.kind=="procedure") ||
        pane->profile.driver==quesail::DatabaseKind::Derby ||
        pane->profile.driver==quesail::DatabaseKind::SQLServer ||
        quesail::usesTypedPgwireValues(pane->profile.driver) || quesail::usesPostgresJdbcBindings(pane->profile.driver) || quesail::supportsNativeMySqlRoutineCall(pane->profile.driver)) {
        if (auto target = databaseToolProfile(pane->profileId,node)) {
            if (target->readOnly || target->http.enabled) {
                showError("无法调用例程","例程调用需要可写的数据库连接。");
                return;
            }
            showRoutineCall(this,*target,pane->baseline,trace,trinoTrial ? pane->editor->toPlainText() : QString{});
        }
        return;
    }
    try {
        const auto sql = quesail::usesOracleSql(pane->profile.driver)
            ? prepareOracleCall(pane, pane->profile, pane->baseline)
            : quesail::sourceCallSql(pane->profile, pane->baseline);
        if (!sql.isEmpty())
            newQuery(sql, pane->profileId, pane->database, quesail::WorkspaceTabKind::Query, pane->node.schema);
    } catch (const std::exception& error) {
        showError("无法生成调用 SQL", QString::fromUtf8(error.what()));
    }
}

void MainWindow::openTriggerFunction(const QString& id,const quesail::CatalogNode& node){
    if(service_.busy())return;
    auto target=databaseToolProfile(id,node);
    if (!target) return;
    const bool generic=quesail::isGenericJdbc(target->driver) && quesail::genericJdbcPostgresObject(node);
    if (!generic && !quesail::usesPostgresTriggers(target->driver)) return;
    if (generic) target->advanced.initialSql.clear();
    runDatabaseJob(this,[target=*target,node,generic]{
        auto db=quesail::connectDatabase(target);const auto cancel=quesail::cancellation();
        const auto d=generic ? quesail::readSourceDefinition(*db,target,node,cancel)
                             : quesail::readTriggerDefinition(*db,target,node,cancel);
        const auto oid=d.creationContext["functionOid"].toString();
        if(!QRegularExpression("^[0-9]+$").match(oid).hasMatch())throw std::runtime_error("无法定位触发函数");
        if (generic) {
            auto function=d.node;
            function.kind="function";
            function.schema=d.creationContext["functionSchema"].toString();
            function.object=function.name=d.creationContext["functionName"].toString();
            function.key=oid;
            return quesail::readSourceDefinition(*db,target,function,cancel).sql;
        }
        auto sql="SELECT pg_get_functiondef("+oid+"::oid)";
        if (target.driver==quesail::DatabaseKind::CockroachDb) {
            auto function=d.node;
            function.kind="function";
            function.schema=d.creationContext["functionSchema"].toString();
            function.object=function.name=d.creationContext["functionName"].toString();
            function.key=oid;
            sql=quesail::definitionSql(target,function);
        }
        const auto r=db->execute(sql,{1,2*1024*1024,1024*1024},cancel);
        if(!r.error.isEmpty())throw std::runtime_error(r.error.toStdString());
        if(r.truncated || r.cellTruncated || r.rows.size()!=1 || r.rows[0][0].toString().isEmpty())throw std::runtime_error("未能读取完整触发函数");
        return r.rows[0][0].toString();
    },[this,id,node](std::optional<QString> sql,const QString& error){
        if(!sql){showError("读取触发函数失败",error);return;}
        newQuery(*sql,id,node.database,quesail::WorkspaceTabKind::Definition,node.schema);
    });
}

void MainWindow::withPackageBody(const QString &id, const quesail::CatalogNode &package,
                         std::function<void(quesail::CatalogNode, bool)> open) {
    if (service_.busy() || workspaceCloseFlow_)
        return;
    auto body = package;
    body.kind = "packageBody";
    body.name = "包体";
    body.expandable = false;
    if (auto *editor = findSourceEditor(id, body, true)) {
        open(body, editor->baseline.exists);
        return;
    }
    if (package.kind == "packageBody") {
        open(body, true);
        return;
    }
    const auto target = databaseToolProfile(id, package);
    if (!target)
        return;
    auto parent = package;
    parent.kind = "package";
    const auto request = QUuid::createUuid().toString(QUuid::Id128);
    auto connection = std::make_shared<QMetaObject::Connection>();
    *connection = connect(&service_, &quesail::QueryService::catalogCompleted, this,
        [this, body, request, connection, open = std::move(open)]
        (const QString &done, const quesail::CatalogResult &result) {
            if (done != request)
                return;
            disconnect(*connection);
            if (result.cancelled || workspaceCloseFlow_)
                return;
            if (!result.error.isEmpty()) {
                showError("无法读取包体目录", result.error);
                return;
            }
            const auto found = std::find_if(result.nodes.cbegin(), result.nodes.cend(),
                [](const auto &node) { return node.kind == "packageBody"; });
            if (found != result.nodes.cend()) {
                open(*found, true);
                return;
            }
            auto draft = body;
            const auto spec = std::find_if(result.nodes.cbegin(), result.nodes.cend(),
                [](const auto &node) { return node.kind == "packageSpec"; });
            if (spec != result.nodes.cend())
                draft.tableProperties["mariaPackagePsm"] =
                    spec->tableProperties.value("mariaPackagePsm").toBool();
            open(draft, false);
        });
    if (!service_.catalog(*target, parent, request))
        disconnect(*connection);
    refreshWorkspaceActivity();
}

void MainWindow::openPackageBody(const QString &id, const quesail::CatalogNode &body) {
    auto package = body;
    package.kind = "package";
    withPackageBody(id, package, [this, id](const quesail::CatalogNode &node, bool exists) {
        if (auto *pane = findSourceEditor(id, node, true)) {
            focusSourceEditor(pane);
            if (!pane->loaded && !pane->loading)
                loadSource(pane);
        } else {
            openSource(id, node, exists);
        }
    });
}

void MainWindow::openPackageSplit(const QString &id, const quesail::CatalogNode &package) {
    withPackageBody(id, package, [this, id, package](const quesail::CatalogNode &bodyNode, bool bodyExists) {
        const auto profile = std::find_if(profiles_.cbegin(), profiles_.cend(),
            [&](const auto &entry) { return entry.id == id; });
        if (profile == profiles_.cend() || !quesail::supportsPackages(profile->driver) ||
            service_.busy() || workspaceCloseFlow_)
            return;
        auto specNode = package;
        specNode.kind = "packageSpec";
        specNode.name = "包头";
        specNode.expandable = false;
        specNode.key.clear();
        auto *spec = findSourceEditor(id, specNode);
        auto *body = findSourceEditor(id, bodyNode, true);
        if (auto *split = dynamic_cast<PackageSplitPane *>(sourceWorkspace(spec))) {
            auto *selected = package.kind == "packageBody" ? split->body : split->spec;
            focusSourceEditor(selected);
            if (!selected->loaded && !selected->dirty())
                loadSource(selected);
            return;
        }
        if (!spec)
            spec = createSourcePane(*profile, specNode, true, false);
        if (!body) {
            body = createSourcePane(*profile, bodyNode, bodyExists, false);
            if (!bodyExists && (profile->readOnly || profile->http.enabled)) {
                quesail::SourceDefinition missing;
                missing.node = bodyNode;
                missing.creationContext["readOnlyDefinition"] = true;
                body->acceptDefinition(missing);
                body->message->setText("此包没有包体。当前连接仅供读取。");
            }
        }
        addPackageSplitTab(spec, body);
        focusSourceEditor(package.kind == "packageBody" ? body : spec);
        if (!spec->loaded && !body->loaded) {
            loadSource(spec);
            if (spec->loading) {
                const QPointer<SourcePane> pending(body);
                const auto request = spec->requestId;
                auto connection = std::make_shared<QMetaObject::Connection>();
                *connection = connect(&service_, &quesail::QueryService::sourceDesignCompleted, body,
                    [this, pending, request, connection](const QString &done, const quesail::SourceDesignResult &result) {
                        if (done != request)
                            return;
                        disconnect(*connection);
                        if (!result.cancelled)
                            QTimer::singleShot(0, this, [this, pending] {
                                if (pending && tabs_->indexOf(sourceWorkspace(pending)) >= 0 && !pending->loaded)
                                    loadSource(pending);
                            });
                    });
            }
        } else if (!spec->loaded) {
            loadSource(spec);
        } else if (!body->loaded) {
            loadSource(body);
        }
    });
}

void MainWindow::recoverPackageBodyDrafts(SourcePane *origin, const QVector<quesail::SourceDefinition> &drafts) {
    const QPointer<QWidget> current = tabs_->currentWidget();
    for (const auto &draft : drafts) {
        auto *target = findSourceEditor(origin->profileId, draft.node, true);
        const bool keepEditor = target && target->loaded && target->dirty();
        if (!target)
            target = createSourcePane(origin->profile, draft.node, false);
        target->recoverPackageDraft(draft, keepEditor);
    }
    if (current)
        tabs_->setCurrentWidget(current);
}

void MainWindow::sequenceDialog(const QString &id, quesail::CatalogNode node, bool existing) {
    if (service_.busy() || workspaceCloseFlow_) return;
    node.kind = "sequence";
    auto target = databaseToolProfile(id,node);
    if (!target || !quesail::supportsSequences(*target)) return;
    if (!existing) {
        if (target->readOnly || target->http.enabled) return;
        node.name = node.object = "new_sequence";
        node.key.clear(); node.detail.clear(); node.tableProperties.clear(); node.expandable = false;
        using K = quesail::DatabaseKind;
        if (node.schema.isEmpty()) {
            if (quesail::usesNativePostgres(target->driver) || quesail::usesPostgresCompatibleSql(target->driver) ||
                (quesail::nativeWireProfile(target->driver) && quesail::nativeWireProfile(target->driver)->protocol==K::PostgreSQL)) node.schema="public";
            else if (target->driver==K::SQLServer) node.schema="dbo";
            else if (target->driver==K::H2 || target->driver==K::H2Legacy || target->driver==K::HsqlDb) node.schema="PUBLIC";
            else if (target->driver==K::Derby) node.schema=target->user.isEmpty()?QString("APP"):target->user.toUpper();
            else if (quesail::usesOracleSql(target->driver) || quesail::usesSchemaOnlyJdbc(target->driver) || target->driver==K::Db2) node.schema=target->user.toUpper();
        }
    }
    SequenceDialog dialog(*target,node,existing,this);
    QString request;
    bool saving = false;
    connect(&service_, &quesail::QueryService::sourceDesignCompleted, &dialog,
        [this,&dialog,&request,&saving](const QString &done, const quesail::SourceDesignResult &result) {
            if (done!=request) return;
            if (saving) dialog.showResult(result);
            else if (!result.error.isEmpty() || result.cancelled || !result.definition.exists)
                dialog.loadFailed(result.cancelled?QString("读取已停止，可重新读取。"):result.error.isEmpty()?QString("序列不存在或无权读取。"):result.error);
            else dialog.acceptDefinition(result.definition);
            refreshWorkspaceActivity();
        });
    connect(&dialog,&SequenceDialog::reloadRequested,&dialog,[this,&dialog,&request,&saving,target] {
        if (service_.busy()) return;
        request=QUuid::createUuid().toString(QUuid::Id128); saving=false;
        if (service_.sourceDefinition(*target,dialog.desiredNode(),request)) {
            dialog.setBusy(true); refreshWorkspaceActivity();
        } else dialog.loadFailed("暂时无法读取，请稍后重试。");
    });
    connect(&dialog,&SequenceDialog::executeRequested,&dialog,[this,&dialog,&request,&saving,target] {
        if (service_.busy()) return;
        // Submit the immutable, displayed SQL; the worker rechecks the baseline.
        const auto sql=dialog.previewSql();
        request=QUuid::createUuid().toString(QUuid::Id128); saving=true;
        if (service_.saveSource(*target,dialog.baseline(),dialog.desiredNode(),sql,false,request)) {
            dialog.setBusy(true); refreshWorkspaceActivity();
        }
    });
    connect(&dialog,&SequenceDialog::cancelRequested,&service_,&quesail::QueryService::cancel);
    if (existing) emit dialog.reloadRequested();
    dialog.exec();
    refreshWorkspaceActivity();
    if (!dialog.changedServer()) return;
    const auto changed=dialog.desiredNode();
    for (int i=0;i<tabs_->count();++i)
        for (auto *pane : sourceEditors(tabs_->widget(i)))
            if (pane->profileId==id && pane->node.kind=="sequence" && pane->node.database==changed.database &&
                pane->node.schema==changed.schema && pane->node.object==changed.object) {
                pane->needsReload=true;
                pane->message->setText("序列参数已通过表单操作，请重新读取服务器定义后再保存。未保存的 SQL 草稿已保留。");
                pane->setBusy(false);
            }
    QTimer::singleShot(0,this,[this,id,changed] { navigation_->refreshFolder(id,changed,"sequences"); });
}
