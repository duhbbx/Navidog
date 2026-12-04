#include "connection_controller.hpp"
#include "connection_dialog.hpp"
#include "navidog/credentials.hpp"
#include "navidog/profile_store.hpp"
#include "navidog/secret_store.hpp"
#include "navidog/ssh_session.hpp"
#include <QFile>
#include <QFileInfo>
#include <QInputDialog>
#include "message_dialog.hpp"
#include <QScopeGuard>
#include <QSet>
#include <QTimer>
#include <QUuid>
#include <algorithm>
#include <utility>

namespace {
bool unencryptedOpenSshKey(const QString &path) {
    QFile key(path);
    if (!QFileInfo(key).isFile() || !key.open(QIODevice::ReadOnly) ||
        key.readLine(64).trimmed() != "-----BEGIN OPENSSH PRIVATE KEY-----")
        return false;
    // The OpenSSH header is followed by a length-prefixed cipher name.
    auto encoded = key.readLine(96).trimmed();
    auto header = QByteArray::fromBase64(encoded.left(32));
    const bool unencrypted = header.startsWith(QByteArrayLiteral("openssh-key-v1\0\0\0\0\x04" "none"));
    encoded.fill('\0');
    header.fill('\0');
    return unencrypted;
}
}

ConnectionController::ConnectionController(
    navidog::QueryService &service, const navidog::ProfileStore &store,
    QVector<navidog::ConnectionProfile> &profiles, QString storePath,
    WorkspaceAccess workspace, QWidget *owner)
    : QObject(owner), service_(service), store_(store), profiles_(profiles),
      storePath_(std::move(storePath)), workspace_(std::move(workspace)), owner_(owner) {}

void ConnectionController::create(const QString &groupId) {
    open(Mode::Create, {}, groupId);
}

void ConnectionController::edit(const QString &id) {
    open(Mode::Edit, id);
}

void ConnectionController::duplicate(const QString &id) {
    open(Mode::Duplicate, id);
}

void ConnectionController::prepareDuplicate(navidog::ConnectionProfile &profile) const {
    const auto base = profile.name + " 副本";
    auto name = base;
    int suffix = 2;
    while (std::any_of(profiles_.cbegin(), profiles_.cend(), [&](const auto &other) {
        return other.name.compare(name, Qt::CaseInsensitive) == 0;
    }))
        name = base + ' ' + QString::number(suffix++);

    profile.id.clear();
    profile.name = name;
    profile.password.clear();
    profile.savePassword = false;
    profile.credentialSource = navidog::CredentialSource::Prompt;
    profile.ssh.password.clear();
    profile.ssh.passphrase.clear();
    profile.http.password.clear();
    profile.http.proxyPassword.clear();
    profile.ssl.damengKeystorePassword.clear();
    profile.ssl.saveDamengKeystorePassword = false;
    profile.ssh.savePassword = false;
    profile.ssh.savePassphrase = false;
    profile.ssh.runStartupCommand = false;
    profile.http.savePassword = false;
    profile.serverVersion.clear();
    profile.detectedVersion = navidog::DatabaseVersion::Unknown;
}

