#include "navidog/firebird_schema_export.hpp"
#include "navidog/ssh_tunnel.hpp"

#include <QCoreApplication>
#include <QDir>
#include <QFileInfo>
#include <QProcess>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QTemporaryFile>

namespace navidog {
namespace {
constexpr qint64 maxScriptBytes = 64 * 1024 * 1024;

struct Client {
    QString executable, root;
};

Client firebirdClient() {
    const QDir application(QCoreApplication::applicationDirPath());
    for (const auto& directory : {application.filePath("../Frameworks/firebird"), application.filePath("firebird")}) {
        const QDir root(directory);
        const auto executable = root.absoluteFilePath("bin/isql");
        if (QFileInfo(executable).isExecutable() && QFileInfo::exists(root.filePath("firebird.msg")))
            return {executable, root.absolutePath()};
    }
#ifdef Q_OS_MACOS
    const QDir installed("/Library/Frameworks/Firebird.framework/Resources");
    const auto executable = installed.filePath("bin/isql");
    if (QFileInfo(executable).isExecutable()) return {executable, installed.absolutePath()};
#else
    const auto executable = QStandardPaths::findExecutable("isql-fb");
    if (!executable.isEmpty()) return {executable, {}};
#endif
    return {};
}

[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString targetAddress(const ConnectionProfile& profile, const QString& database, int tunnelPort) {
    auto host = tunnelPort ? QString("127.0.0.1") : profile.host;
    if (host.contains(':') && !host.startsWith('[')) host = '[' + host + ']';
    if (host.isEmpty() || host.contains('/') || host.contains('@') || host.contains(QChar(0)) ||
        database.isEmpty() || database.contains(QChar(0)) || database.contains('\n') || database.contains('\r'))
        fail("请选择有效的 Firebird 服务和数据库。");
    return "inet://" + host + ':' + QString::number(tunnelPort ? tunnelPort : profile.port) + '/' + database;
}

QByteArray extractSql(const Client& client, const ConnectionProfile& profile, const QString& address,
                      const TaskContext& task) {
    QProcess child;
    auto environment = QProcessEnvironment::systemEnvironment();
    environment.remove("ISC_PATH");
    environment.insert("ISC_USER", profile.user);
    environment.insert("ISC_PASSWORD", profile.password);
    if (!client.root.isEmpty()) {
        environment.insert("FIREBIRD", client.root);
        environment.insert("FIREBIRD_MSG", client.root);
    }
    child.setProcessEnvironment(environment);
    child.setStandardInputFile(QProcess::nullDevice());
    child.start(client.executable, {"-b", "-x", "-nod", "-ch", "UTF8", address}, QIODevice::ReadOnly);
    if (!child.waitForStarted(5000)) fail("未能启动 Firebird isql。");

    QByteArray script, diagnostics;
    const auto collect = [&] {
        while (child.bytesAvailable() > 0) {
            const auto chunk = child.read(64 * 1024);
            if (script.size() + chunk.size() > maxScriptBytes) fail("Firebird 结构 SQL 超过 64 MiB。");
            script.append(chunk);
        }
        diagnostics = (diagnostics + child.readAllStandardError()).right(8192);
        if (task.report) task.report({script.size(), 0, TaskUnit::Bytes, "正在读取 Firebird 对象结构"});
    };
    try {
        while (child.state() != QProcess::NotRunning) {
            if (task.cancel->load()) fail("操作已停止。");
            child.waitForReadyRead(100);
            collect();
        }
        collect();
    } catch (const std::exception&) {
        child.kill();
        child.waitForFinished(3000);
        throw;
    }
    if (task.cancel->load()) fail("操作已停止。");
    if (child.exitStatus() != QProcess::NormalExit || child.exitCode() != 0) {
        auto message = QString::fromUtf8(diagnostics).trimmed();
        if (!profile.password.isEmpty()) message.replace(profile.password, "[已隐藏]");
        fail(message.isEmpty() ? "Firebird isql 未能导出数据库目录。" : message);
    }
    return script;
}
}

QString exportFirebirdSchemaSql(const ConnectionProfile& profile, const CatalogNode& scope, const QString& destination,
                                const TaskContext& task) {
    try {
        if (profile.driver != DatabaseKind::Firebird || profile.http.enabled || scope.kind != "database")
            fail("请选择 Firebird 数据库。");
        if (destination.isEmpty() || QFileInfo::exists(destination)) fail("请选择尚不存在的 SQL 文件。");
        if (task.cancel->load()) fail("操作已停止。");
        const auto client = firebirdClient();
        if (client.executable.isEmpty()) fail("找不到 Firebird 官方 isql 工具。");
        const auto database = scope.database.isEmpty() ? profile.database : scope.database;
        const auto tunnel = profile.ssh.enabled ? openSshTunnel(profile) : nullptr;
        const auto address = targetAddress(profile, database, tunnel ? tunnel->port() : 0);
        const auto bytes = extractSql(client, profile, address, task);
        if (bytes.isEmpty() || bytes.contains('\0')) fail("Firebird isql 未返回有效的 SQL 文本。");
        auto script = QString::fromUtf8(bytes);
        static const QRegularExpression createDatabase(
            R"(\A\s*(SET SQL DIALECT [123];)[\s\r\n]*/\*\s*CREATE DATABASE[^*]*\*/)",
            QRegularExpression::CaseInsensitiveOption);
        const auto header = createDatabase.match(script);
        if (!header.hasMatch()) fail("未能确认 Firebird isql 返回的转储格式。");
        script.replace(header.capturedStart(), header.capturedLength(), header.captured(1));
        if (!profile.password.isEmpty() && script.contains(profile.password))
            fail("SQL 转储包含与连接密码相同的文字，文件未保存。");
        QTemporaryFile staging(QFileInfo(destination).absolutePath() + "/.navidog-schema-XXXXXX");
        if (!staging.open()) fail(staging.errorString());
        staging.setPermissions(QFileDevice::ReadOwner | QFileDevice::WriteOwner);
        const auto output = ("-- Navidog Firebird 结构导出\n"
            "-- 请使用 Firebird isql 在准备好的目标数据库中执行。行数据需单独迁移。\n\n" + script).toUtf8();
        if (staging.write(output) != output.size() || !staging.flush()) fail(staging.errorString());
        staging.close();
        if (task.cancel->load()) fail("操作已停止。");
        if (!staging.rename(destination)) fail(staging.errorString());
        staging.setAutoRemove(false);
        return {};
    } catch (const std::exception& error) {
        return QString::fromUtf8(error.what());
    }
}
}
