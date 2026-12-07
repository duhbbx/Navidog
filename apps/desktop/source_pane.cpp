#include "navidog/package_design.hpp"
#include "navidog/routine_design.hpp"
#include "navidog/sequence_design.hpp"
#include "navidog/trigger_design.hpp"
#include "source_pane.hpp"
#include "debug_pane.hpp"
#include "navidog/object_management.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/metadata_cache.hpp"
#include "navidog/jdbc_routine_call.hpp"
#include "navidog/risingwave.hpp"
#include "navidog/script_document.hpp"
#include "components.hpp"
#include "editor.hpp"
#include "sql_outline.hpp"
#include "editor_sql_tools.hpp"
#include <QHBoxLayout>
#include <QJsonArray>
#include <QVBoxLayout>
#include <QTableView>
#include <QTabWidget>
#include <QStandardItemModel>
#include <QHeaderView>
#include <QClipboard>
#include <QFileDialog>
#include <QApplication>
#include <QLabel>
#include <QSignalBlocker>
#include <QSplitter>
#include <QUuid>
namespace {
QJsonObject nodeJson(const navidog::CatalogNode& n){return {{"kind",n.kind},{"name",n.name},{"object",n.object},{"database",n.database},{"schema",n.schema},{"key",n.key},{"detail",n.detail},{"tableProperties",QJsonObject::fromVariantMap(n.tableProperties)},{"comment",n.comment}};}
navidog::CatalogNode readNode(QJsonObject v){navidog::CatalogNode n;n.kind=v["kind"].toString();n.name=v["name"].toString();n.object=v["object"].toString();n.database=v["database"].toString();n.schema=v["schema"].toString();n.key=v["key"].toString();n.detail=v["detail"].toString();n.tableProperties=v["tableProperties"].toObject().toVariantMap();n.comment=v["comment"].toString();return n;}
}
SourcePane::SourcePane(const navidog::ConnectionProfile& p,const navidog::CatalogNode& n,bool existing,QWidget* parent):WorkspacePane(parent),profile(p),node(n){
    setObjectName("sourceDesigner");profileId=p.id;database=n.database;requestId=QUuid::createUuid().toString(QUuid::Id128);baseline.node=n;baseline.exists=existing;loaded=!existing;kind=navidog::WorkspaceTabKind::Definition;
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);auto* tools=new QWidget;auto* toolbar=toolbar_=new QHBoxLayout(tools);navidog::ui::compactToolbarRow(toolbar,6,6);save=new navidog::ui::Button("保存","saveSource",navidog::ui::QuickActionIcon::Save);reload=new navidog::ui::Button("重新读取","reloadSource",navidog::ui::QuickActionIcon::Refresh);run=new navidog::ui::Button(navidog::isSourceRelation(n.kind)?"查看数据":(navidog::usesSchemaOnlyJdbc(p.driver) || navidog::supportsNativeMySqlRoutineCall(p.driver))?"调用例程":"生成调用 SQL","callSource");stop=new navidog::ui::Button("停止","stopSource",navidog::ui::QuickActionIcon::Stop);copy=new navidog::ui::Button("复制定义","copySource",navidog::ui::QuickActionIcon::Copy);toolbar->addWidget(save);toolbar->addWidget(reload);
    compile=new navidog::ui::Button("编译","compileSource");
    if (p.driver==navidog::DatabaseKind::Db2) compile->setText(
        n.kind=="packageBody" ? "重新编译包体" :
        navidog::isPackageObject(n.kind) || navidog::isPackageMember(n) ? "重新验证整个包" : "重新验证");
    compile->setVisible(navidog::supportsObjectCompile(p.driver,n.kind) &&
        !(p.driver == navidog::DatabaseKind::MogDb && navidog::isPackageMember(n)));
    compile->setToolTip(p.driver==navidog::DatabaseKind::SQLServer ? "标记服务器上的例程，在下次运行时重新编译" :
        navidog::isInterSystems(p.driver) ? "编译服务器上保存的整个所属类；请先保存本地修改" :
        "编译服务器上的已保存定义；请先保存本地修改");
    toolbar->addWidget(compile);
    properties=new navidog::ui::Button("属性","sourceProperties",navidog::ui::QuickActionIcon::Info);
    toolbar->addWidget(properties);
    connect(compile,&QToolButton::clicked,this,&SourcePane::compileRequested);
    connect(properties,&QToolButton::clicked,this,&SourcePane::propertiesRequested);
    query=new navidog::ui::Button("查询视图","querySource",navidog::ui::QuickActionIcon::NewQuery);
    query->setToolTip("在新查询标签中编辑 SELECT；查询已保存的视图");toolbar->addWidget(query);
    query->setVisible(navidog::isSourceRelation(n.kind));connect(query,&QToolButton::clicked,this,&SourcePane::queryRequested);
    toolbar->addWidget(run);run->setVisible(navidog::isSourceRelation(n.kind) || navidog::isRoutineObject(n.kind));debug=new navidog::ui::Button("调试","debugSource",navidog::ui::QuickActionIcon::Search);debug->setVisible(navidog::isRoutineObject(n.kind));debug->setToolTip("按数据库能力检查环境并启动交互式或辅助调试");toolbar->addWidget(debug);connect(debug,&QToolButton::clicked,this,&SourcePane::debugRequested);toolbar->addWidget(stop);auto* format=format_=new navidog::ui::Button("格式化 SQL","formatSource",navidog::ui::QuickActionIcon::Format);toolbar->addWidget(format);auto* convert=convert_=new navidog::ui::Button("转换 SQL","convertSource",navidog::ui::QuickActionIcon::Compare);toolbar->addWidget(convert);auto *outlineToggle = outlineToggle_ = new navidog::ui::Button("结构导航", "toggleSqlOutline", navidog::ui::QuickActionIcon::Outline);toolbar->addWidget(outlineToggle);connect(convert,&QToolButton::clicked,this,[this]{openSqlTool(EditorSqlTool::Convert);});connect(format,&QToolButton::clicked,this,&SourcePane::formatRequested);if (navidog::isPackageObject(n.kind)) {
        splitButton_ = new navidog::ui::Button("并排编辑", "splitPackageSource");
        connect(splitButton_, &QToolButton::clicked, this, &SourcePane::packageSplitRequested);
        toolbar->addWidget(splitButton_);
    }
    if (n.kind=="materializedView" && navidog::supportsMaterializedViewRevision(p.driver)) {
        materializedViewRevision_=new navidog::ui::Button("另存新版","reviseMaterializedView",navidog::ui::QuickActionIcon::Add);
        toolbar->addWidget(materializedViewRevision_);
        connect(materializedViewRevision_,&QToolButton::clicked,this,&SourcePane::materializedViewRevisionRequested);
    }
    if (p.driver==navidog::DatabaseKind::RisingWave && n.kind=="function") {
        deploymentDefinition_=new navidog::ui::Button("打开部署 SQL","openRisingWaveDeployment",navidog::ui::QuickActionIcon::Open);
        toolbar->addWidget(deploymentDefinition_);
        connect(deploymentDefinition_,&QToolButton::clicked,this,[this] {
            const auto path=QFileDialog::getOpenFileName(this,"打开 RisingWave 部署 SQL",{},"SQL 文件 (*.sql);;所有文件 (*)");
            if (path.isEmpty()) return;
            try {
                const auto document=navidog::readScriptDocument(path,1024*1024);
                const auto definition=navidog::risingWaveDeploymentDefinition(baseline,document.text);
                navidog::ui::Dialog dialog(this);
                dialog.setWindowTitle("部署定义 · "+baseline.node.object);
                dialog.resize(850,560);
                auto* layout=new QVBoxLayout(&dialog);
                auto* metadata=new QLabel("目录签名  "+baseline.node.object+"("+baseline.node.detail+")");
                metadata->setTextFormat(Qt::PlainText);
                metadata->setTextInteractionFlags(Qt::TextSelectableByMouse);
                metadata->setWordWrap(true);
                layout->addWidget(metadata);
                auto* source=new SqlReadOnlyView;
                source->setDatabaseKind(navidog::DatabaseKind::RisingWave);
                source->setSourceSql(definition);
                layout->addWidget(source->withActions(),1);
                auto* buttons=new QDialogButtonBox(QDialogButtonBox::Close);
                connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
                layout->addWidget(buttons);
                dialog.exec();
            } catch (const std::exception& error) {
                message->setText(QString::fromUtf8(error.what()));
            }
        });
    }
    toolbar->addStretch();toolbar->addWidget(copy);layout->addWidget(tools);
    splitToolRow_ = new QWidget;
    splitToolbar_ = new QHBoxLayout(splitToolRow_);
    navidog::ui::compactToolbarRow(splitToolbar_, 6, 6);
    splitToolbar_->addStretch();
    splitToolRow_->hide();
    layout->addWidget(splitToolRow_);
    auto* identity=new QWidget;auto* row=new QHBoxLayout(identity);row->setContentsMargins(12,5,12,8);row->addWidget(new QLabel(navidog::catalogObjectTypeName(n.kind)+"名称"));name=new navidog::ui::TextInput;name->setObjectName("sourceName");name->setMaximumWidth(300);name->setText(n.object);name->setReadOnly(existing || n.kind=="packageBody");row->addWidget(name);auto* context=connectionContext_=new QLabel(p.name+(!n.database.isEmpty()?" / "+n.database:QString{})+(!n.schema.isEmpty() && n.schema!=n.database?" / "+n.schema:QString{}));context->setObjectName("muted");row->addWidget(context);row->addStretch();layout->addWidget(identity);
    auto* tabs=sections_=new QTabWidget;tabs->setObjectName("sourceSections");editor=new SqlEditor;editor->setSqlToolsEnabled(true,true);connect(editor,&SqlEditor::conversionRequested,this,[this]{openSqlTool(EditorSqlTool::Convert);});connect(editor,&SqlEditor::optimizationRequested,this,[this]{openSqlTool(EditorSqlTool::Optimize);});
    auto syntaxProfile=p;
    if (navidog::isGenericJdbc(p.driver)) {
        const auto dialect=navidog::genericJdbcPostgresObject(n) ? navidog::DatabaseKind::PostgreSQL :
            navidog::genericJdbcViewDialect(n);
        if (dialect!=navidog::DatabaseKind::Unknown) {
            syntaxProfile.driver=dialect;
            syntaxProfile.version=syntaxProfile.detectedVersion=navidog::DatabaseVersion::Auto;
            syntaxProfile.serverVersion=n.tableProperties.value("jdbcViewVersion").toString();
        }
    }
    editor->setDatabaseContext(syntaxProfile, n.database, n.schema);
    editor->setObjectName("sourceEditor");editorArea_ = new SqlEditorArea(editor, outlineToggle, true);
    tabs->addTab(editorArea_, "定义");
    connect(outlineToggle, &QToolButton::toggled, tabs, [tabs, area = editorArea_](bool open) {
        if (open) tabs->setCurrentWidget(area);
    });auto* parameterPage=new QWidget(tabs);auto* parameterLayout=new QVBoxLayout(parameterPage);parameterLayout->setContentsMargins(0,0,0,0);auto* table=new QTableView;parameters=new QStandardItemModel(table);parameters->setHorizontalHeaderLabels({"参数","类型 / 模式"});table->setModel(parameters);table->setSelectionBehavior(QAbstractItemView::SelectItems);table->setEditTriggers(QAbstractItemView::NoEditTriggers);table->setAlternatingRowColors(true);table->horizontalHeader()->setStretchLastSection(true);table->horizontalHeader()->setDefaultSectionSize(220);parameterLayout->addWidget(table);auto* help=new QLabel(navidog::isInterSystems(p.driver) && existing ? "参数和成员属性由所属类维护；此页显示当前签名，定义页编辑成员源码体。" : "在完整定义中修改参数，保存后重新读取。例程内部变量可在定义中查看和编辑。");help->setContentsMargins(12,8,12,8);parameterLayout->addWidget(help);if(navidog::isRoutineObject(n.kind))tabs->addTab(parameterPage,"参数");else parameterPage->hide();
    if(!navidog::isPackageMember(n) && navidog::isRoutineObject(n.kind) && (navidog::debugCapabilities(p.driver,p.serverVersion).backend!=navidog::DebugBackend::None || navidog::supportsAssistedRoutineDebug(p.driver))){debugger=new DebugPane(editor,this);tabs->addTab(debugger,navidog::debugCapabilities(p.driver,p.serverVersion).backend==navidog::DebugBackend::None?"辅助调试":"调试");editor->setDebugAssistanceEnabled(true);
    connect(debugger,&DebugPane::activated,this,[this]{sections_->setCurrentWidget(debugger);});
    connect(debugger,&DebugPane::changed,this,&SourcePane::draftChanged);
    connect(debugger,&DebugPane::activityChanged,this,[this]{setBusy(serviceBusy_);});
    connect(debugger,&DebugPane::mysqlTestCopyRequested,this,&SourcePane::mysqlTestCopyRequested);
    connect(debugger,&DebugPane::queryRequested,this,&SourcePane::debugQueryRequested);
    connect(debugger,&DebugPane::traceCallRequested,this,&SourcePane::traceCallRequested);
    connect(debugger,&DebugPane::sourceInsertionRequested,this,[this](const QString& sql){if(debugging())return;sections_->setCurrentIndex(0);auto cursor=editor->textCursor();cursor.beginEditBlock();cursor.insertText(sql);cursor.endEditBlock();editor->setTextCursor(cursor);editor->setFocus();});
    }
    layout->addWidget(tabs,1);
    message=new QLabel(existing?"点击重新读取以加载完整定义":"编辑完整定义后保存");message->setObjectName("sourceMessage");message->setWordWrap(true);message->setTextFormat(Qt::PlainText);message->setTextInteractionFlags(Qt::TextSelectableByMouse);message->setContentsMargins(12,8,12,8);layout->addWidget(message);if((navidog::isMySqlFamily(p.driver)) && existing && n.kind!="view")message->setText("MySQL 修改例程需要删除后重建；保存时核对原定义和授权，失败会尝试恢复。保存前将展示确认。");
    if(debugger)connect(debugger,&DebugPane::notice,this,[this](const QString& text){message->setText(text);});
    if(navidog::isRoutineObject(n.kind) && !navidog::routineDesignHint(p.driver).isEmpty())message->setText(navidog::routineDesignHint(p.driver));
    if(n.kind=="trigger")message->setText(existing?"触发器随表的数据写入自动执行。编辑保存会短暂删除后重建，并保留原有执行顺序；失败时尝试恢复。":"请将 ON 后的表名改为目标表，选择 BEFORE / AFTER 和 INSERT / UPDATE / DELETE，再编辑触发器逻辑。触发器由表写入自动执行，不能直接调用。");
    if(n.kind=="trigger" && (navidog::supportsCrossDatabaseTriggers(p.driver) ||
        p.driver==navidog::DatabaseKind::GreatSql)) message->setText(navidog::triggerDesignHint(p.driver));
    if(n.kind=="trigger" && p.driver==navidog::DatabaseKind::Teradata)
        message->setText(existing?"保存前核对服务器定义，再用原生 REPLACE TRIGGER 更新。":"在 ON 中指定目标表，并填写触发事件和动作。");
    if(n.kind=="sequence")message->setText(existing?"修改已有序列请使用 ALTER SEQUENCE。默认草稿保留序列参数，不重置起点，也不会读取下一值。":"编辑 CREATE SEQUENCE 后保存；新建完成后可以查看属性和修改参数。");
    if(n.kind=="sequence" && existing && (!navidog::supportsSequenceAlter(p.driver) || !baseline.creationContext.value("alterSupported").toBool(true)))message->setText("此连接提供序列新建、查看和删除操作；已有定义只读。");
    if(navidog::isPackageObject(n.kind))message->setText(n.kind=="packageBody"?"包体需实现包头中声明的子程序。保存包体保留包头。":"先保存包头，再通过包菜单新建 / 打开包体。修改包头后请检查包体；删除包头会同时删除包体。");
    if(p.driver==navidog::DatabaseKind::MariaDB && navidog::isPackageObject(n.kind) && n.kind!="packageBody")message->setText("MariaDB 替换已有包头时会删除包体。保存前会完整读取包体并保留为草稿；保存包头后，请核对并重新保存包体。");
    if(p.driver==navidog::DatabaseKind::GBase8s && navidog::isPackageObject(n.kind))message->setText("GBase 8s 包 DDL 需要以所属用户连接，JDBC URL 需启用 DELIMIDENT=y。替换包头会删除包体，原包体将保留为恢复草稿。");
    if (navidog::isPackageMember(n))
        message->setText(p.driver == navidog::DatabaseKind::MogDb
            ? "当前定义页保存所属包的完整包体。参数页仅显示当前成员。成员增删请同时维护包规范和包体。"
            : "当前定义页编辑所属包的完整包体；保存和编译会作用于整个包体。参数页仅显示当前成员。成员增删请同时维护包规范和包体。");
    if(n.kind=="view")message->setText(existing?"编辑完整视图定义后保存；查看数据和查询使用服务器上已保存的视图。":"填写视图名称并编辑 CREATE VIEW 定义，保存后可查看数据和查询。");
    if(p.http.enabled)message->setText("HTTP 连接可读取定义。保存对象请使用直连或 SSH 连接。");
    if(!existing){try{baseline.sql=navidog::sourceTemplate(p,n);editor->setPlainText(baseline.sql);}catch(const std::exception& error){message->setText(QString::fromUtf8(error.what()));}}
    if(debugger)debugger->setContext(profile,baseline);
    connect(save,&QToolButton::clicked,this,&SourcePane::saveRequested);connect(reload,&QToolButton::clicked,this,&SourcePane::reloadRequested);connect(stop,&QToolButton::clicked,this,&SourcePane::stopRequested);connect(run,&QToolButton::clicked,this,&SourcePane::callRequested);connect(copy,&QToolButton::clicked,this,[this]{QApplication::clipboard()->setText(node.kind=="sequence" && baseline.exists && !dirty()?baseline.sql:editor->toPlainText());});connect(editor,&QPlainTextEdit::textChanged,this,[this]{setBusy(false);emit draftChanged();});connect(name,&QLineEdit::textChanged,this,[this]{node.object=node.name=name->text().trimmed();if(!baseline.exists){try{auto text=navidog::rewriteSourceTarget(editor->toPlainText(),profile,node);QSignalBlocker blocker(editor);editor->setPlainText(text);}catch(...){} }setBusy(false);emit draftChanged();});setBusy(false);
}
bool SourcePane::dirty() const {
    const auto sql = editor->toPlainText();
    if (baseline.exists)
        return sql != (node.kind=="sequence" ? navidog::sequenceEditSql(baseline) : baseline.sql);
    return baseline.creationContext.value("packageRecovery").toBool() ||
        baseline.creationContext.value("packageCreateOutcomeUncertain").toBool() ||
        name->text().trimmed() != baseline.node.object || sql != baseline.sql;
}
bool SourcePane::sqlToolsAvailable()const{
    return !(navidog::isPackageObject(node.kind) && baseline.creationContext.value("wrapped").toBool()) &&
        !(navidog::isInterSystems(profile.driver) && baseline.creationContext.value("sourceFormat").toString()!="iris-query");
}
navidog::CatalogNode SourcePane::desiredNode()const{
    if(baseline.exists)return baseline.node;
    // Body names are bound to their package, including spaces in quoted names.
    if(node.kind=="packageBody")return node;
    auto n=node;n.object=n.name=name->text().trimmed();return n;
}
void SourcePane::acceptDefinition(const navidog::SourceDefinition& d){baseline=d;node=d.node;if(!d.creationContext["editorHint"].toString().isEmpty())message->setText(d.creationContext["editorHint"].toString());if(d.creationContext["readOnlyDefinition"].toBool() && !d.creationContext["readOnlyReason"].toString().isEmpty())message->setText(d.creationContext["readOnlyReason"].toString());parameterMetadataLoaded_=true;if(d.node.kind=="sequence" && !d.creationContext.value("alterSupported").toBool(true))message->setText("此类型的序列仅支持查看定义和删除，不支持修改参数。");if(d.node.kind=="sequence" && d.creationContext["maxValueOnly"].toBool())message->setText("此版本的序列参数修改仅支持 MAXVALUE；默认草稿不会重置序列起点。");{QSignalBlocker block(name);name->setText(d.node.object);name->setReadOnly(d.exists || d.node.kind=="packageBody");}{QSignalBlocker block(editor);editor->setPlainText(d.node.kind=="sequence"?navidog::sequenceEditSql(d):d.sql);}parameters->removeRows(0,parameters->rowCount());for(auto n:d.parameters)parameters->appendRow({new QStandardItem(n.name),new QStandardItem(n.detail)});loaded=true;needsReload=false;if(debugger)debugger->setContext(profile,baseline);setBusy(false);emit draftChanged();}
void SourcePane::recoverPackageDraft(const navidog::SourceDefinition& d,bool keepEditor){
    const auto local=editor->toPlainText();
    auto draft=d;draft.exists=false;draft.creationContext["packageRecovery"]=true;
    acceptDefinition(draft);
    if(keepEditor){QSignalBlocker block(editor);editor->setPlainText(local);}
    message->setText(navidog::databaseKindName(profile.driver)+" 替换包头可能删除包体。原包体源码和本地修改已保留，请核对新包头后保存此草稿以重新创建包体。创建不会覆盖其他会话已创建的包体。");
    setBusy(false);emit draftChanged();
}
void SourcePane::markPackageCreationUncertain(){
    if(baseline.exists || !navidog::isPackageObject(node.kind))return;
    baseline.node=desiredNode();
    baseline.creationContext["packageCreateOutcomeUncertain"]=true;
    setBusy(false);emit draftChanged();
}
void SourcePane::setBusy(bool busy){serviceBusy_=busy;
    const bool activeDebug=debugging(),readOnly=baseline.creationContext.value("readOnlyDefinition").toBool();
    const bool ready=!busy && !activeDebug && loaded && !needsReload;
    const bool editableSequence=node.kind!="sequence" || (navidog::supportsSequences(profile) &&
        (!baseline.exists || (navidog::supportsSequenceAlter(profile.driver) && baseline.creationContext.value("alterSupported").toBool(true))));
    const bool genericObject=navidog::isGenericJdbc(profile.driver) && navidog::genericJdbcPostgresObject(node);
    const bool genericWritable=!genericObject || node.tableProperties.value("jdbcPostgresWritable").toBool();
    const bool writable=editableSequence && navidog::supportsSourceDesign(profile.driver,node) && genericWritable &&
        !readOnly && !profile.readOnly && !profile.http.enabled;
    const bool canCompile = navidog::supportsObjectCompile(profile.driver,node.kind) &&
        !(profile.driver == navidog::DatabaseKind::MogDb && navidog::isPackageMember(node)) &&
        !(profile.driver == navidog::DatabaseKind::Oscar && node.tableProperties.value("routineOverloads").toInt()>1);
    compile->setVisible(canCompile);
    compile->setEnabled(canCompile && writable && ready && baseline.exists && !dirty());
    properties->setEnabled(!busy && loaded && baseline.exists && navidog::supportsObjectProperties(profile.driver,node.kind));
    const auto backend=navidog::debugCapabilities(profile.driver,profile.serverVersion).backend;
    const auto format=baseline.creationContext.value("sourceFormat").toString();
    const bool postgresJdbc=genericObject && navidog::isRoutineObject(node.kind);
    const bool supportedAtelierSource=backend!=navidog::DebugBackend::InterSystems || format.isEmpty() || format=="iris-body";
    const bool spl = navidog::supportsSplFileTrace(profile.driver);
    const bool debugSupported=!navidog::isPackageMember(node) && navidog::isRoutineObject(node.kind) &&
        supportedAtelierSource && (postgresJdbc || backend!=navidog::DebugBackend::None || navidog::supportsAssistedRoutineDebug(profile.driver));
    const bool debugLoaded = !spl || navidog::canTraceSplDefinition(baseline);
    const bool callable=!postgresJdbc || !baseline.creationContext.contains("pgCallUnavailable");
    if (postgresJdbc) {
        run->setText("调用例程");
        debug->setText("跟踪调用");
        debug->setToolTip("收集 PostgreSQL 例程发回的 NOTICE 和 WARNING");
    }
    debug->setVisible(debugSupported);debug->setEnabled(debugSupported && debugLoaded && callable && genericWritable && ready && parameterMetadataLoaded_ && baseline.exists && (!dirty() || canTrialTrinoDraft()));
    if (debugger && spl) sections_->setTabVisible(sections_->indexOf(debugger), debugLoaded);
    save->setEnabled(writable && ready && (baseline.exists ? dirty() : !editor->toPlainText().trimmed().isEmpty()));
    reload->setEnabled(!activeDebug && !busy && (baseline.exists || baseline.creationContext.value("packageRecovery").toBool() || baseline.creationContext.value("packageCreateOutcomeUncertain").toBool()));
    stop->setEnabled(busy && (loading || saving));
    const bool overloadChoice=(profile.driver==navidog::DatabaseKind::H2 || profile.driver==navidog::DatabaseKind::H2Legacy || profile.driver==navidog::DatabaseKind::DuckDb) && baseline.creationContext.value("overloads").toInt()>1;
    run->setEnabled(!overloadChoice && callable && genericWritable && ready && (!navidog::isRoutineObject(node.kind) || parameterMetadataLoaded_) && baseline.exists && !dirty());
    query->setEnabled(ready && baseline.exists);
    run->setToolTip(navidog::isSourceRelation(node.kind)?"查看服务器上已保存的视图数据":overloadChoice?"此对象包含多个重载，请按完整定义选择参数后编写调用 SQL":"生成当前对象的调用 SQL");
    if (splitButton_) splitButton_->setEnabled(!busy && baseline.exists);
    if (materializedViewRevision_) {
        const auto available=profile.driver==navidog::DatabaseKind::Oscar
            ? baseline.creationContext.value("oscarMaterializedRevisionAvailable").toBool()
            : !baseline.creationContext.contains("h2MaterializedRevisionAvailable") ||
                baseline.creationContext.value("h2MaterializedRevisionAvailable").toBool();
        materializedViewRevision_->setEnabled(available && ready && baseline.exists && !profile.readOnly && !profile.http.enabled);
        materializedViewRevision_->setToolTip(available ? QString{} : baseline.creationContext.value("readOnlyReason").toString());
    }
    if (deploymentDefinition_)
        deploymentDefinition_->setEnabled(ready && baseline.exists && baseline.node.key.toUInt()!=0);
    copy->setEnabled(!editor->toPlainText().isEmpty());
    editor->setReadOnly(readOnly || !genericWritable || !editableSequence || !navidog::supportsSourceDesign(profile.driver,node) ||
        activeDebug || busy || (baseline.exists && !loaded));name->setEnabled(!busy);
    const bool objectScript=navidog::isInterSystems(profile.driver) && baseline.creationContext.value("sourceFormat").toString()!="iris-query";
    for(const auto& control:{QString("formatSource"),QString("convertSource"),QString("toggleSqlOutline")})
        if(auto* button=findChild<QToolButton*>(control))button->setVisible(sqlToolsAvailable());
    editor->setSqlToolsEnabled(sqlToolsAvailable(),sqlToolsAvailable());
    if(!sqlToolsAvailable())editorArea_->setOutlineOpen(false);
    const auto language=baseline.creationContext.value("language").toString();
    sections_->setTabText(0,navidog::isPackageMember(node)?QString("所属包体"):objectScript?(language.isEmpty()?QString("ObjectScript"):language)+" 源码":"定义");
}
QJsonObject SourcePane::sessionState()const {
    QJsonObject state{{"debugger",debugger?debugger->sessionState():QJsonObject{}},{"kind","source"},{"profileId",profileId},{"database",database},{"node",nodeJson(desiredNode())},{"baselineNode",nodeJson(baseline.node)},{"exists",baseline.exists},{"baselineSql",baseline.sql},{"sqlMode",baseline.sqlMode},{"debugSql",baseline.debugSql},{"creationContext",baseline.creationContext},{"outlineOpen",editorArea_->outlineOpen()},{"sql",editor->toPlainText()}};
    if (!loaded) state["loaded"] = false;
    if (needsReload) state["needsReload"] = true;
    if(parameterMetadataLoaded_) {
        QJsonArray args;for(const auto& n:baseline.parameters)args.append(nodeJson(n));state["parameters"]=args;
    }
    return state;
}
void SourcePane::restoreState(const QJsonObject& state) {
    if(debugger)debugger->restoreState(state["debugger"].toObject());
    node=readNode(state["node"].toObject());baseline.node=readNode(state["baselineNode"].toObject());
    baseline.exists=state["exists"].toBool();baseline.sql=state["baselineSql"].toString();baseline.sqlMode=state["sqlMode"].toString();baseline.debugSql=state["debugSql"].toString();baseline.creationContext=state["creationContext"].toObject();
    if (!baseline.exists && baseline.sql.isEmpty()) {
        try { baseline.sql = navidog::sourceTemplate(profile,baseline.node); }
        catch (const std::exception&) {}
    }
    baseline.parameters.clear();parameters->removeRows(0,parameters->rowCount());
    parameterMetadataLoaded_=state["parameters"].isArray();
    for(const auto& value:state["parameters"].toArray()) {
        if(baseline.parameters.size()>=1000){parameterMetadataLoaded_=false;break;}
        const auto n=readNode(value.toObject());baseline.parameters<<n;
        parameters->appendRow({new QStandardItem(n.name),new QStandardItem(n.detail)});
    }
    {QSignalBlocker block(name);name->setText(node.object);name->setReadOnly(baseline.exists || node.kind=="packageBody");}
    {QSignalBlocker block(editor);editor->setPlainText(state["sql"].toString());}
    editorArea_->setOutlineOpen(state["outlineOpen"].toBool(true));
    loaded = state["loaded"].toBool(true);
    needsReload = state["needsReload"].toBool();
    emit draftChanged();
    if(debugger)debugger->setContext(profile,baseline);setBusy(false);
    message->setText(!loaded || needsReload ? "点击重新读取以核对服务器定义。" :
        navidog::isRoutineObject(node.kind) && !parameterMetadataLoaded_?"已恢复本地草稿；旧草稿未保存参数元数据，重新读取后可生成调用 SQL。":"已恢复本地草稿；保存时会重新核对服务器定义。");
}

