#include "ssh_key_dialog.hpp"
#include "components.hpp"
#include "navidog/ssh_session.hpp"
#include <QClipboard>
#include <QDir>
#include <QFileDialog>
#include <QFileInfo>
#include <QInputDialog>
#include <QListWidget>
#include <QMessageBox>
#include <QProcess>
#include <QSettings>
#include <QStandardPaths>
#include <QTemporaryDir>
#include <QThread>

namespace {
using namespace navidog::ui;
using Icon = QuickActionIcon;
constexpr auto entriesKey = "ssh/localKeyFiles";

QString fingerprint(const QString &path) {
    if (!QFileInfo(path).isFile()) return {};
    QFile key(path + ".pub");
    if (!key.open(QIODevice::ReadOnly) || key.size() > 16384) return {};
    return navidog::sshPublicKeyFingerprint(key.read(16385));
}

class KeyDialog final : public Dialog {
public:
    KeyDialog(QWidget *parent, QString current, const QString &action)
        : Dialog(parent), current_(std::move(current)) {
        setWindowTitle("SSH 密钥管理");
        setObjectName("sshKeyManager");
        resize(665, 450);
        auto *layout = new QVBoxLayout(this);
        auto *search = new TextInput;
        search->setPlaceholderText("按文件名、路径或 SHA256 指纹查找");
        search->setAccessibleName("查找 SSH 密钥");
        layout->addWidget(search);
        keys_ = new QListWidget;
        keys_->setObjectName("sshLocalKeys");
        keys_->setAlternatingRowColors(true);
        keys_->setSpacing(3);
        layout->addWidget(keys_, 1);
        detail_ = new QLabel;
        detail_->setTextFormat(Qt::PlainText);
        detail_->setTextInteractionFlags(Qt::TextSelectableByMouse);
        detail_->setWordWrap(true);
        layout->addWidget(detail_);
        feedback_ = new QLabel;
        feedback_->setTextFormat(Qt::PlainText);
        feedback_->setWordWrap(true);
        layout->addWidget(feedback_);
        auto *tools = new QHBoxLayout;
        navidog::ui::compactToolbarRow(tools, 0, 0, 0);
        generate_ = add(tools, "生成 Ed25519", "sshGenerateKey", Icon::Add, [this] { generate(); });
        add(tools, "导入已有密钥", "sshImportKey", Icon::Import, [this] {
            const auto path = QFileDialog::getOpenFileName(this, "选择已有私钥", QDir::home().filePath(".ssh"));
            if (!path.isEmpty()) registerKey(path);
        });
        copy_ = add(tools, "复制公钥指纹", "sshCopyFingerprint", Icon::Copy, [this] {
            QApplication::clipboard()->setText(fingerprint(selected()));
        });
        tools->addStretch();
        layout->addLayout(tools);
        auto *footer = new QHBoxLayout;
#ifdef Q_OS_MACOS
        keychain_ = add(footer, "保存到钥匙串…", "sshRememberKeyPassphrase", Icon::Key, [this] {
            bool accepted = false;
            auto phrase = QInputDialog::getText(this, "保存私钥密码",
                 "输入此私钥的解锁密码。", QLineEdit::Password, {}, &accepted);
            if (accepted && !phrase.isEmpty()) updateKeychain(std::move(phrase));
        });
        forget_ = add(footer, "清除钥匙串密码", "sshForgetKeyPassphrase", Icon::Remove, [this] {
            if (QMessageBox::question(this, "清除私钥密码", "从钥匙串移除此密钥的已存密码？",
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes) updateKeychain({});
        });
#endif
        footer->addStretch();
        choose_ = add(footer, action.isEmpty() ? QStringLiteral("使用此密钥") : action,
                      "sshChooseKey", Icon::Check, [this] { if (!selected().isEmpty()) accept(); });
        add(footer, "关闭", "sshCloseKeyManager", Icon::Close, [this] { reject(); });
        layout->addLayout(footer);
        connect(search, &QLineEdit::textChanged, this, [this](const QString &query) {
            for (int row = 0; row < keys_->count(); ++row)
                keys_->item(row)->setHidden(!keys_->item(row)->toolTip().contains(query, Qt::CaseInsensitive));
            updateActions();
        });
        connect(keys_, &QListWidget::currentItemChanged, this, [this] { updateActions(); });
        reload(current_);
    }

    QString selected() const {
        const auto *item = keys_->currentItem();
        return item && !item->isHidden() ? item->data(Qt::UserRole).toString() : QString{};
    }

private:
    Button *add(QHBoxLayout *row, const QString &name, const QString &objectName, Icon icon,
                const std::function<void()> &callback) {
        auto *button = new Button(name, objectName, icon);
        row->addWidget(button);
        connect(button, &Button::clicked, this, callback);
        return button;
    }

    void reload(const QString &path) {
        auto entries = QSettings().value(entriesKey).toStringList();
        if (!current_.isEmpty() && !entries.contains(current_)) entries.prepend(current_);
        keys_->clear();
        for (const auto &entry : std::as_const(entries)) {
            const auto id = fingerprint(entry);
            if (id.isEmpty()) continue;
            const auto shortName = QFileInfo(entry).fileName();
            auto *item = new QListWidgetItem(shortName + "\n" + id, keys_);
            item->setToolTip(entry + '\n' + id);
            item->setData(Qt::UserRole, entry);
            if (entry == path) keys_->setCurrentItem(item);
        }
        if (!keys_->currentItem()) keys_->setCurrentRow(0);
        updateActions();
        if (keys_->count() == 0) feedback_->setText("生成新密钥，或导入带有同名 .pub 文件的已有 OpenSSH 密钥。");
    }

    void updateActions() {
        const auto key = selected();
        detail_->setText(key);
        choose_->setEnabled(!key.isEmpty());
        copy_->setEnabled(!key.isEmpty());
#ifdef Q_OS_MACOS
        keychain_->setEnabled(!key.isEmpty() && !keychainBusy_);
        forget_->setEnabled(!keychainBusy_ && navidog::hasSshKeychainPassphrase(key));
#endif
    }

    void registerKey(const QString &path) {
        const auto canonical = QFileInfo(path).canonicalFilePath();
        if (canonical.isEmpty() || fingerprint(canonical).isEmpty()) {
            feedback_->setText("请选择带有效同名 .pub 公钥文件的 OpenSSH 私钥。");
            return;
        }
        QSettings settings;
        auto entries = settings.value(entriesKey).toStringList();
        entries.removeAll(canonical);
        entries.prepend(canonical);
        settings.setValue(entriesKey, entries);
        feedback_->setText("密钥已加入本机列表。");
        reload(canonical);
    }

    void generate() {
        const auto binary = QStandardPaths::findExecutable("ssh-keygen");
        if (binary.isEmpty()) {
            feedback_->setText("请安装 OpenSSH 客户端，或导入已有密钥。");
            return;
        }
        if (QMessageBox::question(this, "生成 Ed25519 密钥",
                "生成一对本机密钥，私钥存于 Navidog 的私有目录。此方式生成的私钥未设口令。继续？",
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
        const auto root = QDir(QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation)).filePath("ssh-keys");
        if (!QDir().mkpath(root) || QFileInfo(root).isSymLink() ||
            !QFile::setPermissions(root, QFileDevice::ReadOwner | QFileDevice::WriteOwner | QFileDevice::ExeOwner)) {
            feedback_->setText("无法创建私有密钥目录。");
            return;
        }
        auto temporary = std::make_shared<QTemporaryDir>(QDir(root).filePath("ed25519-XXXXXX"));
        if (!temporary->isValid()) { feedback_->setText("无法创建密钥子目录。"); return; }
        const auto path = temporary->filePath("id_ed25519");
        auto *process = new QProcess(this);
        generate_->setEnabled(false);
        feedback_->setText("正在生成 Ed25519 密钥…");
        connect(process, &QProcess::errorOccurred, this, [this, process](QProcess::ProcessError error) {
            if (error != QProcess::FailedToStart) return;
            feedback_->setText("无法启动 ssh-keygen。");
            generate_->setEnabled(true);
            process->deleteLater();
        });
        connect(process, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
                [this, path, temporary, process](int code, QProcess::ExitStatus status) {
            generate_->setEnabled(true);
            if (code == 0 && status == QProcess::NormalExit && !fingerprint(path).isEmpty() &&
                QFile::setPermissions(path, QFileDevice::ReadOwner | QFileDevice::WriteOwner)) {
                temporary->setAutoRemove(false);
                registerKey(path);
            } else feedback_->setText("未能生成密钥，请检查本机目录权限和 OpenSSH 安装。");
            process->deleteLater();
        });
        process->start(binary, {"-q", "-t", "ed25519", "-C", "Navidog", "-N", QString{}, "-f", path});
        process->closeWriteChannel();
    }

#ifdef Q_OS_MACOS
    void updateKeychain(QString phrase) {
        const auto path = selected();
        if (path.isEmpty()) return;
        auto result = std::make_shared<QString>();
        const auto saving = !phrase.isEmpty();
        auto *thread = QThread::create([path, phrase = std::move(phrase), result] () mutable {
            try { navidog::setSshKeychainPassphrase(path, phrase); }
            catch (const std::exception &e) { *result = QString::fromUtf8(e.what()); }
            phrase.fill(QChar(0));
        });
        keychainBusy_ = true;
        updateActions();
        connect(thread, &QThread::finished, this, [this, result, saving] {
            keychainBusy_ = false;
            feedback_->setText(result->isEmpty() ? (saving ? "私钥密码已保存到钥匙串。" : "已移除钥匙串密码。") : *result);
            updateActions();
        });
        connect(thread, &QThread::finished, thread, &QObject::deleteLater);
        thread->start();
    }
    Button *keychain_ = nullptr, *forget_ = nullptr;
    bool keychainBusy_ = false;
#endif
    QString current_;
    QListWidget *keys_;
    QLabel *detail_, *feedback_;
    Button *generate_, *choose_, *copy_;
};
}

QString chooseSshKey(QWidget *parent, const QString &current, const QString &action) {
    KeyDialog dialog(parent, current, action);
    return dialog.exec() == QDialog::Accepted ? dialog.selected() : QString{};
}
