#include "connection_dialog.hpp"
#include "connection_form.hpp"
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QScrollArea>
#include <QScrollBar>
#include <QUuid>
#include <QMessageBox>
#include "navidog/secret_store.hpp"
#include <QVBoxLayout>

namespace {
using K=navidog::DatabaseKind;
const QVector<K> kinds{K::MySQL,K::PostgreSQL,K::SQLServer,K::Oracle,K::SQLite,K::OceanBase,K::MariaDB,K::TiDB,K::Dameng,K::H2,K::Kingbase,K::UxDb,K::Redis,
                         K::PolarDbMySql,K::PolarDbPostgres,K::GaussDb,K::Db2,K::DuckDb,K::ClickHouse,K::MongoDb,K::OpenGauss,
                         K::Doris,K::StarRocks,K::CockroachDb,K::YugabyteDb};
using namespace navidog::ui::connectionForm;
}

ConnectionDialog::ConnectionDialog(const navidog::ConnectionProfile& original,bool editing,const QVector<navidog::ConnectionGroup>& groups,navidog::QueryService& service,QWidget* parent,bool chooseTypeFirst)
    :Dialog(parent),original_(original),groups_(groups),service_(service),editing_(editing) {
    setObjectName("connectionDialog");
    setWindowTitle(editing ? "编辑连接" : "新建连接");
    resize(900, 714);
    setMinimumSize(850, 570);
    setStyleSheet(R"(
        QDialog#connectionDialog { background: #f1f6fa; }
        QDialog#connectionDialog QWidget { font-size: 13px; color: #172d46; }
        QWidget#connectionHeader, QWidget#connectionFooter {
            background: #ffffff; border: 0;
        }
        QWidget#connectionFooter { border-top: 1px solid #d7e2eb; }
        QDialog#connectionDialog QLabel#connectionTitle { font-size: 22px; font-weight: 650; }
        QLabel#connectionBadge { background: #e6f1f9; border: 1px solid #d5e7f5; border-radius: 11px; }
        QDialog#connectionDialog QLabel#connectionSectionTitle { font-size: 14px; font-weight: 650; }
        QDialog#connectionDialog QLabel#connectionHint, QDialog#connectionDialog QLabel#driverStatus { color: #536a7e; font-size: 12px; }
        QFrame#connectionSection { background: #ffffff; border: 1px solid #d7e2eb; border-radius: 9px; }
        QWidget#connectionFormCanvas, QScrollArea#connectionFormScroll { background: #f1f6fa; }
        QDialog#connectionDialog QLineEdit, QDialog#connectionDialog QComboBox,
        QDialog#connectionDialog QSpinBox, QDialog#connectionDialog QPlainTextEdit {
            padding: 4px 9px; min-height: 22px; border: 1px solid #c6d5e2;
            border-radius: 6px; background: #fcfdff; selection-background-color: #146397;
            selection-color: #ffffff;
        }
        QDialog#connectionDialog QComboBox { padding-right: 28px; }
        QDialog#connectionDialog QSpinBox { padding-right: 23px; }
        QDialog#connectionDialog QComboBox QLineEdit, QDialog#connectionDialog QSpinBox QLineEdit {
            padding: 0; min-height: 0; border: 0; background: transparent;
        }
        QDialog#connectionDialog QComboBox::drop-down {
            subcontrol-origin: padding; subcontrol-position: top right; width: 26px; border: 0;
        }
        QDialog#connectionDialog QComboBox::down-arrow {
            image: url(:/connection/icons/chevron-down.png); width: 13px; height: 13px;
        }
        QDialog#connectionDialog QSpinBox::up-button, QDialog#connectionDialog QSpinBox::down-button {
            subcontrol-origin: border; width: 20px; border: 0;
        }
        QDialog#connectionDialog QSpinBox::up-button { subcontrol-position: top right; }
        QDialog#connectionDialog QSpinBox::down-button { subcontrol-position: bottom right; }
        QDialog#connectionDialog QSpinBox::up-arrow {
            image: url(:/connection/icons/chevron-up.png); width: 11px; height: 11px;
        }
        QDialog#connectionDialog QSpinBox::down-arrow {
            image: url(:/connection/icons/chevron-down.png); width: 11px; height: 11px;
        }
        QDialog#connectionDialog QLineEdit:focus, QDialog#connectionDialog QComboBox:focus,
        QDialog#connectionDialog QSpinBox:focus, QDialog#connectionDialog QPlainTextEdit:focus { border-color: #2277ad; }
        QDialog#connectionDialog QLineEdit:disabled, QDialog#connectionDialog QComboBox:disabled,
        QDialog#connectionDialog QSpinBox:disabled { background: #edf2f6; color: #64778a; }
        QDialog#connectionDialog QCheckBox { spacing: 7px; }
        QDialog#connectionDialog QCheckBox:disabled { color: #66798a; }
        QDialog#connectionDialog QCheckBox::indicator {
            width: 15px; height: 15px; border: 1px solid #9eb3c5; border-radius: 4px; background: #ffffff;
        }
        QDialog#connectionDialog QCheckBox::indicator:hover, QDialog#connectionDialog QCheckBox::indicator:focus {
            border-color: #146397;
        }
        QDialog#connectionDialog QCheckBox::indicator:checked {
            background: #146397; border-color: #146397; image: url(:/connection/icons/check.png);
        }
        QDialog#connectionDialog QCheckBox::indicator:disabled { background: #edf2f6; border-color: #c6d5e2; }
        QDialog#connectionDialog QCheckBox::indicator:checked:disabled { background: #748da3; }
        QScrollArea#connectionFormScroll QScrollBar:vertical {
            background: transparent; width: 11px; margin: 4px 2px 4px 0;
        }
        QScrollArea#connectionFormScroll QScrollBar::handle:vertical {
            background: #aec3d4; border-radius: 4px; min-height: 26px;
        }
        QScrollArea#connectionFormScroll QScrollBar::handle:vertical:disabled { background: transparent; }
        QScrollArea#connectionFormScroll QScrollBar::add-line:vertical,
        QScrollArea#connectionFormScroll QScrollBar::sub-line:vertical { height: 0; }
        QScrollArea#connectionFormScroll QScrollBar::add-page:vertical,
        QScrollArea#connectionFormScroll QScrollBar::sub-page:vertical { background: transparent; }
        QDialog#connectionDialog QPushButton {
            padding: 4px 12px; min-height: 24px; border: 1px solid #c6d5e2;
            border-radius: 6px; background: #ffffff;
        }
        QDialog#connectionDialog QPushButton:hover { background: #edf5fc; border-color: #9bbcd5; }
        QDialog#connectionDialog QPushButton:focus { border-color: #2277ad; }
        QDialog#connectionDialog QPushButton[primary="true"] {
            background: #146397; border-color: #146397; color: #ffffff; font-weight: 600;
        }
        QDialog#connectionDialog QPushButton[primary="true"]:hover { background: #0d507e; }
        QDialog#connectionDialog QPushButton[primary="true"]:focus { border-color: #73bff2; }
        QDialog#connectionDialog QPushButton:disabled { color: #697d8f; background: #edf2f6; border-color: #d7e2eb; }
        QDialog#connectionDialog QPushButton[connectionIconOnly="true"] { padding: 4px 7px; }
        QDialog#connectionDialog QTabWidget::tab-bar { alignment: center; }
        QDialog#connectionDialog QTabWidget::pane { border: 0; border-top: 1px solid #d7e2eb; }
        QDialog#connectionDialog QTabBar::tab {
            background: transparent; border: 1px solid transparent; border-radius: 6px;
            padding: 7px 13px; margin: 0 2px 6px 2px; color: #536a7e;
        }
        QDialog#connectionDialog QTabBar::tab:hover { background: #e7f0f8; }
        QDialog#connectionDialog QTabBar::tab:selected {
            background: #e0edf8; border-color: #c6ddf0; color: #144f7a; font-weight: 600;
        }
        QDialog#connectionDialog QTabBar::tab:focus { border-color: #2277ad; }
        QWidget#connectionFilters { background: #e8f0f7; }
        QDialog#connectionDialog QScrollArea#connectionCardScroll QScrollBar:vertical:disabled { background: transparent; }
        QDialog#connectionDialog QScrollArea#connectionCardScroll QScrollBar::handle:vertical:disabled { background: transparent; }
        QDialog#connectionDialog QToolButton[connectionCard="true"] {
            border: 1px solid #d7e2eb; border-radius: 8px; padding: 10px 4px; background: #ffffff;
        }
        QDialog#connectionDialog QToolButton[connectionCard="true"]:hover { background: #e9f3fb; border-color: #b5cde2; }
        QDialog#connectionDialog QToolButton[connectionCard="true"]:checked { background: #e0edf8; border-color: #5d9bc6; }
    )");
    auto* layout=new QVBoxLayout(this);layout->setContentsMargins(0,0,0,0);layout->setSpacing(0);
    pages_=new QStackedWidget;pages_->setObjectName("connectionWizardPages");layout->addWidget(pages_);
    if (!editing_ || original_.driver == K::Unknown)
        buildPicker();
    if (picker_ && ((!editing_ && chooseTypeFirst) || original_.driver == K::Unknown)) {
        showPicker();
        return;
    }
    buildSettings();
    chooseDriver(original_.driver);
    showSettings();
}

