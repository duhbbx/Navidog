#include "connection_controller.hpp"
#include "components.hpp"
#include "export_paths.hpp"
#include "navidog/connection_archive.hpp"
#include "navidog/profile_store.hpp"

#include <QEventLoop>
#include <QFormLayout>
#include <QInputDialog>
#include <QFile>
#include <QFileDialog>
#include <QDir>
#include <QFileInfo>
#include <QListWidget>
#include <QRegularExpression>
#include <QUrl>
#include <QUuid>
#include "message_dialog.hpp"
#include <QProgressDialog>
#include <QSet>
#include <QThread>
#include <algorithm>
#include <exception>
#include <utility>

namespace {
using namespace navidog;
using namespace navidog::ui;

class ExportConnectionsDialog final : public Dialog {
public:
    ExportConnectionsDialog(const QVector<ConnectionProfile>& profiles,
                            const QVector<ConnectionGroup>& groups,
                            const QString& preferredId, QWidget* parent)
        : Dialog(parent) {
        setObjectName("exportConnectionsDialog");
        setWindowTitle("导出连接");
        resize(540, 500);
        auto* layout = new QVBoxLayout(this);
        layout->addWidget(new QLabel("选择要导出的连接", this));
        auto* list = new CategoryList(this);
        list->setObjectName("exportConnectionList");
        QHash<QString, QString> groupNames;
        for (const auto& group : groups) groupNames.insert(group.id, group.name);
        for (const auto& profile : profiles) {
            const auto group = groupNames.value(profile.groupId);
            const auto label = profile.name + " · " + databaseKindName(profile.driver);
            auto* item = new QListWidgetItem(group.isEmpty() ? label : group + " / " + label, list);
            item->setData(Qt::UserRole, profile.id);
            item->setCheckState(preferredId.isEmpty() || profile.id == preferredId ? Qt::Checked : Qt::Unchecked);
            if (item->checkState() == Qt::Checked) ids_.insert(profile.id);
        }
        layout->addWidget(list, 1);
        if (std::any_of(profiles.cbegin(), profiles.cend(), [](const auto &p) { return !p.ssh.jumpIds.isEmpty(); }))
            layout->addWidget(new QLabel("导出带跳板的 SSH 连接时会一并包含引用的跳板配置。", this));
        auto* include = new CheckBox("包含密码并加密备份", this);
        include->setObjectName("includeConnectionPasswords");
        layout->addWidget(include);
        auto* credentials = new QWidget(this);
        auto* fields = new QFormLayout(credentials);
        fields->setContentsMargins(0, 0, 0, 0);
        password_ = new TextInput(credentials);
        password_->setObjectName("connectionArchivePassword");
        password_->setEchoMode(QLineEdit::Password);
        password_->setMaxLength(1024);
        auto* confirm = new TextInput(credentials);
        confirm->setObjectName("confirmConnectionArchivePassword");
        confirm->setEchoMode(QLineEdit::Password);
        confirm->setMaxLength(1024);
        fields->addRow("备份口令", password_);
        fields->addRow("确认口令", confirm);
        auto* hint = new QLabel("导入时需要此口令。已保存和本次会话中可用的密码会一起加密。", credentials);
        hint->setWordWrap(true);
        fields->addRow(hint);
        layout->addWidget(credentials);
        credentials->hide();
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Save | QDialogButtonBox::Cancel, this);
        auto* save = buttons->button(QDialogButtonBox::Save);
        save->setText("导出…");
        save->setProperty("primary", true);
        buttons->button(QDialogButtonBox::Cancel)->setText("取消");
        layout->addWidget(buttons);
        const auto update = [this, include, confirm, save] {
            save->setEnabled(!ids_.isEmpty() && (!include->isChecked() ||
                             (!password_->text().isEmpty() && password_->text() == confirm->text())));
        };
        connect(list, &QListWidget::itemChanged, this, [this, update](QListWidgetItem* item) {
            const auto id = item->data(Qt::UserRole).toString();
            if (item->checkState() == Qt::Checked) ids_.insert(id);
            else ids_.remove(id);
            update();
        });
        connect(include, &CheckBox::toggled, this, [this, credentials, update](bool enabled) {
            includePasswords_ = enabled;
            credentials->setVisible(enabled);
            if (enabled) password_->setFocus();
            update();
        });
        connect(password_, &QLineEdit::textChanged, this, update);
        connect(confirm, &QLineEdit::textChanged, this, update);
        connect(buttons, &QDialogButtonBox::accepted, this, &QDialog::accept);
        connect(buttons, &QDialogButtonBox::rejected, this, &QDialog::reject);
        update();
    }