void SourcePane::openSqlTool(EditorSqlTool tool) {
    if(navidog::isPackageObject(node.kind) && baseline.creationContext.value("wrapped").toBool()) {
        message->setText("WRAPPED 编码定义不适用 SQL 转换或优化；修改逻辑时请用原始未包装源码替换完整定义。");return;
    }
    if(baseline.creationContext.value("sourceFormat").toString()=="iris-body") {
        message->setText("当前编辑器显示 IRIS 方法体；SQL 工具请在查询工作区使用。");return;
    }
    if (sqlTools_ && !sourceWorkspace(this)->property("closingWorkspace").toBool())
        sqlTools_->open(*this, *editor, tool, profileId, database, node.schema);
}

bool SourcePane::canTrialTrinoDraft() const {
    return profile.driver==navidog::DatabaseKind::Trino && !profile.readOnly && !profile.http.enabled &&
        !serviceBusy_ && !debugging() && loaded && !needsReload && baseline.exists && parameterMetadataLoaded_;
}
void SourcePane::startDebugger(const navidog::ConnectionProfile& p){if(!debugger || !loaded || !parameterMetadataLoaded_ || needsReload || !baseline.exists || (dirty() && !canTrialTrinoDraft()))return;profile=p;debugger->activate(p,baseline);}
bool SourcePane::debugging()const{return debugger && debugger->active();}

