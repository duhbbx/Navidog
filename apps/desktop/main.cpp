#include "main_window.hpp"
#include "operation_monitor.hpp"
#include "startup_timing.hpp"
#include "quesail/brand_compatibility.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/agent_desktop.hpp"
#include <QLocalServer>
#include <QLocalSocket>
#include <QJsonDocument>
#include "quesail/local_store.hpp"
#include <QSettings>
#include <QApplication>
#include <QCommandLineParser>
#include <QStandardPaths>
#include <QTimer>
#include <QDir>
#include <QIcon>
#include <QLockFile>
#include "message_dialog.hpp"
#include "popup_surface.hpp"
#include <QTranslator>
#include <QLibraryInfo>

int main(int argc, char** argv) {
    StartupTiming startup;
    QApplication app(argc, argv);
    quesail::ui::MenuPopupStyle menuPopupStyle;
    app.installEventFilter(&menuPopupStyle);
    app.setStyleSheet(QStringLiteral("QMenu { %1 padding:5px; }")
                          .arg(quesail::ui::popupSurfaceStyle()));
    startup.mark("qt_application");
    app.setApplicationName("Quesail");
    app.setOrganizationName("Quesail");
    app.setApplicationDisplayName("Quesail");
    app.setApplicationVersion(QUESAIL_VERSION);
    const QIcon applicationIcon(QStringLiteral(":/branding/quesail.png"));
    if (!applicationIcon.isNull()) app.setWindowIcon(applicationIcon);
#ifdef Q_OS_LINUX
    app.setDesktopFileName(QStringLiteral("quesail"));
#endif

    QTranslator qtChinese;
#if QT_VERSION >= QT_VERSION_CHECK(6,0,0)
    const auto translationPath=QLibraryInfo::path(QLibraryInfo::TranslationsPath);
#else
    const auto translationPath=QLibraryInfo::location(QLibraryInfo::TranslationsPath);
#endif
    const auto appDirectory=QCoreApplication::applicationDirPath();
    if (qtChinese.load("qtbase_zh_CN",QDir(appDirectory).filePath("../Resources/translations")) ||
        qtChinese.load("qtbase_zh_CN",QDir(appDirectory).filePath("translations")) ||
        qtChinese.load("qtbase_zh_CN",translationPath))
        app.installTranslator(&qtChinese);
    startup.mark("translation");

    QCommandLineParser parser;
    parser.setApplicationDescription("Quesail — 跨平台数据库工作台");
    parser.addHelpOption();
    parser.addVersionOption();

    parser.addOption({"verify-app-icon", "Validate the embedded application icon and exit"});
    parser.addOption({"data-dir", "Local workspace directory", "path"});
    parser.addOption({"no-auto-connect", "Restore the workspace without opening database connections at startup"});
    parser.addOption({"screenshot", "Run demo, save a screenshot and exit", "path"});
    parser.process(app);
    if (parser.isSet("verify-app-icon"))
        return applicationIcon.isNull() || applicationIcon.pixmap(32,32).isNull() ? 2 : 0;

    const auto data = parser.isSet("data-dir") ? parser.value("data-dir") :
        quesail::defaultWorkspaceDirectory();

    QDir().mkpath(data);
    QLockFile workspaceLock(QDir(data).filePath("harbor.lock"));
    workspaceLock.setStaleLockTime(0);
    if (!workspaceLock.tryLock()) {
        quesail::ui::MessageDialog::information(nullptr,"Quesail","此工作区已在运行，请切换到现有窗口。");
        return 1;
    }
    try {
        quesail::migrateLocalWorkspace(data);
    } catch (const std::exception& error) {
        quesail::ui::MessageDialog::warning(nullptr, "工作区迁移失败", QString::fromUtf8(error.what()));
        return 1;
    }
    if (!parser.isSet("data-dir")) {
        QSettings settings;
        const auto migrated = QStringLiteral("branding/preferences-migrated");
        if (!settings.value(migrated, false).toBool()) {
            const auto previousBrand = quesail::previousProductName();
            QSettings previous(previousBrand, previousBrand);
            for (const auto& key : previous.allKeys())
                if (!settings.contains(key)) settings.setValue(key, previous.value(key));
            settings.setValue(migrated, true);
            settings.sync();
        }
    }
    startup.mark("workspace_path_and_lock");

    const bool autoConnectOnStartup = !parser.isSet("no-auto-connect");
    OperationMonitor operations(data);
    MainWindow window(data, nullptr, &startup, autoConnectOnStartup);
    QLocalServer agentBridge;
    agentBridge.setSocketOptions(QLocalServer::UserAccessOption);
    const auto agentEndpoint = quesail::agentDesktopServerName(quesail::localStorePath(data));
    if (!agentBridge.listen(agentEndpoint)) {
        QLocalServer::removeServer(agentEndpoint);
        agentBridge.listen(agentEndpoint);
    }
    QObject::connect(&agentBridge, &QLocalServer::newConnection, &window, [&] {
        while (agentBridge.hasPendingConnections()) {
            auto *peer = agentBridge.nextPendingConnection();
            peer->setReadBufferSize(96 * 1024);
            QObject::connect(peer, &QLocalSocket::disconnected, peer, &QObject::deleteLater);
            const auto process = [peer, &window] {
                if (peer->bytesAvailable() >= 96 * 1024) {
                    peer->abort();
                    return;
                }
                if (!peer->canReadLine())
                    return;
                const auto request = QJsonDocument::fromJson(peer->readLine(96 * 1024)).object();
                const auto action = request.value("action").toString();
                const auto result = quesail::agentConnectionToolPermission(action) != quesail::AgentPermission::Disabled
                    ? window.runAgentConnectionAction(action, request.value("arguments").toObject())
                    : QJsonObject{{"opened", window.openAgentTarget(request)}};
                peer->write(QJsonDocument(result).toJson(QJsonDocument::Compact) + '\n');
                peer->disconnectFromServer();
            };
            QObject::connect(peer, &QLocalSocket::readyRead, peer, process);
            QTimer::singleShot(5000, peer, [peer] { peer->disconnectFromServer(); });
            if (peer->canReadLine())
                process();
        }
    });
    startup.mark("window_ready_to_show");
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &window, [&] { startup.write(data); });
    window.show();
    startup.mark("window_show_returned");
    QTimer::singleShot(1500, &window, [&] { startup.write(data); });
    if (!parser.isSet("screenshot")) {
        window.scheduleUpdateCheck();
        QTimer::singleShot(1000, &operations, &OperationMonitor::start);
    }
    if (parser.isSet("screenshot")) {
        const auto path = parser.value("screenshot");
        QObject::connect(&window, &MainWindow::queryFinished, &app, [&window, &app, path] {
            QTimer::singleShot(250, &app, [&window, &app, path] { const bool ok = window.grab().save(path); app.exit(ok ? 0 : 2); });
        });
        QTimer::singleShot(30000, &app, [&app] {
            app.exit(3);
        });
    }
    if (autoConnectOnStartup && !window.restoredSession()) {
        QTimer::singleShot(100, &window, &MainWindow::runCurrent);
    }

    return app.exec();
}