    const QSet<QString>& ids() const { return ids_; }
    QString password() const { return includePasswords_ ? password_->text() : QString{}; }

private:
    TextInput* password_;
    QSet<QString> ids_;
    bool includePasswords_ = false;
};

void archiveOperation(QWidget* owner, const QString& label, const std::function<void()>& work) {
    QProgressDialog progress(label, QString{}, 0, 0, owner);
    progress.setWindowModality(Qt::WindowModal);
    progress.setCancelButton(nullptr);
    progress.setWindowFlag(Qt::WindowCloseButtonHint, false);
    progress.setMinimumDuration(0);
    std::exception_ptr failure;
    QEventLoop done;
    std::unique_ptr<QThread> thread(QThread::create([&] {
        try { work(); }
        catch (...) { failure = std::current_exception(); }
    }));
    QObject::connect(thread.get(), &QThread::finished, &done, &QEventLoop::quit, Qt::QueuedConnection);
    progress.show();
    thread->start();
    done.exec();
    thread->wait();
    if (failure) std::rethrow_exception(failure);
}
}

void ConnectionController::exportConnections(const QString& preferredId) {
    if (profiles_.isEmpty()) {
        emit statusChanged("没有可以导出的连接");
        return;
    }
    const auto groups = workspace_.groups();
    ExportConnectionsDialog dialog(profiles_, groups, preferredId, owner_);
    if (dialog.exec() != QDialog::Accepted) return;
    WorkspaceProfiles backup;
    QSet<QString> groupIds;
    auto exportedIds = dialog.ids();
    for (int remaining = profiles_.size(); remaining > 0; --remaining) {
        const auto size = exportedIds.size();
        for (const auto &profile : std::as_const(profiles_))
            if (exportedIds.contains(profile.id))
                for (const auto &id : profile.ssh.jumpIds) exportedIds.insert(id);
        if (exportedIds.size() == size) break;
    }
    for (const auto& profile : std::as_const(profiles_)) {
        if (!exportedIds.contains(profile.id)) continue;
        auto entry = profile;
        if (!dialog.ids().contains(profile.id)) {
            entry.credentialSource = CredentialSource::Prompt;
            entry.savePassword = entry.ssh.savePassword = entry.ssh.savePassphrase = entry.http.savePassword =
                entry.ssl.saveDamengKeystorePassword = false;
            entry.password.clear();
            entry.ssh.password.clear();
            entry.ssh.passphrase.clear();
            entry.http.password.clear();
            entry.http.proxyPassword.clear();
            entry.ssl.damengKeystorePassword.clear();
        }
        backup.connections.push_back(std::move(entry));
        groupIds.insert(profile.groupId);
    }
    if (backup.connections.isEmpty()) return;
    const bool all = backup.connections.size() == profiles_.size();
    QSet<QString> exportedGroupIds;
    for (const auto& group : groups)
        if (all || groupIds.contains(group.id)) {
            backup.groups.push_back(group);
            exportedGroupIds.insert(group.id);
        }
    for (auto& profile : backup.connections)
        if (!exportedGroupIds.contains(profile.groupId)) profile.groupId.clear();
    const auto password = dialog.password();
    const auto context = backup.connections.size() == 1 ? exportContext(backup.connections.front()) : ExportContext{};
    const auto path = chooseExportFile(owner_, "保存连接备份", context, "连接备份",
                                       password.isEmpty() ? "Navidog 连接 (*.json)"
                                                          : "Navidog 加密连接 (*.ndconn)");
    if (path.isEmpty()) return;
    try {
        archiveOperation(owner_, "正在导出连接…", [&] { exportConnectionArchive(path, backup, password); });
        emit statusChanged(QString("已导出 %1 个连接").arg(backup.connections.size()));
    } catch (const std::exception& error) {
        navidog::ui::MessageDialog::warning(owner_, "导出连接失败", QString::fromUtf8(error.what()));
    }
}

