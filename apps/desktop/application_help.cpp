#include "application_help.hpp"
#include "components.hpp"
#include "quesail/local_store.hpp"
#include "quesail/operation_timing.hpp"
#include "startup_timing.hpp"

#include "message_dialog.hpp"
#include <QCoreApplication>
#include <QDateTime>
#include <QDesktopServices>
#include <QFile>
#include <QFontDatabase>
#include <QFontInfo>
#include <QGridLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QStatusBar>
#include <QSysInfo>
#include <QVersionNumber>
#include <algorithm>
#include <array>
#include <functional>
#include <utility>

namespace {

const auto latestReleaseUrl =
    "https://github.com/duhbbx/Quesail/releases/latest";

// 发布页的地址
const auto releasesPage = "https://github.com/duhbbx/Quesail/releases";
// tag
const auto releasePages = "https://github.com/duhbbx/Quesail/releases/tag/";
const auto apiCooldownKey = "github-update-retry-after";
const auto pageCooldownKey = "github-release-page-retry-after";
constexpr int maxReleaseBytes = 512 * 1024;
constexpr int maxLogBytes = 128 * 1024;


// 环境信息，电脑的信息
struct DesktopInfoField {
    const char *label, *clipboardLabel, *id;
    QString value;
};

// 获取计算机信息，用的是qt中的库
std::array<DesktopInfoField, 4> desktopInfo() {
    auto version = QCoreApplication::applicationVersion();
    if (version.isEmpty())
        version = QStringLiteral(QUESAIL_VERSION);
    if (!version.startsWith('v'))
        version.prepend('v');

    auto system = QSysInfo::prettyProductName();
#ifdef Q_OS_MACOS
    const auto productVersion = QSysInfo::productVersion();
    if (!productVersion.isEmpty() && productVersion != "unknown")
        system = "macOS " + productVersion;
#endif
    auto architecture = QSysInfo::currentCpuArchitecture();
    if (architecture == "arm64")
        architecture = "aarch64";

    return {{{"版本", "Quesail Version", "aboutVersion", version},
             {"运行环境", "Runtime", "aboutRuntime", "Desktop"},
             {"操作系统", "Operating System", "aboutOperatingSystem", system},
             {"架构", "Architecture", "aboutArchitecture", architecture}}};
}

// 复制电脑的环境信息到剪切板
void copyDesktopInfo(const std::array<DesktopInfoField, 4> &details) {
    QStringList lines;
    for (const auto &field : details)
        lines << QString("%1: %2").arg(
            QString::fromLatin1(field.clipboardLabel), field.value);
    QApplication::clipboard()->setText(lines.join('\n'));
}

// 访问github拉取最新的版本信息进行了限流
QString rateLimitMessage(qint64 retryAt) {
    const auto localTime = QDateTime::fromSecsSinceEpoch(retryAt);
    return QString("GitHub 暂时限制了请求。可在 %1 "
                   "后重新检查，或直接打开发布页。")
        .arg(localTime.toString("yyyy-MM-dd HH:mm:ss"));
}

qint64 retryTime(const QNetworkReply &reply, int status,
                 const QByteArray &body) {
    if (status != 403 && status != 429)
        return 0;
    const auto wait = reply.rawHeader("Retry-After").toInt();
    const bool exhausted =
        reply.rawHeader("X-RateLimit-Remaining").trimmed() == "0";
    if (status == 403 && wait <= 0 && !exhausted &&
        !QJsonDocument::fromJson(body)
             .object()
             .value("message")
             .toString()
             .contains("rate limit", Qt::CaseInsensitive))
        return 0;
    const auto now = QDateTime::currentSecsSinceEpoch();
    const auto reset =
        exhausted ? reply.rawHeader("X-RateLimit-Reset").toLongLong() : 0;
    const auto retryAt = std::max(reset, now + std::max(0, wait));
    return retryAt > now ? retryAt : now + 60;
}

QVersionNumber stableVersion(const QString &text) {
    static const QRegularExpression pattern(
        QStringLiteral("\\Av?([0-9]+\\.[0-9]+\\.[0-9]+)\\z"));
    const auto match = pattern.match(text);
    if (!match.hasMatch())
        return {};
    const auto version = QVersionNumber::fromString(match.captured(1));
    return version.segmentCount() == 3 ? version : QVersionNumber{};
}

QString alignedTimingLog(const QString &text, int columns) {
    auto lines = text.split('\n');
    QVector<qsizetype> widths(columns - 1, 0);
    for (const auto &line : std::as_const(lines)) {
        const auto fields = line.split('\t');
        if (fields.size() == columns)
            for (int column = 0; column < widths.size(); ++column)
                widths[column] =
                    std::max<qsizetype>(widths[column], fields[column].size());
    }
    for (auto &line : lines) {
        const auto fields = line.split('\t');
        if (fields.size() != columns)
            continue;
        line.clear();
        for (int column = 0; column < widths.size(); ++column)
            line += fields[column].leftJustified(widths[column] + 2);
        line += fields.back();
    }
    return lines.join('\n');
}

class TimingLogDialog final : public quesail::ui::Dialog {
  public:
    TimingLogDialog(QWidget *owner, bool operations, const QString &directory,
                    std::function<QString()> readReport)
        : Dialog(owner), readReport_(std::move(readReport)),
          columns_(operations ? 4 : 3) {
        setObjectName(operations ? "operationLogDialog" : "startupLogDialog");
        setWindowTitle(operations ? "运行耗时日志" : "启动日志");
        setAttribute(Qt::WA_DeleteOnClose);
        resize(operations ? 840 : 720, 430);

        auto *layout = new QVBoxLayout(this);
        if (operations)
            layout->addWidget(new QLabel(
                QString(
                    "记录达到 %1 ms 的操作。ui 为界面线程，worker 为后台线程。")
                    .arg(quesail::operationLogThresholdMs),
                this));
        text_ = new QPlainTextEdit(this);
        text_->setObjectName(operations ? "operationLogText"
                                        : "startupLogText");
        text_->setReadOnly(true);
        text_->setLineWrapMode(QPlainTextEdit::NoWrap);
        auto font = QFontDatabase::systemFont(QFontDatabase::FixedFont);
        font.setStyleHint(QFont::Monospace);
        if (!QFontInfo(font).fixedPitch())
            font.setFamily("monospace");
        // Use the resolved platform font so the app's global font rule cannot
        // override the fixed pitch needed to align the report columns.
        text_->setStyleSheet(
            QStringLiteral("font-family: \"%1\"; font-size: 13px;")
                .arg(QFontInfo(font).family()));
        layout->addWidget(text_, 1);

        auto *buttons = new QDialogButtonBox(this);
        if (operations) {
            auto *refreshButton =
                buttons->addButton("刷新", QDialogButtonBox::ActionRole);
            refreshButton->setObjectName("refreshOperationLog");
            connect(refreshButton, &QPushButton::clicked, this,
                    &TimingLogDialog::refresh);
        }
        auto *copy =
            buttons->addButton("复制日志", QDialogButtonBox::ActionRole);
        auto *folder =
            buttons->addButton("打开日志目录", QDialogButtonBox::ActionRole);
        auto *close = buttons->addButton("关闭", QDialogButtonBox::RejectRole);
        layout->addWidget(buttons);
        connect(copy, &QPushButton::clicked, this,
                [this] { QApplication::clipboard()->setText(report_); });
        connect(folder, &QPushButton::clicked, this, [directory] {
            QDesktopServices::openUrl(QUrl::fromLocalFile(directory));
        });
        connect(close, &QPushButton::clicked, this, &QDialog::close);
        refresh();
    }

