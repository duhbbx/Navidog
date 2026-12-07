#include "navidog/informix.hpp"
#include "../../src/core/jdbc_catalog.hpp"
#include "server_accounts_pane.hpp"
#include "components.hpp"
#include <QCoreApplication>
#include <QDialogButtonBox>
#include <QFormLayout>
#include <QHeaderView>
#include <QFontDatabase>
#include <array>
#include <QJsonObject>
#include <QPointer>
#include <QPushButton>
#include <QRunnable>
#include <QSignalBlocker>
#include <QSplitter>
#include <QSpinBox>
#include <QStandardItemModel>
#include <QThreadPool>
#include <QTimer>
#include <QTreeView>

using namespace navidog;
using namespace navidog::ui;
using E = AccountEngine;
using A = AccountAction;
using S = AccountScope;
using P = PrincipalKind;

namespace {
QString principalKey(const ServerPrincipal &principal) {
    return QString::number(int(principal.kind))+QChar(0)+principal.name+QChar(0)+principal.host;
}
QThreadPool *accountPool() {
    static auto *pool=[] {
        auto *app=QCoreApplication::instance();
        auto *worker=new QThreadPool(app);
        worker->setMaxThreadCount(4);
        QObject::connect(app,&QCoreApplication::aboutToQuit,worker,[worker] { worker->waitForDone(); });
        return worker;
    }();
    return pool;
}
QLabel *label(const QString &text, const char *name = nullptr) {
    auto *value=new QLabel(text);
    value->setTextFormat(Qt::PlainText);
    if (name) value->setObjectName(QString::fromLatin1(name));
    return value;
}
QPlainTextEdit *display(const char *name) {
    auto *edit=new QPlainTextEdit;
    edit->setObjectName(QString::fromLatin1(name));
    edit->setReadOnly(true);
    edit->setFont(QFontDatabase::systemFont(QFontDatabase::FixedFont));
    edit->setLineWrapMode(QPlainTextEdit::WidgetWidth);
    return edit;
}
QString title(A action, P kind=P::User) {
    switch (action) {
    case A::Create: return kind==P::Role ? "新建角色" : "新建用户";
    case A::Drop: return "删除";
    case A::Rename: return "重命名";
    case A::Password: return "修改密码";
    case A::Enable: return "允许登录";
    case A::Disable: return "禁止登录";
    case A::Grant: return "授权";
    case A::Revoke: return "撤权";
    case A::Deny: return "拒绝";
    }
    return {};
}
QComboBox *field(const char *id, const QString &placeholder = {}) {
    auto *select=new Select;
    select->setObjectName(QString::fromLatin1(id));
    select->setSizeAdjustPolicy(QComboBox::AdjustToMinimumContentsLengthWithIcon);
    select->setMinimumContentsLength(13);
    if (!placeholder.isEmpty()) {
        select->setEditable(true);
        select->setInsertPolicy(QComboBox::NoInsert);
        select->lineEdit()->setPlaceholderText(placeholder);
    }
    return select;
}
QString grantLabel(E engine, S scope) {
    return scope==S::Membership || ((engine==E::Oracle || engine==E::Exasol) && scope==S::Server)
        ? "允许管理该授权（ADMIN OPTION）" : "允许转授（GRANT OPTION）";
}
}