void ConnectionDialog::buildPicker() {
    picker_ = new QWidget(pages_);
    auto* pickerLayout=new QVBoxLayout(picker_);pickerLayout->setContentsMargins(0,0,0,0);pickerLayout->setSpacing(0);pages_->addWidget(picker_);
    auto* body=new QWidget;auto* bodyLayout=new QHBoxLayout(body);bodyLayout->setContentsMargins(0,0,0,0);bodyLayout->setSpacing(0);pickerLayout->addWidget(body,1);
    auto* filterScroll = new QScrollArea;
    filterScroll->setWidgetResizable(true);
    filterScroll->setFrameShape(QFrame::NoFrame);
    filterScroll->setFixedWidth(190);
    auto* filters=new QWidget;filters->setObjectName("connectionFilters");auto* filterLayout=new QVBoxLayout(filters);filterLayout->setContentsMargins(22,28,16,20);filterLayout->setSpacing(15);filterLayout->addWidget(new QLabel("连接筛选"));filterScroll->setWidget(filters);bodyLayout->addWidget(filterScroll);
    auto* content=new QWidget;auto* contentLayout=new QVBoxLayout(content);contentLayout->setContentsMargins(24,22,24,20);auto* pickerTitle=new QLabel("新建连接");pickerTitle->setObjectName("connectionTitle");pickerTitle->setAlignment(Qt::AlignCenter);contentLayout->addWidget(pickerTitle);
    auto* heading=new QHBoxLayout;heading->setContentsMargins(0,24,0,8);heading->addWidget(new QLabel("选择一个连接类型："));heading->addStretch();auto* search=new navidog::ui::TextInput;search->setObjectName("connectionTypeSearch");search->setPlaceholderText("搜索连接类型");search->setClearButtonEnabled(true);search->setMaximumWidth(188);search->addAction(icon("search"), QLineEdit::LeadingPosition);heading->addWidget(search);contentLayout->addLayout(heading);
    auto* cardScroll = new QScrollArea(content);
    cardScroll->setObjectName("connectionCardScroll");
    cardScroll->setWidgetResizable(true);
    cardScroll->setFrameShape(QFrame::NoFrame);
    cardScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    // Reserve the scrollbar width before the first layout and while filtering.
    cardScroll->setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOn);
    auto* scrollbar = cardScroll->verticalScrollBar();
    scrollbar->setEnabled(false);
    connect(scrollbar, &QScrollBar::rangeChanged, scrollbar, [scrollbar](int minimum, int maximum) {
        scrollbar->setEnabled(maximum > minimum);
    });
    auto* cardPanel = new QWidget;
    auto* grid=new QGridLayout(cardPanel);
    grid->setAlignment(Qt::AlignTop);
    grid->setHorizontalSpacing(10);
    grid->setVerticalSpacing(18);
    auto* empty = new QLabel("没有匹配的连接类型", content);
    empty->setAlignment(Qt::AlignCenter);
    empty->hide();
    contentLayout->addWidget(cardScroll,1);
    contentLayout->addWidget(empty);
    bodyLayout->addWidget(content,1);
    QVector<navidog::ui::Button*> cards;QVector<navidog::ui::CheckBox*> checks;
    for(int i=0;i<kinds.size();++i){const auto kind=kinds[i];auto* check=new navidog::ui::CheckBox(navidog::databaseKindName(kind));check->setChecked(true);filterLayout->addWidget(check);checks<<check;
        auto* card=new navidog::ui::Button(navidog::databaseKindName(kind),"choose_"+navidog::databaseKindKey(kind));card->setProperty("connectionCard",true);card->setIcon(navidog::ui::databaseIcon(kind));card->setIconSize(QSize(48,48));card->setToolButtonStyle(Qt::ToolButtonTextUnderIcon);card->setCheckable(true);card->setAutoExclusive(true);card->setMinimumSize(105,108);card->setSizePolicy(QSizePolicy::Expanding,QSizePolicy::Fixed);grid->addWidget(card,i/5,i%5);cards<<card;
        connect(card, &QToolButton::toggled, this, [this, kind](bool checked) {
            if (checked) {
                pendingKind_ = kind;
                next_->setEnabled(true);
            }
        });
    }
    cardScroll->setWidget(cardPanel);
    filterLayout->addStretch();
    auto filter=[search,cards,checks,grid,empty]{int count=0;for(int i=0;i<cards.size();++i){auto* card=cards[i];grid->removeWidget(card);bool show=checks[i]->isChecked() && card->text().contains(search->text().trimmed(),Qt::CaseInsensitive);card->setVisible(show);if(show){grid->addWidget(card,count/5,count%5);++count;}}empty->setVisible(count==0);};
    connect(search,&QLineEdit::textChanged,this,filter);for(auto* check:checks)connect(check,&QCheckBox::toggled,this,filter);
    auto* pickerFooter=new QHBoxLayout;pickerFooter->setContentsMargins(20,12,20,12);pickerFooter->addStretch();auto* cancel=new navidog::ui::PushButton("取消");pickerFooter->addWidget(cancel);next_=new navidog::ui::PushButton("下一步");next_->setObjectName("connectionNext");next_->setProperty("primary",true);next_->setEnabled(false);buttonIcon(next_, "arrow-right");pickerFooter->addWidget(next_);pickerLayout->addLayout(pickerFooter);connect(cancel,&QPushButton::clicked,this,&ConnectionDialog::reject);connect(next_,&QPushButton::clicked,this,&ConnectionDialog::showSettings);
}

