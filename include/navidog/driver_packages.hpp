#pragma once

#include "database_types.hpp"
#include <QByteArray>
#include <QUrl>

namespace navidog {
enum class DriverPackage { Java, Redis, H2, Dameng, Db2, Kingbase, GaussDb, OpenGauss, Trino, PrestoSql, Access, Ignite2, Hive, Neo4j, Iris, Spanner };
struct DriverDownload {
    QString asset;
    QUrl url;
    QByteArray sha256;
    qint64 maxBytes = 0;
    bool archive = false;
};
enum class JavaRuntimeSource { Managed, System, Custom };
struct JavaRuntimePreference {
    JavaRuntimeSource source = JavaRuntimeSource::Managed;
    QString path;
};

QString driverPackagesDirectory();
QString driverPackageDirectory(DriverPackage);
QString packagePlatform();
QString javaPackageExecutable();
std::optional<JavaRuntimePreference> javaRuntimePreference();
bool saveJavaRuntimePreference(const JavaRuntimePreference&);
QString javaRuntimeExecutable(const std::optional<JavaRuntimePreference>&,
                              const QString& bundledExecutable = {});
QString javaRuntimeVersion(const QString& executable);
QString managedJdbcJar(DatabaseKind);
QString jdbcJarPath(DatabaseKind, const QString& selected);
DriverDownload driverDownload(DriverPackage);
DriverDownload githubDriverAsset(DriverDownload, const QByteArray& releaseJson);
QString redisPackageLibraryName();
bool jdbcBridgeSupported();
bool managedRedisSupported();
}