ServerAccountsPane::ServerAccountsPane(const Profile &profile, const QString &database, ProfileProvider authenticate)
    : previewProfile_(profile), authenticate_(std::move(authenticate)),
      engine_(isGenericJdbc(profile.driver) ? E::Postgres : accountEngine(profile.driver)),
      writable_(!profile.readOnly && !profile.http.enabled), genericJdbc_(isGenericJdbc(profile.driver)) {
    profileId=profile.id;
    this->database=database;
    if (!database.isEmpty()) previewProfile_.database=database;
    if (genericJdbc_) previewProfile_.driver=DatabaseKind::PostgreSQL;
    setObjectName("serverAccountsWorkspace");
    auto *layout=new QVBoxLayout(this);
    layout->setContentsMargins(12,10,12,10);
    auto *heading=new QHBoxLayout;
    compactToolbarRow(heading, 0, 0, 0);
    heading->addWidget(label("用户与权限","workspaceTitle"));
    connectionLabel_=label(profile.name+"  /  "+databaseKindName(profile.driver),"muted");
    heading->addWidget(connectionLabel_);
    heading->addStretch();
    layout->addLayout(heading);
    description_=label(profile.driver==DatabaseKind::DocumentDb
        ? QString("用户和角色在 admin 管理。集合和数据库授权使用所选的资源范围。")
        : accountEngineDescription(engine_),"muted");
    description_->setWordWrap(true);
    layout->addWidget(description_);
    if (engine_==E::File || engine_==E::None) {
        layout->addStretch();
        return;
    }

    if (engine_==E::Ignite3) {
        auto *management=new QHBoxLayout;
        management->addWidget(label("管理端口"));
        managementPort_=new NumberInput;
        managementPort_->setObjectName("ignite3ManagementPort");
        managementPort_->setRange(1,65535);
        managementPort_->setValue(10400);
        management->addWidget(managementPort_);
        managementTls_=new CheckBox("HTTPS");
        managementTls_->setObjectName("ignite3ManagementTls");
        managementTls_->setChecked(true);
        management->addWidget(managementTls_);
        management->addStretch();
        layout->addLayout(management);
        connect(managementTls_,&QCheckBox::toggled,this,[this](bool tls) {
            if (managementPort_->value()==(tls?10300:10400)) managementPort_->setValue(tls?10400:10300);
        });
    }
    if (engine_==E::SqlServer) {
        realmChoice_=field("serverAccountsRealm");
        realmChoice_->setMinimumContentsLength(8);
        realmChoice_->addItems({"数据库级","实例级"});
        heading->addWidget(realmChoice_);
        connect(realmChoice_,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int index){
            setRealm(index==1 ? AccountRealm::Instance : AccountRealm::Database,true);
        });
    }
    refresh_=new Button("刷新","serverAccountsRefresh");
    newUser_=new Button("新建用户","serverAccountNewUser");
    newRole_=new Button("新建角色","serverAccountNewRole");
    external_=new Button(engine_==E::Ignite2 ? "输入账号" : "选择外部用户","serverAccountExternalUser");
    external_->setVisible(engine_==E::Db2 || engine_==E::Ignite2);
    heading->addWidget(refresh_);
    heading->addWidget(newUser_);
    heading->addWidget(newRole_);
    heading->addWidget(external_);

    auto *workspace=new QSplitter(Qt::Horizontal);
    workspace->setChildrenCollapsible(false);
    layout->addWidget(workspace,1);
    auto *left=new QWidget;
    auto *leftLayout=new QVBoxLayout(left);
    leftLayout->setContentsMargins(0,0,6,0);
    auto *filters=new QHBoxLayout;
    filter_=new TextInput;
    filter_->setObjectName("serverAccountsFilter");
    filter_->setPlaceholderText("搜索名称或主机");
    filter_->setClearButtonEnabled(true);
    type_=field("serverAccountsKind");
    type_->addItems({"全部","用户","角色"});
    type_->setVisible(engine_!=E::Ignite3 && engine_!=E::Ignite2);
    filters->addWidget(filter_,1);
    filters->addWidget(type_);
    leftLayout->addLayout(filters);
    model_=new QStandardItemModel(this);
    model_->setHorizontalHeaderLabels({"账号","类型"});
    view_=new QTreeView;
    view_->setObjectName("serverAccountsList");
    view_->setModel(model_);
    view_->setRootIsDecorated(false);
    view_->setUniformRowHeights(true);
    view_->setAlternatingRowColors(true);
    view_->setEditTriggers(QAbstractItemView::NoEditTriggers);
    view_->setSelectionMode(QAbstractItemView::SingleSelection);
    view_->header()->setStretchLastSection(false);
    view_->header()->setSectionResizeMode(0,QHeaderView::Stretch);
    view_->header()->setSectionResizeMode(1,QHeaderView::ResizeToContents);
    leftLayout->addWidget(view_,1);
    workspace->addWidget(left);

    auto *right=new QWidget;
    auto *rightLayout=new QVBoxLayout(right);
    rightLayout->setContentsMargins(6,0,0,0);
    summary_=label("选择一个用户或角色","workspaceTitle");
    summary_->setWordWrap(true);
    rightLayout->addWidget(summary_);
    auto *lifecycle=new OverflowStrip;
    rename_=new Button("重命名","serverAccountRename");
    password_=new Button("修改密码","serverAccountPassword");
    enable_=new Button(title(A::Enable),"serverAccountEnable");
    disable_=new Button(title(A::Disable),"serverAccountDisable");
    if (engine_==E::Oracle) {
        enable_->setText("解锁");
        disable_->setText("锁定");
    }
    drop_=new Button("删除","serverAccountDrop");
    drop_->setProperty("danger",true);
    for (auto *button:{rename_,password_,enable_,disable_,drop_})
        lifecycle->row()->addWidget(button);
    lifecycle->row()->addStretch();
    lifecycle->complete({rename_,password_,enable_,disable_,drop_});
    rightLayout->addWidget(lifecycle);

    auto *sections=new QSplitter(Qt::Vertical);
    sections->setChildrenCollapsible(false);
    auto *existing=new QWidget;
    auto *existingLayout=new QVBoxLayout(existing);
    existingLayout->setContentsMargins(0,0,0,0);
    existingLayout->addWidget(label(engine_==E::Ignite3 || engine_==E::Ignite2 ? "认证信息" : "角色与权限"));
    permissions_=display("serverAccountPermissions");
    existingLayout->addWidget(permissions_,1);
    detailStatus_=label({},"muted");
    detailStatus_->setWordWrap(true);
    existingLayout->addWidget(detailStatus_);
    sections->addWidget(existing);

    editor_=new QWidget;
    auto *editorLayout=new QVBoxLayout(editor_);
    editorLayout->setContentsMargins(0,5,0,0);
    editorLayout->addWidget(label("权限变更"));
    auto *target=new QHBoxLayout;
    scope_=field("serverAccountScope");
    privilege_=field("serverAccountPrivilege");
    schema_=field("serverAccountSchema","选择或输入架构 / 数据库");
    object_=field("serverAccountObject","选择或输入对象");
    role_=field("serverAccountRole","选择或输入角色");
    qualifier_=new TextInput;
    qualifier_->setObjectName("serverAccountRoleScope");
    qualifier_->setPlaceholderText(engine_==E::Mongo ? "角色所在数据库（选填）" : "角色 Host（选填）");
    for (auto *control : std::array<QWidget *,6>{scope_,privilege_,schema_,object_,role_,qualifier_})
        target->addWidget(control,control==scope_ ? 0 : 1);
    editorLayout->addLayout(target);
    option_=new CheckBox("允许转授");
    auto *tools=new QHBoxLayout;
    compactToolbarRow(tools, 0, 0, 0);
    tools->addWidget(option_);
    tools->addStretch();
    deny_=new Button("拒绝","serverAccountDeny");
    revoke_=new Button("撤权","serverAccountRevoke");
    grant_=new Button("授权","serverAccountGrant");
    tools->addWidget(deny_);
    tools->addWidget(revoke_);
    tools->addWidget(grant_);
    editorLayout->addLayout(tools);
    sections->addWidget(editor_);
    editor_->setVisible(engine_!=E::Ignite3 && engine_!=E::Ignite2);
    sections->setStretchFactor(0,1);
    rightLayout->addWidget(sections,1);
    workspace->addWidget(right);
    workspace->setSizes({310,780});
    status_=label("点击刷新，读取服务器账号目录。","muted");
    status_->setObjectName("serverAccountsStatus");
    status_->setWordWrap(true);
    layout->addWidget(status_);

    if (managementPort_) {
        const auto invalidate=[this] {
            catalog_={};
            loaded_=false;
            rebuild();
            status_->setText("点击刷新，读取此端口的 Ignite 3 账号。");
        };
        connect(managementPort_,qOverload<int>(&QSpinBox::valueChanged),this,invalidate);
        connect(managementTls_,&QCheckBox::toggled,this,invalidate);
    }
    connect(refresh_,&QToolButton::clicked,this,&ServerAccountsPane::refresh);
    auto *search=new QTimer(this);
    search->setSingleShot(true);
    search->setInterval(160);
    connect(filter_,&QLineEdit::textChanged,search,qOverload<>(&QTimer::start));
    connect(search,&QTimer::timeout,this,[this,search]{
        if (busy_) search->start();
        else rebuild();
    });
    connect(type_,qOverload<int>(&QComboBox::currentIndexChanged),this,[this]{ rebuild(); });
    connect(view_->selectionModel(),&QItemSelectionModel::currentChanged,this,[this] {
        if (!updating_) selectPrincipal();
    });
    connect(scope_,qOverload<int>(&QComboBox::currentIndexChanged),this,[this] {
        if (!updating_) scopeChanged();
    });
    connect(schema_,qOverload<int>(&QComboBox::activated),this,[this]{ loadObjects(); });
    connect(schema_->lineEdit(),&QLineEdit::editingFinished,this,[this]{ loadObjects(); });
    connect(role_,qOverload<int>(&QComboBox::currentIndexChanged),this,[this](int row) {
        if (row>=0 && (engine_==E::MySql || previewProfile_.driver==DatabaseKind::DocumentDb))
            qualifier_->setText(role_->itemData(row).toString());
    });
    connect(newUser_,&QToolButton::clicked,this,[this]{ principalAction(A::Create,P::User); });
    connect(newRole_,&QToolButton::clicked,this,[this]{ principalAction(A::Create,P::Role); });
    connect(external_,&QToolButton::clicked,this,[this] {
        const bool ignite=engine_==E::Ignite2;
        Dialog dialog(this);
        dialog.setWindowTitle(ignite ? "输入已知账号" : "选择外部用户");
        auto *layout=new QFormLayout(&dialog);
        auto *name=new TextInput;
        name->setPlaceholderText(ignite ? "区分大小写的用户名" : "Db2 授权 ID");
        layout->addRow(ignite ? "用户名" : "授权 ID",name);
        auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
        layout->addRow(buttons);
        connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
        connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        if (dialog.exec()!=QDialog::Accepted || name->text().trimmed().isEmpty())
            return;
        const auto key=name->text().trimmed();
        auto found=std::find_if(catalog_.principals.cbegin(),catalog_.principals.cend(),[&](const auto &p) {
            return p.kind==P::User && p.name==key;
        });
        if (found==catalog_.principals.cend()) {
            if (ignite && !ignite2Known_.contains(key)) ignite2Known_<<key;
            catalog_.principals << Principal{key,{},P::User,
                ignite ? "手动输入 · 待服务器核对" : "外部用户",ignite && key=="ignite"};
        }
        filter_->clear();
        type_->setCurrentIndex(0);
        rebuild(principalKey(Principal{key,{},P::User,{},false}));
    });
    for (auto pair:{std::pair{rename_,A::Rename}, {password_,A::Password}, {enable_,A::Enable},
                   {disable_,A::Disable}, {drop_,A::Drop}})
        connect(pair.first,&QToolButton::clicked,this,[this,action=pair.second]{ principalAction(action); });
    for (auto pair:{std::pair{grant_,A::Grant}, {revoke_,A::Revoke}, {deny_,A::Deny}})
        connect(pair.first,&QToolButton::clicked,this,[this,action=pair.second]{ permissionAction(action); });
    updateScope();
    updateActions();
}