  private:
    void refresh() {
        report_ = readReport_();
        auto display = alignedTimingLog(report_, columns_);
        if (columns_ == 4 && report_.count('\n') == 1)
            display += "\n暂无达到阈值的记录。";
        text_->setPlainText(display);
        if (columns_ == 4)
            text_->moveCursor(QTextCursor::End);
    }

    std::function<QString()> readReport_;
    int columns_;
    QPlainTextEdit *text_;
    QString report_;
};
} // namespace

ReleaseChecker::ReleaseChecker(QString currentVersion, QUrl endpoint,
                               QString cooldownStore, Source source, QObject *parent)
    : QObject(parent), currentVersion_(std::move(currentVersion)),
      endpoint_(std::move(endpoint)), cooldownStore_(std::move(cooldownStore)), source_(source) {
    storage_.setMaxThreadCount(1);
}

ReleaseChecker::~ReleaseChecker() { storage_.waitForDone(); }

void ReleaseChecker::check() {
    if (reply_ || readingCooldown_)
        return;
    const bool releasesPageLookup = source_ == Source::PublicPage;
    const auto cooldownKey = releasesPageLookup ? pageCooldownKey : apiCooldownKey;
    if (!loadedCooldown_ && !cooldownStore_.isEmpty()) {
        readingCooldown_ = true;
        storage_.start(QRunnable::create([this, path = cooldownStore_, cooldownKey] {
            qint64 retryAt = 0;
            try {
                const auto stored =
                    quesail::LocalStore(path).document(cooldownKey);
                if (stored)
                    retryAt = stored->toLongLong();
            } catch (const std::exception &) {
                // Keep update checks available if the local cache is
                // inaccessible.
            }
            QMetaObject::invokeMethod(
                this,
                [this, retryAt] {
                    retryAt_ = retryAt;
                    loadedCooldown_ = true;
                    readingCooldown_ = false;
                    check();
                },
                Qt::QueuedConnection);
        }));
        return;
    }
    if (retryAt_ > QDateTime::currentSecsSinceEpoch()) {
        emit finished({{}, {}, rateLimitMessage(retryAt_)});
        return;
    }
    if (!network_)
        network_ = new QNetworkAccessManager(this);
    QNetworkRequest request(endpoint_);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute,
                         QNetworkRequest::ManualRedirectPolicy);
    if (!releasesPageLookup)
        request.setRawHeader("Accept", "application/vnd.github+json");
    request.setRawHeader("User-Agent", "Quesail-UpdateChecker");
    auto *reply = reply_ = releasesPageLookup ? network_->head(request) : network_->get(request);
    reply->setReadBufferSize(maxReleaseBytes + 1);
    connect(reply, &QIODevice::readyRead, this, [reply] {
        if (reply->bytesAvailable() > maxReleaseBytes)
            reply->abort();
    });
    QTimer::singleShot(8000, reply, [reply] {
        if (reply->isRunning()) {
            reply->setProperty("updateCheckTimedOut", true);
            reply->abort();
        }
    });
    connect(reply, &QNetworkReply::finished, this, [this, reply, cooldownKey] {
        reply_ = nullptr;
        reply->deleteLater();
        ReleaseCheckResult result;
        const auto status =
            reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        if (reply->property("updateCheckTimedOut").toBool()) {
            result.error = "连接 GitHub 超时，请稍后重试。";
        } else if (reply->bytesAvailable() > maxReleaseBytes) {
            result.error = "GitHub 发布信息超过大小限制。";
        } else {
            const auto body = reply->readAll();
            if (const auto retryAt = retryTime(*reply, status, body);
                retryAt > 0) {
                retryAt_ = retryAt;
                if (!cooldownStore_.isEmpty()) {
                    storage_.start(
                        QRunnable::create([path = cooldownStore_, retryAt, cooldownKey] {
                            try {
                                quesail::LocalStore(path).putDocument(
                                    cooldownKey, QByteArray::number(retryAt));
                            } catch (const std::exception &) {
                                // This session still honors the cooldown.
                            }
                        }));
                }
                result.error = rateLimitMessage(retryAt_);
            } else if (status == 404) {
                result.error = "GitHub 发布信息暂不可用，请在发布页查看。";
            } else if (const auto location = reply->attribute(QNetworkRequest::RedirectionTargetAttribute).toUrl();
                       status >= 300 && status < 400 && reply->error() == QNetworkReply::NoError && !location.isEmpty()) {
                // GitHub's public latest-release URL points directly at the latest stable tag.
                const auto tag = location.path().section('/', -1);
                const auto latest = stableVersion(tag);
                const auto current = stableVersion(currentVersion_);
                if (latest.isNull() || current.isNull() ||
                    location != QUrl(QString::fromLatin1(releasePages) + tag)) {
                    result.error = "无法识别 GitHub 发布页返回的正式版本。";
                } else {
                    result.latestVersion = latest.toString();
                    if (latest > current)
                        result.releasePage = location;
                }
            } else if (status != 200 ||
                       reply->error() != QNetworkReply::NoError) {
                result.error =
                    status ? QString("GitHub 请求失败（HTTP %1）。").arg(status)
                           : "无法连接 GitHub，请检查网络后重试。";
            } else {
                const auto object = QJsonDocument::fromJson(body).object();
                const auto tag = object.value("tag_name").toString();
                const auto latest = stableVersion(tag);
                const auto current = stableVersion(currentVersion_);
                if (latest.isNull() || current.isNull() ||
                    object.value("draft").toBool() ||
                    object.value("prerelease").toBool()) {
                    result.error = "无法识别 GitHub 返回的正式版本。";
                } else {
                    result.latestVersion = latest.toString();
                    if (latest > current)
                        result.releasePage =
                            QUrl(QString::fromLatin1(releasePages) + tag);
                }
            }
        }
        emit finished(result);
    });
}

