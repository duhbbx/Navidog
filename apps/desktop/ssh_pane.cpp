#include "ssh_pane.hpp"
#include "components.hpp"
#include "navidog/ssh_session.hpp"
#include <QApplication>
#include <QClipboard>
#include <QContextMenuEvent>
#include <QTextBlock>
#include <algorithm>
#include <QDialogButtonBox>
#include <QDir>
#include <QElapsedTimer>
#include <QFileDialog>
#include <QFileInfo>
#include <QFontDatabase>
#include <QFormLayout>
#include <QHeaderView>
#include <QInputDialog>
#include <QKeyEvent>
#include <QLocale>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QThread>
#include <QTimer>
#include <QTreeWidget>
#include <map>

#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
#include <QStringDecoder>
#else
#include <QTextCodec>
#endif

Q_DECLARE_METATYPE(navidog::SftpDirectory)

namespace {
using navidog::ui::Button;
using navidog::ui::NumberInput;
using navidog::ui::TextInput;
using Icon = navidog::ui::QuickActionIcon;
using Profile = navidog::ConnectionProfile;
using Session = navidog::SshSession;

class ShellView final : public QPlainTextEdit {
public:
    explicit ShellView(QWidget* parent) : QPlainTextEdit(parent) {
        setObjectName("sshTerminal");
        setAccessibleName("SSH 终端");
        setReadOnly(true);
        setAttribute(Qt::WA_InputMethodEnabled, true);
        setUndoRedoEnabled(false);
        const auto fixed = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        setFont(fixed);
        setStyleSheet(QString("QPlainTextEdit#sshTerminal { font-family: \"%1\"; padding: 6px; }")
                      .arg(fixed.family()));
        setMaximumBlockCount(6000);
        setLineWrapMode(QPlainTextEdit::NoWrap);
        position_ = QTextCursor(document());
    }

    std::function<void(QByteArray)> send;
    std::function<void(int, int)> resized;

    QSize cells() const {
        const auto metrics = fontMetrics();
        return {qMax(1, viewport()->width() / qMax(1, metrics.horizontalAdvance('M'))),
                qMax(1, viewport()->height() / qMax(1, metrics.lineSpacing()))};
    }

    void output(const QByteArray &bytes) {
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        const QString decoded = decoder_(bytes);
#else
        const QString decoded = decoder_->toUnicode(bytes);
#endif
        QTextCursor cursor(position_);
        cursor.beginEditBlock();
        QString text;
        auto flush = [&] {
            if (text.isEmpty()) return;
            // CR and backspace let line-oriented tools update their current line.
            if (cursor.positionInBlock() < cursor.block().length() - 1) {
                const int replace = qMin(int(text.size()), cursor.block().length() - 1 - cursor.positionInBlock());
                cursor.setPosition(cursor.position() + replace, QTextCursor::KeepAnchor);
            }
            cursor.insertText(text);
            text.clear();
        };
        for (const auto ch : decoded) {
            if (escape_ == Escape::Start) {
                escape_ = ch == '[' ? Escape::Csi : ch == ']' || ch == 'P' || ch == '_' ||
                    ch == '^' || ch == 'X' ? Escape::String :
                    ch.unicode() >= 0x20 && ch.unicode() <= 0x2f ? Escape::Intermediate : Escape::None;
                continue;
            }
            if (escape_ == Escape::String || escape_ == Escape::StringEnd) {
                if (ch == QChar(7) || (escape_ == Escape::StringEnd && ch == '\\')) escape_ = Escape::None;
                else escape_ = ch == QChar(27) ? Escape::StringEnd : Escape::String;
                continue;
            }
            if (escape_ == Escape::Csi || escape_ == Escape::Intermediate) {
                const int finalByte = escape_ == Escape::Csi ? 0x40 : 0x30;
                if (ch.unicode() >= finalByte && ch.unicode() <= 0x7e) {
                    if (escape_ == Escape::Csi && ch == 'K') {
                        cursor.movePosition(QTextCursor::EndOfBlock, QTextCursor::KeepAnchor);
                        cursor.removeSelectedText();
                    }
                    escape_ = Escape::None;
                }
                continue;
            }
            if (ch.unicode() >= 0x20 && !ch.isPrint() && !ch.isSpace() &&
                ch.category() != QChar::Other_Format && !ch.isSurrogate()) continue;
            if (ch.unicode() >= 0x20 || ch == '\t') {
                text += ch;
                // Long lines must be bounded even when a process never emits a newline.
                if (cursor.positionInBlock() + text.size() >= 16384) {
                    flush();
                    cursor.insertBlock();
                }
                continue;
            }
            flush();
            if (ch == '\n') {
                cursor.movePosition(QTextCursor::EndOfBlock);
                cursor.insertBlock();
            } else if (ch == '\r') cursor.movePosition(QTextCursor::StartOfBlock);
            else if (ch == '\b' && cursor.positionInBlock() > 0) cursor.movePosition(QTextCursor::PreviousCharacter);
            else if (ch == QChar(27)) escape_ = Escape::Start;
        }
        flush();
        cursor.endEditBlock();
        position_ = cursor;
        constexpr int maximumCharacters = 1024 * 1024;
        if (document()->characterCount() > maximumCharacters) {
            QTextCursor trim(document());
            trim.setPosition(document()->characterCount() - maximumCharacters);
            trim.movePosition(QTextCursor::Start, QTextCursor::KeepAnchor);
            trim.removeSelectedText();
        }
        if (!textCursor().hasSelection()) {
            setTextCursor(position_);
            ensureCursorVisible();
        }
    }