void ConnectionController::open(Mode mode, const QString &id, const QString &groupId) {
    if (dialog_) {
        if (dialog_->isVisible()) dialog_->raise();
        else emit statusChanged("请在驱动与运行时标签中返回当前连接设置");
        return;
    }
    if (service_.operationBusy() || service_.catalogBusy()) {
        navidog::ui::MessageDialog::information(owner_, "编辑连接",
            "当前正在读取或保存数据库对象，请等待完成或停止该操作后再编辑连接。");
        return;
    }
    if (workspace_.closingTabs()) {
        emit statusChanged("正在关闭标签并准备连接设置，请稍候");
        return;
    }

    const bool editing = mode == Mode::Edit;
    navidog::ConnectionProfile original;
    if (mode == Mode::Create) {
        original.groupId = groupId;
    } else {
        auto found = std::find_if(profiles_.cbegin(), profiles_.cend(),
                                  [&](const auto &profile) { return profile.id == id; });
        if (found == profiles_.cend())
            return;
        original = *found;
        if (editing && !workspace_.prepareEdit(id))
            return;
    }
    if (mode == Mode::Duplicate)
        prepareDuplicate(original);
    original.credentialStorePath = storePath_;
    if (editing && navidog::hasRememberedSecrets(original) && !original.secretsLoaded) {
        try {
            navidog::loadConnectionSecrets(original);
        } catch (const std::exception &error) {
            emit statusChanged(QString::fromUtf8(error.what()));
        }
    }

    dialog_ = new ConnectionDialog(original, editing, workspace_.groups(), service_,
                                   owner_, mode == Mode::Create);
    dialog_->setSshDefaults(sshDefaults_);
    dialog_->configureSshRoutes(profiles_, original.id,
        [this](auto &profile, bool credentials) { return resolveSshRoute(profile, credentials); },
        [this](const auto &id, const auto &key) { return trustSshHop(id, key); });
    runDialog(original, editing, id);
}

void ConnectionController::runDialog(const navidog::ConnectionProfile &original, bool editing,
                                     const QString &id) {
    auto* dialog = dialog_.data();
    bool suspended = false;
    const auto cleanup = qScopeGuard([this, &suspended] {
        if (!suspended && dialog_) {
            dialog_->deleteLater();
            dialog_.clear();
        }
    });
    for (;;) {
        const int result = dialog->exec();
        if (result == ConnectionDialog::ManageDrivers && workspace_.openDrivers) {
            suspended = true;
            const QPointer<ConnectionDialog> draft = dialog;
            workspace_.openDrivers(dialog->driverKind(), [this, draft, original, editing, id](QString jar) {
                if (!draft) return;
                QTimer::singleShot(0, this, [this, draft, original, editing, id, jar = std::move(jar)] {
                    if (!draft || draft != dialog_) return;
                    draft->resumeAfterDriverManagement(jar);
                    runDialog(original, editing, id);
                });
            });
            return;
        }
        if (result != QDialog::Accepted) return;
        auto profile = dialog->profile();
        profile.id = editing ? id : QUuid::createUuid().toString(QUuid::Id128);
        profile.credentialStorePath = storePath_;
        if (profile.driver == navidog::DatabaseKind::Ssh && !resolveSshRoute(profile, false)) continue;
        profile.sshJumps.clear();
        if (editing && (profile.driver != original.driver || profile.host != original.host ||
                        profile.port != original.port || profile.database != original.database ||
                        profile.user != original.user)) {
            profile.serverVersion.clear();
            profile.detectedVersion = navidog::DatabaseVersion::Unknown;
        }
        const bool nameTaken = std::any_of(profiles_.cbegin(), profiles_.cend(),
            [&](const auto &other) {
                return other.id != profile.id && other.name.compare(profile.name, Qt::CaseInsensitive) == 0;
            });
        if (nameTaken) {
            navidog::ui::MessageDialog::information(dialog, "连接名称重复", "已有同名连接，请使用其他名称。");
            continue;
        }

        navidog::WorkspaceProfiles updated{profiles_, workspace_.groups()};
        if (editing) {
            auto found = std::find_if(updated.connections.begin(), updated.connections.end(),
                                      [&](const auto &entry) { return entry.id == id; });
            if (found == updated.connections.end())
                return;
            *found = profile;
        } else {
            updated.connections.push_back(profile);
        }
        try {
            store_.saveWorkspace(updated);
        } catch (const std::exception &error) {
            navidog::ui::MessageDialog::warning(dialog, "无法保存", QString::fromUtf8(error.what()));
            continue;
        }
        profiles_ = std::move(updated.connections);

        auto comparable = profile;
        comparable.name = original.name;
        comparable.groupId = original.groupId;
        comparable.notes = original.notes;
        const bool endpointChanged = editing && comparable != original;
        emit connectionSaved(profile.id, editing, endpointChanged);
        emit statusChanged(endpointChanged ? "连接已更新，旧会话已关闭；对象页需重新读取。"
                           : editing ? "连接已更新" : "连接已保存，双击即可打开。");
        return;
    }
}