ServerAccountsPane::~ServerAccountsPane() {
    if (cancel_) cancel_->store(true);
}

QJsonObject ServerAccountsPane::sessionState() const {
    QJsonObject state{{"kind","serverAccounts"},{"profileId",profileId},{"database",database},
        {"filter",filter_ ? filter_->text() : QString()},{"type",type_ ? type_->currentIndex() : 0},{"realm",int(realm_)}};
    if (managementPort_) {
        state["managementPort"]=managementPort_->value();
        state["managementTls"]=managementTls_->isChecked();
    }
    return state;
}
void ServerAccountsPane::restoreState(const QJsonObject &state) {
    if (!filter_) return;
    if (realmChoice_ && state["realm"].toInt()==int(AccountRealm::Instance)) {
        QSignalBlocker block(realmChoice_);
        realmChoice_->setCurrentIndex(1);
        setRealm(AccountRealm::Instance,false);
    }
    if (managementPort_) {
        managementTls_->setChecked(state["managementTls"].toBool(true));
        managementPort_->setValue(qBound(1,state["managementPort"].toInt(10400),65535));
    }
    filter_->setText(state["filter"].toString());
    type_->setCurrentIndex(engine_==E::Ignite3 || engine_==E::Ignite2 ? 0 : qBound(0,state["type"].toInt(),2));
}

void ServerAccountsPane::setRealm(AccountRealm realm, bool load) {
    if (realm==realm_ || busy_) return;
    realm_=realm;
    engine_=accountEngine(previewProfile_.driver,realm_);
    const bool instance=realm==AccountRealm::Instance;
    previewProfile_.database=instance ? "master" : database;
    catalog_={};
    loaded_=false;
    displayedKey_.clear();
    objectDirectory_.clear();
    schema_->clear();
    object_->clear();
    role_->clear();
    newUser_->setText(instance ? "新建登录" : "新建用户");
    type_->setItemText(1,instance ? "登录" : "用户");
    description_->setText(previewProfile_.driver==DatabaseKind::DocumentDb
        ? QString("用户和角色在 admin 管理。集合和数据库授权使用所选的资源范围。")
        : accountEngineDescription(engine_));
    connectionLabel_->setText(previewProfile_.name+"  /  SQL Server");
    status_->setText("点击刷新，读取服务器账号目录。");
    rebuild();
    if (load) refresh();
}