void ConnectionDialog::buildSettings() {
    using namespace navidog::ui;
    settings_ = new QWidget(pages_);
    auto* settingsLayout = new QVBoxLayout(settings_);
    settingsLayout->setContentsMargins(0, 0, 0, 0);
    settingsLayout->setSpacing(0);
    pages_->addWidget(settings_);

    auto* header = new QWidget;
    header->setObjectName("connectionHeader");
    auto* headerLayout = new QHBoxLayout(header);
    headerLayout->setContentsMargins(26, 15, 26, 15);
    headerLayout->setSpacing(12);
    auto* badge = new QLabel;
    badge->setObjectName("connectionBadge");
    badge->setFixedSize(44, 44);
    badge->setAlignment(Qt::AlignCenter);
    badge->setPixmap(icon("database").pixmap(QSize(24, 24)));
    title_ = new QLabel;
    title_->setObjectName("connectionTitle");
    headerLayout->addWidget(badge);
    headerLayout->addWidget(title_, 1);
    settingsLayout->addWidget(header);

    tabs_ = new QTabWidget;
    tabs_->setObjectName("connectionSettingsTabs");
    tabs_->setIconSize(QSize(15, 15));
    settingsLayout->addWidget(tabs_, 1);

    QVBoxLayout* generalColumn;
    generalPage_ = page(generalColumn, settings_);
    general_ = section(generalColumn, "连接地址", "server");
    credentials_ = section(generalColumn, "身份验证", "user-round");
    name_ = new TextInput;
    name_->setObjectName("connectionName");
    name_->setPlaceholderText("例如：本地开发库");
    host_ = new TextInput;
    host_->setObjectName("connectionHost");
    host_->setAccessibleName("主机");
    host_->setPlaceholderText("主机名或 IP 地址");
    port_ = new NumberInput;
    port_->setObjectName("connectionPort");
    port_->setAccessibleName("端口");
    port_->setRange(1, 65535);
    port_->setFixedSize(101, 34);
    host_->setFixedHeight(34);
    endpoint_ = new QWidget;
    auto* endpointLayout = inlineRow(endpoint_);
    endpointLayout->addWidget(host_, 1);
    endpointLayout->addWidget(port_);
    database_ = new TextInput;
    database_->setObjectName("databasePath");
    user_ = new TextInput;
    user_->setObjectName("connectionUser");
    password_ = new PasswordInput;
    password_->setObjectName("connectionPassword");
    passwordless_ = new CheckBox("此连接无需密码");
    passwordless_->setObjectName("connectionPasswordless");
    path_ = new QWidget;
    auto* pathLayout = inlineRow(path_);
    pathLayout->addWidget(database_, 1);
    browse_ = new PushButton("浏览…");
    browse_->setObjectName("browseDatabase");
    buttonIcon(browse_, "folder-open");
    pathLayout->addWidget(browse_);
    databaseLabel_ = new QLabel;
    databaseLabel_->setBuddy(database_);

    extra_ = new ConnectionOptionsEditor(this);
    for (auto* formPage : {extra_->advancedPage, extra_->sslPage, extra_->sshPage,
                           extra_->httpPage, extra_->notesPage}) formPage->hide();
    advancedPage_ = extra_->advancedPage;
    auto* advanced = extra_->advancedForm;
    sslPage_ = extra_->sslPage;
    tls_ = extra_->tls;
    tls_->setObjectName("connectionTls");
    extra_->outputContext = [this] {
        navidog::ConnectionProfile value;
        value.name = name_->text();
        value.driver = kind_;
        value.database = database_->text();
        return navidog::ui::exportContext(value);
    };

    oceanBaseMode_ = new Select;
    oceanBaseMode_->setObjectName("oceanBaseTenantMode");
    oceanBaseMode_->addItem("MySQL 模式", QVariant::fromValue(K::OceanBase));
    oceanBaseMode_->addItem("Oracle 模式", QVariant::fromValue(K::OceanBaseOracle));
    h2Mode_ = new Select;
    h2Mode_->setObjectName("h2ConnectionMode");
    h2Mode_->addItems({"TCP 服务", "本地文件"});
    general_->addRow("名称", name_);
    general_->addRow("租户模式", oceanBaseMode_);
    general_->addRow("连接方式", h2Mode_);
    general_->addRow("连接类型", extra_->oracleAddress);
    auto* endpointLabel = new QLabel("主机与端口");
    endpointLabel->setBuddy(host_);
    general_->addRow(endpointLabel, endpoint_);
    oracleIdentity_ = new QWidget;
    auto* identityLayout = inlineRow(oracleIdentity_);
    identityLayout->addWidget(extra_->serviceName);
    identityLayout->addWidget(extra_->sid);
    identityLayout->addStretch();
    general_->addRow("连接标识", oracleIdentity_);
    general_->addRow(databaseLabel_, path_);

    credentials_->addRow("用户名", user_);
    credentials_->addRow("密码", password_);
    auto* passwordOptions = new QWidget;
    auto* passwordOptionsLayout = inlineRow(passwordOptions);
    passwordOptionsLayout->addWidget(passwordless_);
    passwordOptionsLayout->addWidget(extra_->savePassword);
    passwordOptionsLayout->addStretch();
    credentials_->addRow(QString{}, passwordOptions);
    credentials_->addRow("角色", extra_->oracleRole);
    credentials_->addRow(QString{}, extra_->externalAuthentication);
    connect(h2Mode_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{
        if(kind_==K::H2){
            database_->clear();
            updateDriver();
        }
    });
    connect(oceanBaseMode_,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this](int index){
        if(index<0 || !navidog::isOceanBase(kind_)) return;
        const auto target=oceanBaseMode_->itemData(index).value<K>();
        if(target!=kind_) chooseDriver(target);
    });
    group_=new navidog::ui::Select;group_->setObjectName("connectionGroup");group_->addItem("我的连接",QString{});for(const auto& g:groups_)group_->addItem(g.name,g.id);advanced->addRow("所属分组",group_);
    version_=new navidog::ui::Select;version_->setObjectName("versionSelect");advanced->addRow("服务端版本",version_);readOnly_=new navidog::ui::CheckBox("使用只读会话");readOnly_->setObjectName("connectionReadOnly");extra_->sessionForm->addRow(readOnly_);
    mongoAuthDatabase_ = new navidog::ui::TextInput;
    mongoAuthDatabase_->setObjectName("mongoAuthDatabase");
    mongoAuthDatabase_->setPlaceholderText("admin");
    advanced->addRow("认证数据库", mongoAuthDatabase_);
    driverNote_=new QLabel;driverNote_->setObjectName("driverStatus");driverNote_->setWordWrap(true);driverNote_->setTextFormat(Qt::PlainText);advanced->addRow("官方驱动",driverNote_);
    QVBoxLayout* databaseColumn;
    databasePage_ = page(databaseColumn, settings_);
    auto* databaseForm = section(databaseColumn, "默认数据库", "database");
    initialDatabase_ = new TextInput;
    initialDatabase_->setObjectName("initialDatabase");
    initialDatabase_->setPlaceholderText("可留空，连接后浏览数据库");
    databaseForm->addRow("初始数据库", initialDatabase_);

    auto* actions = new QWidget;
    actions->setObjectName("connectionFooter");
    auto* actionsLayout = new QVBoxLayout(actions);
    actionsLayout->setContentsMargins(22, 11, 22, 11);
    actionsLayout->setSpacing(6);
    settingsLayout->addWidget(actions);
    result_ = new QLabel;
    result_->setObjectName("connectionTestResult");
    result_->setWordWrap(true);
    result_->setTextFormat(Qt::PlainText);
    result_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    result_->setMaximumHeight(85);
    actionsLayout->addWidget(result_);
    result_->hide();
    auto* footer = new QHBoxLayout;
    footer->setSpacing(8);
    actionsLayout->addLayout(footer);

    back_ = new PushButton("上一步", actions);
    back_->setObjectName("connectionBack");
    buttonIcon(back_, "arrow-left");
    if (editing_) back_->hide();
    footer->addWidget(back_);
    auto* drivers = new PushButton("驱动与运行时");
    drivers->setObjectName("manageConnectionDriver");
    buttonIcon(drivers, "settings-2");
    footer->addWidget(drivers);
    footer->addStretch();
    auto* settingsCancel = new PushButton("取消");
    footer->addWidget(settingsCancel);
    connect(settingsCancel, &QPushButton::clicked, this, &ConnectionDialog::reject);
    test_ = new PushButton("测试连接");
    test_->setObjectName("testConnection");
    buttonIcon(test_, "plug-zap");
    footer->addWidget(test_);
    buttons_ = new FormButtons;
    auto* unusedCancel = buttons_->button(QDialogButtonBox::Cancel);
    buttons_->removeButton(unusedCancel);
    delete unusedCancel;
    auto* save = buttons_->button(QDialogButtonBox::Save);
    save->setText("保存连接");
    buttonIcon(save, "check");
    buttons_->setSizePolicy(QSizePolicy::Maximum, QSizePolicy::Fixed);
    footer->addWidget(buttons_);
    connect(drivers, &QPushButton::clicked, this, [this] {
        if (!testing_) done(ManageDrivers);
    });
    connect(back_,&QPushButton::clicked,this,&ConnectionDialog::showPicker);connect(passwordless_,&QCheckBox::toggled,this,[this](bool checked){password_->setEnabled(!checked && kind_!=K::SQLite && !(kind_==K::Oracle && extra_->externalAuthentication->isChecked()));if(checked)extra_->savePassword->setChecked(false);extra_->savePassword->setEnabled(!checked && kind_!=K::SQLite && navidog::localSecretStoreAvailable());});
    connect(browse_,&QPushButton::clicked,this,[this]{auto file=QFileDialog::getOpenFileName(this,kind_==K::H2?"选择 H2 数据库":kind_==K::DuckDb?"选择 DuckDB 数据库":"选择 SQLite 数据库",database_->text(),kind_==K::H2?"H2 (*.mv.db)":kind_==K::DuckDb?"DuckDB (*.duckdb *.db);;所有文件 (*)":"SQLite (*.db *.sqlite *.sqlite3);;所有文件 (*)");if(!file.isEmpty())database_->setText(file);});
    connect(buttons_,&QDialogButtonBox::rejected,this,&ConnectionDialog::reject);connect(buttons_,&QDialogButtonBox::accepted,this,[this]{if(validate())accept();});
    connect(test_,&QPushButton::clicked,this,[this]{if(!validate(false))return;testId_=QUuid::createUuid().toString();if(service_.testConnection(profile(),testId_)){setTesting(true);result_->setStyleSheet({});setResult("正在测试连接…");}else setResult("正在处理其他数据库操作，请稍后重试。");});
    connect(&service_,&navidog::QueryService::connectionTestCompleted,this,[this](const QString& id,const navidog::QueryOutcome& outcome){if(id!=testId_)return;setTesting(false);if(!outcome.sshHostKey.isEmpty()){auto p=profile();auto warning=QString("SSH 服务器：%1:%2\n指纹：%3\n\n请通过可信渠道核对指纹。%4").arg(p.ssh.host).arg(p.ssh.port).arg(outcome.sshFingerprint,outcome.sshHostKeyMismatch?"已保存的密钥发生变化。是否替换并重新测试？":"是否信任此密钥并重新测试？");if(QMessageBox::warning(this,"核对 SSH 主机密钥",warning,QMessageBox::Yes|QMessageBox::Cancel,QMessageBox::Cancel)==QMessageBox::Yes){extra_->hostKey=outcome.sshHostKey;test_->click();}return;}if(outcome.result.cancelled){setResult("测试已停止");return;}const bool ok=outcome.result.error.isEmpty();result_->setStyleSheet(ok?"color:#24734b":"color:#a63d32");setResult(ok?QString("连接成功 · %1 · %2 ms").arg(outcome.serverVersion).arg(outcome.result.elapsedMs):"连接失败：\n"+outcome.result.error);});
    extra_->changed=[this]{if(!testing_)setResult({});bool oracle=kind_==K::Oracle;bool tns=oracle && extra_->oracleAddress->currentIndex()==1;host_->setEnabled(!tns);port_->setEnabled(!tns);oracleIdentity_->setEnabled(!tns);if(oracle)databaseLabel_->setText(tns?"网络服务名：":extra_->sid->isChecked()?"SID：":"服务名称：");bool external=oracle && extra_->externalAuthentication->isChecked();user_->setEnabled(!external);password_->setEnabled(!external && !passwordless_->isChecked());extra_->savePassword->setEnabled(!external && !passwordless_->isChecked() && kind_!=K::SQLite && navidog::localSecretStoreAvailable());};
    extra_->changed();
    alignLabels(this);
    auto invalidate=[this]{if(!testing_)setResult({});};for(auto* edit:{host_,database_,initialDatabase_,user_,password_})connect(edit,&QLineEdit::textChanged,this,invalidate);connect(port_,QOverload<int>::of(&QSpinBox::valueChanged),this,invalidate);connect(tls_,&QCheckBox::toggled,this,invalidate);connect(readOnly_,&QCheckBox::toggled,this,invalidate);connect(passwordless_,&QCheckBox::toggled,this,invalidate);
}
void ConnectionDialog::resumeAfterDriverManagement(const QString& jar) {
    if (!jar.isEmpty()) extra_->setJdbcDriverJar(jar);
    for (const auto& entry : navidog::driverRegistry()) if (entry.id == kind_) {
        driverNote_->setText(entry.provider + "\n" + entry.status);
        test_->setEnabled(entry.ready);
        break;
    }
}