QString SourcePane::tabTitle() const {
    return (baseline.exists ? "设计 · " : "新建 · ") +
        (navidog::isPackageObject(node.kind) ? navidog::catalogObjectTypeName(node.kind) + " · " : QString{}) +
        name->text() + (dirty() ? " *" : "");
}

void SourcePane::setPackageSplitMode(bool split, bool restored) {
    if (split) {
        outlineBeforeSplit_ = editorArea_->outlineOpen();
        if (!restored)
            editorArea_->setOutlineOpen(false);
    } else {
        editorArea_->setOutlineOpen(outlineBeforeSplit_ && sqlToolsAvailable());
    }
    connectionContext_->setVisible(!split);
    auto *from = split ? toolbar_ : splitToolbar_;
    auto *to = split ? splitToolbar_ : toolbar_;
    for (auto *button : {format_, convert_, outlineToggle_, copy}) {
        from->removeWidget(button);
        if (!split && button == copy)
            to->addWidget(button);
        else
            to->insertWidget(to->count() - (split ? 1 : 2), button);
    }
    splitToolRow_->setVisible(split);
    splitButton_->setVisible(!split);
}

PackageSplitPane::PackageSplitPane(SourcePane *packageSpec, SourcePane *packageBody, bool restored)
    : spec(packageSpec), body(packageBody),
      detachButton(new navidog::ui::Button("拆为独立标签", "detachPackageEditors")),
      splitter_(new QSplitter(Qt::Horizontal)), active_(spec) {
    setObjectName("packageSplitPane");
    kind = navidog::WorkspaceTabKind::Definition;
    profileId = spec->profileId;
    database = spec->database;
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    layout->setSpacing(0);
    auto *toolbar = new QHBoxLayout;
    navidog::ui::compactToolbarRow(toolbar, 6, 6);
    toolbar->addWidget(detachButton);
    const auto contextText = spec->profile.name +
        (database.isEmpty() ? QString{} : " / " + database) +
        (spec->node.schema.isEmpty() || spec->node.schema == database ? QString{} : " / " + spec->node.schema);
    auto *context = new QLabel(contextText);
    context->setTextFormat(Qt::PlainText);
    context->setToolTip(contextText);
    context->setObjectName("muted");
    context->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
    toolbar->addWidget(context, 1);
    layout->addLayout(toolbar);
    splitter_->setObjectName("packageEditorSplitter");
    splitter_->setChildrenCollapsible(false);
    splitter_->setHandleWidth(5);
    for (auto *source : {spec, body}) {
        splitter_->addWidget(source);
        source->setPackageSplitMode(true, restored);
        source->show();
    }
    splitter_->setSizes({1, 1});
    layout->addWidget(splitter_, 1);
    connect(qApp, &QApplication::focusChanged, this, [this](QWidget *, QWidget *focused) {
        if (!focused)
            return;
        for (auto *source : {spec, body})
            if (source == focused || source->isAncestorOf(focused))
                active_ = source;
    });
}