ApplicationHelp::ApplicationHelp(QMenu *menu, QWidget *owner,
                                 const QString &dataDirectory,
                                 const StartupTiming *startupTiming)
    : QObject(owner), owner_(owner), dataDirectory_(dataDirectory),
      startupTiming_(startupTiming),
      checker_(QCoreApplication::applicationVersion(), QUrl(latestReleaseUrl),
               quesail::localStorePath(dataDirectory_), ReleaseChecker::Source::PublicPage) {
    checkAction_ = quesail::ui::addIconAction(
        *menu, quesail::ui::QuickActionIcon::Refresh, "检查更新", this,
        [this] { checkForUpdates(true); });
    checkAction_->setObjectName("menuCheckForUpdates");
    connect(&checker_, &ReleaseChecker::finished, this,
            &ApplicationHelp::showUpdateResult);
    quesail::ui::addIconAction(*menu, quesail::ui::QuickActionIcon::Document,
                               "查看启动日志", this,
                               [this] { showTimingLog(false); })
        ->setObjectName("menuStartupLog");
    quesail::ui::addIconAction(*menu, quesail::ui::QuickActionIcon::Events,
                               "查看运行耗时日志", this,
                               [this] { showTimingLog(true); })
        ->setObjectName("menuOperationLog");
    menu->addSeparator();
    using Icon = quesail::ui::QuickActionIcon;
    auto *about = quesail::ui::addIconAction(*menu, Icon::Help, "关于 Quesail",
                                             this, &ApplicationHelp::showAbout);
    about->setObjectName("menuAboutQuesail");
    about->setMenuRole(QAction::NoRole);
    auto *copy = quesail::ui::addIconAction(
        *menu, Icon::Copy, "复制系统信息", this, [this] {
            copyDesktopInfo(desktopInfo());
            if (auto *status = owner_->findChild<QStatusBar *>())
                status->showMessage("已复制系统信息", 2500);
        });
    copy->setObjectName("menuCopySystemInfo");
    copy->setMenuRole(QAction::NoRole);
}

