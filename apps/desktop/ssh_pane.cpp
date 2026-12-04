#include "ssh_pane.hpp"
#include "ssh_terminal.hpp"
#include "components.hpp"
#include "navidog/ssh_session.hpp"
#include <algorithm>
#include <QDialogButtonBox>
#include <QDir>
#include <QDrag>
#include <QDragEnterEvent>
#include <QFileSystemModel>
#include <QMimeData>
#include <QTreeView>
#include <QUrl>
#include <QMenu>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QLocale>
#include <QMessageBox>
#include <QSet>
#include <QSignalBlocker>
#include <QShortcut>
#include <QSplitter>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <map>
#include <limits>

Q_DECLARE_METATYPE(navidog::SftpDirectory)

namespace {
using navidog::ui::Button;
using navidog::ui::NumberInput;
using navidog::ui::TextInput;
using Icon = navidog::ui::QuickActionIcon;
using Profile = navidog::ConnectionProfile;
using Session = navidog::SshSession;

class Worker final : public QObject {
    Q_OBJECT
public:
    using FileOperation = std::function<void(Session&, const navidog::SftpProgress&)>;
    explicit Worker(Profile profile) : profile_(std::move(profile)) {}

    void connectShell(const QSize &size, const navidog::Cancellation &cancel, const QString &startupCommand) {
        try {
            session_ = navidog::openSshSession(profile_, cancel, [this](int index) { emit connecting(index); });
        } catch (const navidog::SshHostKeyError &error) {
            emit untrusted(error.publicKey, error.fingerprint, error.mismatch, error.hop);
            return;
        } catch (const std::exception &error) {
            emit connectFailed(QString::fromUtf8(error.what()));
            return;
        }
        emit connected(session_->serverBanner());
        try {
            session_->openShell(size.width(), size.height(), startupCommand);
            auto* timer = new QTimer(this);
            connect(timer, &QTimer::timeout, this, [this, timer]{ pollShell(timer); });
            timer->start(18);
            emit shellReady();
        } catch (const std::exception &error) {
            emit shellEnded(QString::fromUtf8(error.what()));
        }
    }

    void send(QByteArray bytes) {
        try {
            if (session_) session_->sendShell(std::move(bytes));
        } catch (const std::exception &error) {
            emit sendFailed(QString::fromUtf8(error.what()));
        }
    }

    void resize(const QSize &size) {
        if (session_) session_->resizeShell(size.width(), size.height());
    }

    void acknowledge() { outputPending_ = false; }

    void files(const QString &directory, const FileOperation &operation, bool listAfterward) {
        try {
            if (!session_) session_ = navidog::openSshSession(profile_);
            if (!fileKeepAlive_ && navidog::effectiveSshSessionOptions(profile_).keepAliveSeconds>0) {
                fileKeepAlive_ = new QTimer(this);
                connect(fileKeepAlive_, &QTimer::timeout, this, [this] {
                    if (!session_) return;
                    try { session_->keepAlive(); }
                    catch (const std::exception &) { session_.reset(); }
                });
                fileKeepAlive_->start(1000);
            }
            QElapsedTimer timer;
            timer.start();
            if (operation) operation(*session_, [this, &timer](qint64 transferred) {
                if (timer.elapsed() < 125) return;
                emit progress(transferred);
                timer.restart();
            });
            if (listAfterward) emit directoryReady(session_->list(directory));
            emit jobDone({});
        } catch (const std::exception &error) {
            session_.reset();
            emit jobDone(QString::fromUtf8(error.what()));
        }
    }

    void startForward(const QString &remote, int port, int local) {
        try {
            if (forwards_.size() >= 8) throw std::runtime_error("最多同时打开 8 个本地转发");
            auto transport = profile_;
            transport.host = remote;
            transport.port = port;
            auto tunnel = navidog::openSshTunnel(transport, local);
            const int listening = tunnel->port();
            forwards_.emplace(listening, std::move(tunnel));
            if (!forwardTimer_) {
                forwardTimer_ = new QTimer(this);
                connect(forwardTimer_, &QTimer::timeout, this, [this]{
                    for (auto it = forwards_.begin(); it != forwards_.end();) {
                        if (it->second->active()) { ++it; continue; }
                        const int port = it->first;
                        it = forwards_.erase(it);
                        emit forwardClosed(port, "SSH 转发已断开");
                    }
                    if (forwards_.empty()) forwardTimer_->stop();
                });
            }
            if (!forwardTimer_->isActive()) forwardTimer_->start(800);
            emit forwardOpened(listening, remote, port);
            emit jobDone({});
        } catch (const std::exception &error) {
            emit jobDone(QString::fromUtf8(error.what()));
        }
    }

    void stopForward(int port) {
        forwards_.erase(port);
        emit forwardClosed(port, {});
        emit jobDone({});
    }

signals:
    void connecting(int index);
    void connected(const QString &banner);
    void connectFailed(const QString &error);
    void untrusted(const QString &key, const QString &fingerprint, bool mismatch, int hop);
    void shellReady();
    void shellOutput(const QByteArray &bytes);
    void shellEnded(const QString &message);
    void sendFailed(const QString &message);
    void directoryReady(const navidog::SftpDirectory &directory);
    void progress(qint64 bytes);
    void jobDone(const QString &error);
    void forwardOpened(int local, const QString &host, int remote);
    void forwardClosed(int local, const QString &error);

private:
    void pollShell(QTimer* timer) {
        if (outputPending_) return;
        try {
            const auto result = session_->pollShell();
            if (!result.bytes.isEmpty()) {
                outputPending_ = true;
                emit shellOutput(result.bytes);
            }
            if (result.finished) {
                timer->stop();
                session_.reset();
                emit shellEnded(QString("Shell 已退出（状态 %1）").arg(result.exitStatus));
            }
        } catch (const std::exception &error) {
            timer->stop();
            session_.reset();
            emit connectFailed(QString::fromUtf8(error.what()));
        }
    }

    Profile profile_;
    std::unique_ptr<Session> session_;
    std::map<int, std::unique_ptr<navidog::SshTunnel>> forwards_;
    QTimer *forwardTimer_ = nullptr, *fileKeepAlive_ = nullptr;
    bool outputPending_ = false;
};

struct WorkerThread {
    QThread* thread = nullptr;
    Worker* worker = nullptr;

    Worker* start(const Profile& profile) {
        thread = new QThread;
        worker = new Worker(profile);
        worker->moveToThread(thread);
        QObject::connect(thread, &QThread::finished, worker, &QObject::deleteLater);
        QObject::connect(thread, &QThread::finished, thread, &QObject::deleteLater);
        thread->start();
        return worker;
    }