namespace {
struct SshConfigSection {
    QStringList hosts;
    QHash<QString, QString> options;
};

bool matchesSshHost(const QStringList &patterns, const QString &alias) {
    bool matched = false;
    for (auto pattern : patterns) {
        const bool exclude = pattern.startsWith('!');
        if (exclude) pattern.remove(0, 1);
        bool matches = pattern.compare(alias, Qt::CaseInsensitive) == 0 || pattern == "*";
        if (!matches && (pattern.contains('*') || pattern.contains('?'))) {
            auto regex = QRegularExpression::escape(pattern);
            regex.replace("\\*", ".*").replace("\\?", ".");
            matches = QRegularExpression("^" + regex + "$", QRegularExpression::CaseInsensitiveOption).match(alias).hasMatch();
        }
        if (!matches) continue;
        if (exclude) return false;
        matched = true;
    }
    return matched;
}

WorkspaceProfiles readOpenSshProfiles(const QByteArray &data, QStringList &issues) {
    static const QRegularExpression directive(R"(^\s*([a-zA-Z]+)\s*=?\s*(.*)$)");
    static const QRegularExpression token(R"cfg("([^"\r\n]*)"|([^\s#"]+)|(#.*))cfg");
    QVector<SshConfigSection> sections{{{"*"}, {}}};
    QStringList aliases;
    bool matchedSection = true;
    bool conditional = false;
    for (const auto &line : QString::fromUtf8(data).split('\n')) {
        const auto match = directive.match(line);
        if (!match.hasMatch()) continue;
        const auto key = match.captured(1).toLower();
        QStringList values;
        auto words = token.globalMatch(match.captured(2));
        while (words.hasNext()) {
            const auto word = words.next();
            if (!word.captured(3).isEmpty()) break;
            values.append(word.capturedStart(1) >= 0 ? word.captured(1) : word.captured(2));
        }
        if (key == "match" || key == "include") conditional = true;
        if (key == "match") { matchedSection = false; continue; }
        if (key == "host") {
            matchedSection = true;
            sections.append({values, {}});
            for (const auto &alias : values)
                if (!alias.startsWith('!') && !alias.contains('*') && !alias.contains('?') && !aliases.contains(alias, Qt::CaseInsensitive))
                    aliases.append(alias);
            if (aliases.size() > 1024 || sections.size() > 2048) {
                issues << "此文件的 Host 条目过多，请拆分后导入。";
                return {};
            }
            continue;
        }
        if (matchedSection && !values.isEmpty() && !sections.last().options.contains(key))
            sections.last().options.insert(key, values.first());
    }
    if (conditional) issues << "Include 与 Match 需要手工核对，导入预览仅使用此文件的 Host 配置。";
    WorkspaceProfiles result;
    QHash<QString, QString> routes;
    for (const auto &alias : aliases) {
        QHash<QString, QString> values;
        for (const auto &section : sections)
            if (matchesSshHost(section.hosts, alias))
                for (auto option = section.options.cbegin(); option != section.options.cend(); ++option)
                    if (!values.contains(option.key())) values.insert(option.key(), option.value());
        if (values.contains("proxycommand") && values.value("proxycommand") != "none") {
            issues << alias + " 使用 ProxyCommand，请手工配置。";
            continue;
        }
        ConnectionProfile profile;
        profile.driver = DatabaseKind::Ssh;
        profile.name = alias;
        profile.id = QUuid::createUuid().toString(QUuid::Id128);
        profile.ssh.enabled = true;
        auto host = values.value("hostname", alias);
        profile.host = profile.ssh.host = host.replace("%h", alias);
        if (profile.host.startsWith('[') && profile.host.endsWith(']'))
            profile.host = profile.ssh.host = profile.host.mid(1, profile.host.size() - 2);
        profile.user = profile.ssh.user = values.value("user", qEnvironmentVariable("USER", qEnvironmentVariable("USERNAME")));
        bool portOk = false;
        profile.port = profile.ssh.port = values.value("port", "22").toInt(&portOk);
        if (profile.host.isEmpty() || profile.host.contains('%') || profile.user.isEmpty() || !portOk ||
            profile.port < 1 || profile.port > 65535) {
            issues << alias + " 的地址、用户或端口需要手工配置。";
            continue;
        }
        profile.tls = false;
        profile.ssh.authentication = SshAuthentication::Agent;
        auto path = values.value("identityfile");
        if (path.startsWith("~/")) path.replace(0, 1, QDir::homePath());
        if (!path.isEmpty() && path != "none") {
            path.replace("%d", QDir::homePath()).replace("%n", alias).replace("%h", profile.host)
                .replace("%r", profile.user).replace("%p", QString::number(profile.port));
            if (QFileInfo(path).isAbsolute() && QFileInfo(path).isReadable() && QFileInfo(path).isFile()) {
                profile.ssh.keyFile = path;
                profile.ssh.authentication = SshAuthentication::PublicKey;
            } else issues << alias + " 的私钥文件不可用，导入设置为 SSH Agent。";
        }
        const auto route = values.value("proxyjump");
        if (!route.isEmpty() && route != "none") routes.insert(profile.id, route);
        result.connections.append(std::move(profile));
    }
    for (int index = 0; index < result.connections.size(); ++index) {
        const auto route = routes.value(result.connections.at(index).id);
        if (route.isEmpty()) continue;
        const auto destinations = route.split(',');
        auto target = result.connections.at(index);
        QSet<QString> endpoints{target.ssh.host.toCaseFolded() + ':' + QString::number(target.port)};
        bool valid = destinations.size() <= maxSshJumpHosts;
        QVector<ConnectionProfile> newHops;
        for (const auto &destination : destinations) {
            if (!valid) break;
            const auto uri = QUrl(destination.startsWith("ssh://") ? destination : "ssh://" + destination, QUrl::StrictMode);
            const auto entry = std::find_if(result.connections.cbegin(), result.connections.cend(), [&](const auto &p) {
                return p.name.compare(uri.host(), Qt::CaseInsensitive) == 0;
            });
            if (!uri.isValid() || uri.host().isEmpty() || !uri.password().isEmpty() || !uri.path().isEmpty()) { valid = false; break; }
            ConnectionProfile hop;
            if (entry != result.connections.cend()) hop = *entry;
            else {
                hop.driver = DatabaseKind::Ssh;
                hop.name = destination;
                hop.host = hop.ssh.host = uri.host();
                hop.user = hop.ssh.user = target.user;
                hop.port = hop.ssh.port = 22;
                hop.ssh.enabled = true;
                hop.ssh.authentication = SshAuthentication::Agent;
                hop.tls = false;
            }
            if (!uri.userName().isEmpty()) hop.user = hop.ssh.user = uri.userName();
            hop.port = hop.ssh.port = uri.port(hop.port);
            const auto endpoint = hop.ssh.host.toCaseFolded() + ':' + QString::number(hop.port);
            if (hop.port < 1 || hop.port > 65535 || endpoints.contains(endpoint)) { valid = false; break; }
            endpoints.insert(endpoint);
            if (entry == result.connections.cend() || entry->user != hop.user || entry->port != hop.port) {
                hop.id = QUuid::createUuid().toString(QUuid::Id128);
                hop.name = destination;
                hop.ssh.jumpIds.clear();
                newHops.append(hop);
            }
            target.ssh.jumpIds << hop.id;
        }
        if (!valid) {
            issues << target.name + " 的 ProxyJump 链路无效，请手工配置。";
            // Keep a missing reference if another imported entry used this alias as a hop.
            result.connections[index].ssh.jumpIds = QStringList{QStringLiteral("invalid")};
            continue;
        }
        result.connections[index] = std::move(target);
        result.connections += newHops;
    }
    // An invalid route must never turn into a direct connection during import.
    result.connections.erase(std::remove_if(result.connections.begin(), result.connections.end(), [](const auto &profile) {
        return profile.ssh.jumpIds == QStringList{QStringLiteral("invalid")};
    }), result.connections.end());
    return result;
}
}

void ConnectionController::importOpenSshConfig() {
    const auto path = QFileDialog::getOpenFileName(owner_, "导入 OpenSSH 配置", QDir::home().filePath(".ssh/config"));
    if (path.isEmpty()) return;
    QFile file(path);
    if (!file.open(QIODevice::ReadOnly) || file.size() > 256 * 1024) {
        navidog::ui::MessageDialog::warning(owner_, "无法导入 SSH 配置", "请选择可读取且小于 256 KiB 的配置文件。");
        return;
    }
    QStringList issues;
    auto imported = readOpenSshProfiles(file.readAll(), issues);
    if (imported.connections.isEmpty()) {
        navidog::ui::MessageDialog::information(owner_, "导入 SSH 配置", issues.isEmpty() ? "没有可导入的 Host 条目。" : issues.join('\n'));
        return;
    }
    const auto groups = workspace_.groups();
    auto updated = mergeConnectionArchive({profiles_, groups}, std::move(imported), storePath_);
    const auto count = updated.connections.size() - profiles_.size();
    navidog::ui::Dialog preview(owner_);
    preview.setObjectName("openSshImportPreview");
    preview.setWindowTitle("预览 OpenSSH 导入");
    preview.resize(580, 480);
    auto *layout = new QVBoxLayout(&preview);
    layout->addWidget(new QLabel(QString("将新增 %1 个 SSH 连接。同名连接会添加编号。").arg(count), &preview));
    auto *list = new QListWidget(&preview);
    for (qsizetype index = profiles_.size(); index < updated.connections.size(); ++index) {
        const auto &entry = updated.connections.at(index);
        new QListWidgetItem(QString("%1   %2@%3:%4   %5")
            .arg(entry.name, entry.user, entry.host).arg(entry.port)
            .arg(entry.ssh.jumpIds.isEmpty() ? QStringLiteral("直连") : QString("%1 层跳板").arg(entry.ssh.jumpIds.size())), list);
    }
    for (const auto &issue : issues) new QListWidgetItem(issue, list);
    layout->addWidget(list, 1);
    auto *buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel, &preview);
    buttons->button(QDialogButtonBox::Ok)->setText("导入连接");
    connect(buttons, &QDialogButtonBox::accepted, &preview, &QDialog::accept);
    connect(buttons, &QDialogButtonBox::rejected, &preview, &QDialog::reject);
    layout->addWidget(buttons);
    if (preview.exec() != QDialog::Accepted) return;
    try {
        store_.saveWorkspace(updated);
        profiles_ = std::move(updated.connections);
        emit connectionsImported(std::move(updated.groups));
        emit statusChanged(QString("已导入 %1 个 SSH 连接").arg(count));
    } catch (const std::exception &error) {
        navidog::ui::MessageDialog::warning(owner_, "导入 SSH 配置失败", QString::fromUtf8(error.what()));
    }
}

void ConnectionController::importConnections() {
    const auto path = QFileDialog::getOpenFileName(owner_, "导入连接", exportDirectory(owner_),
                                                   "Navidog 连接 (*.json *.ndconn)");
    if (path.isEmpty()) return;
    try {
        const auto bytes = readConnectionArchiveFile(path);
        QString password;
        if (connectionArchiveIsEncrypted(bytes)) {
            bool accepted = false;
            password = QInputDialog::getText(owner_, "解锁连接备份", "备份口令", QLineEdit::Password,
                                             {}, &accepted);
            if (!accepted) return;
        }
        WorkspaceProfiles imported;
        archiveOperation(owner_, "正在读取连接备份…", [&] { imported = decodeConnectionArchive(bytes, password); });
        const auto count = imported.connections.size();
        if (!count && imported.groups.isEmpty()) {
            emit statusChanged("备份中没有连接或分组");
            return;
        }
        auto updated = mergeConnectionArchive({profiles_, workspace_.groups()}, std::move(imported), storePath_);
        store_.saveWorkspace(updated);
        profiles_ = std::move(updated.connections);
        emit connectionsImported(std::move(updated.groups));
        emit statusChanged(QString("已导入 %1 个连接").arg(count));
    } catch (const std::exception& error) {
        navidog::ui::MessageDialog::warning(owner_, "导入连接失败", QString::fromUtf8(error.what()));
    }
}