void ConnectionDialog::chooseDriver(K kind) {
    if(kind==K::Unknown)return;
    if(kind_!=K::Unknown)drafts_[int(kind_)]=profile();
    auto p=drafts_.value(int(kind),original_);
    if(!drafts_.contains(int(kind)) && navidog::isOceanBase(kind) && navidog::isOceanBase(kind_)) {
        p=drafts_.value(int(kind_));
        p.driver=kind;
        p.database.clear();
        p.user.clear();
        p.password.clear();
        p.advanced.initialSql.clear();
        p.advanced.socketFile.clear();
        p.advanced.charset.clear();
        p.advanced.keepAlive=false;
        p.advanced.compression=false;
        p.ssl.serverName.clear();
        p.http={};
        p.readOnly=false;
        p.savePassword=false;
        p.credentialSource=navidog::CredentialSource::Prompt;
    } else if(!drafts_.contains(int(kind)) && kind!=original_.driver){p.driver=kind;p.database.clear();p.password.clear();p.advanced={};p.ssl={};p.ssh={};p.http={};p.oracle={};p.jdbcDriverJar.clear();p.h2File=false;p.mongoAuthDatabase.clear();p.savePassword=false;if(kind==K::SQLServer || kind==K::Oracle)p.ssl.verification=navidog::SslVerification::Identity;p.version=navidog::DatabaseVersion::Auto;p.user=(kind==K::MySQL || kind==K::MariaDB || kind==K::TiDB)?"root":navidog::usesNativePostgres(kind)?"postgres":kind==K::H2?"sa":"";p.credentialSource=navidog::CredentialSource::Prompt;for(const auto& d:navidog::driverRegistry())if(d.id==kind)p.port=d.defaultPort?d.defaultPort:5432;if(navidog::usesNativePostgres(kind))p.database="postgres";if(kind==K::Oracle)p.database="ORCL";
        if(kind==K::ClickHouse){p.user="default";p.database="default";p.tls=false;}
        if(kind==K::MongoDb)p.tls=false;
        if(kind==K::CockroachDb){p.user="root";p.database="defaultdb";}
        if(kind==K::YugabyteDb){p.user="yugabyte";p.database="yugabyte";}
        if(kind==K::OpenGauss)p.database="postgres";
        if(navidog::isAnalyticalMySql(kind))p.user="root";
        if(kind==K::DuckDb)p.tls=false;if(navidog::usesJdbcDriver(kind) || kind==K::Redis)p.tls=false;}
    kind_=kind;
    {QSignalBlocker block(h2Mode_);h2Mode_->setCurrentIndex(p.h2File?1:0);}
    updateDriver();extra_->setProfile(p);mongoAuthDatabase_->setText(p.mongoAuthDatabase);name_->setText(p.name);host_->setText(p.host);port_->setValue(p.port);database_->setText(p.database);initialDatabase_->setText(p.database);user_->setText(p.user);password_->setText(p.password);version_->setCurrentIndex(qMax(0,version_->findData(QVariant::fromValue(p.version))));group_->setCurrentIndex(qMax(0,group_->findData(p.groupId)));tls_->setChecked(p.tls);readOnly_->setChecked(p.readOnly && readOnly_->isEnabled());passwordless_->setChecked(p.credentialSource==navidog::CredentialSource::Passwordless);password_->setEnabled(!passwordless_->isChecked());
    if (picker_) {
        const auto cardKind = navidog::isOceanBase(kind) ? K::OceanBase : kind;
        if (auto* card = picker_->findChild<QToolButton*>("choose_" + navidog::databaseKindKey(cardKind)))
            card->setChecked(true);
    }
}
void ConnectionDialog::updateDriver() {
    const bool h2=kind_==K::H2, h2File=h2 && h2Mode_->currentIndex()==1;
    const bool local=navidog::isFileDatabase(kind_),dbTab=navidog::isMySqlFamily(kind_) ||
        navidog::isAnalyticalMySql(kind_) || kind_==K::SQLServer;
    mongoAuthDatabase_->setVisible(kind_==K::MongoDb);
    extra_->advancedForm->labelForField(mongoAuthDatabase_)->setVisible(kind_==K::MongoDb);
    {
        QSignalBlocker block(oceanBaseMode_);
        oceanBaseMode_->setCurrentIndex(kind_==K::OceanBaseOracle?1:0);
        oceanBaseMode_->setVisible(navidog::isOceanBase(kind_));
        general_->labelForField(oceanBaseMode_)->setVisible(navidog::isOceanBase(kind_));
    }
    h2Mode_->setVisible(h2);
    general_->labelForField(h2Mode_)->setVisible(h2);
    user_->setPlaceholderText(navidog::isOceanBase(kind_)?"用户@租户 或 用户@租户#集群":QString{});
    title_->setText(QString(editing_?"编辑连接（%1）":"新建连接（%1）").arg(navidog::databaseKindName(kind_)));
    while (tabs_->count()) tabs_->removeTab(0);
    tabs_->addTab(generalPage_, icon("server"), "常规");
    tabs_->addTab(advancedPage_, icon("sliders-horizontal"), "高级");
    if (dbTab) tabs_->addTab(databasePage_, icon("database"), "数据库");
    if (!local && kind_ != K::Redis && !navidog::usesJdbcCatalog(kind_))
        tabs_->addTab(sslPage_, icon("shield-check"), "SSL");
    if (!local && !h2File) tabs_->addTab(extra_->sshPage, icon("terminal"), "SSH");
    if (navidog::isMySqlFamily(kind_) || navidog::usesNativePostgres(kind_) || kind_ == K::SQLite)
        tabs_->addTab(extra_->httpPage, icon("globe"), "HTTP");
    tabs_->addTab(extra_->notesPage, icon("sticky-note"), "备注");
    extra_->updateKind(kind_);
    version_->clear();version_->addItem("自动检测",QVariant::fromValue(navidog::DatabaseVersion::Auto));for(const auto& v:navidog::versionsFor(kind_))version_->addItem(v.name,QVariant::fromValue(v.version));
    showRow(general_, endpoint_, !local && !h2File);
    credentials_->parentWidget()->setVisible(!local);
    const bool initialPath=!dbTab && !(kind_==K::OceanBaseOracle || kind_==K::Dameng);
    showRow(general_, path_, initialPath);browse_->setVisible(local || h2File);databaseLabel_->setText((local || h2File)?"数据库文件：":kind_==K::Oracle?"服务名称：":kind_==K::Redis?"数据库编号：":"初始数据库：");database_->setPlaceholderText(h2File?"选择现有 .mv.db 文件":kind_==K::DuckDb?"选择现有 DuckDB 文件":local?"选择现有 SQLite 数据库文件":kind_==K::Oracle?"例如 FREEPDB1":kind_==K::Redis?"默认 0":navidog::usesJdbcCatalog(kind_)?"输入数据库名称":"postgres");
    readOnly_->setEnabled(!navidog::usesSchemaAtConnection(kind_) && kind_!=K::SQLServer && !navidog::isCommandDatabase(kind_) && kind_!=K::ClickHouse);if(!readOnly_->isEnabled())readOnly_->setChecked(false);
    const bool oracle = kind_ == K::Oracle;
    showRow(general_, extra_->oracleAddress, oracle);
    showRow(general_, oracleIdentity_, oracle);
    showRow(credentials_, extra_->oracleRole, oracle);
    showRow(credentials_, extra_->externalAuthentication, oracle);
    extra_->savePassword->setVisible(!local);

    for(const auto& d:navidog::driverRegistry())if(d.id==kind_){driverNote_->setText(d.provider+"\n"+d.status);test_->setEnabled(d.ready);}
    database_->setReadOnly(original_.id=="harbor-demo");browse_->setEnabled(original_.id!="harbor-demo");back_->setEnabled(original_.id!="harbor-demo");setResult({});
}
void ConnectionDialog::showSettings() {
    if (picker_ && pages_->currentWidget() == picker_) {
        if (pendingKind_ == K::Unknown)
            return;
        if (!settings_)
            buildSettings();
        const auto activeCard = navidog::isOceanBase(kind_) ? K::OceanBase : kind_;
        if (pendingKind_ != activeCard)
            chooseDriver(pendingKind_);
        next_->setDefault(false);
    }
    pages_->setCurrentWidget(settings_);
    name_->setFocus();
    buttons_->button(QDialogButtonBox::Save)->setDefault(true);
}

