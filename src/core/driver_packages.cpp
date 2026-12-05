#include "navidog/driver_packages.hpp"
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSettings>
#include <QSet>
#include <QStandardPaths>
#include <QSysInfo>
#include <QVersionNumber>
#include <stdexcept>

namespace navidog {
namespace {
constexpr auto releaseRepository = "https://github.com/duhbbx/Navidog/releases/download/";
constexpr auto maven = "https://repo.maven.apache.org/maven2/";
constexpr qint64 mib = 1024 * 1024;
constexpr auto javaPreferenceKey = "jdbc/javaRuntime";
#ifdef Q_OS_WIN
constexpr auto javaBinary = "bin/java.exe";
#else
constexpr auto javaBinary = "bin/java";
#endif

QString absoluteExecutable(const QString& path) {
    const QFileInfo executable(path);
    return executable.isAbsolute() && executable.isFile() && executable.isExecutable()
        ? executable.absoluteFilePath() : QString{};
}

QString supportedJava(const QString& path) {
    if (path.isEmpty()) return {};
    const QFileInfo info(path);
    const auto executable = absoluteExecutable(info.isDir()
        ? QDir(path).filePath(javaBinary) : path);
    const auto version = QVersionNumber::fromString(javaRuntimeVersion(executable));
    return !version.isNull() && version.majorVersion() >= 17 ? executable : QString{};
}

QString systemJava() {
    if (const auto java = supportedJava(qEnvironmentVariable("JAVA_HOME")); !java.isEmpty())
        return java;
    if (const auto java = supportedJava(QStandardPaths::findExecutable("java")); !java.isEmpty())
        return java;
#ifdef Q_OS_MACOS
    QString selected;
    QVersionNumber best;
    for (const auto& directory : {QDir::homePath() + "/Library/Java/JavaVirtualMachines",
                                  QString("/Library/Java/JavaVirtualMachines")}) {
        const QDir root(directory);
        for (const auto& bundle : root.entryList({"*.jdk", "*.jre"}, QDir::Dirs)) {
            const auto java = supportedJava(root.filePath(bundle + "/Contents/Home"));
            const auto version = QVersionNumber::fromString(javaRuntimeVersion(java));
            if (!java.isEmpty() && version > best) {
                selected = java;
                best = version;
            }
        }
    }
    return selected;
#else
    return {};
#endif
}

QString packageKey(DriverPackage package) {
    switch (package) {
    case DriverPackage::Java: return "java";
    case DriverPackage::Redis: return "redis";
    case DriverPackage::H2: return "h2";
    case DriverPackage::Dameng: return "dameng";
    case DriverPackage::Db2: return "db2";
    case DriverPackage::Kingbase: return "kingbase";
    case DriverPackage::GaussDb: return "gaussdb";
    case DriverPackage::OpenGauss: return "opengauss";
    case DriverPackage::Trino: return "trino";
    case DriverPackage::PrestoSql: return "prestosql";
    case DriverPackage::Access: return "access";
    case DriverPackage::Ignite2: return "ignite2";
    case DriverPackage::Hive: return "hive";
    case DriverPackage::Neo4j: return "neo4j";
    case DriverPackage::Iris: return "iris";
    case DriverPackage::Spanner: return "spanner";
    }
    return {};
}
}

QString packagePlatform() {
    auto arch = QSysInfo::buildCpuArchitecture();
#if defined(Q_OS_MACOS)
    // A Universal executable must use the architecture of the active slice.
# if defined(__aarch64__) || defined(__arm64__)
    arch = "arm64";
# elif defined(__x86_64__)
    arch = "x86_64";
# endif
    const QString os = "macos";
#elif defined(Q_OS_WIN)
    const QString os = "windows";
#elif defined(Q_OS_LINUX) && !defined(Q_OS_ANDROID)
    const QString os = "linux";
#else
    const QString os;
    return {};
#endif
    if (arch == "aarch64") arch = "arm64";
    if (arch != "arm64" && arch != "x86_64") return {};
#if defined(Q_OS_WIN) || defined(Q_OS_LINUX)
    if (arch != "x86_64") return {}; // Hosted release builds currently produce x64 packages.
#endif
    return os + '-' + arch;
}

QString driverPackagesDirectory() {
    const auto data = QStandardPaths::writableLocation(QStandardPaths::AppLocalDataLocation);
    return data.isEmpty() ? QString{} : QDir(data).filePath("components");
}

QString driverPackageDirectory(DriverPackage package) {
    const auto root = driverPackagesDirectory();
    if (root.isEmpty()) return {};
    QString key = packageKey(package);
    // Java's module set now includes the compiler, RMI and extended sockets.
    // An older managed image must not shadow the expanded runtime.
    if (package == DriverPackage::Java)
        key += '/' + packagePlatform() + "/0.57.13";
    if (package == DriverPackage::Redis)
        key += '/' + packagePlatform() + "/0.54.23";
    return QDir(root).filePath(key);
}

QString javaPackageExecutable() {
    return QDir(driverPackageDirectory(DriverPackage::Java)).filePath(javaBinary);
}

QString javaRuntimeVersion(const QString& executable) {
    const auto path = QFileInfo(executable).canonicalFilePath();
    if (path.isEmpty()) return {};
    QFile release(QDir(QFileInfo(path).absolutePath()).filePath("../release"));
    if (!release.open(QIODevice::ReadOnly) || release.size() > 65536) return {};
    for (const auto& property : release.readAll().split('\n')) {
        const auto line = property.trimmed();
        if (line.startsWith("JAVA_VERSION=\"") && line.endsWith('"'))
            return QString::fromLatin1(line.mid(14, line.size() - 15));
    }
    return {};
}

JavaLaunchSettings javaLaunchSettings() {
    const auto values = QSettings().value("jdbc/javaLaunch").toMap();
    JavaLaunchSettings out;
    out.initialHeapMiB = values.value("initialHeapMiB", 0).toInt();
    out.maximumHeapMiB = values.value("maximumHeapMiB", 384).toInt();
    out.vmOptions = values.value("vmOptions").toStringList();
    const auto environment = values.value("environment").toMap();
    for (auto it = environment.cbegin(); it != environment.cend(); ++it)
        out.environment.insert(it.key(), it.value().toString());
    out.removedEnvironment = values.value("removedEnvironment").toStringList();
    return out;
}

QString javaLaunchSettingsError(const JavaLaunchSettings& settings) {
    if (settings.maximumHeapMiB < 16 || settings.maximumHeapMiB > 1048576)
        return "最大堆内存应在 16 至 1048576 MiB 之间。";
    if (settings.initialHeapMiB < 0 || settings.initialHeapMiB > settings.maximumHeapMiB)
        return "初始堆内存不能超过最大堆内存；设为 0 表示自动。";
    if (settings.vmOptions.size() > 128)
        return "额外 JVM 参数不能超过 128 项。";
    qsizetype total = 0;
    const QStringList reserved{"-cp", "-classpath", "--class-path", "-jar", "-m", "--module",
                               "--", "-version", "--version", "-help", "--help", "-h", "-?", "-X"};
    for (const auto& option : settings.vmOptions) {
        total += option.size();
        if (!option.startsWith('-') || option.contains(QChar::Null) ||
            option.contains('\n') || option.contains('\r') || total > 32768)
            return "JVM 参数请逐行填写，每行一个以 - 开头的参数，总长度不能超过 32768 个字符。";
        if (option.startsWith("-Xms", Qt::CaseInsensitive) || option.startsWith("-Xmx", Qt::CaseInsensitive))
            return "请使用上方的初始堆和最大堆设置内存，不要重复填写 -Xms / -Xmx。";
        for (const auto& name : reserved)
            if (option == name || option.startsWith(name + '=') || option.startsWith(name + ' '))
                return "JVM 参数不能替换 Navidog 的 Java 入口或类路径，也不能使用帮助 / 版本退出参数。";
        if (option.startsWith("-Djava.class.path="))
            return "JVM 参数不能替换 Navidog 的 Java 类路径。";
    }
    if (settings.environment.size() + settings.removedEnvironment.size() > 128)
        return "环境变量配置不能超过 128 项。";
    static const QRegularExpression name("^[A-Za-z_][A-Za-z0-9_]*$");
    QSet<QString> seen;
    const auto validName = [&](QString key) {
        if (!name.match(key).hasMatch()) return false;
#ifdef Q_OS_WIN
        key = key.toUpper();
#endif
        if (seen.contains(key)) return false;
        seen.insert(key);
        return true;
    };
    total = 0;
    for (auto it = settings.environment.cbegin(); it != settings.environment.cend(); ++it) {
        if (!validName(it.key())) return "环境变量名无效或重复，请使用字母、数字和下划线，且不要以数字开头。";
        total += it.key().size() + it.value().size();
        if (it.value().contains(QChar::Null) || total > 32768)
            return "环境变量不能包含空字符，总长度不能超过 32768 个字符。";
    }
    for (const auto& key : settings.removedEnvironment)
        if (!validName(key)) return "移除的环境变量名无效、重复或与覆盖项冲突。";
    return {};
}

bool saveJavaLaunchSettings(const JavaLaunchSettings& value) {
    if (!javaLaunchSettingsError(value).isEmpty()) return false;
    QVariantMap environment;
    for (auto it = value.environment.cbegin(); it != value.environment.cend(); ++it)
        environment.insert(it.key(), it.value());
    QSettings settings;
    settings.setValue("jdbc/javaLaunch", QVariantMap{
        {"initialHeapMiB", value.initialHeapMiB}, {"maximumHeapMiB", value.maximumHeapMiB},
        {"vmOptions", value.vmOptions}, {"environment", environment},
        {"removedEnvironment", value.removedEnvironment}});
    settings.sync();
    return settings.status() == QSettings::NoError;
}

QStringList javaLaunchVmOptions(const JavaLaunchSettings& settings) {
    const auto error = javaLaunchSettingsError(settings);
    if (!error.isEmpty()) throw std::runtime_error(error.toStdString());
    QStringList options;
    if (settings.initialHeapMiB)
        options << QString("-Xms%1m").arg(settings.initialHeapMiB);
    options << QString("-Xmx%1m").arg(settings.maximumHeapMiB) << "-Djava.awt.headless=true";
    return options + settings.vmOptions;
}

QProcessEnvironment javaLaunchEnvironment(const JavaLaunchSettings& settings,
                                         QProcessEnvironment environment) {
    const auto error = javaLaunchSettingsError(settings);
    if (!error.isEmpty()) throw std::runtime_error(error.toStdString());
    for (auto it = settings.environment.cbegin(); it != settings.environment.cend(); ++it)
        environment.insert(it.key(), it.value());
    for (const auto& key : settings.removedEnvironment) environment.remove(key);
    return environment;
}

std::optional<JavaRuntimePreference> javaRuntimePreference() {
    const auto setting = QSettings().value(javaPreferenceKey).toMap();
    const auto source = setting.value("source").toString();
    if (source == "managed") return JavaRuntimePreference{};
    if (source == "system") return JavaRuntimePreference{JavaRuntimeSource::System, {}};
    if (source == "custom")
        return JavaRuntimePreference{JavaRuntimeSource::Custom, setting.value("path").toString()};
    return {};
}

bool saveJavaRuntimePreference(const JavaRuntimePreference& preference) {
    QString source;
    switch (preference.source) {
    case JavaRuntimeSource::Managed: source = "managed"; break;
    case JavaRuntimeSource::System: source = "system"; break;
    case JavaRuntimeSource::Custom:
        if (supportedJava(preference.path).isEmpty()) return false;
        source = "custom";
        break;
    }
    QSettings settings;
    settings.setValue(javaPreferenceKey, QVariantMap{
        {"source", source},
        {"path", preference.source == JavaRuntimeSource::Custom ? preference.path : QString{}}
    });
    settings.sync();
    return settings.status() == QSettings::NoError;
}

QString javaRuntimeExecutable(const std::optional<JavaRuntimePreference>& preference,
                              const QString& bundledExecutable) {
    if (preference) {
        if (preference->source == JavaRuntimeSource::System) return systemJava();
        if (preference->source == JavaRuntimeSource::Custom) return supportedJava(preference->path);
    }
    if (const auto managed = absoluteExecutable(javaPackageExecutable()); !managed.isEmpty())
        return managed;
    if (!preference)
        if (const auto external = absoluteExecutable(qEnvironmentVariable("NAVIDOG_JAVA")); !external.isEmpty())
            return external;
    return absoluteExecutable(bundledExecutable);
}

QString redisPackageLibraryName() {
#ifdef Q_OS_WIN
    return "navidog-hiredis.dll";
#elif defined(Q_OS_MACOS)
    return "libnavidog-hiredis.dylib";
#else
    return "libnavidog-hiredis.so";
#endif
}

QString managedJdbcJar(DatabaseKind kind) {
    DriverPackage package;
    switch (kind) {
    case DatabaseKind::H2: package = DriverPackage::H2; break;
    case DatabaseKind::Dameng: package = DriverPackage::Dameng; break;
    case DatabaseKind::Db2: package = DriverPackage::Db2; break;
    case DatabaseKind::Kingbase: package = DriverPackage::Kingbase; break;
    case DatabaseKind::GaussDb: package = DriverPackage::GaussDb; break;
    case DatabaseKind::OpenGauss: package = DriverPackage::OpenGauss; break;
    case DatabaseKind::Trino: package = DriverPackage::Trino; break;
    case DatabaseKind::PrestoSql: package = DriverPackage::PrestoSql; break;
    case DatabaseKind::Access: package = DriverPackage::Access; break;
    case DatabaseKind::Ignite2: package = DriverPackage::Ignite2; break;
    case DatabaseKind::Spanner:
    case DatabaseKind::SpannerPostgres: package = DriverPackage::Spanner; break;
    case DatabaseKind::Iris: package = DriverPackage::Iris; break;
    case DatabaseKind::Neo4j: package = DriverPackage::Neo4j; break;
    case DatabaseKind::Hive:
    case DatabaseKind::SparkSql: package = DriverPackage::Hive; break;
    default: return {};
    }
    const auto jar = QFileInfo(QDir(driverPackageDirectory(package)).filePath(driverDownload(package).asset));
    return jar.isFile() && jar.isReadable() ? jar.absoluteFilePath() : QString{};
}

QString jdbcJarPath(DatabaseKind kind, const QString& selected) {
    if (!selected.isEmpty()) return selected;
    const auto managed = managedJdbcJar(kind);
    if (!managed.isEmpty() || kind != DatabaseKind::Trino) return managed;
    const QFileInfo previous(QDir(driverPackageDirectory(DriverPackage::Trino)).filePath("trino-jdbc-480.jar"));
    return previous.isFile() && previous.isReadable() ? previous.absoluteFilePath() : QString{};
}

DriverDownload driverDownload(DriverPackage package) {
    auto jar = [](const QString& path, const char* digest) -> DriverDownload {
        return {path.section('/', -1), QUrl(maven + path), QByteArray::fromHex(digest), 24 * mib, false};
    };
    switch (package) {
    case DriverPackage::H2:
        return jar("com/h2database/h2/2.3.232/h2-2.3.232.jar",
                   "8dae62d22db8982c3dcb3826edb9c727c5d302063a67eef7d63d82de401f07d3");
    case DriverPackage::Dameng:
        return jar("com/dameng/DmJdbcDriver18/8.1.3.140/DmJdbcDriver18-8.1.3.140.jar",
                   "9af4ff4d6ed15948507f528a18ab9b7196b3600d9169ad7998c19869031a3c6f");
    case DriverPackage::Db2:
        return jar("com/ibm/db2/jcc/12.1.3.0/jcc-12.1.3.0.jar",
                   "6380b30ba7ce3262c775720066dbd2a3abc14dd0212619068e589866894029c7");
    case DriverPackage::Kingbase:
        return jar("cn/com/kingbase/kingbase8/9.0.1/kingbase8-9.0.1.jar",
                   "662ad6f0646cc3fb9b552c9fff93e09bf9eb12e4a9f33f0dec18a624cb48104c");
    case DriverPackage::GaussDb:
        return jar("com/huaweicloud/gaussdb/gaussdbjdbc/506.0.0.b058/gaussdbjdbc-506.0.0.b058.jar",
                   "f7cbac0cb554a408bbe683167f9b25e61fc2b21552098ac12e925a205e342765");
    case DriverPackage::OpenGauss:
        return jar("org/opengauss/opengauss-jdbc/7.0.0-og/opengauss-jdbc-7.0.0-og.jar",
                   "976a3eb98a9ca537a667be672d9bd8f6bc6415fcc6f4a782217a5bd7be30dc4f");
    case DriverPackage::Trino:
        return jar("io/trino/trino-jdbc/484/trino-jdbc-484.jar",
                   "46476af2968e6f3234e8b22d7e29c26e6d7213ce88ab546a29c4c318c921cd34");
    case DriverPackage::Spanner: {
        auto download = jar("com/google/cloud/google-cloud-spanner-jdbc/2.50.0/google-cloud-spanner-jdbc-2.50.0-single-jar-with-dependencies.jar",
                            "2ac13fcfac356f480c8b6b48131446693926c3c4fee20912f28b21654422a245");
        download.maxBytes = 96 * mib;
        return download;
    }
    case DriverPackage::Iris:
        return jar("com/intersystems/intersystems-jdbc/3.11.0/intersystems-jdbc-3.11.0.jar",
                   "08469804eadbfe62f8139b42cd81af814180300f006d5132dd1ab11c8f9d80ce");
    case DriverPackage::Neo4j:
        return jar("org/neo4j/neo4j-jdbc-full-bundle/6.9.1/neo4j-jdbc-full-bundle-6.9.1.jar",
                   "ad2ea00288bd1ec40c65674cb8c44cf3e1e5c2975d997272149f10229be4c511");
    case DriverPackage::Hive: {
        auto download = jar("org/apache/hive/hive-jdbc/4.0.1/hive-jdbc-4.0.1-standalone.jar",
                            "5d74bb0130aae6a8a2fad9cf5ffa1608974a55f1013464334490f7e06311959e");
        download.maxBytes = 64 * mib;
        return download;
    }
    case DriverPackage::Ignite2:
        return jar("org/apache/ignite/ignite-core/2.17.0/ignite-core-2.17.0.jar",
                   "99eb9daa15208b6aaf39adb11403b5f6a6380ace134a5100b9be349bc81901da");
    case DriverPackage::Access:
        return jar("io/github/spannm/ucanaccess/5.2.0/ucanaccess-5.2.0-uber.jar",
                   "3512cd32fa8b5cd96a37f2bedf1e240a79be26104422476b0f1b915a5dfc8b02");
    case DriverPackage::PrestoSql:
        return jar("io/prestosql/presto-jdbc/350/presto-jdbc-350.jar",
                   "664a23e517c120c1d5a9bb88b215612b117415b9f1649bc22c48298eaf3f979b");
    case DriverPackage::Java:
    case DriverPackage::Redis: {
        const auto platform = packagePlatform();
        if (platform.isEmpty()) return {};
        const auto prefix = package == DriverPackage::Java ? "JRE" : "Driver-Redis";
        return {QString("Navidog-%1-%2-%3.tar.gz").arg(NAVIDOG_VERSION, prefix, platform), {},
                {}, package == DriverPackage::Java ? 180 * mib : 8 * mib, true};
    }
    }
    return {};
}

DriverDownload githubDriverAsset(DriverDownload download, const QByteArray& releaseJson) {
    const auto release = QJsonDocument::fromJson(releaseJson).object();
    const auto tag = QStringLiteral("v" NAVIDOG_VERSION);
    if (release["tag_name"].toString() != tag || release["draft"].toBool()) return {};
    const auto expectedUrl = QUrl(releaseRepository + tag + '/' + download.asset);
    static const QRegularExpression hashPattern("^sha256:[0-9a-f]{64}$");
    for (const auto& value : release["assets"].toArray()) {
        const auto entry = value.toObject();
        if (entry["name"].toString() != download.asset) continue;
        const auto digest = entry["digest"].toString();
        const auto size = entry["size"].toDouble();
        if (!hashPattern.match(digest).hasMatch() || size <= 0 || size > download.maxBytes ||
            entry["state"].toString() != "uploaded" ||
            QUrl(entry["browser_download_url"].toString()) != expectedUrl) return {};
        download.url = expectedUrl;
        download.maxBytes = qint64(size);
        download.sha256 = QByteArray::fromHex(digest.mid(7).toLatin1());
        return download;
    }
    return {};
}

bool jdbcBridgeSupported() {
#ifdef NAVIDOG_HAS_JDBC
    return true;
#else
    return false;
#endif
}
bool managedRedisSupported() {
#ifdef NAVIDOG_MANAGED_REDIS
    return true;
#else
    return false;
#endif
}
}