void ServerAccountsPane::dispatch(Read read, Done done) {
    if (busy_) return;
    const auto profile=authenticate_();
    if (!profile) {
        status_->setText("连接未授权。");
        return;
    }
    auto target=*profile;
    const bool generic=genericJdbc_ && isGenericJdbc(target.driver);
    if ((genericJdbc_ && !generic) || (!generic && target.driver!=previewProfile_.driver)) {
        status_->setText("连接类型已变更，请重新打开用户与权限工作台。");
        return;
    }
    if (managementPort_) {
        target.port=managementPort_->value();
        target.tls=managementTls_->isChecked();
    }
    if (realm_==AccountRealm::Instance) target.database="master";
    if (usesInformixObjectCatalog(target.driver)) target=informixObjectProfile(target,{});
    target.advanced.initialSql.clear();
    target.advanced.connectTimeout=qBound(1,target.advanced.connectTimeout,12);
    target.advanced.readTimeout=qBound(1,target.advanced.readTimeout ? target.advanced.readTimeout : 15,25);
    writable_=!target.readOnly && !target.http.enabled;
    cancel_=cancellation();
    busy_=true;
    status_->setText("正在与服务器通信…");
    updateActions();
    accountPool()->start(QRunnable::create(
        [guard=QPointer<ServerAccountsPane>(this), app=QCoreApplication::instance(),
         token=cancel_, read=std::move(read), done=std::move(done), target=std::move(target),
         generic, expectedDatabase=database]() mutable {
            Result result;
            try {
                auto db=target.driver==DatabaseKind::Ignite3 ?
                    connectIgnite3AccountManagement(target) : connectDatabase(target);
                if (generic) {
                    const auto metadata=readGenericJdbcNames(*db,token);
                    CatalogNode scope;
                    scope.kind=expectedDatabase.isEmpty() ? "connection" : "schema";
                    scope.database=expectedDatabase;
                    if (!genericJdbcPostgresScope(metadata,scope))
                        throw std::runtime_error("用户与权限工作台需要同一 PostgreSQL 12+ JDBC Catalog。");
                    target.readOnly=target.readOnly || !genericJdbcPostgresScope(metadata,scope,true);
                    const auto path=db->execute("SET search_path = pg_catalog",{},token);
                    if (path.cancelled || token->load()) throw std::runtime_error("操作已停止。");
                    if (!path.error.isEmpty()) throw std::runtime_error(path.error.toStdString());
                    target.driver=DatabaseKind::PostgreSQL;
                    target.database=metadata.catalog;
                }
                result=read(*db,target,token);
            } catch (const std::exception &error) {
                result.error=QString::fromUtf8(error.what()).left(4096);
            }
            QMetaObject::invokeMethod(app,[guard,done,result=std::move(result),generic,
                                          readOnly=target.readOnly,activeCatalog=target.database] {
                if (!guard) return;
                guard->busy_=false;
                if (generic && result.error.isEmpty()) {
                    guard->writable_=!readOnly;
                    guard->database=activeCatalog;
                }
                guard->status_->setText(result.error.isEmpty() ? result.notice : result.error);
                if (result.error.isEmpty() && done) done(result);
                guard->updateActions();
            },Qt::QueuedConnection);
        }));
}

void ServerAccountsPane::refresh() {
    if (!refresh_) return;
    const auto preferred=selected() ? principalKey(*selected()) : QString();
    dispatch([realm=realm_](auto &db,const auto &p,const auto &cancel) {
        Result out;
        out.catalog=readServerAccounts(db,p,cancel,realm);
        return out;
    },[this,preferred](const Result &out){ installCatalog(*out.catalog,preferred); });
}
void ServerAccountsPane::installCatalog(const Catalog &catalog, const QString &preferred) {
    displayedKey_.clear();
    catalog_=catalog;
    if (engine_==E::Ignite2) for (const auto& name:ignite2Known_) {
        if (std::none_of(catalog_.principals.cbegin(),catalog_.principals.cend(),
            [&name](const Principal& principal){ return principal.name==name; }))
            catalog_.principals<<Principal{name,{},P::User,"本工作台记录 · 待服务器核对",name=="ignite"};
    }
    if (!catalog.database.isEmpty()) {
        previewProfile_.database=catalog.database;
        connectionLabel_->setText(previewProfile_.name+"  /  "+databaseKindName(previewProfile_.driver)+
                                  "  /  "+catalog.database);
    }
    loaded_=true;
    rebuild(preferred);
    if (!busy_)
        status_->setText(catalog_.notice.isEmpty() ? QString("已读取 %1 个账号和角色。").arg(catalog_.principals.size()) : catalog_.notice);
}

const ServerAccountsPane::Principal *ServerAccountsPane::selected() const {
    const auto index=view_->currentIndex();
    if (!index.isValid()) return nullptr;
    const auto row=model_->index(index.row(),0).data(Qt::UserRole);
    if (!row.isValid()) return nullptr;
    const int i=row.toInt();
    return i>=0 && i<catalog_.principals.size() ? &catalog_.principals.at(i) : nullptr;
}

void ServerAccountsPane::rebuild(const QString &preferred) {
    const auto current=preferred.isEmpty() && selected() ? principalKey(*selected()) : preferred;
    updating_=true;
    model_->removeRows(0,model_->rowCount());
    int select=-1;
    for (int i=0;i<catalog_.principals.size();++i) {
        const auto &p=catalog_.principals.at(i);
        const auto name=principalLabel(p);
        if (!name.contains(filter_->text(),Qt::CaseInsensitive)) continue;
        if (type_->currentIndex()!=0 && (type_->currentIndex()==2)!=(p.kind==P::Role)) continue;
        auto *item=new QStandardItem(name);
        item->setData(i,Qt::UserRole);
        model_->appendRow({item,new QStandardItem(p.kind==P::Role ? "角色" :
            realm_==AccountRealm::Instance ? "登录" : "用户")});
        if (principalKey(p)==current) select=model_->rowCount()-1;
    }
    if (model_->rowCount()) view_->setCurrentIndex(model_->index(qMax(0,select),0));
    updating_=false;
    selectPrincipal(!busy_);
}

