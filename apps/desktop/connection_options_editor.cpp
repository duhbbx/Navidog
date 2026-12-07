#include "navidog/database_sql.hpp"
#include "editor.hpp"
#include "connection_options_editor.hpp"
#include "connection_form.hpp"
#include "navidog/manual_jdbc_profiles.hpp"
#include "navidog/native_wire_profiles.hpp"
#include "navidog/ssh_tunnel.hpp"
#include "navidog/secret_store.hpp"
#include "navidog/credentials.hpp"
#include "ssh_key_dialog.hpp"
#include <QVBoxLayout>
#include <QHBoxLayout>
#include <QScrollArea>
#include <QFileDialog>
#include <QDialogButtonBox>
#include <QGroupBox>
#include <QLabel>
#include <QSignalBlocker>
#include <QSaveFile>
#include "message_dialog.hpp"
#include "navidog/http_tunnel.hpp"
namespace {
using K=navidog::DatabaseKind;
using namespace navidog::ui;
using namespace navidog::ui::connectionForm;

}
bool ConnectionOptionsEditor::sshEnabled() const { return check_.value("useSsh")->isChecked(); }
void ConnectionOptionsEditor::notify(){if(changed)changed();}
void ConnectionOptionsEditor::setJdbcDriverJar(const QString& path) { text_["jdbcDriverJar"]->setText(path); }
void ConnectionOptionsEditor::watch(QWidget* widget){if(auto* e=qobject_cast<QLineEdit*>(widget))connect(e,&QLineEdit::textChanged,this,[this]{notify();});else if(auto* c=qobject_cast<QComboBox*>(widget))connect(c,QOverload<int>::of(&QComboBox::currentIndexChanged),this,[this]{updateEnabled();notify();});else if(auto* s=qobject_cast<QSpinBox*>(widget))connect(s,QOverload<int>::of(&QSpinBox::valueChanged),this,[this]{notify();});else if(auto* b=qobject_cast<QCheckBox*>(widget))connect(b,&QCheckBox::toggled,this,[this]{updateEnabled();notify();});}
TextInput* ConnectionOptionsEditor::input(QFormLayout* form, QString key, QString label, bool password) {
    TextInput* edit = password ? static_cast<TextInput*>(new PasswordInput) : new TextInput;
    edit->setObjectName("connection_" + key);
    text_[key] = edit;
    form->addRow(label, edit);
    watch(edit);
    return edit;
}

TextInput* ConnectionOptionsEditor::file(QFormLayout* form, QString key, QString label, bool directory) {
    auto* row = new QWidget;
    auto* layout = inlineRow(row);
    auto* edit = new TextInput;
    edit->setObjectName("connection_" + key);
    edit->setAccessibleName(label);
    text_[key] = edit;
    layout->addWidget(edit, 1);
    auto* browse = new PushButton;
    browse->setProperty("connectionIconOnly", true);
    browse->setToolTip(directory ? "选择文件夹" : "选择文件");
    browse->setAccessibleName(browse->toolTip());
    buttonIcon(browse, "folder-open");
    layout->addWidget(browse);
    auto* caption = new QLabel(label);
    caption->setBuddy(edit);
    form->addRow(caption, row);
    rows_[key] = row;
    watch(edit);
    connect(browse, &QPushButton::clicked, this, [edit, directory, row] {
        const auto path = directory ? QFileDialog::getExistingDirectory(row, "选择文件夹", edit->text())
                                    : QFileDialog::getOpenFileName(row, "选择文件", edit->text());
        if (!path.isEmpty()) edit->setText(path);
    });
    return edit;
}

navidog::ui::CheckBox* ConnectionOptionsEditor::check(QFormLayout* form,QString key,QString label){auto* value=new navidog::ui::CheckBox(label);value->setObjectName("connection_"+key);check_[key]=value;form->addRow(value);watch(value);return value;}
navidog::ui::NumberInput* ConnectionOptionsEditor::number(QFormLayout* form,QString key,QString label,int min,int max){auto* value=new navidog::ui::NumberInput;value->setObjectName("connection_"+key);value->setRange(min,max);value->setMaximumWidth(110);number_[key]=value;form->addRow(label,value);watch(value);return value;}
navidog::ui::Select* ConnectionOptionsEditor::select(QFormLayout* form,QString key,QString label,const QStringList& values,bool editable){auto* value=new navidog::ui::Select;value->setObjectName("connection_"+key);value->setEditable(editable);value->addItems(values);select_[key]=value;form->addRow(label,value);watch(value);return value;}
void ConnectionOptionsEditor::optionalNumber(QFormLayout* form, const QString& flag, const QString& key,
                                              const QString& label, int minimum, int maximum) {
    auto* row = new QWidget;
    rows_[key] = row;
    auto* layout = inlineRow(row);
    layout->setSpacing(14);
    auto* enabled = new CheckBox("启用");
    enabled->setMinimumWidth(58);
    enabled->setObjectName("connection_" + flag);
    enabled->setAccessibleName(label);
    check_[flag] = enabled;
    layout->addWidget(enabled);
    auto* value = new NumberInput;
    value->setObjectName("connection_" + key);
    value->setAccessibleName(label + "数值");
    value->setRange(minimum, maximum);
    value->setFixedWidth(112);
    number_[key] = value;
    layout->addWidget(value);
    layout->addStretch();
    auto* caption = new QLabel(label);
    caption->setBuddy(enabled);
    form->addRow(caption, row);
    watch(enabled);
    watch(value);
}

