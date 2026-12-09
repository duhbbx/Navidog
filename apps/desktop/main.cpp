#include "main_window.hpp"
#include "message_dialog.hpp"
#include "operation_monitor.hpp"
#include "popup_surface.hpp"
#include "quesail/agent_access.hpp"
#include "quesail/agent_desktop.hpp"
#include "quesail/brand_compatibility.hpp"
#include "quesail/local_store.hpp"
#include "startup_timing.hpp"
#include <QApplication>
#include <QCommandLineParser>
#include <QDir>
#include <QIcon>
#include <QJsonDocument>
#include <QLibraryInfo>
#include <QLocalServer>
#include <QLocalSocket>
#include <QLockFile>
#include <QSettings>
#include <QStandardPaths>
#include <QTimer>
#include <QTranslator>

int main(int argc, char **argv) {
    StartupTiming startup;
    QApplication app(argc, argv);
    quesail::ui::MenuPopupStyle menuPopupStyle;
    // installEventFilter 把 &menuPopupStyle 注册到应用对象上，意味着整个应用中所有被发送到 app 的事件，
    // 都会先经过 MenuPopupStyle::eventFilter() 处理一遍。
    // 因为 QApplication 是最顶层的对象，装在这里相当于全局事件过滤器——能捕获应用级别的所有事件（鼠标点击、键盘、焦点变化等）。
    // 这是一个典型的 Qt 全局事件过滤模式，常见于菜单/弹出层管理：
    // 通过监听全局事件（尤其是鼠标按下、点击、焦点切换），来判断用户是否点击了 popup 外部，从而自动关闭弹出菜单；
    // 或者统一拦截/调整某些事件，来应用一致的 popup 样式与行为（例如 macOS 上的阴影、圆角、定位）。
    app.installEventFilter(&menuPopupStyle);
    app.setStyleSheet(QStringLiteral("QMenu { %1 padding:5px; }")
                          .arg(quesail::ui::popupSurfaceStyle()));
    startup.mark("qt_application");
    app.setApplicationName("Quesail");
    app.setOrganizationName("Quesail");
    app.setApplicationDisplayName("Quesail");
    app.setApplicationVersion(QUESAIL_VERSION);

    // 设置应用的icon
    const QIcon applicationIcon(QStringLiteral(":/branding/quesail.png"));
    if (!applicationIcon.isNull())
        app.setWindowIcon(applicationIcon);

// 在 Linux 系统上，告诉窗口系统（尤其是 Wayland）你的应用程序对应的是哪个桌面入口文件（.desktop 文件），
// 从而让任务栏、程序坞等能正确显示应用图标和关联窗口。
// 在 Linux 的 Wayland 显示协议下，应用程序的窗口需要一个 app_id 来让合成器（Compositor，类似 Windows 的桌面窗口管理器）识别它。
// Qt 的 Wayland 后端会直接读取这个属性，去掉 .desktop 后缀后作为 app_id 使用。
// 如果没有正确设置，Wayland 合成器就不知道窗口属于哪个应用，任务栏上可能只会显示一个通用的空白图标。
#ifdef Q_OS_LINUX
    app.setDesktopFileName(QStringLiteral("quesail"));
#endif

    // QTranslator 是 Qt 的翻译加载器。注意它是在栈上创建的，同样要注意生命周期：
    // 它必须在 app.exec() 期间一直存活（通常写在 main() 里就没问题），否则翻译会失效甚至崩溃。
    QTranslator qtChinese;
    // 兼容 Qt5 / Qt6 获取翻译文件目录
    // TranslationsPath 是 Qt 安装目录下存放官方翻译文件（qtbase_zh_CN.qm 等）的路径
#if QT_VERSION >= QT_VERSION_CHECK(6, 0, 0)
    const auto translationPath =
        QLibraryInfo::path(QLibraryInfo::TranslationsPath);
#else
    const auto translationPath =
        QLibraryInfo::location(QLibraryInfo::TranslationsPath);
#endif
    const auto appDirectory = QCoreApplication::applicationDirPath();
    if (qtChinese.load(
            "qtbase_zh_CN",
            QDir(appDirectory).filePath("../Resources/translations")) ||
        qtChinese.load("qtbase_zh_CN",
                       QDir(appDirectory).filePath("translations")) ||
        qtChinese.load("qtbase_zh_CN", translationPath))
        app.installTranslator(&qtChinese);
    startup.mark("translation");


    QCommandLineParser parser;
    parser.setApplicationDescription("Quesail — 跨平台数据库工作台");
    parser.addHelpOption();
    parser.addVersionOption();

    parser.addOption(
        {"verify-app-icon", "Validate the embedded application icon and exit"});
    parser.addOption({"data-dir", "Local workspace directory", "path"});
    parser.addOption({"no-auto-connect",
                      "Restore the workspace without opening database "
                      "connections at startup"});
    parser.addOption(
        {"screenshot", "Run demo, save a screenshot and exit", "path"});
    parser.process(app);
    if (parser.isSet("verify-app-icon"))
        return applicationIcon.isNull() ||
                       applicationIcon.pixmap(32, 32).isNull()
                   ? 2
                   : 0;

    const auto data = parser.isSet("data-dir")
                          ? parser.value("data-dir")
                          : quesail::defaultWorkspaceDirectory();

    QDir().mkpath(data);
    QLockFile workspaceLock(QDir(data).filePath("harbor.lock"));
    workspaceLock.setStaleLockTime(0);
    if (!workspaceLock.tryLock()) {
        quesail::ui::MessageDialog::information(
            nullptr, "Quesail", "此工作区已在运行，请切换到现有窗口。");
        return 1;
    }
    try {
        quesail::migrateLocalWorkspace(data);
    } catch (const std::exception &error) {
        quesail::ui::MessageDialog::warning(nullptr, "工作区迁移失败",
                                            QString::fromUtf8(error.what()));
        return 1;
    }
    if (!parser.isSet("data-dir")) {
        QSettings settings;
        const auto migrated = QStringLiteral("branding/preferences-migrated");
        if (!settings.value(migrated, false).toBool()) {
            const auto previousBrand = quesail::previousProductName();
            QSettings previous(previousBrand, previousBrand);
            for (const auto &key : previous.allKeys())
                if (!settings.contains(key))
                    settings.setValue(key, previous.value(key));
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
    const auto agentEndpoint =
        quesail::agentDesktopServerName(quesail::localStorePath(data));
    if (!agentBridge.listen(agentEndpoint)) {
        QLocalServer::removeServer(agentEndpoint);
        agentBridge.listen(agentEndpoint);
    }
    QObject::connect(&agentBridge, &QLocalServer::newConnection, &window, [&] {
        while (agentBridge.hasPendingConnections()) {
            auto *peer = agentBridge.nextPendingConnection();
            peer->setReadBufferSize(96 * 1024);
            QObject::connect(peer, &QLocalSocket::disconnected, peer,
                             &QObject::deleteLater);
            const auto process = [peer, &window] {
                if (peer->bytesAvailable() >= 96 * 1024) {
                    peer->abort();
                    return;
                }
                if (!peer->canReadLine())
                    return;
                const auto request =
                    QJsonDocument::fromJson(peer->readLine(96 * 1024)).object();
                const auto action = request.value("action").toString();
                const auto result =
                    quesail::agentConnectionToolPermission(action) !=
                            quesail::AgentPermission::Disabled
                        ? window.runAgentConnectionAction(
                              action, request.value("arguments").toObject())
                        : QJsonObject{
                              {"opened", window.openAgentTarget(request)}};
                peer->write(
                    QJsonDocument(result).toJson(QJsonDocument::Compact) +
                    '\n');
                peer->disconnectFromServer();
            };
            QObject::connect(peer, &QLocalSocket::readyRead, peer, process);
            QTimer::singleShot(5000, peer,
                               [peer] { peer->disconnectFromServer(); });
            if (peer->canReadLine())
                process();
        }
    });
    startup.mark("window_ready_to_show");
    // 这是应用 main() 函数末尾的启动编排（startup orchestration）：展示主窗口、埋点启动耗时、触发启动后的后台任务，
    // 并且支持一个无头截图模式（--screenshot）用于自动化测试/文档生成

    // 退出时写启动数据 + 显示窗口
    // aboutToQuit 时兜底写一次 startup.write(data)：保证无论应用怎么退出，启动耗时数据都会落盘。
    QObject::connect(&app, &QCoreApplication::aboutToQuit, &window,
                     [&] { startup.write(data); });
  
    window.show();
    startup.mark("window_show_returned");
    // 窗口显示 1.5 秒后再写一次 startup.write(data)。意义是：此时首帧渲染、初次布局、可能的异步初始化基本都完成了，
    // 记录下的启动耗时数据比 show() 刚返回时更完整（比如首帧上屏时间）。
    // 这里 &window 作为 receiver：窗口若在 1.5 秒内被销毁，定时器自动取消，避免悬空引用。
    QTimer::singleShot(1500, &window, [&] { startup.write(data); });

    // 只有非截图模式才：scheduleUpdateCheck()：安排检查应用更新（网络请求）；
    // 1 秒后启动 OperationMonitor（大概率是监控后台操作/任务进度，比如文件传输、同步等）。
    // 用 parser.isSet("screenshot") 判断：截图模式是自动化场景，不需要联网更新、不需要后台监控，避免干扰截图结果和拖慢退出。
    if (!parser.isSet("screenshot")) {
        window.scheduleUpdateCheck();
        QTimer::singleShot(1000, &operations, &OperationMonitor::start);
    }
    // 无头截图工具模式
    if (parser.isSet("screenshot")) {
        // 读取 --screenshot 的参数值作为保存路径
        const auto path = parser.value("screenshot");

        // 监听 MainWindow::queryFinished 信号（应该是"窗口内容查询/加载完成"的信号，说明界面已经处于可截图状态）；
        QObject::connect(
            &window, &MainWindow::queryFinished, &app, [&window, &app, path] {

                // 收到信号后再等 250ms（留给布局、动画、异步绘制收尾）
                QTimer::singleShot(250, &app, [&window, &app, path] {
                    const bool ok = window.grab().save(path);
                    app.exit(ok ? 0 : 2);
                });
            });
        // 30 秒兜底超时：如果 queryFinished 迟迟不来（界面卡住/加载失败），30 秒后 app.exit(3) 强制退出，退出码 3 表示超时
        QTimer::singleShot(30000, &app, [&app] { app.exit(3); });
    }

    // 如果命令行/配置开启了 autoConnectOnStartup，并且本次启动没有恢复上次会话（即不是从"恢复会话"路径进来的），
    // 就 100ms 后调用 runCurrent()——大概率是"自动连接当前选中的条目/执行当前操作"。
    // restoredSession() 这个判断很重要：如果用户上次退出时还有会话要恢复，就不该再自动连接新的，避免冲突。
    if (autoConnectOnStartup && !window.restoredSession()) {
        QTimer::singleShot(100, &window, &MainWindow::runCurrent);
    }

    return app.exec();
}