void PackageSplitPane::selectEditor(SourcePane *source) {
    active_ = source;
    source->editor->setFocus();
}

QString PackageSplitPane::tabTitle() const {
    return "并排 · " + spec->node.object + (dirty() ? " *" : "");
}

bool PackageSplitPane::dirty() const {
    return spec->dirty() || body->dirty();
}

void PackageSplitPane::clearDeletedBody() {
    navidog::SourceDefinition missing;
    missing.node = body->baseline.node;
    body->acceptDefinition(missing);
    body->message->setText("包体已删除。输入完整包体定义后可保存。");
}

void PackageSplitPane::setBusy(bool busy) {
    spec->setBusy(busy);
    body->setBusy(busy);
    detachButton->setEnabled(!busy);
}

void PackageSplitPane::openSqlTool(EditorSqlTool tool) {
    active_->openSqlTool(tool);
}

QJsonObject PackageSplitPane::sessionState() const {
    return {{"kind", "packageSplit"}, {"profileId", profileId}, {"database", database},
            {"spec", spec->sessionState()}, {"body", body->sessionState()},
            {"layout", QString::fromLatin1(splitter_->saveState().toBase64())},
            {"activeBody", active_ == body}};
}

void PackageSplitPane::restoreLayout(const QJsonObject &state) {
    const auto layout = state["layout"].toString();
    if (layout.size() <= 256)
        splitter_->restoreState(QByteArray::fromBase64(layout.toLatin1()));
    splitter_->setOrientation(Qt::Horizontal);
    splitter_->setChildrenCollapsible(false);
    splitter_->setHandleWidth(5);
    active_ = state["activeBody"].toBool() ? body : spec;
    setFocusProxy(active_->editor);
}

QVector<SourcePane *> sourceEditors(QWidget *pane) {
    if (auto *split = dynamic_cast<PackageSplitPane *>(pane))
        return {split->spec, split->body};
    if (auto *source = qobject_cast<SourcePane *>(pane))
        return {source};
    return {};
}

SourcePane *activeSourceEditor(QWidget *pane) {
    if (auto *split = dynamic_cast<PackageSplitPane *>(pane))
        return split->activeEditor();
    return qobject_cast<SourcePane *>(pane);
}

WorkspacePane *sourceWorkspace(SourcePane *source) {
    if (!source)
        return nullptr;
    for (auto *parent = source->parentWidget(); parent; parent = parent->parentWidget())
        if (auto *split = dynamic_cast<PackageSplitPane *>(parent))
            return split;
    return source;
}