ConnectionOptionsEditor::ConnectionOptionsEditor(QWidget* parent) : QObject(parent) {
    QVBoxLayout* advancedColumn;
    advancedPage = page(advancedColumn, parent);
    behaviorForm_ = section(advancedColumn, "连接行为", "timer");
    advancedForm = section(advancedColumn, "驱动与配置", "sliders-horizontal");
    sessionForm = section(advancedColumn, "会话设置", "terminal");
    auto* behavior = behaviorForm_;
    number(behavior, "connectTimeout", "连接超时（秒）", 1, 600);
    optionalNumber(behavior, "readTimeoutEnabled", "readTimeout", "读取 / 查询超时（秒）", 1, 86400);
    optionalNumber(behavior, "writeTimeoutEnabled", "writeTimeout", "写入超时（秒）", 1, 86400);
    optionalNumber(behavior, "keepAlive", "keepAliveSeconds", "保持连接间隔（秒）", 1, 86400);
    optionalNumber(behavior, "limitSessions", "maxSessions", "连接会话上限", 1, 16);
    check(behavior, "autoConnect", "自动连接");
    check(behavior, "compression", "使用压缩");
    check(behavior, "useSocket", "使用 Socket 文件");
    file(behavior, "socket", "Socket 文件");

    select(advancedForm, "charset", "客户端字符集", {"utf8mb4"}, true);
    file(advancedForm, "jdbcDriverJar", "JDBC 驱动 JAR")->setPlaceholderText("选择数据库官方 JDBC JAR");
    file(advancedForm, "oracleClient", "Oracle 客户端", true);
    file(advancedForm, "oracleConfig", "TNS 配置目录", true);
    select(advancedForm,"sqlServerOdbcDriver","SQL Server ODBC 驱动",{"自动（优先 18）","Microsoft ODBC 18","Microsoft ODBC 17"})
        ->setToolTip("选择本机安装的驱动。旧服务器的 TLS 能力取决于系统和服务器补丁。");
    file(advancedForm,"cacheJava","Caché 运行时")->setPlaceholderText("可选，选择 Java 17 的 bin/java");
    auto* atelier=number(advancedForm,"atelierPort","Atelier 源码 API 端口",0,65535);
    atelier->setSpecialValueText("关闭");
    atelier->setToolTip("使用当前连接主机、Namespace 和凭据访问 Web Gateway。Caché 通过此端口保存并编译对象源码。");
    check(advancedForm,"atelierTls","Atelier 使用 HTTPS（验证证书）")
        ->setToolTip("远程连接需要 HTTPS 或 SSH 隧道。本机可使用 HTTP。");
    input(advancedForm,"jdbcDriverClass","JDBC 驱动类");
    input(advancedForm,"jdbcConnectionUrl","JDBC URL")->setToolTip("按厂商说明配置地址和 TLS。账号、密码和令牌请填写在凭据栏。");
    input(advancedForm,"hiveHttpPath","Thrift HTTP 路径")->setPlaceholderText("留空使用 binary，HTTP 默认路径为 cliservice");
    input(advancedForm,"hivePrincipal","Kerberos 服务主体")->setPlaceholderText("可选，例如 hive/server.example.com@EXAMPLE.COM");
    file(advancedForm,"hiveJava","Kerberos 使用的 Java 17")->setPlaceholderText("选择 Java 17 的 bin/java");
    file(advancedForm,"hiveKrb5Config","Kerberos 配置")->setPlaceholderText("留空使用系统 krb5.conf");
    input(advancedForm,"databendWarehouse","Warehouse");
    input(advancedForm,"bigQueryLocation","作业区域")->setPlaceholderText("例如 US 或 europe-west1");
    input(advancedForm,"bigQueryMaxBilled","扫描预算（字节）")->setPlaceholderText("留空使用项目默认限制");
    input(advancedForm,"cnosTenant","CnosDB 租户")->setPlaceholderText("cnosdb");
    file(advancedForm,"tdWsLibrary","TDengine 客户端库")->setPlaceholderText("libtaosws（6041）或 libtaos（6030）");
    select(advancedForm,"iotdbModel","IoTDB 数据模型",{"树模型","表模型"},false);
    select(advancedForm,"cassandraConsistency","CQL 一致性级别",{"LOCAL_ONE","ONE","QUORUM","LOCAL_QUORUM","ALL"},false);
    select(advancedForm,"kafkaSasl","SASL 机制",{"PLAIN","SCRAM-SHA-256","SCRAM-SHA-512"},false);
    input(sessionForm, "applicationName", "应用名称");
    initialSql_ = new SqlEditor;
    initialSql_->setSqlToolsEnabled(false, false);
    initialSql_->setObjectName("connectionInitialSql");
    initialSql_->setFixedHeight(82);
    initialSql_->setPlaceholderText("建立连接后执行的 SQL");
    sessionForm->addRow("初始查询", initialSql_);
    connect(initialSql_, &QPlainTextEdit::textChanged, this, [this] { notify(); });

    QVBoxLayout* sslColumn;
    sslPage = page(sslColumn, parent);
    auto* ssl = sslForm_ = section(sslColumn, "传输加密", "shield-check");
    tls = check(ssl, "useTls", "使用 SSL");
    select(ssl, "sslVerification", "服务器验证", {"加密连接", "验证 CA 证书", "验证 CA 和服务器主机名"});
    file(ssl, "sslCA", "CA 证书");
    file(ssl, "sslCertificate", "客户端证书");
    file(ssl, "sslKey", "客户端密钥");
    input(ssl, "sslServerName", "服务器主机名")->setPlaceholderText("默认使用数据库主机名");
    input(ssl, "sslCiphers", "TLS 密码套件")->setToolTip("例如 ECDHE-RSA-AES256-GCM-SHA384");
    auto* tlsVersions = select(ssl, "tlsVersions", "TLS 版本", {});
    tlsVersions->addItem("默认（由驱动协商）", QString{});
    tlsVersions->addItem("TLS 1.2 或 1.3", "TLSv1.2,TLSv1.3");
    tlsVersions->addItem("仅 TLS 1.2", "TLSv1.2");
    tlsVersions->addItem("仅 TLS 1.3", "TLSv1.3");
    tlsVersions->setToolTip("默认使用当前数据库驱动的 TLS 协商设置");
    file(ssl, "oracleWallet", "Oracle 钱包目录", true);
    input(ssl, "oracleServerDN", "服务器证书 DN");
    file(ssl, "damengKeystoreDirectory", "证书目录", true)->setPlaceholderText("包含 .keystore 的目录");
    input(ssl, "damengKeystorePassword", "密钥库密码", true)->setPlaceholderText("留空使用达梦默认密码");
    check(ssl, "saveDamengKeystorePassword", "记住密钥库密码（本机加密）");
    auto* damengTlsHelp = new QLabel("达梦服务器需启用认证并加密的 SSL 模式（ENABLE_ENCRYPT 为 1 或 5）。SSL 可以和 SSH 隧道一起使用。");
    damengTlsHelp->setWordWrap(true);
    damengTlsHelp->setObjectName("connectionHint");
    ssl->addRow(damengTlsHelp);
    rows_["damengTlsHelp"] = damengTlsHelp;

    QVBoxLayout* sshColumn;
    sshPage = page(sshColumn, parent);
    auto* ssh = sshForm = section(sshColumn, "SSH 隧道", "terminal");
    sshHeading_ = ssh->parentWidget()->findChild<QLabel*>("connectionSectionTitle");
    auto* auth = sshAuthForm_ = section(sshColumn, "身份验证与主机密钥", "key-round");
    auto* session = sshSessionForm_ = section(sshColumn, "会话与登录命令", "sliders-horizontal");
    check(ssh, "useSsh", "使用 SSH 隧道");
    auto* host = input(ssh, "sshHost", "主机");
    host->setPlaceholderText("主机名或 IP 地址");
    host->setAccessibleName("SSH 主机");
    auto* port = number(ssh, "sshPort", "端口", 1, 65535);
    port->setAccessibleName("SSH 端口");
    port->setFixedWidth(106);
    for (auto* field : {static_cast<QWidget*>(host), static_cast<QWidget*>(port)}) {
        auto row = ssh->takeRow(field);
        delete row.labelItem->widget();
        delete row.labelItem;
        delete row.fieldItem;
    }
    auto* endpoint = new QWidget;
    auto* address = inlineRow(endpoint);
    address->addWidget(host, 1);
    address->addWidget(port);
    ssh->addRow("主机与端口", endpoint);
    input(ssh, "sshUser", "用户名");
    auto *override = check(session, "sshOverrideDefaults", "使用此连接自己的会话设置");
    number(session, "sshTimeout", "连接超时（秒）", 1, 60);
    number(session, "sshOperationTimeout", "操作超时（秒）", 1, 300);
    number(session, "sshKeepAlive", "保活间隔（秒）", 0, 3600)->setSpecialValueText("关闭");
    check(session, "sshCompression", "启用 SSH 压缩");
    connect(override, &QCheckBox::toggled, this, [this](bool checked) {
        if (!checked) showSshSessionOptions(sshDefaults_);
    });
    check(session, "sshRunStartupCommand", "首次打开会话时执行登录后命令");
    sshStartup_ = new QPlainTextEdit;
    sshStartup_->setObjectName("connection_sshStartupCommand");
    sshStartup_->setFixedHeight(72);
    sshStartup_->setPlaceholderText(QStringLiteral("例如 cd /var/log"));
    sshStartup_->setToolTip("在远端 POSIX Shell 中执行，之后进入交互终端。请勿在命令中填写密码或令牌。");
    session->addRow("登录后命令", sshStartup_);
    connect(sshStartup_, &QPlainTextEdit::textChanged, this, [this] { notify(); });
    connect(text_["sshHost"], &QLineEdit::textEdited, this, [this] { resetHostKey(); });
    connect(number_["sshPort"], QOverload<int>::of(&QSpinBox::valueChanged), this, [this] { resetHostKey(); });
    select(auth, "sshAuthentication", "验证方法", {"密码", "公钥", "密码和公钥", "SSH Agent"});
    input(auth, "sshPassword", "密码", true);
    check(auth, "saveSshPassword", "保存密码");
    file(auth, "sshKey", "私钥");
    auto *keys = new Button("SSH 密钥管理", "connection_sshKeyManager", QuickActionIcon::Key);
    rows_["sshKey"]->layout()->addWidget(keys);
    connect(keys, &Button::clicked, this, [this] {
        const auto path = chooseSshKey(rows_["sshKey"], text_["sshKey"]->text());
        if (path.isEmpty() || path == text_["sshKey"]->text()) return;
        text_["sshPassphrase"]->clear();
        check_["saveSshPassphrase"]->setChecked(false);
        text_["sshKey"]->setText(path);
    });
    input(auth, "sshPassphrase", "密钥密码", true);
    check(auth, "saveSshPassphrase", "保存密钥密码");
    file(auth, "knownHosts", "known_hosts 文件")->setPlaceholderText("默认 ~/.ssh/known_hosts");
    auto* clearKey = new PushButton("清除已保存的主机密钥");
    clearKey->setObjectName("clearSshHostKey");
    buttonIcon(clearKey, "key-round");
    auth->addRow(QString{}, clearKey);
    connect(clearKey, &QPushButton::clicked, this, [this] { resetHostKey(); });

    QVBoxLayout* httpColumn;
    httpPage = page(httpColumn, parent);
    auto* http = section(httpColumn, "HTTP 隧道", "globe");
    auto* proxy = section(httpColumn, "HTTP 代理", "network");
    check(http, "useHttp", "使用 HTTP 隧道");
    input(http, "httpUrl", "隧道网址")->setPlaceholderText("https://example.com/navidog-tunnel.php");
    check(http, "httpAuthentication", "使用验证");
    input(http, "httpUser", "用户名");
    input(http, "httpPassword", "密码", true);
    check(http, "saveHttpPassword", "保存密码");
    check(http, "httpBase64", "用 base64 编码传出查询");
    input(advancedForm,"serviceBusToken","Service Bus 数据令牌",true)
        ->setToolTip("使用面向 https://servicebus.azure.net/ 的 Entra 访问令牌。ARM 令牌用于目录。");
    check(advancedForm,"saveServiceBusToken","记住数据令牌（本机加密）");
    auto* script = new PushButton("导出隧道脚本");
    script->setObjectName("exportHttpTunnelScript");
    buttonIcon(script, "file-code");
    http->addRow(QString{}, script);
    auto* bridgeHelp = new QLabel("将脚本上传到启用 PDO 的 PHP 8+ 服务器，并配置 NAVIDOG_TUNNEL_USER、NAVIDOG_TUNNEL_PASSWORD、NAVIDOG_DB_HOSTS。交互式事务和表设计请使用直连或 SSH。");
    bridgeHelp->setWordWrap(true);
    bridgeHelp->setObjectName("connectionHint");
    http->addRow(bridgeHelp);
    connect(script, &QPushButton::clicked, this, [this, parent] {
        const auto path = chooseExportFile(parent, "导出 Navidog HTTP 隧道脚本",
            outputContext ? outputContext() : ExportContext{}, "HTTP隧道脚本", "PHP (*.php)");
        if (path.isEmpty()) return;
        try {
            QSaveFile file(path);
            const auto bytes = navidog::httpTunnelScript();
            if (!file.open(QIODevice::WriteOnly) || file.write(bytes) != bytes.size() || !file.commit())
                throw std::runtime_error("无法保存隧道脚本");
        } catch (const std::exception& error) {
            navidog::ui::MessageDialog::warning(parent, "导出失败", QString::fromUtf8(error.what()));
        }
    });
    check(proxy, "useProxy", "使用 HTTP 代理");
    input(proxy, "proxyHost", "代理主机");
    number(proxy, "proxyPort", "代理端口", 1, 65535);
    input(proxy, "proxyUser", "代理用户名");
    input(proxy, "proxyPassword", "代理密码", true);

    QVBoxLayout* notesColumn;
    notesPage = page(notesColumn, parent);
    notesColumn->setAlignment({});
    auto* notesForm = section(notesColumn, "连接备注", "sticky-note");
    notes_ = new MultiLineInput;
    notes_->setObjectName("connectionNotes");
    notes_->setAccessibleName("连接备注");
    notes_->setPlaceholderText("记录用途、环境或维护人。请勿填写密码。");
    notes_->setMinimumHeight(270);
    notesForm->addRow(notes_);
    connect(notes_, &QPlainTextEdit::textChanged, this, [this] { notify(); });
    savePassword=new navidog::ui::CheckBox("记住密码（本机加密）");savePassword->setObjectName("saveConnectionPassword");savePassword->setEnabled(navidog::localSecretStoreAvailable());watch(savePassword);

    oracleAddress=new navidog::ui::Select;oracleAddress->setObjectName("oracleAddressKind");oracleAddress->addItems({"基本","TNS"});watch(oracleAddress);
    oracleRole=new navidog::ui::Select;oracleRole->setObjectName("oracleRole");oracleRole->addItems({"默认","SYSDBA","SYSOPER"});watch(oracleRole);
    externalAuthentication=new navidog::ui::CheckBox("操作系统验证");externalAuthentication->setObjectName("oracleExternalAuthentication");watch(externalAuthentication);
    serviceName=new QRadioButton("服务名称");sid=new QRadioButton("SID");serviceName->setChecked(true);connect(serviceName,&QRadioButton::toggled,this,[this]{notify();});
    connect(check_["useSsh"],&QCheckBox::toggled,this,[this](bool enabled){if(enabled)check_["useHttp"]->setChecked(false);});connect(check_["useHttp"],&QCheckBox::toggled,this,[this](bool enabled){if(enabled)check_["useSsh"]->setChecked(false);});
}
void ConnectionOptionsEditor::resetHostKey(){hostKey.clear();notify();}
void ConnectionOptionsEditor::setSshDefaults(const navidog::SshSessionOptions &options) {
    sshDefaults_ = options;
    if (!check_["sshOverrideDefaults"]->isChecked()) showSshSessionOptions(options);
}
void ConnectionOptionsEditor::showSshSessionOptions(const navidog::SshSessionOptions &options) {
    number_["sshTimeout"]->setValue(options.connectTimeout);
    number_["sshOperationTimeout"]->setValue(options.operationTimeout);
    number_["sshKeepAlive"]->setValue(options.keepAliveSeconds);
    check_["sshCompression"]->setChecked(options.compression);
}
void ConnectionOptionsEditor::setProfile(const navidog::ConnectionProfile& p){
    text_["jdbcDriverJar"]->setText(p.jdbcDriverJar);
    text_["jdbcDriverClass"]->setText(p.jdbcDriverClass);
    text_["jdbcConnectionUrl"]->setText(p.jdbcConnectionUrl);
    text_["cacheJava"]->setText(p.cacheJava);
    number_["atelierPort"]->setValue(p.interSystemsAtelierPort);
    check_["atelierTls"]->setChecked(p.interSystemsAtelierTls);
    text_["hiveHttpPath"]->setText(p.hiveHttpPath);
    text_["hivePrincipal"]->setText(p.hivePrincipal);
    text_["hiveJava"]->setText(p.hiveJava);
    text_["hiveKrb5Config"]->setText(p.hiveKrb5Config);
    select_["iotdbModel"]->setCurrentIndex(p.iotdbTable?1:0);
    select_["cassandraConsistency"]->setCurrentText(p.cassandraConsistency.isEmpty()?"LOCAL_ONE":p.cassandraConsistency);
    select_["sqlServerOdbcDriver"]->setCurrentIndex(int(p.advanced.sqlServerOdbcDriver));
    kind_=p.driver;const auto& a=p.advanced;const auto& s=p.ssl;const auto& t=p.ssh;const auto& h=p.http;
    number_["connectTimeout"]->setValue(a.connectTimeout);number_["readTimeout"]->setValue(qMax(1,a.readTimeout));number_["writeTimeout"]->setValue(qMax(1,a.writeTimeout));number_["keepAliveSeconds"]->setValue(a.keepAliveSeconds);number_["maxSessions"]->setValue(qMax(1,a.maxSessions));
    check_["keepAlive"]->setChecked(a.keepAlive);check_["readTimeoutEnabled"]->setChecked(a.readTimeout>0);check_["writeTimeoutEnabled"]->setChecked(a.writeTimeout>0);check_["compression"]->setChecked(a.compression);check_["autoConnect"]->setChecked(a.autoConnect);check_["limitSessions"]->setChecked(a.maxSessions>0);check_["useSocket"]->setChecked(!a.socketFile.isEmpty());text_["socket"]->setText(a.socketFile);text_["applicationName"]->setText(a.applicationName);initialSql_->setPlainText(a.initialSql);
    updateKind(p.driver);select_["charset"]->setCurrentText(navidog::connectionCharset(p));
    text_["databendWarehouse"]->setText(p.databendWarehouse);
    text_["bigQueryLocation"]->setText(p.bigQueryLocation);
    text_["bigQueryMaxBilled"]->setText(p.bigQueryMaxBilled);
    text_["cnosTenant"]->setText(p.cnosTenant);
    text_["tdWsLibrary"]->setText(p.tdWsLibrary);
    select_["kafkaSasl"]->setCurrentText(p.kafkaSasl.isEmpty()?"PLAIN":p.kafkaSasl);
    tls->setChecked(p.tls);select_["sslVerification"]->setCurrentIndex(int(s.verification));text_["sslKey"]->setText(s.keyFile);text_["sslCertificate"]->setText(s.certificateFile);text_["sslCA"]->setText(s.caFile);text_["sslServerName"]->setText(s.serverName);text_["sslCiphers"]->setText(s.ciphers);text_["oracleWallet"]->setText(s.walletDirectory);text_["oracleServerDN"]->setText(s.serverDN);
    auto* tlsVersions = select_["tlsVersions"];
    const auto priorCustom = tlsVersions->findData(true, Qt::UserRole + 1);
    if (priorCustom >= 0)
        tlsVersions->removeItem(priorCustom);
    const auto savedVersions = s.tlsVersions.trimmed();
    int versionIndex = savedVersions.isEmpty() ? 0 : tlsVersions->findData(savedVersions);
    if (versionIndex < 0) {
        versionIndex = tlsVersions->count();
        tlsVersions->addItem(savedVersions, savedVersions);
        tlsVersions->setItemData(versionIndex, true, Qt::UserRole + 1);
    }
    tlsVersions->setCurrentIndex(versionIndex);
    text_["damengKeystoreDirectory"]->setText(s.damengKeystoreDirectory);
    text_["damengKeystorePassword"]->setText(s.damengKeystorePassword);
    check_["saveDamengKeystorePassword"]->setChecked(s.saveDamengKeystorePassword && navidog::hasRememberedSecrets(p));
    check_["sshOverrideDefaults"]->setChecked(t.sessionOptions.has_value());
    showSshSessionOptions(t.sessionOptions.value_or(sshDefaults_));
    sshStartup_->setPlainText(t.startupCommand);
    check_["sshRunStartupCommand"]->setChecked(t.runStartupCommand);
    check_["useSsh"]->setChecked(t.enabled);text_["sshHost"]->setText(t.host);number_["sshPort"]->setValue(t.port);text_["sshUser"]->setText(t.user);select_["sshAuthentication"]->setCurrentIndex(int(t.authentication));text_["sshPassword"]->setText(t.password);text_["sshKey"]->setText(t.keyFile);text_["sshPassphrase"]->setText(t.passphrase);text_["knownHosts"]->setText(t.knownHostsFile);check_["saveSshPassword"]->setChecked(t.savePassword && navidog::hasRememberedSecrets(p));check_["saveSshPassphrase"]->setChecked(t.savePassphrase && navidog::hasRememberedSecrets(p));hostKey=t.hostKey;
    check_["useHttp"]->setChecked(h.enabled);text_["httpUrl"]->setText(h.url);check_["httpAuthentication"]->setChecked(h.authentication);text_["httpUser"]->setText(h.user);text_["httpPassword"]->setText(h.password);check_["saveHttpPassword"]->setChecked(h.savePassword && navidog::hasRememberedSecrets(p));check_["httpBase64"]->setChecked(h.base64);check_["useProxy"]->setChecked(h.proxyEnabled);text_["proxyHost"]->setText(h.proxyHost);number_["proxyPort"]->setValue(h.proxyPort);text_["proxyUser"]->setText(h.proxyUser);text_["proxyPassword"]->setText(h.proxyPassword);
    text_["serviceBusToken"]->setText(p.driver==K::ServiceBus?h.password:QString{});
    check_["saveServiceBusToken"]->setChecked(p.driver==K::ServiceBus && h.savePassword && navidog::hasRememberedSecrets(p));
    oracleAddress->setCurrentIndex(p.oracle.addressKind==navidog::OracleAddressKind::TNS?1:0);serviceName->setChecked(p.oracle.addressKind!=navidog::OracleAddressKind::SID);sid->setChecked(p.oracle.addressKind==navidog::OracleAddressKind::SID);oracleRole->setCurrentIndex(int(p.oracle.role));externalAuthentication->setChecked(p.oracle.externalAuthentication);text_["oracleClient"]->setText(p.oracle.clientDirectory);text_["oracleConfig"]->setText(p.oracle.configDirectory);savePassword->setChecked(p.savePassword && navidog::hasRememberedSecrets(p));notes_->setPlainText(p.notes);updateEnabled();
}
void ConnectionOptionsEditor::apply(navidog::ConnectionProfile& p)const {
    p.jdbcDriverJar=navidog::usesJdbcDriver(kind_)?text_["jdbcDriverJar"]->text().trimmed():QString{};
    p.jdbcDriverClass=navidog::isManualJdbc(kind_)?text_["jdbcDriverClass"]->text().trimmed():QString{};
    p.jdbcConnectionUrl=navidog::isManualJdbc(kind_)?text_["jdbcConnectionUrl"]->text().trimmed():QString{};
    p.cacheJava=kind_==K::Cache?text_["cacheJava"]->text().trimmed():QString{};
    p.interSystemsAtelierPort=navidog::isInterSystems(kind_)?number_["atelierPort"]->value():0;
    p.interSystemsAtelierTls=!navidog::isInterSystems(kind_) || check_["atelierTls"]->isChecked();
    p.bigQueryLocation=kind_==K::BigQuery?text_["bigQueryLocation"]->text().trimmed():QString{};
    p.bigQueryMaxBilled=kind_==K::BigQuery?text_["bigQueryMaxBilled"]->text().trimmed():QString{};
    p.hiveHttpPath=navidog::isHiveThrift(kind_)?text_["hiveHttpPath"]->text().trimmed():QString{};
    p.hivePrincipal=navidog::isHiveThrift(kind_)?text_["hivePrincipal"]->text().trimmed():QString{};
    p.hiveJava=navidog::isHiveThrift(kind_)?text_["hiveJava"]->text().trimmed():QString{};
    p.hiveKrb5Config=navidog::isHiveThrift(kind_)?text_["hiveKrb5Config"]->text().trimmed():QString{};
    p.iotdbTable=kind_==K::IoTDb && select_["iotdbModel"]->currentIndex()==1;
    p.cassandraConsistency=navidog::isCqlFamily(kind_)?select_["cassandraConsistency"]->currentText():QString{};
    auto& a=p.advanced;
    a.sqlServerOdbcDriver=kind_==K::SQLServer?navidog::SqlServerOdbcDriver(select_["sqlServerOdbcDriver"]->currentIndex()):navidog::SqlServerOdbcDriver::Automatic;
    a.connectTimeout=number_["connectTimeout"]->value();a.readTimeout=check_["readTimeoutEnabled"]->isChecked()?number_["readTimeout"]->value():0;a.writeTimeout=check_["writeTimeoutEnabled"]->isChecked()?number_["writeTimeout"]->value():0;a.keepAlive=check_["keepAlive"]->isChecked();a.keepAliveSeconds=number_["keepAliveSeconds"]->value();a.maxSessions=check_["limitSessions"]->isChecked()?number_["maxSessions"]->value():0;a.compression=check_["compression"]->isChecked();a.autoConnect=check_["autoConnect"]->isChecked();auto charset=select_["charset"]->currentText();if(!a.charset.isEmpty() || charset!=navidog::connectionCharset(p))a.charset=charset;a.socketFile=check_["useSocket"]->isChecked()?text_["socket"]->text().trimmed():QString{};a.applicationName=text_["applicationName"]->text();a.initialSql=initialSql_->toPlainText();
    p.tdWsLibrary=kind_==K::Tdengine?text_["tdWsLibrary"]->text().trimmed():QString{};
    p.cnosTenant=kind_==K::CnosDb?text_["cnosTenant"]->text().trimmed():QString{};
    p.kafkaSasl=kind_==K::Kafka?select_["kafkaSasl"]->currentText():QString{};
    p.databendWarehouse=kind_==K::Databend?text_["databendWarehouse"]->text().trimmed():QString{};
    p.tls=tls->isChecked();auto& s=p.ssl;s.verification=navidog::SslVerification(select_["sslVerification"]->currentIndex());s.keyFile=text_["sslKey"]->text().trimmed();s.certificateFile=text_["sslCertificate"]->text().trimmed();s.caFile=text_["sslCA"]->text().trimmed();s.serverName=text_["sslServerName"]->text().trimmed();s.ciphers=text_["sslCiphers"]->text().trimmed();s.tlsVersions=select_["tlsVersions"]->currentData().toString();s.walletDirectory=text_["oracleWallet"]->text().trimmed();s.serverDN=text_["oracleServerDN"]->text().trimmed();
    s.damengKeystoreDirectory = kind_ == K::Dameng ? text_["damengKeystoreDirectory"]->text().trimmed() : QString{};
    s.damengKeystorePassword = kind_ == K::Dameng && p.tls ? text_["damengKeystorePassword"]->text() : QString{};
    s.saveDamengKeystorePassword = kind_ == K::Dameng && p.tls && check_["saveDamengKeystorePassword"]->isChecked();
    if(s.saveDamengKeystorePassword && s.damengKeystorePassword.isEmpty())
        s.damengKeystorePassword = "changeit";
    auto& t=p.ssh;t.enabled=kind_==K::Ssh || check_["useSsh"]->isChecked();t.host=text_["sshHost"]->text().trimmed();t.port=number_["sshPort"]->value();t.user=text_["sshUser"]->text().trimmed();t.authentication=navidog::SshAuthentication(select_["sshAuthentication"]->currentIndex());t.password=text_["sshPassword"]->text();t.keyFile=text_["sshKey"]->text().trimmed();t.passphrase=text_["sshPassphrase"]->text();t.knownHostsFile=text_["knownHosts"]->text().trimmed();t.hostKey=hostKey;t.savePassword=check_["saveSshPassword"]->isChecked();t.savePassphrase=check_["saveSshPassphrase"]->isChecked();
    if (kind_ == K::Ssh) {
        a = {};
        if (check_["sshOverrideDefaults"]->isChecked())
            t.sessionOptions = navidog::SshSessionOptions{number_["sshKeepAlive"]->value(),number_["sshTimeout"]->value(),
                number_["sshOperationTimeout"]->value(),check_["sshCompression"]->isChecked()};
        else t.sessionOptions.reset();
        t.startupCommand = sshStartup_->toPlainText();
        t.runStartupCommand = check_["sshRunStartupCommand"]->isChecked() && !t.startupCommand.trimmed().isEmpty();
        const bool key = t.authentication == navidog::SshAuthentication::PublicKey ||
            t.authentication == navidog::SshAuthentication::PasswordAndKey;
        const bool password = t.authentication == navidog::SshAuthentication::Password ||
            t.authentication == navidog::SshAuthentication::PasswordAndKey;
        if (!key) {
            t.keyFile.clear();
            t.passphrase.clear();
            t.savePassphrase = false;
        }
        if (!password) {
            t.password.clear();
            t.savePassword = false;
        }
    }
    auto& h=p.http;h.enabled=check_["useHttp"]->isChecked();h.url=text_["httpUrl"]->text().trimmed();h.authentication=check_["httpAuthentication"]->isChecked();h.user=text_["httpUser"]->text();h.password=text_["httpPassword"]->text();h.savePassword=check_["saveHttpPassword"]->isChecked();h.base64=check_["httpBase64"]->isChecked();h.proxyEnabled=check_["useProxy"]->isChecked();h.proxyHost=text_["proxyHost"]->text().trimmed();h.proxyPort=number_["proxyPort"]->value();h.proxyUser=text_["proxyUser"]->text();h.proxyPassword=text_["proxyPassword"]->text();
    if (kind_==K::ServiceBus) {
        // The existing auxiliary encrypted credential can carry the data-plane
        // token without enabling an HTTP tunnel for the connection.
        h={};
        h.password=text_["serviceBusToken"]->text();
        h.savePassword=check_["saveServiceBusToken"]->isChecked();
    }
    p.oracle.addressKind=oracleAddress->currentIndex()==1?navidog::OracleAddressKind::TNS:sid->isChecked()?navidog::OracleAddressKind::SID:navidog::OracleAddressKind::ServiceName;p.oracle.role=navidog::OracleRole(oracleRole->currentIndex());p.oracle.externalAuthentication=externalAuthentication->isChecked();p.oracle.clientDirectory=text_["oracleClient"]->text().trimmed();p.oracle.configDirectory=text_["oracleConfig"]->text().trimmed();p.savePassword=savePassword->isChecked();p.notes=notes_->toPlainText();
}
void ConnectionOptionsEditor::updateKind(K kind){kind_=kind;
    initialSql_->setHighlightDialect(navidog::compilerDialectFor(kind).value_or(navidog::sql::compiler::Dialect::PostgreSQL));
    const auto wire = navidog::nativeWireProfile(kind);
    const bool mysql = navidog::isMySqlFamily(kind) || (wire && wire->protocol == K::MySQL);
    const bool pg = navidog::usesNativePostgres(kind) || (wire && wire->protocol == K::PostgreSQL);
    const bool oracle = kind == K::Oracle, obOracle = kind == K::OceanBaseOracle;
    const bool local = kind == K::SQLite;
    behaviorForm_->parentWidget()->setVisible(!local);
    showRow(behaviorForm_, rows_["maxSessions"], !local);
    showRow(behaviorForm_, check_["autoConnect"], !local);
    showRow(behaviorForm_, number_["connectTimeout"], !local);
    showRow(behaviorForm_, rows_["readTimeout"], !local);
    showRow(behaviorForm_, rows_["keepAliveSeconds"], pg || mysql);
    showRow(behaviorForm_, rows_["writeTimeout"], pg || mysql || obOracle || navidog::isRedisFamily(kind));
    showRow(behaviorForm_, check_["compression"], mysql);
    showRow(behaviorForm_, check_["useSocket"], mysql);
    showRow(behaviorForm_, rows_["socket"], mysql);
    showRow(advancedForm, rows_["jdbcDriverJar"], navidog::usesJdbcDriver(kind));
    showRow(advancedForm, rows_["oracleClient"], oracle);
    showRow(advancedForm, rows_["oracleConfig"], oracle);
    showRow(advancedForm, select_["charset"], mysql || pg || oracle);
    showRow(sessionForm, text_["applicationName"], pg || kind == K::SQLServer);
    showRow(advancedForm,text_["databendWarehouse"],kind==K::Databend);
    showRow(advancedForm,text_["cnosTenant"],kind==K::CnosDb);
    showRow(advancedForm,rows_["tdWsLibrary"],kind==K::Tdengine);
    showRow(sessionForm,initialSql_,kind!=K::CnosDb);
    showRow(advancedForm,select_["kafkaSasl"],kind==K::Kafka);
    showRow(advancedForm,text_["serviceBusToken"],kind==K::ServiceBus);
    showRow(advancedForm,check_["saveServiceBusToken"],kind==K::ServiceBus);
    check_["saveServiceBusToken"]->setEnabled(navidog::localSecretStoreAvailable());
    const auto manual=navidog::manualJdbcProfile(kind);
    showRow(advancedForm,text_["jdbcDriverClass"],manual);
    showRow(advancedForm,text_["jdbcConnectionUrl"],manual);
    if (manual) {
        text_["jdbcConnectionUrl"]->setPlaceholderText(QString::fromLatin1(manual->exampleUrl));
        if (text_["jdbcDriverClass"]->text().isEmpty())
            text_["jdbcDriverClass"]->setText(QString::fromLatin1(manual->driverClass));
    }

    showRow(advancedForm,rows_["cacheJava"],kind==K::Cache);
    showRow(advancedForm,number_["atelierPort"],navidog::isInterSystems(kind));
    showRow(advancedForm,check_["atelierTls"],navidog::isInterSystems(kind));
    showRow(advancedForm,text_["bigQueryLocation"],kind==K::BigQuery);
    showRow(advancedForm,text_["bigQueryMaxBilled"],kind==K::BigQuery);
    showRow(advancedForm,select_["sqlServerOdbcDriver"],kind==K::SQLServer);
    showRow(advancedForm,text_["hiveHttpPath"],navidog::isHiveThrift(kind));
    showRow(advancedForm,text_["hivePrincipal"],navidog::isHiveThrift(kind));
    showRow(advancedForm,rows_["hiveJava"],navidog::isHiveThrift(kind));
    showRow(advancedForm,rows_["hiveKrb5Config"],navidog::isHiveThrift(kind));
    showRow(advancedForm,select_["iotdbModel"],kind==K::IoTDb);
    showRow(advancedForm,select_["cassandraConsistency"],navidog::isCqlFamily(kind));
    auto* charset=select_["charset"];auto previous=charset->currentText();{QSignalBlocker block(charset);charset->clear();charset->addItems(mysql?QStringList{"utf8mb4","utf8mb3","latin1","gbk","gb18030","big5","sjis","ascii"}:pg?QStringList{"UTF8","LATIN1","WIN1252","GBK","GB18030","BIG5","SJIS"}:QStringList{"UTF8"});if(charset->findText(previous)>=0)charset->setCurrentText(previous);charset->setEditable(mysql || pg);}
    auto* ssl = sslForm_;
    const bool dameng = kind == K::Dameng;
    const bool spanner = navidog::isSpanner(kind);
    const bool redis = navidog::isRedisFamily(kind);
    tls->setText(redis ? "使用 TLS 并验证服务器身份" : spanner ? "使用云端 TLS（本机模拟器关闭）" : "使用 SSL");
    showRow(ssl,rows_["damengKeystoreDirectory"],dameng);
    showRow(ssl,text_["damengKeystorePassword"],dameng);
    showRow(ssl,check_["saveDamengKeystorePassword"],dameng);
    showRow(ssl,rows_["damengTlsHelp"],dameng);
    const bool httpVerification = navidog::isHttpMetadataService(kind) || kind==K::Mqtt || kind==K::Nats || kind==K::NebulaGraph || kind==K::BigQuery || kind==K::Neo4j || navidog::isCqlFamily(kind) || kind==K::RabbitMq || kind==K::Databend || kind==K::CnosDb || navidog::isEtcd(kind) || navidog::isTrinoFamily(kind);
    if (auto* label=qobject_cast<QLabel*>(ssl->labelForField(rows_["sslCA"])))
        label->setText(navidog::isTrinoFamily(kind)?"Java 信任库：":"CA 证书：");
    showRow(ssl,select_["sslVerification"],!redis && !dameng && !spanner && !httpVerification && kind!=K::Kafka && kind!=K::Tdengine && !navidog::isCqlFamily(kind));
    for(auto key:{"sslKey","sslCertificate","sslCA"}){auto* row=rows_[key];showRow(ssl,row,(!redis || QString(key)=="sslCA") && !oracle && !dameng && !spanner && kind!=K::SQLServer && kind!=K::Tdengine && kind!=K::Neo4j && ((!httpVerification && !navidog::isCqlFamily(kind)) || kind==K::RavenDb || QString(key)=="sslCA"));}
    showRow(ssl, rows_["oracleWallet"], oracle);
    showRow(ssl, select_["tlsVersions"], (mysql || pg || obOracle) && !spanner);
    const bool showSslTextFields = !dameng && !spanner && kind != K::Neo4j && kind != K::Kafka &&
        kind != K::Tdengine && !navidog::isCqlFamily(kind);
    showRow(ssl, text_["sslCiphers"], showSslTextFields && (mysql || obOracle));
    showRow(ssl, text_["sslServerName"],
        showSslTextFields && !oracle && !obOracle && !navidog::isTrinoFamily(kind) && kind != K::NebulaGraph);
    showRow(ssl, text_["oracleServerDN"], showSslTextFields && oracle);
    updateEnabled();
}
void ConnectionOptionsEditor::updateEnabled(){if(check_.isEmpty() || !check_.contains("useProxy"))return;bool ssh=kind_==K::Ssh || check_["useSsh"]->isChecked(),http=check_["useHttp"]->isChecked();check_["useSsh"]->setEnabled(kind_!=K::Access && navidog::sshAvailable() && !http);check_["useHttp"]->setEnabled((navidog::isMySqlFamily(kind_) || navidog::usesNativePostgres(kind_) || kind_==K::SQLite) && !ssh);
    const bool standalone = kind_ == K::Ssh;
    sshHeading_->setText(standalone ? "连接地址" : "SSH 隧道");
    showRow(sshForm, check_["useSsh"], !standalone);
    sshSessionForm_->parentWidget()->setVisible(standalone);
    const bool ownSshOptions = check_["sshOverrideDefaults"]->isChecked();
    for (const auto key : {"sshTimeout", "sshOperationTimeout", "sshKeepAlive"}) number_[key]->setEnabled(ownSshOptions);
    check_["sshCompression"]->setEnabled(ownSshOptions);
    if (kind_==K::SQLite) {
        showRow(behaviorForm_, rows_["readTimeout"], ssh);
        showRow(behaviorForm_, number_["connectTimeout"], ssh);
        behaviorForm_->parentWidget()->setVisible(ssh);
    }
    number_["readTimeout"]->setEnabled(check_["readTimeoutEnabled"]->isChecked());number_["writeTimeout"]->setEnabled(check_["writeTimeoutEnabled"]->isChecked());number_["keepAliveSeconds"]->setEnabled(check_["keepAlive"]->isChecked());number_["maxSessions"]->setEnabled(check_["limitSessions"]->isChecked());rows_["socket"]->setEnabled(check_["useSocket"]->isChecked() && !ssh && !http);check_["useSocket"]->setEnabled(!ssh && !http);
    for(auto key:{"sslKey","sslCertificate","sslCA","oracleWallet"})rows_[key]->setEnabled(tls->isChecked() && !http);for(auto key:{"sslServerName","sslCiphers","oracleServerDN"})text_[key]->setEnabled(tls->isChecked() && !http);select_["tlsVersions"]->setEnabled(tls->isChecked() && !http);select_["sslVerification"]->setEnabled(tls->isChecked() && !http);tls->setEnabled(!http);
    rows_["damengKeystoreDirectory"]->setEnabled(tls->isChecked());
    text_["damengKeystorePassword"]->setEnabled(tls->isChecked());
    check_["saveDamengKeystorePassword"]->setEnabled(tls->isChecked() && navidog::localSecretStoreAvailable());
    for(auto key:{"sshHost","sshUser","sshPassword","sshPassphrase","knownHosts","sshKey"})text_[key]->setEnabled(ssh);number_["sshPort"]->setEnabled(ssh);select_["sshAuthentication"]->setEnabled(ssh);int method=select_["sshAuthentication"]->currentIndex();bool password=method==0 || method==2,key=method==1 || method==2;text_["sshPassword"]->setEnabled(ssh && password);rows_["sshKey"]->setEnabled(ssh && key);text_["sshPassphrase"]->setEnabled(ssh && key);check_["saveSshPassword"]->setEnabled(ssh && password && navidog::localSecretStoreAvailable());check_["saveSshPassphrase"]->setEnabled(ssh && key && navidog::localSecretStoreAvailable());
    auto showAuth = [this](QWidget* field, bool visible) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 4, 0)
        sshAuthForm_->setRowVisible(field, visible);
#else
        showRow(sshAuthForm_, field, visible);
#endif
    };
    showAuth(text_["sshPassword"], !standalone || password);
    showAuth(check_["saveSshPassword"], !standalone || password);
    showAuth(rows_["sshKey"], !standalone || key);
    showAuth(text_["sshPassphrase"], !standalone || key);
    showAuth(check_["saveSshPassphrase"], !standalone || key);
    text_["httpUrl"]->setEnabled(http);check_["httpAuthentication"]->setEnabled(http);check_["httpBase64"]->setEnabled(http);bool auth=http && check_["httpAuthentication"]->isChecked();text_["httpUser"]->setEnabled(auth);text_["httpPassword"]->setEnabled(auth);check_["saveHttpPassword"]->setEnabled(auth && navidog::localSecretStoreAvailable());check_["useProxy"]->setEnabled(http);bool proxy=http && check_["useProxy"]->isChecked();for(auto key:{"proxyHost","proxyUser","proxyPassword"})text_[key]->setEnabled(proxy);number_["proxyPort"]->setEnabled(proxy);
}