    void reset() {
        clear();
        position_ = QTextCursor(document());
        escape_ = Escape::None;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
        decoder_.resetState();
#else
        decoder_.reset(QTextCodec::codecForName("UTF-8")->makeDecoder());
#endif
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QPlainTextEdit::resizeEvent(event);
        const auto size = cells();
        if (resized) resized(size.width(), size.height());
    }

    void keyPressEvent(QKeyEvent* event) override {
        if (!send) { QPlainTextEdit::keyPressEvent(event); return; }
        if (event->matches(QKeySequence::Copy) && textCursor().hasSelection()) { copy(); return; }
        if (event->matches(QKeySequence::Paste)) { pasteText(); return; }
        if (event->matches(QKeySequence::SelectAll)) { selectAll(); return; }
        QByteArray data;
#ifdef Q_OS_MAC
        const bool control = event->modifiers().testFlag(Qt::MetaModifier);
#else
        const bool control = event->modifiers().testFlag(Qt::ControlModifier);
#endif
        if (control && event->key() >= Qt::Key_A && event->key() <= Qt::Key_Z)
            data += char(event->key() - Qt::Key_A + 1);
        else {
            switch (event->key()) {
            case Qt::Key_Return: case Qt::Key_Enter: data = "\r"; break;
            case Qt::Key_Backspace: data = "\x7f"; break;
            case Qt::Key_Tab: data = "\t"; break;
            case Qt::Key_Escape: data = "\x1b"; break;
            case Qt::Key_Up: data = "\x1b[A"; break;
            case Qt::Key_Down: data = "\x1b[B"; break;
            case Qt::Key_Right: data = "\x1b[C"; break;
            case Qt::Key_Left: data = "\x1b[D"; break;
            case Qt::Key_Home: data = "\x1b[H"; break;
            case Qt::Key_End: data = "\x1b[F"; break;
            case Qt::Key_Delete: data = "\x1b[3~"; break;
            default:
                if (!control && !(event->modifiers() & Qt::ControlModifier))
                    data = event->text().toUtf8();
                break;
            }
        }
        if (!data.isEmpty()) send(std::move(data));
        event->accept();
    }

    void inputMethodEvent(QInputMethodEvent* event) override {
        if (send && !event->commitString().isEmpty()) send(event->commitString().toUtf8());
        else QPlainTextEdit::inputMethodEvent(event);
    }