void ServerAccountsPane::selectPrincipal(bool read) {
    const auto *p=selected();
    const auto key=p ? principalKey(*p) : QString();
    if (key==displayedKey_ && !key.isEmpty()) return;
    displayedKey_.clear();
    permissions_->clear();
    detailStatus_->clear();
    summary_->setText(p ? principalLabel(*p)+(p->status.isEmpty() ? "" : "  ·  "+p->status) : "选择一个用户或角色");
    const auto previous=scope_->currentData();
    {
        QSignalBlocker blocked(scope_);
        scope_->clear();
        if (p)
            for (const auto choice:accountScopes(engine_,p->kind))
                scope_->addItem(accountScopeLabel(engine_,choice),int(choice));
        const auto index=scope_->findData(previous);
        if (index>=0) scope_->setCurrentIndex(index);
    }
    {
        QSignalBlocker blocked(role_);
        const auto current=role_->currentText();
        role_->clear();
        for (const auto &entry:catalog_.principals)
            if (entry.kind==P::Role || engine_==E::Cassandra) role_->addItem(entry.name,entry.host);
        role_->setCurrentIndex(-1);
        role_->setEditText(current);
    }
    updateScope();
    updateActions();
    if (!p || !read) return;
    if (engine_==E::Ignite3) {
        displayedKey_=key;
        permissions_->setPlainText("认证提供方 · "+p->host+"\n认证方式 · Basic");
        return;
    }
    if (engine_==E::Ignite2) {
        displayedKey_=key;
        permissions_->setPlainText(p->status);
        return;
    }
    dispatch([principal=*p,realm=realm_](auto &db,const auto &profile,const auto &cancel) {
        Result out;
        out.details=readServerAccountDetails(db,profile,principal,cancel,realm);
        return out;
    },[this,key](const Result &out) {
        displayedKey_=key;
        const auto &details=*out.details;
        permissions_->setPlainText(details.permissions.join("\n"));
        detailStatus_->setText(details.permissions.isEmpty() && details.notice.isEmpty() ?
                               "该账号在当前可见范围内没有直接授权。" : details.notice);
        status_->setText(catalog_.notice);
    });
}

void ServerAccountsPane::updateActions() {
    const auto *p=selected();
    const bool canWrite=writable_ && loaded_ && !busy_;
    refresh_->setEnabled(!busy_);
    if (managementPort_) {
        managementPort_->setEnabled(!busy_);
        managementTls_->setEnabled(!busy_);
    }
    if (realmChoice_) realmChoice_->setEnabled(!busy_);
    view_->setEnabled(!busy_);
    filter_->setEnabled(!busy_);
    type_->setEnabled(!busy_);
    external_->setEnabled(loaded_ && !busy_);
    for (auto pair:{std::pair{newUser_,P::User},{newRole_,P::Role}}) {
        const bool available=accountActionAvailable(engine_,A::Create,Principal{{},{},pair.second,{},false},previewProfile_.driver);
        pair.first->setVisible(available);
        pair.first->setEnabled(canWrite && available && (engine_!=E::Ignite3 || !catalog_.providers.isEmpty()));
    }
    for (auto pair:{std::pair{rename_,A::Rename}, {password_,A::Password}, {enable_,A::Enable},
                   {disable_,A::Disable}, {drop_,A::Drop}}) {
        const bool available=p && accountActionAvailable(engine_,pair.second,*p,previewProfile_.driver);
        pair.first->setProperty("overflowExcluded",!available);
        pair.first->setVisible(available);
        pair.first->setEnabled(canWrite && available);
    }
    password_->setText(engine_==E::Weaviate ? "轮换 API 密钥" : title(A::Password));
    editor_->setEnabled(p && !busy_);
    const bool canGrant=canWrite && p && !p->fixed && scope_->count()>0;
    for (auto *button:{grant_,revoke_,deny_}) button->setEnabled(canGrant);
    if (!writable_ && loaded_ && !busy_ && status_->text().isEmpty())
        status_->setText("当前连接为只读，或使用 HTTP 隧道。");
}

void ServerAccountsPane::updateScope() {
    const auto choice=S(scope_->currentData().toInt());
    const bool membership=choice==S::Membership;
    const bool redis=engine_==E::Redis;
    const auto *p=selected();
    role_->setVisible(membership);
    if (engine_==E::Impala && role_->lineEdit())
        role_->lineEdit()->setPlaceholderText("输入外部组名称");
    qualifier_->setVisible(membership && (engine_==E::Mongo || engine_==E::MySql));
    schema_->setVisible(accountScopeUsesSchema(engine_,choice));
    object_->setVisible(redis || accountScopeUsesObject(choice));
    privilege_->setVisible(!membership && !redis);
    object_->lineEdit()->setPlaceholderText(choice==S::RedisCommand ? "命令或 @命令类别" :
        choice==S::RedisKeys || choice==S::RedisChannels ? "模式，例如 app:*" :
        choice==S::EtcdKey ? "输入完整键，例如 /app/config" :
        choice==S::EtcdPrefix ? "输入前缀，例如 /app/" :
        choice==S::NacosResource ? "例如 public:DEFAULT_GROUP:config/app.yaml" : "选择或输入对象");
    {
        QSignalBlocker blocker(privilege_);
        privilege_->clear();
        privilege_->addItems(accountPrivileges(engine_,choice));
    }
    const bool delegation=accountDelegationAvailable(engine_,choice) &&
        !(p && p->kind==P::Role && ((engine_==E::Oracle && choice!=S::Membership && choice!=S::Server) ||
            (engine_==E::Teradata && choice!=S::Membership)));
    option_->setText(grantLabel(engine_,choice));
    option_->setVisible(delegation);
    if (!delegation) option_->setChecked(false);
    deny_->setVisible((engine_==E::SqlServer || engine_==E::SqlServerInstance) && !membership);
    revoke_->setText(redis && choice!=S::RedisCommand ? "重置全部模式" : "撤权");
}