    void stop(QObject* receiver) {
        if (!worker) return;
        QObject::disconnect(worker, nullptr, receiver, nullptr);
        thread->quit();
        worker = nullptr;
        thread = nullptr;
    }
};

QString childPath(const QString &parent, const QString &name) {
    return parent.endsWith('/') ? parent + name : parent + '/' + name;
}

QString readName(QWidget* owner, const QString &title, const QString &initial = {}) {
    bool accepted = false;
    const auto name = QInputDialog::getText(owner, title, "名称", QLineEdit::Normal, initial, &accepted);
    if (!accepted) return {};
    if (name.isEmpty() || name == "." || name == ".." || name.contains('/') || name.contains(QChar(0))) {
        QMessageBox::warning(owner, title, "请输入单个文件或目录名称。");
        return {};
    }
    return name;
}

class LocalFilesView final : public QTreeView {
public:
    std::function<bool(QObject*)> acceptsRemote;
    std::function<void(const QModelIndex&)> downloadHere;
protected:
    void dragEnterEvent(QDragEnterEvent *event) override { acceptRemote(event); }
    void dragMoveEvent(QDragMoveEvent *event) override { acceptRemote(event); }
    void dropEvent(QDropEvent *event) override {
        if (!acceptRemote(event)) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        downloadHere(indexAt(event->position().toPoint()));
#else
        downloadHere(indexAt(event->pos()));
#endif
    }
private:
    bool acceptRemote(QDropEvent *event) {
        const bool accepted = acceptsRemote && acceptsRemote(event->source());
        if (accepted) event->acceptProposedAction();
        else event->ignore();
        return accepted;
    }
};

class LocalFileModel final : public QFileSystemModel {
public:
    using QFileSystemModel::QFileSystemModel;
    QVariant headerData(int section, Qt::Orientation direction, int role) const override {
        if (direction == Qt::Horizontal && role == Qt::DisplayRole) {
            if (section == 0) return QStringLiteral("名称");
            if (section == 1) return QStringLiteral("大小");
        }
        return QFileSystemModel::headerData(section, direction, role);
    }
};

class RemoteFilesView final : public QTreeWidget {
public:
    std::function<bool()> canTransfer;
    std::function<void(const QList<QUrl>&, QTreeWidgetItem*)> uploadHere;
protected:
    void startDrag(Qt::DropActions) override {
        if (!canTransfer || !canTransfer()) return;
        const auto items = selectedItems();
        if (items.isEmpty() || std::any_of(items.cbegin(), items.cend(), [](const auto *item) {
                return item->data(0, Qt::UserRole + 1).toBool();
            })) return;
        QDrag drag(this);
        auto *mime = new QMimeData;
        mime->setData("application/x-navidog-sftp-file", "file");
        drag.setMimeData(mime);
        drag.exec(Qt::CopyAction);
    }
    void dragEnterEvent(QDragEnterEvent *event) override { acceptFiles(event); }
    void dragMoveEvent(QDragMoveEvent *event) override { acceptFiles(event); }
    void dropEvent(QDropEvent *event) override {
        if (!acceptFiles(event)) return;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        uploadHere(event->mimeData()->urls(), itemAt(event->position().toPoint()));
#else
        uploadHere(event->mimeData()->urls(), itemAt(event->pos()));
#endif
    }
private:
    bool acceptFiles(QDropEvent *event) {
        const bool accepted = canTransfer && canTransfer() && event->mimeData()->hasUrls();
        if (accepted) { event->setDropAction(Qt::CopyAction); event->accept(); }
        else event->ignore();
        return accepted;
    }
};
}

class SshPane::State {
public:
    State(SshPane* pane, QWidget* content, TrustHostKey trust, std::function<void()> status, RequestSplit split)
        : pane_(pane), trust_(std::move(trust)), statusChanged_(std::move(status)) {
        qRegisterMetaType<navidog::SftpDirectory>();
        auto* root = new QVBoxLayout(content);
        root->setContentsMargins(12, 10, 12, 10);
        root->setSpacing(8);
        auto* header = new QHBoxLayout;
        auto* icon = new QLabel;
        icon->setPixmap(navidog::ui::quickActionIcon(Icon::Terminal).pixmap(30, 30));
        header->addWidget(icon);
        auto* titles = new QVBoxLayout;
        titles->setSpacing(1);
        host_ = label("sshEndpoint");
        status_ = label("sshStatus");
        auto titleFont = host_->font();
        titleFont.setBold(true);
        host_->setFont(titleFont);
        titles->addWidget(host_);
        route_ = label("sshRoute");
        route_->setWordWrap(true);
        titles->addWidget(route_);
        titles->addWidget(status_);
        header->addLayout(titles, 1);
        reconnect_ = button(header, "重连", "sshReconnect", Icon::Refresh, [this] { reconnect(); });
        disconnect_ = button(header, "断开", "sshDisconnect", Icon::Disconnect, [this] { stop("已断开"); });
        if (split && !pane_->split_)
            button(header, "分屏", "sshSplit", Icon::Columns, [this, split] {
                QMenu menu(pane_);
                menu.addAction("左右分屏…", pane_, [this, split] { split(pane_, Qt::Horizontal); });
                menu.addAction("上下分屏…", pane_, [this, split] { split(pane_, Qt::Vertical); });
                menu.exec(QCursor::pos());
            });
        if (pane_->split_) button(header, "关闭分屏", "sshCloseSplit", Icon::Close, [this] { pane_->closeSplit(); });
        root->addLayout(header);

        tabs_ = new QTabWidget;
        tabs_->setObjectName("sshWorkspaceTabs");
        tabs_->setDocumentMode(true);
        notice_ = label("sshNotice");
        buildTerminal();
        buildFiles();
        buildForwards();
        root->addWidget(tabs_, 1);
        notice_->setWordWrap(true);
        root->addWidget(notice_);
        QObject::connect(tabs_, &QTabWidget::currentChanged, pane_, [this](int tab) {
            if (tab != 1) return;
            if (localModel_->rootPath().isEmpty()) showLocalDirectory(localDirectory_);
            if (online_ && directory_.isEmpty() && !busy_) list(".");
        });
        terminal_->resized = [this](int columns, int rows) {
            call(shell_, [size = QSize(columns, rows)](Worker* worker) { worker->resize(size); });
        };
    }

    ~State() { release(); }