    void contextMenuEvent(QContextMenuEvent* event) override {
        QMenu menu;
        auto* copyAction = menu.addAction("复制");
        copyAction->setEnabled(textCursor().hasSelection());
        QObject::connect(copyAction, &QAction::triggered, this, &QPlainTextEdit::copy);
        auto* pasteAction = menu.addAction("粘贴到终端");
        pasteAction->setEnabled(bool(send));
        QObject::connect(pasteAction, &QAction::triggered, this, [this]{ pasteText(); });
        menu.exec(event->globalPos());
    }

private:
    void pasteText() {
        auto text = QApplication::clipboard()->text();
        text.replace("\r\n", "\n");
        text.replace('\n', '\r');
        if (send) send(text.toUtf8());
    }

    enum class Escape { None, Start, Csi, Intermediate, String, StringEnd };
    Escape escape_ = Escape::None;
    QTextCursor position_;
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    QStringDecoder decoder_{QStringDecoder::Utf8};
#else
    std::unique_ptr<QTextDecoder> decoder_{QTextCodec::codecForName("UTF-8")->makeDecoder()};
#endif
};

class Worker final : public QObject {
    Q_OBJECT
public:
    using FileOperation = std::function<void(Session&, const navidog::SftpProgress&)>;
    explicit Worker(Profile profile) : profile_(std::move(profile)) {}