std::optional<navidog::ConnectionProfile> ConnectionController::authenticatedProfile(const QString &id) {
    const auto profile = std::find_if(profiles_.begin(), profiles_.end(),
        [&](const auto &entry) { return entry.id == id; });
    if (profile == profiles_.end()) return {};
    if (profile->driver != navidog::DatabaseKind::Ssh) {
        if (!promptPassword(*profile)) return {};
        if (profile->driver == navidog::DatabaseKind::Redis &&
            profile->redis.mode == navidog::RedisMode::Sentinel && profile->redis.sentinelAuthentication &&
            profile->redis.sentinelPassword.isEmpty()) {
            bool accepted = false;
            const auto password = QInputDialog::getText(owner_, "Redis Sentinel 密码",
                profile->name, QLineEdit::Password, {}, &accepted);
            if (!accepted || password.isEmpty()) return {};
            profile->redis.sentinelPassword = password;
        }
        auto authenticated = *profile;
        if (navidog::isRedisFamily(authenticated.driver) &&
            sshEnvironment(authenticated) == navidog::SshEnvironment::Production)
            authenticated.readOnly = true;
        return authenticated;
    }
    auto ssh = *profile;
    if (!resolveSshRoute(ssh, true) || !promptPassword(ssh)) return {};
    ssh.ssh.environment = sshEnvironment(ssh);
    return ssh;
}

navidog::SshEnvironment ConnectionController::sshEnvironment(const navidog::ConnectionProfile &profile) const {
    using Environment = navidog::SshEnvironment;
    if (profile.ssh.environment != Environment::Inherit) return profile.ssh.environment;
    for (const auto &group : workspace_.groups()) {
        if (group.id != profile.groupId) continue;
        const auto name = group.name.trimmed().toLower();
        if (QStringList{"prod", "production", "生产", "生产环境", "正式环境"}.contains(name)) return Environment::Production;
        if (QStringList{"test", "qa", "staging", "测试", "测试环境", "预发", "预发环境"}.contains(name)) return Environment::Test;
        if (QStringList{"dev", "development", "开发", "开发环境"}.contains(name)) return Environment::Development;
    }
    return Environment::Inherit;
}

bool ConnectionController::resolveSshRoute(navidog::ConnectionProfile &target, bool credentials) {
    target.sshJumps.clear();
    if (credentials && !target.ssh.sessionOptions) target.ssh.sessionOptions = sshDefaults_;
    if (target.ssh.jumpIds.isEmpty()) return true;
    const auto endpoint = [](const auto &ssh) { return ssh.host.toCaseFolded() + '\n' + QString::number(ssh.port); };
    QSet<QString> seen{endpoint(target.ssh)};
    QVector<navidog::ConnectionProfile> hops;
    for (const auto &id : target.ssh.jumpIds) {
        const auto entry = std::find_if(profiles_.cbegin(), profiles_.cend(), [&](const auto &p) {
            return p.id == id && p.driver == navidog::DatabaseKind::Ssh;
        });
        const int hop = hops.size() + 1;
        QString error;
        if (entry == profiles_.cend()) error = QString("第 %1 跳连接已移除，请重新选择跳板。").arg(hop);
        else if (target.id == id || seen.contains(endpoint(entry->ssh)))
            error = QString("第 %1 跳 %2 与链路中的主机重复。").arg(hop).arg(entry->name);
        if (!error.isEmpty()) {
            navidog::ui::MessageDialog::warning(dialog_ && dialog_->isVisible() ? dialog_.data() : owner_,
                                                "SSH 跳板配置", error);
            return false;
        }
        seen.insert(endpoint(entry->ssh));
        hops.append(*entry);
    }
    for (auto &hop : hops) {
        if (credentials && !promptPassword(hop)) return false;
        auto ssh = hop.ssh;
        ssh.jumpIds.clear();
        if (credentials && !ssh.sessionOptions) ssh.sessionOptions = sshDefaults_;
        if (!credentials) { ssh.password.clear(); ssh.passphrase.clear(); }
        target.sshJumps.append(std::move(ssh));
    }
    return true;
}

