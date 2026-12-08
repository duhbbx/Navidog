#pragma once

#include <QObject>
#include <QPointer>
#include <QString>
#include <QThreadPool>
#include <QUrl>

class QAction;
class QDialog;
class QMenu;
class QNetworkAccessManager;
class QNetworkReply;
class QWidget;
class StartupTiming;

struct ReleaseCheckResult {
    QString latestVersion;
    QUrl releasePage;
    QString error;
};

class ReleaseChecker final : public QObject {
    Q_OBJECT

  public:
    enum class Source { Api, PublicPage };
    ReleaseChecker(QString currentVersion, QUrl endpoint, QString cooldownStore = {},
                   Source source = Source::Api, QObject *parent = nullptr);
    ~ReleaseChecker() override;
    void check();

  signals:
    void finished(const ReleaseCheckResult &result);

  private:
    QString currentVersion_;
    QUrl endpoint_;
    QString cooldownStore_;
    Source source_;
    qint64 retryAt_ = 0;
    bool loadedCooldown_ = false;
    bool readingCooldown_ = false;
    QThreadPool storage_;
    QNetworkAccessManager *network_ = nullptr;
    QNetworkReply *reply_ = nullptr;
};

class ApplicationHelp final : public QObject {
  public:
    ApplicationHelp(QMenu *menu, QWidget *owner, const QString &dataDirectory,
                    const StartupTiming *startupTiming);
    void checkForUpdates(bool manual);

  private:
    void showAbout();
    void showTimingLog(bool operations);
    void showUpdateResult(const ReleaseCheckResult &result);

    QWidget *owner_;
    QString dataDirectory_;
    const StartupTiming *startupTiming_;
    ReleaseChecker checker_;
    QAction *checkAction_;
    QPointer<QDialog> logDialog_, operationLogDialog_, updateDialog_;
    bool manualCheck_ = false;
    QUrl lastOfferedRelease_;
};