void ApplicationHelp::showAbout() {
    using Icon = quesail::ui::QuickActionIcon;
    const auto details = desktopInfo();
    quesail::ui::Dialog dialog(owner_);
    dialog.setObjectName("aboutQuesailDialog");
    dialog.setWindowTitle("关于 Quesail");
    dialog.setMinimumWidth(510);
    dialog.resize(556, 352);
    dialog.setStyleSheet(R"(
    QDialog#aboutQuesailDialog { background:#f6f8fc; }
    QWidget#aboutProduct { background:#0b2048; border-radius:10px; }
    QLabel#aboutProductName { color:#f9fbff; font-size:30px; font-weight:700; }
    QLabel#aboutProductSubtitle { color:#bfcee5; font-size:13px; }
    QFrame#aboutSystemDetails { background:white; border:1px solid #d7e0eb; border-radius:8px; }
    QFrame#aboutSystemDivider { background:#e3eaf2; border:0; }
    QLabel[aboutFieldLabel=true], QLabel#aboutCopyStatus { color:#52687e; }
    QLabel[aboutFieldValue=true] { color:#182c48; font-weight:600; font-size:13px; }
    QToolButton#copyAboutSystemInfo { background:white; border-color:#d7e0eb; }
    QToolButton#copyAboutSystemInfo:hover, QToolButton#copyAboutSystemInfo:focus { background:#eaf1fa; border-color:#8bb4d6; }
  )");
    auto *layout = new QVBoxLayout(&dialog);
    layout->setContentsMargins(22, 22, 22, 18);
    layout->setSpacing(16);

    auto *product = new QWidget;
    product->setObjectName("aboutProduct");
    auto *heading = new QHBoxLayout(product);
    heading->setContentsMargins(16, 12, 20, 12);
    heading->setSpacing(14);
    auto *mark = new QLabel;
    mark->setPixmap(QIcon(":/branding/quesail.png").pixmap(76, 76));
    heading->addWidget(mark);
    auto *identity = new QVBoxLayout;
    identity->setSpacing(2);
    auto *name = new QLabel("Quesail");
    name->setObjectName("aboutProductName");
    auto *subtitle = new QLabel("数据库工作台");
    subtitle->setObjectName("aboutProductSubtitle");
    identity->addWidget(name);
    identity->addWidget(subtitle);
    heading->addLayout(identity, 1);
    layout->addWidget(product);

    auto *panel = new QFrame;
    panel->setObjectName("aboutSystemDetails");
    auto *fields = new QGridLayout(panel);
    fields->setContentsMargins(16, 4, 16, 4);
    fields->setHorizontalSpacing(20);
    fields->setVerticalSpacing(0);
    fields->setColumnMinimumWidth(0, 94);
    fields->setColumnStretch(1, 1);
    int row = 0;
    for (const auto &field : details) {
        if (row > 0) {
            auto *divider = new QFrame;
            divider->setObjectName("aboutSystemDivider");
            divider->setFixedHeight(1);
            fields->addWidget(divider, row++, 0, 1, 2);
        }
        auto *label = new QLabel(QString::fromUtf8(field.label));
        label->setProperty("aboutFieldLabel", true);
        label->setMinimumHeight(34);
        auto *value = new QLabel(field.value);
        value->setObjectName(QString::fromLatin1(field.id));
        value->setProperty("aboutFieldValue", true);
        value->setTextFormat(Qt::PlainText);
        value->setTextInteractionFlags(Qt::TextSelectableByMouse);
        value->setWordWrap(true);
        fields->addWidget(label, row, 0);
        fields->addWidget(value, row++, 1);
    }
    layout->addWidget(panel, 1);

    auto *footer = new QHBoxLayout;
    auto *copy = new quesail::ui::Button("复制系统信息", "copyAboutSystemInfo",
                                         Icon::Copy);
    auto *feedback = new QLabel;
    feedback->setObjectName("aboutCopyStatus");
    auto *close = new quesail::ui::PushButton("关闭");
    close->setObjectName("closeAboutQuesail");
    close->setProperty("primary", true);
    close->setDefault(true);
    footer->addWidget(copy);
    footer->addWidget(feedback, 1);
    footer->addWidget(close);
    layout->addLayout(footer);
    connect(copy, &QToolButton::clicked, &dialog, [details, feedback] {
        copyDesktopInfo(details);
        feedback->setText("已复制");
    });
    connect(close, &QPushButton::clicked, &dialog, &QDialog::accept);
    dialog.exec();
}

void ApplicationHelp::checkForUpdates(bool manual) {
    if (updateDialog_) {
        if (manual) {
            updateDialog_->raise();
            updateDialog_->activateWindow();
        }
        return;
    }
    manualCheck_ |= manual;
    checkAction_->setText("正在检查更新");
    checker_.check();
}

void ApplicationHelp::showUpdateResult(const ReleaseCheckResult &result) {
    const bool manual = std::exchange(manualCheck_, false);
    checkAction_->setText("检查更新");
    if (!manual && (result.releasePage.isEmpty() ||
                    result.releasePage == lastOfferedRelease_))
        return;

    const auto current = QCoreApplication::applicationVersion();
    QString title = "检查更新";
    QString message;
    if (!result.error.isEmpty()) {
        title = "暂时无法检查更新";
        message = result.error;
    } else if (result.releasePage.isEmpty()) {
        title = result.latestVersion == current ? "已是最新版本" : "检查更新";
        message = result.latestVersion == current
                      ? QString("当前版本 %1。").arg(current)
                      : QString("当前版本 %1。GitHub 最新正式版本为 %2。")
                            .arg(current, result.latestVersion);
    } else {
        lastOfferedRelease_ = result.releasePage;
        title = "发现新版本";
        message = QString("Quesail %1 已发布。当前版本 %2。")
                      .arg(result.latestVersion, current);
    }

    auto *dialog = new quesail::ui::MessageDialog(
        result.error.isEmpty() ? QMessageBox::Information
                               : QMessageBox::Warning,
        title, message, QMessageBox::Close, owner_);
    updateDialog_ = dialog;
    dialog->setObjectName("updateCheckResult");
    dialog->setAttribute(Qt::WA_DeleteOnClose);
    dialog->setAttribute(Qt::WA_ShowWithoutActivating, !manual);
    dialog->setDefaultButton(QMessageBox::Close);
    if (!result.error.isEmpty() || !result.releasePage.isEmpty()) {
        const auto page = result.releasePage.isEmpty() ? QUrl(releasesPage)
                                                       : result.releasePage;
        auto *release =
            dialog->addButton("查看 GitHub 发布", QMessageBox::ActionRole);
        release->setIcon(quesail::ui::quickActionIcon(
            quesail::ui::QuickActionIcon::Link, false));
        connect(release, &QPushButton::clicked, owner_,
                [page] { QDesktopServices::openUrl(page); });
    }
    dialog->show();
}

void ApplicationHelp::showTimingLog(bool operations) {
    auto &dialog = operations ? operationLogDialog_ : logDialog_;
    if (dialog) {
        dialog->raise();
        dialog->activateWindow();
        return;
    }
    dialog = new TimingLogDialog(
        owner_, operations, dataDirectory_, [this, operations] {
            if (operations)
                return QString::fromUtf8(quesail::operationLogSnapshot().text);
            if (startupTiming_)
                return QString::fromUtf8(startupTiming_->report());
            QFile file(QDir(dataDirectory_).filePath("startup.log"));
            return file.open(QIODevice::ReadOnly)
                       ? QString::fromUtf8(file.read(maxLogBytes))
                       : QString("无法读取启动日志。\n%1")
                             .arg(file.errorString());
        });
    dialog->show();
}