void ServerAccountsPane::scopeChanged() {
    updateScope();
    const auto choice=S(scope_->currentData().toInt());
    if (accountScopeUsesSchema(engine_,choice) && schema_->count()==0) {
        dispatch([](auto &db,const auto &p,const auto &cancel) {
            Result out;
            out.choices=serverAccountSchemas(db,p,cancel);
            return out;
        },[this](const Result &out) {
            auto text=schema_->currentText();
            schema_->addItems(out.choices);
            schema_->setEditText(text);
        });
    } else if (accountScopeUsesObject(choice)) {
        loadObjects();
    }
}

void ServerAccountsPane::loadObjects() {
    const auto choice=S(scope_->currentData().toInt());
    const auto schema=schema_->currentText();
    if (!accountScopeUsesObject(choice) || (schema.isEmpty() && engine_!=E::Mongo &&
        engine_!=E::Spanner && engine_!=E::Weaviate))
        return;
    const auto directory=QString::number(int(choice))+QChar(0)+schema;
    if (objectDirectory_==directory) return;
    const auto draft=object_->currentText();
    const auto reusable=objectDirectory_.isEmpty() ? draft : QString();
    dispatch([choice,schema](auto &db,const auto &p,const auto &cancel) {
        Result out;
        out.choices=serverAccountObjects(db,p,choice,schema,cancel);
        return out;
    },[this,directory,reusable](const Result &out) {
        objectDirectory_=directory;
        QSignalBlocker blocker(object_);
        object_->clear();
        object_->addItems(out.choices);
        object_->setCurrentIndex(-1);
        object_->setEditText(reusable);
    });
}