    void start(Profile profile, bool allowStartup = true) {
        stop({});
        profile_ = std::move(profile);
        const auto environment = navidog::sshEnvironmentLabel(profile_.ssh.environment);
        host_->setText(endpoint(profile_.ssh) + (environment.isEmpty() ? QString{} : QString("  [%1]").arg(environment)));
        if (profile_.ssh.environment == navidog::SshEnvironment::Production) {
            const auto dark = host_->palette().window().color().lightness() < 128;
            host_->setStyleSheet(dark ? "color:#ff9a92" : "color:#a0352d");
        }
        QStringList hops{QStringLiteral("本机")};
        for (const auto &hop : std::as_const(profile_.sshJumps)) hops << endpoint(hop);
        hops << endpoint(profile_.ssh);
        route_->setText(hops.join("  →  "));
        route_->setVisible(!profile_.sshJumps.isEmpty());
        terminal_->reset();
        notice_->clear();
        status_->setText("正在连接…");
        waiting_ = true;
        updateActions();
        auto* worker = shell_.start(profile_);
        const auto generation = generation_;
        QObject::connect(worker, &Worker::connecting, pane_, [this, generation](int index) {
            if (generation != generation_ || profile_.sshJumps.isEmpty()) return;
            status_->setText(index < profile_.sshJumps.size() ? QString("正在验证第 %1 跳 · %2")
                .arg(index + 1).arg(endpoint(profile_.sshJumps.at(index))) : QStringLiteral("正在验证目标主机…"));
        });
        QObject::connect(worker, &Worker::connected, pane_, [this, generation](const QString &banner) {
            if (generation != generation_) return;
            waiting_ = false;
            online_ = true;
            status_->setText(banner.isEmpty() ? QStringLiteral("已连接") : QString("已连接 · %1").arg(banner));
            statusChanged_();
            wireFiles();
            updateActions();
            if (tabs_->currentIndex() == 1) list(".");
        });
        QObject::connect(worker, &Worker::untrusted, pane_, [this, generation, allowStartup](const QString &key, const QString &fingerprint, bool mismatch, int hop) {
            if (generation != generation_) return;
            const auto &options = hop >= 0 ? profile_.sshJumps.at(hop) : profile_.ssh;
            const auto stage = hop >= 0 ? QString("第 %1 跳").arg(hop + 1) : QStringLiteral("目标主机");
            const auto details = QString("%1 · %2\n%3").arg(stage, endpoint(options), fingerprint);
            stop("尚未连接");
            if (mismatch) {
                notice_->setText("SSH 主机密钥发生变化。请核实指纹后，在连接设置中重新测试。\n" + details);
                return;
            }
            if (QMessageBox::question(pane_, "核对 SSH 主机密钥", details +
                    "\n\n请通过可信渠道核对指纹。是否信任此主机并继续连接？",
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
            if (trust_(hop >= 0 ? profile_.ssh.jumpIds.at(hop) : profile_.id, key)) {
                auto trusted = profile_;
                if (hop >= 0) trusted.sshJumps[hop].hostKey = key;
                else trusted.ssh.hostKey = key;
                start(std::move(trusted), allowStartup);
            }
        });
        QObject::connect(worker, &Worker::connectFailed, pane_, [this, generation](const QString &error) {
            if (generation != generation_) return;
            stop("连接已断开");
            notice_->setText(error);
        });
        QObject::connect(worker, &Worker::shellReady, pane_, [this, generation] {
            if (generation != generation_) return;
            terminal_->setSender([this](QByteArray bytes) {
                call(shell_, [bytes = std::move(bytes)](Worker* worker) { worker->send(bytes); });
            });
            if (tabs_->currentIndex() == 0) terminal_->setFocus(Qt::OtherFocusReason);
        });
        QObject::connect(worker, &Worker::shellOutput, pane_, [this, generation](const QByteArray &bytes) {
            if (generation != generation_) return;
            terminal_->output(bytes);
            call(shell_, [](Worker* worker) { worker->acknowledge(); });
        });
        QObject::connect(worker, &Worker::sendFailed, pane_, [this, generation](const QString &error) {
            if (generation == generation_) notice_->setText(error);
        });
        QObject::connect(worker, &Worker::shellEnded, pane_, [this, generation](const QString &message) {
            if (generation != generation_) return;
            terminal_->setSender({});
            notice_->setText(message);
        });
        connectionCancel_ = navidog::cancellation();
        const auto startup = allowStartup && profile_.ssh.runStartupCommand ? profile_.ssh.startupCommand : QString{};
        call(shell_, [size = terminal_->cells(), cancel = connectionCancel_, startup](Worker* worker) {
            worker->connectShell(size, cancel, startup);
        });
    }

    void stop(const QString &status) {
        const bool notify = online_;
        release();
        online_ = waiting_ = busy_ = false;
        terminal_->setSender({});
        status_->setText(status);
        directory_.clear();
        remotePath_->clear();
        filesTree_->clear();
        {
            const QSignalBlocker block(folders_);
            folders_->clear();
        }
        forwardsTree_->clear();
        updateActions();
        if (notify) statusChanged_();
    }

    bool active() const { return online_ || waiting_; }
    bool connected() const { return online_; }
    void reconnect() { start(profile_, false); }
    bool usesProfile(const QString &id) const { return profile_.id == id || profile_.ssh.jumpIds.contains(id); }
    navidog::SshEnvironment profileEnvironment() const { return profile_.ssh.environment; }
    void focusTerminal() { tabs_->setCurrentIndex(0); terminal_->setFocus(Qt::ShortcutFocusReason); }
    void setCursorAppearance(SshCursorStyle style, bool blinking) { terminal_->setCursorAppearance(style, blinking); }

private:
    static QString endpoint(const navidog::SshConnectionOptions &options) {
        return QString("%1@%2:%3").arg(options.user, options.host).arg(options.port);
    }

    void buildTerminal() {
        auto *page = new QWidget;
        auto *layout = new QVBoxLayout(page);
        layout->setContentsMargins(0, 5, 0, 0);
        auto *searchBar = new QWidget(page);
        auto *row = new QHBoxLayout(searchBar);
        row->setContentsMargins(0, 0, 0, 0);
        auto *query = new TextInput;
        query->setObjectName("sshTerminalSearch");
        query->setPlaceholderText("查找终端输出");
        query->setMaxLength(256);
        row->addWidget(query, 1);
        auto *regex = new navidog::ui::CheckBox("正则");
        auto *matchCase = new navidog::ui::CheckBox("区分大小写");
        row->addWidget(regex);
        row->addWidget(matchCase);
        auto *count = label("sshSearchCount");
        row->addWidget(count);
        terminal_ = new SshTerminal(page);
        auto find = [this, count](bool previous) {
            const auto matches = terminal_->findNext(previous);
            count->setText(matches >= 1000 ? QStringLiteral("1000+ 项") : QString("%1 项").arg(matches));
        };
        auto update = [this, query, regex, matchCase, find] {
            terminal_->setSearch(query->text(), regex->isChecked(), matchCase->isChecked());
            find(false);
        };
        button(row, "上一个", "sshFindPrevious", Icon::Up, [find] { find(true); });
        button(row, "下一个", "sshFindNext", Icon::Search, [find] { find(false); });
        button(row, "关闭查找", "sshCloseSearch", Icon::Close, [this, searchBar] {
            searchBar->hide(); terminal_->setSearch({}, false, false); terminal_->setFocus();
        });
        terminal_->searchRequested = [searchBar, query, update] {
            searchBar->show(); query->setFocus(); query->selectAll(); update();
        };
        QObject::connect(query, &QLineEdit::textChanged, pane_, update);
        QObject::connect(query, &QLineEdit::returnPressed, pane_, [find] { find(false); });
        QObject::connect(regex, &QCheckBox::toggled, pane_, update);
        QObject::connect(matchCase, &QCheckBox::toggled, pane_, update);
        searchBar->hide();
        layout->addWidget(searchBar);
        layout->addWidget(terminal_, 1);
        tabs_->addTab(page, navidog::ui::quickActionIcon(Icon::Terminal, false), "终端");
    }
    static QLabel* label(const QString &name) {
        auto* result = new QLabel;
        result->setObjectName(name);
        result->setTextFormat(Qt::PlainText);
        return result;
    }

    Button* button(QHBoxLayout* row, const QString &text, const QString &name, Icon icon,
                   const std::function<void()> &action) {
        auto* widget = new Button(text, name, icon);
        row->addWidget(widget);
        QObject::connect(widget, &Button::clicked, pane_, action);
        return widget;
    }

    static QTreeWidget* tree(const QString &name, const QStringList &headers) {
        auto* result = new QTreeWidget;
        configureTree(result, name, headers);
        return result;
    }

    static void configureTree(QTreeWidget *result, const QString &name, const QStringList &headers) {
        result->setObjectName(name);
        result->setHeaderLabels(headers);
        result->setUniformRowHeights(true);
        result->setRootIsDecorated(false);
        result->setAlternatingRowColors(true);
        result->setSelectionMode(QAbstractItemView::SingleSelection);
        result->header()->setStretchLastSection(false);
        result->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        for (int i = 1; i < headers.size(); ++i)
            result->header()->setSectionResizeMode(i, QHeaderView::ResizeToContents);
    }

    void buildFiles() {
        auto* page = new QWidget;
        auto* layout = new QVBoxLayout(page);
        layout->setContentsMargins(0, 6, 0, 0);
        auto* split = new QSplitter(Qt::Horizontal);
        split->setObjectName("sftpDualPane");
        split->setChildrenCollapsible(false);
        buildLocalFiles(split);
        auto* remotePane = new QWidget(split);
        auto* remoteLayout = new QVBoxLayout(remotePane);
        remoteLayout->setContentsMargins(4, 0, 0, 0);
        remoteLayout->addWidget(new QLabel("远程文件", remotePane));
        auto* location = new QHBoxLayout;
        up_ = button(location, "上一级", "sftpParent", Icon::Up, [this] { list(childPath(directory_, "..")); });
        remotePath_ = new TextInput;
        remotePath_->setObjectName("sftpPath");
        remotePath_->setAccessibleName("远程目录");
        remotePath_->setPlaceholderText("远程目录");
        location->addWidget(remotePath_, 1);
        refresh_ = button(location, "刷新", "sftpRefresh", Icon::Refresh, [this] { list(remotePath_->text()); });
        QObject::connect(remotePath_, &QLineEdit::returnPressed, pane_, [this] { list(remotePath_->text()); });
        remoteLayout->addLayout(location);
        auto* tools = new QHBoxLayout;
        upload_ = button(tools, "上传…", "sftpUpload", Icon::Import, [this]{ upload(); });
        download_ = button(tools, "下载…", "sftpDownload", Icon::Export, [this]{ download(); });
        const QKeySequence uploadKey("Ctrl+Shift+U"), downloadKey("Ctrl+Shift+D");
        upload_->setToolTip("上传 · " + uploadKey.toString(QKeySequence::NativeText));
        download_->setToolTip("下载 · " + downloadKey.toString(QKeySequence::NativeText));
        auto *uploadShortcut = new QShortcut(uploadKey, page);
        auto *downloadShortcut = new QShortcut(downloadKey, page);
        uploadShortcut->setContext(Qt::WidgetWithChildrenShortcut);
        downloadShortcut->setContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(uploadShortcut, &QShortcut::activated, upload_, &QToolButton::click);
        QObject::connect(downloadShortcut, &QShortcut::activated, download_, &QToolButton::click);
        mkdir_ = button(tools, "新建目录…", "sftpMkdir", Icon::NewFolder, [this]{
            const auto name = readName(pane_, "新建远程目录");
            if (name.isEmpty()) return;
            fileJob(directory_, [path = childPath(directory_, name)](Session &session, const auto&) {
                session.mkdir(path);
            }, true);
        });
        rename_ = button(tools, "重命名…", "sftpRename", Icon::Edit, [this]{ rename(); });
        remove_ = button(tools, "删除…", "sftpRemove", Icon::Remove, [this]{ remove(); });
        tools->addStretch();
        cancel_ = button(tools, "取消传输", "sftpCancel", Icon::Stop, [this] { if (transfer_) transfer_->store(true); });
        remoteLayout->addLayout(tools);
        auto* remoteSplit = new QSplitter(Qt::Horizontal);
        remoteSplit->setChildrenCollapsible(false);
        folders_ = tree("sftpDirectoryTree", {"远程目录"});
        folders_->setAccessibleName("SFTP 远程目录树");
        folders_->setRootIsDecorated(true);
        folders_->setMinimumWidth(140);
        folders_->setIndentation(12);
        filesTree_ = new RemoteFilesView;
        configureTree(filesTree_, "sftpFiles", {"名称", "大小", "修改时间"});
        filesTree_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        filesTree_->setDragEnabled(true);
        filesTree_->setAcceptDrops(true);
        filesTree_->setDragDropMode(QAbstractItemView::DragDrop);
        filesTree_->setDefaultDropAction(Qt::CopyAction);
        filesTree_->canTransfer = [this] { return online_ && !busy_ && !directory_.isEmpty(); };
        filesTree_->uploadHere = [this](const QList<QUrl> &urls, QTreeWidgetItem *item) {
            QStringList paths;
            for (const auto &url : urls) {
                if (!url.isLocalFile()) { notice_->setText("请拖入本地文件。"); return; }
                paths << url.toLocalFile();
            }
            const auto target = item && item->data(0, Qt::UserRole + 1).toBool()
                ? childPath(directory_, item->data(0, Qt::UserRole).toString()) : directory_;
            uploadFiles(paths, target);
        };
        localFiles_->acceptsRemote = [this](QObject *source) { return source == filesTree_ && filesTree_->canTransfer(); };
        localFiles_->downloadHere = [this](const QModelIndex &index) {
            downloadFiles(index.isValid() && localModel_->isDir(index) ? localModel_->filePath(index) : localDirectory_);
        };
        remoteSplit->addWidget(folders_);
        remoteSplit->addWidget(filesTree_);
        remoteSplit->setStretchFactor(1, 1);
        remoteSplit->setSizes({145, 375});
        remoteLayout->addWidget(remoteSplit, 1);
        split->setStretchFactor(1, 1);
        split->setSizes({300, 680});
        layout->addWidget(split, 1);
        QObject::connect(folders_, &QTreeWidget::currentItemChanged, pane_, [this](QTreeWidgetItem* item) {
            if (!item) return;
            const auto path = item->data(0, Qt::UserRole).toString();
            if (path != directory_) list(path);
        });
        QObject::connect(folders_, &QTreeWidget::itemExpanded, pane_, [this](QTreeWidgetItem* item) {
            const auto path = item->data(0, Qt::UserRole).toString();
            if (path != directory_ && !item->data(0, Qt::UserRole + 1).toBool()) list(path);
        });
        QObject::connect(filesTree_, &QTreeWidget::itemSelectionChanged, pane_, [this]{ updateActions(); });
        QObject::connect(filesTree_, &QTreeWidget::itemActivated, pane_, [this](QTreeWidgetItem* item){
            if (item->data(0, Qt::UserRole + 1).toBool() || item->data(0, Qt::UserRole + 2).toBool())
                list(childPath(directory_, item->data(0, Qt::UserRole).toString()));
        });
        filesTree_->setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::connect(filesTree_, &QWidget::customContextMenuRequested, pane_, [this](const QPoint &point) {
            auto *item = filesTree_->itemAt(point);
            if (!item) return;
            if (!item->isSelected()) filesTree_->setCurrentItem(item);
            navidog::ui::ContextMenu menu(filesTree_);
            menu.addAction("下载到本地目录…", download_, &QToolButton::click)->setEnabled(download_->isEnabled());
            menu.addAction("另存为…", pane_, [this] { downloadAs(); })
                ->setEnabled(download_->isEnabled() && filesTree_->selectedItems().size() == 1);
            menu.addAction("重命名…", rename_, &QToolButton::click)->setEnabled(rename_->isEnabled());
            menu.addAction("删除…", remove_, &QToolButton::click)->setEnabled(remove_->isEnabled());
            menu.execAt(filesTree_->viewport()->mapToGlobal(point), filesTree_);
        });
        localFiles_->setContextMenuPolicy(Qt::CustomContextMenu);
        QObject::connect(localFiles_, &QWidget::customContextMenuRequested, pane_, [this](const QPoint &point) {
            const auto index = localFiles_->indexAt(point);
            if (!index.isValid() || localModel_->isDir(index)) return;
            auto *selection = localFiles_->selectionModel();
            if (!selection->isSelected(index))
                selection->setCurrentIndex(index, QItemSelectionModel::ClearAndSelect | QItemSelectionModel::Rows);
            navidog::ui::ContextMenu menu(localFiles_);
            menu.addAction("上传到远程目录…", upload_, &QToolButton::click)->setEnabled(upload_->isEnabled());
            menu.execAt(localFiles_->viewport()->mapToGlobal(point), localFiles_);
        });
        tabs_->addTab(page, navidog::ui::quickActionIcon(Icon::Folder, false), "SFTP 文件");
    }

    void buildLocalFiles(QSplitter *split) {
        auto *panel = new QWidget(split);
        auto *layout = new QVBoxLayout(panel);
        layout->setContentsMargins(0, 0, 4, 0);
        layout->addWidget(new QLabel("本地文件", panel));
        auto *row = new QHBoxLayout;
        button(row, "上一级", "sftpLocalParent", Icon::Up, [this] {
            QDir directory(localDirectory_);
            if (directory.cdUp()) showLocalDirectory(directory.absolutePath());
        });
        localPath_ = new TextInput;
        localPath_->setObjectName("sftpLocalPath");
        localPath_->setAccessibleName("本地目录");
        row->addWidget(localPath_, 1);
        button(row, "选择目录…", "sftpChooseLocalDirectory", Icon::Folder, [this] {
            const auto path = QFileDialog::getExistingDirectory(pane_, "选择本地目录", localDirectory_);
            if (!path.isEmpty()) showLocalDirectory(path);
        });
        layout->addLayout(row);
        localFiles_ = new LocalFilesView;
        localFiles_->setObjectName("sftpLocalFiles");
        localFiles_->setAccessibleName("SFTP 本地文件列表");
        localFiles_->setSelectionMode(QAbstractItemView::ExtendedSelection);
        localFiles_->setRootIsDecorated(false);
        localFiles_->setUniformRowHeights(true);
        localFiles_->setAlternatingRowColors(true);
        localFiles_->setDragEnabled(true);
        localFiles_->setAcceptDrops(true);
        localFiles_->setDragDropMode(QAbstractItemView::DragDrop);
        localFiles_->setDefaultDropAction(Qt::CopyAction);
        localModel_ = new LocalFileModel(localFiles_);
        localModel_->setReadOnly(true);
        localModel_->setFilter(QDir::AllDirs | QDir::Files | QDir::NoDotAndDotDot);
        localFiles_->setModel(localModel_);
        localFiles_->hideColumn(2);
        localFiles_->hideColumn(3);
        localFiles_->header()->setStretchLastSection(false);
        localFiles_->header()->setSectionResizeMode(0, QHeaderView::Stretch);
        localFiles_->header()->setSectionResizeMode(1, QHeaderView::ResizeToContents);
        layout->addWidget(localFiles_, 1);
        QObject::connect(localPath_, &QLineEdit::returnPressed, pane_, [this] { showLocalDirectory(localPath_->text()); });
        QObject::connect(localFiles_, &QTreeView::activated, pane_, [this](const QModelIndex &item) {
            if (localModel_->isDir(item)) showLocalDirectory(localModel_->filePath(item));
        });
        localDirectory_ = QDir::homePath();
        localPath_->setText(localDirectory_);
    }

    void showLocalDirectory(const QString &path) {
        const QFileInfo directory(path);
        if (!directory.isDir()) {
            notice_->setText("请选择可用的本地目录。");
            return;
        }
        localDirectory_ = directory.absoluteFilePath();
        localFiles_->setRootIndex(localModel_->setRootPath(localDirectory_));
        localPath_->setText(localDirectory_);
    }

    static QTreeWidgetItem* newDirectory(const QString &name, const QString &path) {
        auto* item = new QTreeWidgetItem({name});
        item->setData(0, Qt::UserRole, path);
        item->setIcon(0, navidog::ui::quickActionIcon(Icon::Folder, false));
        item->setChildIndicatorPolicy(QTreeWidgetItem::ShowIndicator);
        return item;
    }

    QTreeWidgetItem* directoryItem(const QString &path) {
        auto* item = folders_->topLevelItem(0);
        if (!item) {
            item = newDirectory("/", "/");
            folders_->addTopLevelItem(item);
        }
        QString absolute = "/";
        for (const auto &segment : path.split('/', Qt::SkipEmptyParts)) {
            absolute = childPath(absolute, segment);
            QTreeWidgetItem* child = nullptr;
            for (int i = 0; i < item->childCount(); ++i)
                if (item->child(i)->data(0, Qt::UserRole).toString() == absolute) {
                    child = item->child(i);
                    break;
                }
            if (!child) {
                child = newDirectory(segment, absolute);
                item->addChild(child);
            }
            item->setExpanded(true);
            item = child;
        }
        return item;
    }

    void updateDirectoryTree(const navidog::SftpDirectory &result) {
        const QSignalBlocker block(folders_);
        auto* item = directoryItem(result.path);
        QSet<QString> names;
        for (const auto &entry : result.entries)
            if (entry.directory) names.insert(entry.name);
        for (int i = item->childCount() - 1; i >= 0; --i) {
            const auto name = item->child(i)->text(0);
            if (!names.remove(name) && !result.truncated) delete item->takeChild(i);
        }
        for (const auto &name : names)
            item->addChild(newDirectory(name, childPath(result.path, name)));
        item->sortChildren(0, Qt::AscendingOrder);
        item->setData(0, Qt::UserRole + 1, true);
        item->setChildIndicatorPolicy(QTreeWidgetItem::DontShowIndicatorWhenChildless);
        item->setExpanded(true);
        folders_->setCurrentItem(item);
        folders_->scrollToItem(item);
    }

    void buildForwards() {
        auto* page = new QWidget;
        auto* layout = new QVBoxLayout(page);
        auto* tools = new QHBoxLayout;
        addForward_ = button(tools, "添加本地转发…", "sshAddForward", Icon::Add, [this]{ addForward(); });
        stopForward_ = button(tools, "停止转发", "sshStopForward", Icon::Stop, [this] {
            auto* item = forwardsTree_->currentItem();
            if (!online_ || busy_ || !item) return;
            const int port = item->data(0, Qt::UserRole).toInt();
            setBusy(true);
            call(files_, [port](Worker* worker){ worker->stopForward(port); });
        });
        tools->addStretch();
        layout->addLayout(tools);
        forwardsTree_ = tree("sshForwards", {"本地监听", "目标地址"});
        layout->addWidget(forwardsTree_, 1);
        QObject::connect(forwardsTree_, &QTreeWidget::itemSelectionChanged, pane_, [this]{ updateActions(); });
        auto* description = label("sshForwardHint");
        description->setText("本地端口仅监听 127.0.0.1。目标地址从 SSH 服务器访问。");
        description->setWordWrap(true);
        layout->addWidget(description);
        tabs_->addTab(page, navidog::ui::quickActionIcon(Icon::Network, false), "端口转发");
    }

    void addForward() {
        if (!online_ || busy_) return;
        navidog::ui::Dialog dialog(pane_);
        dialog.setWindowTitle("添加本地转发");
        auto* layout = new QVBoxLayout(&dialog);
        auto* form = new QFormLayout;
        auto* host = new TextInput;
        host->setText("127.0.0.1");
        auto* remote = new NumberInput;
        remote->setRange(1, 65535);
        remote->setValue(5432);
        auto* local = new NumberInput;
        local->setRange(0, 65535);
        local->setSpecialValueText("自动分配");
        form->addRow("目标主机", host);
        form->addRow("目标端口", remote);
        form->addRow("本地端口", local);
        layout->addLayout(form);
        auto* buttons = new QDialogButtonBox(QDialogButtonBox::Ok | QDialogButtonBox::Cancel);
        buttons->button(QDialogButtonBox::Ok)->setText("启动转发");
        QObject::connect(buttons, &QDialogButtonBox::accepted, &dialog, [&] {
            if (host->text().trimmed().isEmpty()) { host->setFocus(); return; }
            dialog.accept();
        });
        QObject::connect(buttons, &QDialogButtonBox::rejected, &dialog, &QDialog::reject);
        layout->addWidget(buttons);
        if (dialog.exec() != QDialog::Accepted || !online_ || busy_) return;
        const auto destination = host->text().trimmed();
        const auto remotePort = remote->value(), localPort = local->value();
        setBusy(true);
        call(files_, [destination, remotePort, localPort](Worker* worker) {
            worker->startForward(destination, remotePort, localPort);
        });
    }

    void wireFiles() {
        auto* worker = files_.start(profile_);
        const auto generation = generation_;
        QObject::connect(worker, &Worker::directoryReady, pane_, [this, generation](const navidog::SftpDirectory &result){
            if (generation != generation_) return;
            directory_ = result.path;
            remotePath_->setText(directory_);
            updateDirectoryTree(result);
            filesTree_->clear();
            auto entries = result.entries;
            std::sort(entries.begin(), entries.end(), [](const auto &a, const auto &b) {
                if (a.directory != b.directory) return a.directory;
                return a.name.localeAwareCompare(b.name) < 0;
            });
            for (const auto &entry : entries) {
                const auto size = entry.size < 0 || entry.directory ? QString{} : QLocale().formattedDataSize(entry.size);
                auto* item = new QTreeWidgetItem(filesTree_, {entry.name, size,
                    entry.modified.isValid() ? QLocale().toString(entry.modified, QLocale::ShortFormat) : QString{}});
                item->setIcon(0, navidog::ui::quickActionIcon(entry.directory ? Icon::Folder :
                                                            entry.symlink ? Icon::Link : Icon::Document, false));
                item->setData(0, Qt::UserRole, entry.name);
                item->setData(0, Qt::UserRole + 1, entry.directory);
                item->setData(0, Qt::UserRole + 2, entry.symlink);
                item->setData(0, Qt::UserRole + 3, entry.size);
                item->setTextAlignment(1, Qt::AlignVCenter | Qt::AlignRight);
            }
            if (result.truncated) notice_->setText("此目录只显示前 10,000 项。");
        });
        QObject::connect(worker, &Worker::jobDone, pane_, [this, generation](const QString &message) {
            if (generation != generation_) return;
            if (!message.isEmpty()) {
                notice_->setText(message);
                if (!directory_.isEmpty()) {
                    const QSignalBlocker block(folders_);
                    folders_->setCurrentItem(directoryItem(directory_));
                }
            }
            else if (transfer_) notice_->setText("传输完成");
            transfer_.reset();
            setBusy(false);
        });
        QObject::connect(worker, &Worker::progress, pane_, [this, generation](qint64 bytes) {
            if (generation != generation_) return;
            const auto transferred = QLocale().formattedDataSize(bytes);
            notice_->setText(transferTotal_ > 0 ? QString("已传输 %1 / %2").arg(transferred, QLocale().formattedDataSize(transferTotal_))
                                                : "已传输 " + transferred);
        });
        QObject::connect(worker, &Worker::forwardOpened, pane_, [this, generation](int local, const QString &host, int port) {
            if (generation != generation_) return;
            auto* item = new QTreeWidgetItem(forwardsTree_, {QString("127.0.0.1:%1").arg(local),
                QString("%1:%2").arg(host).arg(port)});
            item->setData(0, Qt::UserRole, local);
            forwardsTree_->setCurrentItem(item);
        });
        QObject::connect(worker, &Worker::forwardClosed, pane_, [this, generation](int port, const QString &error) {
            if (generation != generation_) return;
            for (int row = 0; row < forwardsTree_->topLevelItemCount(); ++row)
                if (forwardsTree_->topLevelItem(row)->data(0, Qt::UserRole).toInt() == port) {
                    delete forwardsTree_->takeTopLevelItem(row);
                    break;
                }
            if (!error.isEmpty()) notice_->setText(error);
            updateActions();
        });
    }

    template <typename Function>
    static void call(WorkerThread &thread, Function function) {
        if (!thread.worker) return;
        QMetaObject::invokeMethod(thread.worker, [worker = thread.worker, function = std::move(function)] {
            function(worker);
        }, Qt::QueuedConnection);
    }

    void fileJob(const QString &directory, Worker::FileOperation operation, bool listAfterward) {
        if (!online_ || busy_) return;
        setBusy(true);
        call(files_, [directory, operation = std::move(operation), listAfterward](Worker* worker) {
            worker->files(directory, operation, listAfterward);
        });
    }

    void list(const QString &path) { fileJob(path.isEmpty() ? QStringLiteral(".") : path, {}, true); }

    void upload() {
        QStringList paths;
        for (const auto &item : localFiles_->selectionModel()->selectedRows()) paths << localModel_->filePath(item);
        if (paths.isEmpty()) paths = QFileDialog::getOpenFileNames(pane_, "选择要上传的文件", localDirectory_);
        uploadFiles(paths, directory_);
    }

    bool confirmTransfer(const QString &title, const QString &details) {
        QMessageBox confirmation(QMessageBox::Question, title, details,
                                 QMessageBox::Ok | QMessageBox::Cancel, pane_);
        confirmation.setTextFormat(Qt::PlainText);
        confirmation.setDefaultButton(QMessageBox::Cancel);
        return confirmation.exec() == QMessageBox::Ok;
    }

    struct TransferFile { QString source, destination; qint64 size; bool overwrite = false; };

    void uploadFiles(const QStringList &paths, const QString &directory) {
        if (paths.isEmpty() || !filesTree_->canTransfer() || directory.isEmpty()) return;
        if (paths.size() > 200) { notice_->setText("单批最多传输 200 个文件。"); return; }
        QVector<TransferFile> files;
        QSet<QString> names;
        for (const auto &path : paths) {
            const QFileInfo file(path);
            if (!file.isFile() || names.contains(file.fileName())) {
                notice_->setText("请选择名称各异的普通本地文件。"); return;
            }
            names.insert(file.fileName());
            files.append({file.absoluteFilePath(), childPath(directory, file.fileName()), file.size()});
        }
        if (!confirmTransfer("上传文件", QString("将 %1 个文件上传到\n%2\n%3\n\n遇到同名文件时停止。")
                .arg(files.size()).arg(host_->text(), directory))) return;
        runTransfer(std::move(files), true);
    }

    void download() { downloadFiles(localDirectory_); }

    void downloadAs() {
        if (!filesTree_->canTransfer() || filesTree_->selectedItems().size() != 1) return;
        const auto *item = filesTree_->selectedItems().first();
        const auto name = item->data(0, Qt::UserRole).toString();
        const auto source = childPath(directory_, name);
        const auto size = item->data(0, Qt::UserRole + 3).toLongLong();
        const auto target = QFileDialog::getSaveFileName(pane_, "另存远程文件", QDir(localDirectory_).filePath(name));
        if (!target.isEmpty()) runTransfer({{source, target, size, QFileInfo::exists(target)}}, false);
    }

    void downloadFiles(const QString &directory) {
        if (!filesTree_->canTransfer() || !QFileInfo(directory).isDir()) return;
        QVector<TransferFile> files;
        const auto items = filesTree_->selectedItems();
        if (items.size() > 200) { notice_->setText("单批最多传输 200 个文件。"); return; }
        bool overwrite = false;
        for (const auto *item : items) {
            const auto name = item->data(0, Qt::UserRole).toString();
            if (item->data(0, Qt::UserRole + 1).toBool() ||
                name.isEmpty() || name == "." || name == ".." || name.contains('/') || name.contains('\\') || name.contains(':')) {
                notice_->setText("请选择可保存到本机的普通文件。"); return;
            }
            const auto target = QDir(directory).filePath(name);
            const QFileInfo existing(target);
            if (existing.isSymLink() || (existing.exists() && !existing.isFile())) {
                notice_->setText("本地目标已被目录或链接占用。"); return;
            }
            overwrite |= existing.exists();
            files.append({childPath(directory_, name), target, item->data(0, Qt::UserRole + 3).toLongLong(), existing.exists()});
        }
        if (files.isEmpty() || !confirmTransfer("下载文件", QString("从 %1 下载 %2 个文件到\n%3%4")
                .arg(host_->text()).arg(files.size()).arg(directory,
                    overwrite ? QStringLiteral("\n\n现有同名文件将被覆盖。") : QString{}))) return;
        runTransfer(std::move(files), false);
    }

    void runTransfer(QVector<TransferFile> files, bool upload) {
        if (!filesTree_->canTransfer()) return;
        transferTotal_ = 0;
        for (const auto &file : std::as_const(files)) {
            if (file.size < 0 || file.size > std::numeric_limits<qint64>::max() - transferTotal_) { transferTotal_ = -1; break; }
            transferTotal_ += file.size;
        }
        transfer_ = navidog::cancellation();
        fileJob(directory_, [files = std::move(files), upload, cancel = transfer_](Session &session, const auto &progress) {
            qint64 completed = 0;
            for (const auto &file : files) {
                qint64 transferred = 0;
                auto update = [&](qint64 bytes) { transferred = bytes; progress(completed + bytes); };
                try {
                    if (upload) session.upload(file.source, file.destination, cancel, update);
                    else session.download(file.source, file.destination, cancel, update, file.overwrite);
                } catch (const std::exception &error) {
                    throw std::runtime_error(QString("%1：%2").arg(file.destination, QString::fromUtf8(error.what())).toStdString());
                }
                completed += file.size >= 0 ? file.size : transferred;
            }
        }, upload);
    }

    void rename() {
        auto* item = filesTree_->currentItem();
        if (!item) return;
        const auto name = item->data(0, Qt::UserRole).toString();
        const auto path = directory_;
        const auto target = readName(pane_, "重命名远程项目", name);
        if (target.isEmpty() || target == name) return;
        fileJob(path, [from = childPath(path, name), to = childPath(path, target)](Session &session, const auto&) {
            session.rename(from, to);
        }, true);
    }

    void remove() {
        auto* item = filesTree_->currentItem();
        if (!item) return;
        const auto name = item->data(0, Qt::UserRole).toString();
        const auto directory = item->data(0, Qt::UserRole + 1).toBool();
        const auto path = directory_;
        QMessageBox confirmation(QMessageBox::Warning, "删除远程项目",
            QString("确定删除 %1？").arg(childPath(path, name)),
            QMessageBox::Yes | QMessageBox::Cancel, pane_);
        confirmation.setTextFormat(Qt::PlainText);
        confirmation.setDefaultButton(QMessageBox::Cancel);
        if (confirmation.exec() != QMessageBox::Yes) return;
        fileJob(path, [remote = childPath(path, name), directory](Session &session, const auto&) {
            session.remove(remote, directory);
        }, true);
    }

    void setBusy(bool busy) {
        busy_ = busy;
        if (busy_) notice_->setText(transfer_ ? QStringLiteral("正在传输…") : QStringLiteral("正在处理…"));
        else if (notice_->text() == "正在处理…") notice_->clear();
        updateActions();
    }

    void updateActions() {
        const bool ready = online_ && !busy_;
        const bool listing = ready && !directory_.isEmpty();
        const auto* item = filesTree_->currentItem();
        const auto files = filesTree_->selectedItems();
        reconnect_->setEnabled(!waiting_);
        disconnect_->setEnabled(waiting_ || online_);
        remotePath_->setEnabled(ready);
        folders_->setEnabled(ready);
        refresh_->setEnabled(ready);
        up_->setEnabled(listing && directory_ != "/");
        upload_->setEnabled(listing);
        download_->setEnabled(listing && !files.isEmpty() && std::all_of(files.cbegin(), files.cend(), [](const auto *file) {
            return !file->data(0, Qt::UserRole + 1).toBool();
        }));
        mkdir_->setEnabled(listing);
        rename_->setEnabled(listing && item && files.size() == 1);
        remove_->setEnabled(listing && item && files.size() == 1);
        cancel_->setVisible(bool(transfer_));
        addForward_->setEnabled(ready);
        stopForward_->setEnabled(ready && forwardsTree_->currentItem());
    }

    void release() {
        ++generation_;
        if (connectionCancel_) connectionCancel_->store(true);
        if (transfer_) transfer_->store(true);
        transfer_.reset();
        shell_.stop(pane_);
        files_.stop(pane_);
    }

    SshPane* pane_;
    TrustHostKey trust_;
    std::function<void()> statusChanged_;
    Profile profile_;
    WorkerThread shell_, files_;
    int generation_ = 0;
    bool online_ = false, waiting_ = false, busy_ = false;
    navidog::Cancellation transfer_, connectionCancel_;
    qint64 transferTotal_ = 0;
    QString directory_;
    QString localDirectory_;
    QTabWidget* tabs_;
    SshTerminal* terminal_;
    QLabel *host_, *status_, *notice_, *route_;
    TextInput *remotePath_, *localPath_;
    LocalFilesView *localFiles_;
    QFileSystemModel *localModel_;
    RemoteFilesView *filesTree_;
    QTreeWidget *folders_, *forwardsTree_;
    Button *reconnect_, *disconnect_, *up_, *refresh_, *upload_, *download_, *mkdir_, *rename_, *remove_,
           *cancel_, *addForward_, *stopForward_;
};

SshPane::SshPane(Profile profile, int sessionNumber, TrustHostKey trust,
                 std::function<void()> onStatus, RequestSplit split, bool child, QWidget* parent)
    : WorkspacePane(parent), sessionNumber_(sessionNumber), splitter_(new QSplitter(this)), split_(child) {
    auto *layout = new QVBoxLayout(this);
    layout->setContentsMargins(0, 0, 0, 0);
    splitter_->setObjectName("sshSessionSplitter");
    splitter_->setChildrenCollapsible(false);
    layout->addWidget(splitter_);
    if (!split_) {
        auto *switchPane = new QShortcut(QKeySequence("Ctrl+Shift+L"), this);
        switchPane->setContext(Qt::WidgetWithChildrenShortcut);
        QObject::connect(switchPane, &QShortcut::activated, this, [this] {
            const auto group = sessions();
            if (group.size() < 2) return;
            auto *focused = QApplication::focusWidget();
            int current = 0;
            for (int index = 1; index < group.size(); ++index)
                if (group.at(index)->isAncestorOf(focused)) { current = index; break; }
            group.at((current + 1) % group.size())->state_->focusTerminal();
        });
    }
    auto *content = new QWidget(splitter_);
    state_ = std::make_unique<State>(this, content, std::move(trust), std::move(onStatus), std::move(split));
    setObjectName("sshWorkspace");
    kind = navidog::WorkspaceTabKind::Ssh;
    profileId = profile.id;
    state_->start(std::move(profile));
}

SshPane::~SshPane() = default;
void SshPane::disconnectHost() { for (auto *session : sessions()) session->disconnectSession(); }
void SshPane::disconnectSession() { state_->stop("已断开"); }
void SshPane::reconnectHost() { state_->reconnect(); }
void SshPane::setCursorAppearance(SshCursorStyle style, bool blinking) { state_->setCursorAppearance(style, blinking); }
bool SshPane::connected() const { return state_->connected(); }
bool SshPane::active() const { return state_->active(); }
bool SshPane::usesProfile(const QString &id) const { return state_->usesProfile(id); }
QList<SshPane*> SshPane::sessions() {
    QList<SshPane*> result{this};
    for (int index = 1; index < splitter_->count(); ++index)
        if (auto *child = dynamic_cast<SshPane*>(splitter_->widget(index))) result.append(child);
    return result;
}
void SshPane::addSplit(SshPane *pane, Qt::Orientation orientation) {
    splitter_->setOrientation(orientation);
    splitter_->addWidget(pane);
    QList<int> sizes;
    for (int index = 0; index < splitter_->count(); ++index) sizes << 1;
    splitter_->setSizes(sizes);
}
void SshPane::closeSplit() {
    if (!split_) return;
    disconnectHost();
    hide();
    setParent(nullptr);
    deleteLater();
}
QString SshPane::tabTitle(const QString &profileName) const {
    const auto title = sessionNumber_ == 1 ? profileName : QString("%1 (%2)").arg(profileName).arg(sessionNumber_);
    const auto environment = navidog::sshEnvironmentLabel(state_->profileEnvironment());
    return environment.isEmpty() ? title : QString("[%1] %2").arg(environment, title);
}

#include "ssh_pane.moc"