bool ConnectionController::trustSshHop(const QString &id, const QString &key) {
    auto updated = navidog::WorkspaceProfiles{profiles_, workspace_.groups()};
    const auto entry = std::find_if(updated.connections.begin(), updated.connections.end(), [&](const auto &p) {
        return p.id == id && p.driver == navidog::DatabaseKind::Ssh;
    });
    if (entry == updated.connections.end()) return false;
    entry->ssh.hostKey = key;
    try {
        store_.saveWorkspace(updated);
    } catch (const std::exception &error) {
        navidog::ui::MessageDialog::warning(owner_, "无法保存 SSH 指纹", QString::fromUtf8(error.what()));
        return false;
    }
    profiles_ = std::move(updated.connections);
    return true;
}

bool ConnectionController::promptPassword(navidog::ConnectionProfile &p) {
    navidog::useSessionCredentialsOnly(p);
    if (navidog::hasRememberedSecrets(p) && !p.secretsLoaded) {
        try {
            navidog::loadConnectionSecrets(p);
        } catch (const std::exception &e) {
            emit statusChanged(QString::fromUtf8(e.what()));
            p.secretsLoaded = true;
        }
    }
    if (p.ssh.enabled && p.ssh.password.isEmpty() &&
        (p.ssh.authentication == navidog::SshAuthentication::Password ||
         p.ssh.authentication == navidog::SshAuthentication::PasswordAndKey)) {
        bool ok = false;
        auto password = QInputDialog::getText(owner_, "SSH 密码",
                                              p.ssh.user + "@" + p.ssh.host,
                                              QLineEdit::Password, {}, &ok);
        if (!ok)
            return false;
        p.ssh.password = password;
    }
    if (p.driver == navidog::DatabaseKind::Ssh && p.ssh.passphrase.isEmpty() &&
        (p.ssh.authentication == navidog::SshAuthentication::PublicKey ||
         p.ssh.authentication == navidog::SshAuthentication::PasswordAndKey) &&
        !unencryptedOpenSshKey(p.ssh.keyFile) && !navidog::hasSshKeychainPassphrase(p.ssh.keyFile)) {
        bool ok = false;
        p.ssh.passphrase = QInputDialog::getText(owner_, "SSH 私钥密码",
            "请输入私钥密码。私钥未加密时可留空。", QLineEdit::Password, {}, &ok);
        if (!ok) return false;
    }
    if (p.http.enabled && p.http.authentication && p.http.password.isEmpty()) {
        bool ok = false;
        auto password = QInputDialog::getText(owner_, "HTTP 验证", p.http.user,
                                              QLineEdit::Password, {}, &ok);
        if (!ok)
            return false;
        p.http.password = password;
    }
    if (p.driver == navidog::DatabaseKind::Dameng && p.tls && p.ssl.damengKeystorePassword.isEmpty()) {
        bool ok = false;
        const auto password = QInputDialog::getText(owner_, "达梦 SSL 密钥库",
            "请输入 .keystore 的密码，留空使用默认密码。", QLineEdit::Password, {}, &ok);
        if (!ok)
            return false;
        p.ssl.damengKeystorePassword = password.isEmpty() ? QStringLiteral("changeit") : password;
    }
    if (p.driver == navidog::DatabaseKind::Ssh || p.driver == navidog::DatabaseKind::SQLite ||
        p.credentialSource == navidog::CredentialSource::Passwordless ||
        (p.driver == navidog::DatabaseKind::Oracle &&
         p.oracle.externalAuthentication) ||
        !p.password.isEmpty())
        return true;
    bool ok = false;
    auto password = QInputDialog::getText(owner_, "连接密码", p.name + " 的密码",
                                          QLineEdit::Password, {}, &ok);
    if (ok)
        p.password = password;
    return ok;
}