void ServerAccountsPane::principalAction(A action, P kind) {
    Change change;
    change.action=action;
    change.realm=realm_;
    if (action==A::Create) {
        if (engine_==E::Ignite3 && catalog_.providers.isEmpty()) return;
        change.principal.kind=kind;
    }
    else if (selected()) change.principal=*selected();
    else return;
    if (action==A::Create || action==A::Rename || (action==A::Password && engine_!=E::Weaviate)) {
        Dialog dialog(this);
        dialog.setWindowTitle(engine_==E::SqlServerInstance && action==A::Create && kind==P::User ?
                              QString("新建登录") : title(action,change.principal.kind));
        auto *form=new QFormLayout(&dialog);
        auto *name=new TextInput;
        auto *extra=new TextInput;
        auto *secret=new TextInput;
        auto *again=new TextInput;
        for (auto *widget:{name,extra,secret,again}) widget->setParent(&dialog);
        secret->setEchoMode(QLineEdit::Password);
        again->setEchoMode(QLineEdit::Password);
        auto *message=label({},"muted");
        message->setWordWrap(true);
        if (action!=A::Password)
            form->addRow(action==A::Rename ? "新名称" : "名称",name);
        const bool user=change.principal.kind==P::User;
        const bool mysql=engine_==E::MySql || engine_==E::GBase8a || engine_==E::Doris || engine_==E::StarRocks || engine_==E::Databend;
        if (action==A::Create && user && mysql) {
            extra->setText("%");
            form->addRow("Host",extra);
        }
        if (action==A::Create && user && engine_==E::SqlServer) {
            extra->setPlaceholderText("现有服务器登录名（选填）");
            form->addRow("关联登录",extra);
            message->setText("填写登录名可关联现有登录。仅填写密码会创建包含用户，两项均留空则创建 WITHOUT LOGIN 用户。");
        }
        const bool usesPassword=action==A::Password || (action==A::Create && user && engine_!=E::Informix &&
            engine_!=E::Dremio && engine_!=E::Weaviate);
        QComboBox* provider=nullptr;
        if (engine_==E::Ignite3 && action==A::Create) {
            provider=new Select(&dialog);
            provider->addItems(catalog_.providers);
            form->addRow("认证提供方",provider);
        }
        QComboBox* etcdInitialRole=nullptr;
        if (previewProfile_.driver==DatabaseKind::EtcdV2 && action==A::Create && user) {
            etcdInitialRole=new Select(&dialog);
            etcdInitialRole->addItem("请选择角色");
            for (const auto& principal : catalog_.principals)
                if (principal.kind==P::Role) etcdInitialRole->addItem(principal.name,principal.name);
            form->addRow("初始角色",etcdInitialRole);
            message->setText("etcd v2 使用初始角色区分新建用户和修改密码。");
        }
        QComboBox* nacosMember=nullptr;
        if (engine_==E::Nacos && action==A::Create && !user) {
            nacosMember=new Select(&dialog);
            nacosMember->addItem("请选择用户");
            for (const auto& principal : catalog_.principals)
                if (principal.kind==P::User) nacosMember->addItem(principal.name,principal.name);
            form->addRow("初始成员",nacosMember);
            message->setText("Nacos 通过为用户分配角色来创建新角色。");
        }
        if (action==A::Create && user && engine_==E::Weaviate)
            message->setText("服务器会生成 API 密钥，创建成功后可复制。");
        if (action==A::Create && user && engine_==E::Dremio)
            message->setText("创建账号后，从账号菜单单独设置密码。");
        if (action==A::Create && user && engine_==E::Informix)
            message->setText("填写现有认证用户名称。Navidog 将授予当前数据库的 CONNECT 权限。");
        if (usesPassword) {
            form->addRow("密码",secret);
            form->addRow("确认密码",again);
        }
        TextInput *oldPassword = nullptr;
        if (action==A::Password && engine_==E::Milvus) {
            oldPassword = new TextInput;
            oldPassword->setEchoMode(QLineEdit::Password);
            form->insertRow(0,"原密码",oldPassword);
        }
        QSpinBox *permanentSpace=nullptr;
        if (action==A::Create && user && engine_==E::Teradata) {
            permanentSpace=new QSpinBox(&dialog);
            permanentSpace->setRange(0,1048576);
            permanentSpace->setSuffix(" MiB");
            form->addRow("用户持久空间",permanentSpace);
        }
        QComboBox *dataSpace=nullptr, *indexSpace=nullptr, *quotaMode=nullptr;
        QSpinBox *quotaValue=nullptr;
        const bool yashan = previewProfile_.driver == DatabaseKind::YashanDb;
        const bool hasPermanentQuota=hasGaussDatabaseNode(previewProfile_.driver) || usesGaussWireCatalog(previewProfile_.driver);
        const bool roleTablespaces=previewProfile_.driver==DatabaseKind::PolarDbPostgres ||
            previewProfile_.driver==DatabaseKind::IvorySql || previewProfile_.driver==DatabaseKind::HighGo ||
            previewProfile_.driver==DatabaseKind::CustomPostgres ||
            usesPostgresCoordinator(previewProfile_.driver) || hasPermanentQuota || usesPostgresJdbcBindings(previewProfile_.driver);
        if (action==A::Create && user && (usesSchemaOnlyJdbc(previewProfile_.driver) || roleTablespaces)) {
            dataSpace=new Select(&dialog);
            indexSpace=new Select(&dialog);
            dataSpace->setObjectName("damengAccountDefaultTablespace");
            indexSpace->setObjectName(yashan || roleTablespaces ? "accountTemporaryTablespace" : "damengAccountDefaultIndexTablespace");
            for (auto* combo : {dataSpace,indexSpace}) {
                combo->addItem("服务器默认");
                combo->setEnabled(false);
            }
            form->addRow("默认数据表空间",dataSpace);
            form->addRow(yashan || roleTablespaces ? "默认临时表空间" : "默认索引表空间",indexSpace);
            if (!roleTablespaces || hasPermanentQuota) {
                quotaMode=new Select(&dialog);
                quotaMode->setObjectName("damengAccountQuotaMode");
                quotaMode->addItem("服务器默认",0);
                if (!hasPermanentQuota) {
                    quotaMode->addItem("禁止分配",1);
                    quotaMode->addItem("不限",2);
                }
                quotaMode->addItem("固定配额",3);
                form->addRow(hasPermanentQuota ? "用户持久空间配额" : "表空间配额",quotaMode);
                quotaValue=new QSpinBox(&dialog);
                quotaValue->setObjectName("damengAccountQuotaSize");
                quotaValue->setRange(1,1048576);
                quotaValue->setValue(64);
                quotaValue->setSuffix(" MiB");
                quotaValue->setEnabled(false);
                form->addRow("配额大小",quotaValue);
                connect(quotaMode,qOverload<int>(&QComboBox::currentIndexChanged),&dialog,
                        [quotaValue,quotaMode](int){ quotaValue->setEnabled(quotaMode->currentData().toInt()==3); });
            }
            message->setText("正在读取表空间…");
            dispatch([](Database& db,const Profile& profile,const Cancellation& token) {
                Result result;
                try { result.tablespaces=accountTablespaces(db,profile,token); }
                catch (const std::exception& error) { result.notice=QString::fromUtf8(error.what()); }
                return result;
            }, [target=QPointer<QDialog>(&dialog),dataSpace,indexSpace,message,yashan,roleTablespaces](const Result& result) {
                if (!target) return;
                message->setText(roleTablespaces && result.notice.isEmpty() && !result.tablespaces.data.isEmpty() ?
                    "选择表空间时同时授予新用户在该表空间创建对象的权限。" : result.notice);
                const auto fill = [](QComboBox* combo, const QStringList& items) {
                    for (const auto& space : items) combo->addItem(space,space);
                    combo->setEnabled(!items.isEmpty());
                };
                fill(dataSpace, result.tablespaces.data);
                fill(indexSpace, yashan || roleTablespaces ? result.tablespaces.temporary : result.tablespaces.index);
            });
        }
        form->addRow(message);
        auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
        form->addRow(buttons);
        connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
        connect(buttons,&QDialogButtonBox::accepted,&dialog,[&] {
            if (dataSpace && busy_) {
                message->setText("请等待表空间目录读取完成。");
                return;
            }
            if (action!=A::Password && name->text().trimmed().isEmpty()) {
                message->setText("请输入名称。"); return;
            }
            if (etcdInitialRole && etcdInitialRole->currentData().toString().isEmpty()) {
                message->setText("请选择一个已有角色。"); return;
            }
            if (nacosMember && nacosMember->currentData().toString().isEmpty()) {
                message->setText("请选择一个已有用户。"); return;
            }
            if (usesPassword && (secret->text()!=again->text() ||
                (secret->text().isEmpty() && !(action==A::Create && engine_==E::SqlServer)))) {
                message->setText("请输入一致的密码。"); return;
            }
            if (oldPassword && oldPassword->text().isEmpty()) {
                message->setText("请输入原密码。");
                return;
            }
            if (engine_==E::SqlServer && !secret->text().isEmpty() && !extra->text().trimmed().isEmpty()) {
                message->setText("请选择关联登录或包含用户密码中的一项。"); return;
            }
            if (dataSpace) {
                change.defaultTablespace=dataSpace->currentData().toString();
                if (yashan || roleTablespaces) change.temporaryTablespace=indexSpace->currentData().toString();
                else change.defaultIndexTablespace=indexSpace->currentData().toString();
                if (yashan && quotaMode->currentIndex() != 0 && change.defaultTablespace.isEmpty()) {
                    message->setText("设置配额前请选择默认数据表空间。");
                    return;
                }
                switch (quotaMode ? quotaMode->currentData().toInt() : 0) {
                case 1: change.tablespaceQuotaMiB=0; break;
                case 2: change.tablespaceQuotaMiB=-1; break;
                case 3:
                    if (!hasPermanentQuota && change.defaultTablespace.isEmpty()) {
                        message->setText("固定配额需要选择默认数据表空间。");
                        return;
                    }
                    change.tablespaceQuotaMiB=quotaValue->value();
                    break;
                default: change.tablespaceQuotaMiB.reset();
                }
            }
            if (permanentSpace) change.permanentSpaceMiB=permanentSpace->value();
            dialog.accept();
        });
        if (dialog.exec()!=QDialog::Accepted) return;
        if (action==A::Create) {
            change.principal.name=name->text().trimmed();
            if (mysql && user) change.principal.host=extra->text().trimmed();
            if (engine_==E::SqlServer) change.extra=extra->text().trimmed();
        } else if (action==A::Rename) {
            change.extra=name->text().trimmed();
        }
        change.password=secret->text();
        if (provider) change.principal.host=provider->currentText();
        if (etcdInitialRole) change.extra=etcdInitialRole->currentData().toString();
        if (nacosMember) change.extra=nacosMember->currentData().toString();
        if (oldPassword) change.currentPassword=oldPassword->text();
    }
    confirm(std::move(change));
}