    void connectShell(const QSize &size) {
        try {
            session_ = navidog::openSshSession(profile_);
        } catch (const navidog::SshHostKeyError &error) {
            emit untrusted(error.publicKey, error.fingerprint, error.mismatch);
            return;
        } catch (const std::exception &error) {
            emit connectFailed(QString::fromUtf8(error.what()));
            return;
        }
        emit connected(session_->serverBanner());
        try {
            session_->openShell(size.width(), size.height());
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
    void connected(const QString &banner);
    void connectFailed(const QString &error);
    void untrusted(const QString &key, const QString &fingerprint, bool mismatch);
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
    QTimer *forwardTimer_ = nullptr;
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
}

class SshPane::State {
public:
    State(SshPane* pane, TrustHostKey trust, std::function<void(bool)> status)
        : pane_(pane), trust_(std::move(trust)), statusChanged_(std::move(status)) {
        qRegisterMetaType<navidog::SftpDirectory>();
        auto* root = new QVBoxLayout(pane_);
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
        titles->addWidget(status_);
        header->addLayout(titles, 1);
        reconnect_ = button(header, "重连", "sshReconnect", Icon::Refresh, [this] { start(profile_); });
        disconnect_ = button(header, "断开", "sshDisconnect", Icon::Disconnect, [this] { stop("已断开"); });
        root->addLayout(header);

        tabs_ = new QTabWidget;
        tabs_->setObjectName("sshWorkspaceTabs");
        tabs_->setDocumentMode(true);
        terminal_ = new ShellView(tabs_);
        tabs_->addTab(terminal_, navidog::ui::quickActionIcon(Icon::Terminal, false), "终端");
        buildFiles();
        buildForwards();
        root->addWidget(tabs_, 1);
        notice_ = label("sshNotice");
        notice_->setWordWrap(true);
        root->addWidget(notice_);
        QObject::connect(tabs_, &QTabWidget::currentChanged, pane_, [this](int tab) {
            if (tab == 1 && online_ && directory_.isEmpty() && !busy_) list(".");
        });
        terminal_->resized = [this](int columns, int rows) {
            call(shell_, [size = QSize(columns, rows)](Worker* worker) { worker->resize(size); });
        };
    }

    ~State() { release(); }

    void start(Profile profile) {
        stop({});
        profile_ = std::move(profile);
        host_->setText(QString("%1@%2 · %3").arg(profile_.ssh.user, profile_.ssh.host)
                       .arg(profile_.ssh.port));
        terminal_->reset();
        notice_->clear();
        status_->setText("正在连接…");
        waiting_ = true;
        updateActions();
        auto* worker = shell_.start(profile_);
        const auto generation = generation_;
        QObject::connect(worker, &Worker::connected, pane_, [this, generation](const QString &banner) {
            if (generation != generation_) return;
            waiting_ = false;
            online_ = true;
            status_->setText(banner.isEmpty() ? QStringLiteral("已连接") : QString("已连接 · %1").arg(banner));
            statusChanged_(true);
            wireFiles();
            updateActions();
            if (tabs_->currentIndex() == 1) list(".");
        });
        QObject::connect(worker, &Worker::untrusted, pane_, [this, generation](const QString &key, const QString &fingerprint, bool mismatch) {
            if (generation != generation_) return;
            const auto details = QString("%1:%2\n%3").arg(profile_.ssh.host).arg(profile_.ssh.port).arg(fingerprint);
            stop("尚未连接");
            if (mismatch) {
                notice_->setText("SSH 主机密钥发生变化。请核实指纹后，在连接设置中重新测试。\n" + details);
                return;
            }
            if (QMessageBox::question(pane_, "核对 SSH 主机密钥", details +
                    "\n\n请通过可信渠道核对指纹。是否信任此主机并继续连接？",
                    QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
            if (trust_(key)) {
                auto trusted = profile_;
                trusted.ssh.hostKey = key;
                start(std::move(trusted));
            }
        });
        QObject::connect(worker, &Worker::connectFailed, pane_, [this, generation](const QString &error) {
            if (generation != generation_) return;
            stop("连接已断开");
            notice_->setText(error);
        });
        QObject::connect(worker, &Worker::shellReady, pane_, [this, generation] {
            if (generation != generation_) return;
            terminal_->send = [this](QByteArray bytes) {
                call(shell_, [bytes = std::move(bytes)](Worker* worker) { worker->send(bytes); });
            };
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
            terminal_->send = {};
            notice_->setText(message);
        });
        call(shell_, [size = terminal_->cells()](Worker* worker) { worker->connectShell(size); });
    }

    void stop(const QString &status) {
        const bool notify = online_;
        release();
        online_ = waiting_ = busy_ = false;
        terminal_->send = {};
        status_->setText(status);
        directory_.clear();
        remotePath_->clear();
        filesTree_->clear();
        forwardsTree_->clear();
        updateActions();
        if (notify) statusChanged_(false);
    }

    bool active() const { return online_ || waiting_; }

private:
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
        return result;
    }

    void buildFiles() {
        auto* page = new QWidget;
        auto* layout = new QVBoxLayout(page);
        auto* location = new QHBoxLayout;
        up_ = button(location, "上一级", "sftpParent", Icon::Up, [this] { list(childPath(directory_, "..")); });
        remotePath_ = new TextInput;
        remotePath_->setObjectName("sftpPath");
        remotePath_->setAccessibleName("远程目录");
        remotePath_->setPlaceholderText("远程目录");
        location->addWidget(remotePath_, 1);
        refresh_ = button(location, "刷新", "sftpRefresh", Icon::Refresh, [this] { list(remotePath_->text()); });
        QObject::connect(remotePath_, &QLineEdit::returnPressed, pane_, [this] { list(remotePath_->text()); });
        layout->addLayout(location);
        auto* tools = new QHBoxLayout;
        upload_ = button(tools, "上传…", "sftpUpload", Icon::Import, [this]{ upload(); });
        download_ = button(tools, "下载…", "sftpDownload", Icon::Export, [this]{ download(); });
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
        layout->addLayout(tools);
        filesTree_ = tree("sftpFiles", {"名称", "大小", "修改时间"});
        layout->addWidget(filesTree_, 1);
        QObject::connect(filesTree_, &QTreeWidget::itemSelectionChanged, pane_, [this]{ updateActions(); });
        QObject::connect(filesTree_, &QTreeWidget::itemActivated, pane_, [this](QTreeWidgetItem* item){
            if (item->data(0, Qt::UserRole + 1).toBool() || item->data(0, Qt::UserRole + 2).toBool())
                list(childPath(directory_, item->data(0, Qt::UserRole).toString()));
        });
        tabs_->addTab(page, navidog::ui::quickActionIcon(Icon::Folder, false), "SFTP 文件");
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
                item->setTextAlignment(1, Qt::AlignVCenter | Qt::AlignRight);
            }
            if (result.truncated) notice_->setText("此目录只显示前 10,000 项。");
        });
        QObject::connect(worker, &Worker::jobDone, pane_, [this, generation](const QString &message) {
            if (generation != generation_) return;
            if (!message.isEmpty()) notice_->setText(message);
            else if (transfer_) notice_->setText("传输完成");
            transfer_.reset();
            setBusy(false);
        });
        QObject::connect(worker, &Worker::progress, pane_, [this, generation](qint64 bytes) {
            if (generation == generation_) notice_->setText("已传输 " + QLocale().formattedDataSize(bytes));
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
        const auto local = QFileDialog::getOpenFileName(pane_, "选择要上传的文件");
        if (local.isEmpty() || !online_ || busy_ || directory_.isEmpty()) return;
        const auto remote = childPath(directory_, QFileInfo(local).fileName());
        transfer_ = navidog::cancellation();
        fileJob(directory_, [local, remote, cancel = transfer_](Session &session, const auto &progress){
            session.upload(local, remote, cancel, progress);
        }, true);
    }

    void download() {
        auto* item = filesTree_->currentItem();
        if (!item) return;
        const auto name = item->data(0, Qt::UserRole).toString();
        const auto remote = childPath(directory_, name);
        const auto local = QFileDialog::getSaveFileName(pane_, "保存下载文件", QDir::home().filePath(name));
        if (local.isEmpty() || !online_ || busy_) return;
        transfer_ = navidog::cancellation();
        fileJob(directory_, [remote, local, cancel = transfer_](Session &session, const auto &progress){
            session.download(remote, local, cancel, progress);
        }, false);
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
        reconnect_->setEnabled(!waiting_);
        disconnect_->setEnabled(waiting_ || online_);
        remotePath_->setEnabled(ready);
        refresh_->setEnabled(ready);
        up_->setEnabled(listing && directory_ != "/");
        upload_->setEnabled(listing);
        download_->setEnabled(listing && item && !item->data(0, Qt::UserRole + 1).toBool());
        mkdir_->setEnabled(listing);
        rename_->setEnabled(listing && item);
        remove_->setEnabled(listing && item);
        cancel_->setVisible(bool(transfer_));
        addForward_->setEnabled(ready);
        stopForward_->setEnabled(ready && forwardsTree_->currentItem());
    }

    void release() {
        ++generation_;
        if (transfer_) transfer_->store(true);
        transfer_.reset();
        shell_.stop(pane_);
        files_.stop(pane_);
    }

    SshPane* pane_;
    TrustHostKey trust_;
    std::function<void(bool)> statusChanged_;
    Profile profile_;
    WorkerThread shell_, files_;
    int generation_ = 0;
    bool online_ = false, waiting_ = false, busy_ = false;
    navidog::Cancellation transfer_;
    QString directory_;
    QTabWidget* tabs_;
    ShellView* terminal_;
    QLabel *host_, *status_, *notice_;
    TextInput* remotePath_;
    QTreeWidget *filesTree_, *forwardsTree_;
    Button *reconnect_, *disconnect_, *up_, *refresh_, *upload_, *download_, *mkdir_, *rename_, *remove_,
           *cancel_, *addForward_, *stopForward_;
};

SshPane::SshPane(Profile profile, TrustHostKey trust, std::function<void(bool)> onStatus, QWidget* parent)
    : WorkspacePane(parent), state_(std::make_unique<State>(this, std::move(trust), std::move(onStatus))) {
    setObjectName("sshWorkspace");
    kind = navidog::WorkspaceTabKind::Ssh;
    profileId = profile.id;
    connectHost(std::move(profile));
}

SshPane::~SshPane() = default;
void SshPane::connectHost(Profile profile) { state_->start(std::move(profile)); }
void SshPane::disconnectHost() { state_->stop("已断开"); }
bool SshPane::active() const { return state_->active(); }

#include "ssh_pane.moc"