void ConnectionDialog::showPicker() {
    if (!picker_ || testing_)
        return;
    pages_->setCurrentWidget(picker_);
    if (settings_)
        buttons_->button(QDialogButtonBox::Save)->setDefault(false);
    next_->setDefault(true);
}

navidog::ConnectionProfile ConnectionDialog::profile() const {
    if (!settings_) {
        auto profile = original_;
        profile.driver = K::Unknown;
        return profile;
    }
    auto p=original_;extra_->apply(p);p.name=name_->text().trimmed();p.groupId=group_->currentData().toString();p.driver=kind_;p.h2File=kind_==K::H2 && h2Mode_->currentIndex()==1;p.version=version_->currentData().value<navidog::DatabaseVersion>();p.host=host_->text().trimmed();p.port=port_->value();p.database=(navidog::isMySqlFamily(kind_) || navidog::isAnalyticalMySql(kind_) || kind_==K::SQLServer?initialDatabase_:database_)->text().trimmed();p.mongoAuthDatabase=kind_==K::MongoDb?mongoAuthDatabase_->text().trimmed():QString{};p.user=user_->text().trimmed();p.password=password_->text();p.tls=tls_->isChecked();p.readOnly=readOnly_->isEnabled() && readOnly_->isChecked();p.savePassword=p.savePassword && !passwordless_->isChecked() && !(p.driver==K::Oracle && p.oracle.externalAuthentication);p.credentialSource=passwordless_->isChecked()?navidog::CredentialSource::Passwordless:(p.savePassword || p.ssh.savePassword || p.ssh.savePassphrase || p.http.savePassword || p.ssl.saveDamengKeystorePassword)?navidog::CredentialSource::LocalEncrypted:navidog::CredentialSource::Prompt;p.secretsLoaded=original_.secretsLoaded || password_->isModified() || p.password!=original_.password || p.ssh.password!=original_.ssh.password || p.ssh.passphrase!=original_.ssh.passphrase || p.http.password!=original_.http.password || p.ssl.damengKeystorePassword!=original_.ssl.damengKeystorePassword;p.credentialContainer.clear();p.credentialVariable.clear();if(p.driver==K::OceanBaseOracle || p.driver==K::Dameng)p.database.clear();if(p.driver!=original_.driver){p.detectedVersion=navidog::DatabaseVersion::Unknown;p.serverVersion.clear();}if(navidog::usesNativePostgres(p.driver) && p.database.isEmpty())p.database="postgres";if(p.h2File){p.ssh.enabled=false;if(!p.database.isEmpty())p.database=QFileInfo(p.database).absoluteFilePath();}if(navidog::usesJdbcCatalog(p.driver) || p.driver==K::Redis)p.tls=false;if(navidog::isFileDatabase(p.driver) && !p.http.enabled && !p.database.isEmpty())p.database=QFileInfo(p.database).absoluteFilePath();return p;
}
bool ConnectionDialog::validate(bool requireName) {
    auto p=profile();QString error;QWidget* focus=nullptr;
    if(requireName && p.name.isEmpty()){error="请填写连接名称。";focus=name_;}else if(kind_==K::Unknown){showPicker();return false;}else if(p.driver==K::SQLite && !p.http.enabled && (database_->text().trimmed().isEmpty() || !QFileInfo(p.database).isFile())){error="请选择已存在的 SQLite 数据库文件。";focus=database_;}else if(!navidog::isFileDatabase(p.driver) && !p.h2File && p.host.isEmpty() && !(p.driver==K::Oracle && p.oracle.addressKind==navidog::OracleAddressKind::TNS)){error="请填写主机。";focus=host_;}else if(p.driver==K::Oracle && p.database.isEmpty()){error="请填写 Oracle 服务名称。";focus=database_;}
    if(error.isEmpty()){try{navidog::validateConnectionOptions(p);return true;}catch(const std::exception& e){error=QString::fromUtf8(e.what());}}tabs_->setCurrentWidget(p.driver==K::Dameng && error.contains(".keystore")?sslPage_:navidog::usesJdbcDriver(p.driver) && error.contains("JDBC JAR")?advancedPage_:generalPage_);result_->setStyleSheet("color:#a63d32");setResult(error);if(focus)focus->setFocus();return false;
}
void ConnectionDialog::setResult(const QString& text) {
    result_->setText(text);
    result_->setVisible(!text.isEmpty());
}
void ConnectionDialog::setTesting(bool value){testing_=value;tabs_->setEnabled(!value);back_->setEnabled(!value && original_.id!="harbor-demo");buttons_->button(QDialogButtonBox::Save)->setEnabled(!value);test_->setEnabled(!value);}
void ConnectionDialog::reject(){if(testing_)service_.cancel();Dialog::reject();}