void ServerAccountsPane::permissionAction(A action) {
    if (!selected()) return;
    Change change;
    change.action=action;
    change.realm=realm_;
    change.principal=*selected();
    change.scope=S(scope_->currentData().toInt());
    change.privilege=privilege_->currentText();
    change.schema=schema_->currentText().trimmed();
    change.object=change.scope==S::Membership ? role_->currentText() : object_->currentText();
    if (change.scope!=S::EtcdKey && change.scope!=S::EtcdPrefix) change.object=change.object.trimmed();
    if (change.scope==S::Membership) change.extra=qualifier_->text().trimmed();
    change.option=action==A::Grant && option_->isVisible() && option_->isChecked();
    confirm(std::move(change));
}

void ServerAccountsPane::confirm(Change change) {
    QString command;
    try {
        command=previewServerAccountChange(previewProfile_,change);
    } catch (const std::exception &error) {
        status_->setText(QString::fromUtf8(error.what()));
        return;
    }
    Dialog dialog(this);
    dialog.setObjectName("serverAccountPreview");
    const auto operationTitle=engine_==E::Weaviate && change.action==A::Password ?
        QString("轮换 API 密钥") : title(change.action,change.principal.kind);
    dialog.setWindowTitle(operationTitle);
    dialog.resize(560,260);
    auto *layout=new QVBoxLayout(&dialog);
    layout->addWidget(label(operationTitle+"  "+principalLabel(change.principal)+
                           (previewProfile_.database.isEmpty() ? "" : "  /  "+previewProfile_.database)));
    auto *preview=display("serverAccountCommand");
    preview->setPlainText(command);
    layout->addWidget(preview,1);
    auto *buttons=new QDialogButtonBox(QDialogButtonBox::Ok|QDialogButtonBox::Cancel);
    buttons->button(QDialogButtonBox::Ok)->setText("确认"+operationTitle);
    buttons->button(QDialogButtonBox::Ok)->setAutoDefault(false);
    buttons->button(QDialogButtonBox::Cancel)->setDefault(true);
    connect(buttons,&QDialogButtonBox::accepted,&dialog,&QDialog::accept);
    connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
    layout->addWidget(buttons);
    if (dialog.exec()!=QDialog::Accepted) return;
    auto principal=change.principal;
    if (change.action==A::Rename) principal.name=change.extra;
    if (engine_==E::Cockroach) principal.name=principal.name.toLower();
    const auto preferred=principalKey(principal);
    const auto completedAction=change.action;
    change.expectedDatabase=catalog_.database;
    dispatch([change=std::move(change),generic=genericJdbc_](auto &db,const auto &p,const auto &cancel) mutable {
        Result out;
        if (generic) {
            CatalogNode scope;
            scope.kind="schema";
            scope.database=change.expectedDatabase;
            requireGenericJdbcPostgresScope(db,scope,cancel,true);
            if (change.action!=A::Create) {
                const auto catalog=readServerAccounts(db,p,cancel,change.realm);
                const auto principal=std::find_if(catalog.principals.cbegin(),catalog.principals.cend(),
                    [&](const Principal& live) {
                        return live.name==change.principal.name && live.kind==change.principal.kind &&
                            !live.fixed;
                    });
                if (principal==catalog.principals.cend())
                    throw std::runtime_error("PostgreSQL 账号身份或权限已变化，请刷新目录。");
            }
        }
        try {
            applyServerAccountChange(db,p,change,cancel,&out.issuedCredential);
        } catch (const std::exception&) {
            if (generic && !change.password.isEmpty())
                throw std::runtime_error("PostgreSQL 账号变更失败。请核对权限、密码策略和服务器状态。");
            throw;
        }
        change.password.clear();
        change.currentPassword.clear();
        try {
            out.catalog=readServerAccounts(db,p,cancel,change.realm);
        } catch (const std::exception &error) {
            out.notice="变更已执行，无法重新读取账号目录。 "+QString::fromUtf8(error.what()).left(300);
        }
        return out;
    },[this,preferred,principal,completedAction](const Result &out) {
        if (engine_==E::Ignite2) {
            if (completedAction==A::Drop) ignite2Known_.removeAll(principal.name);
            else if (!ignite2Known_.contains(principal.name)) ignite2Known_<<principal.name;
        }
        if (out.catalog) installCatalog(*out.catalog,preferred);
        if (!out.issuedCredential.isEmpty()) {
            Dialog dialog(this);
            dialog.setWindowTitle("Weaviate API 密钥");
            dialog.resize(520,130);
            auto *form=new QFormLayout(&dialog);
            auto *key=new TextInput;
            key->setReadOnly(true);
            key->setText(out.issuedCredential);
            form->addRow("API 密钥",key);
            form->addRow(label("请复制并保存密钥，服务器只返回这一次。"));
            auto *buttons=new QDialogButtonBox(QDialogButtonBox::Close,&dialog);
            connect(buttons,&QDialogButtonBox::rejected,&dialog,&QDialog::reject);
            form->addRow(buttons);
            key->selectAll();
            dialog.exec();
        }
    });
}
