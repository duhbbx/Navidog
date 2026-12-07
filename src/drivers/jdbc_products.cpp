#include "navidog/driver_packages.hpp"
#include "navidog/database_sql.hpp"
#include "navidog/catalog.hpp"
#include "navidog/manual_jdbc_profiles.hpp"
#include "jdbc_bridge.hpp"
#include <QFileInfo>
#include <QHostAddress>
#include <QRegularExpression>
#include <QUrl>

namespace navidog {
namespace {
struct VendorDriver {
    DatabaseKind kind;
    const char* name;
    const char* protocol;
};
constexpr VendorDriver vendors[] = {
    {DatabaseKind::Spanner, "com.google.cloud.spanner.jdbc.JdbcDriver", "cloudspanner"},
    {DatabaseKind::SpannerPostgres, "com.google.cloud.spanner.jdbc.JdbcDriver", "cloudspanner"},
    {DatabaseKind::Iris, "com.intersystems.jdbc.IRISDriver", "IRIS"},
    {DatabaseKind::Cache, "com.intersys.jdbc.CacheDriver", "Cache"},
    {DatabaseKind::Neo4j, "org.neo4j.jdbc.Neo4jDriver", "neo4j"},
    {DatabaseKind::OpenGauss, "org.opengauss.Driver", "opengauss"},
    {DatabaseKind::Hive, "org.apache.hive.jdbc.HiveDriver", "hive2"},
    {DatabaseKind::SparkSql, "org.apache.hive.jdbc.HiveDriver", "hive2"},
    {DatabaseKind::Ignite2, "org.apache.ignite.IgniteJdbcThinDriver", "ignite:thin"},
    {DatabaseKind::Access, "net.ucanaccess.jdbc.UcanaccessDriver", "ucanaccess"},
    {DatabaseKind::H2, "org.h2.Driver", "h2:tcp"},
    {DatabaseKind::Kingbase, "com.kingbase8.Driver", "kingbase8"},
    {DatabaseKind::UxDb, "com.uxsino.uxdb.Driver", "uxdb"},
    {DatabaseKind::GaussDb, "com.huawei.gaussdb.jdbc.Driver", "gaussdb"},
    {DatabaseKind::Trino, "io.trino.jdbc.TrinoDriver", "trino"},
    {DatabaseKind::PrestoSql, "io.prestosql.jdbc.PrestoDriver", "presto"},
    {DatabaseKind::Db2, "com.ibm.db2.jcc.DB2Driver", "db2"},
};

QString serverEndpoint(const ConnectionProfile& p) {
    auto host = p.transportHost.isEmpty() ? p.host : p.transportHost;
    if (host.startsWith('[') && host.endsWith(']'))
        host = host.mid(1, host.size() - 2);
    if (QHostAddress(host).protocol() == QAbstractSocket::IPv6Protocol && !host.contains('%'))
        host = '[' + host + ']';
    else if (!QRegularExpression("^[A-Za-z0-9_.-]+$").match(host).hasMatch())
        throw std::runtime_error("数据库主机名或 IP 地址无效");
    return host + ':' + QString::number(p.transportPort ? p.transportPort : p.port);
}
}

std::unique_ptr<Database> connectJdbcProduct(const ConnectionProfile& p,bool isolatedProcess) {
    if (isManualJdbc(p.driver)) {
        JdbcConnectionSpec spec;
        spec.isolatedProcess = true;
        spec.genericJdbc = isGenericJdbc(p.driver);
        spec.driverJar = QFileInfo(p.jdbcDriverJar).absoluteFilePath();
        spec.driverClass = p.jdbcDriverClass;
        spec.url = p.jdbcConnectionUrl.trimmed();
        spec.properties = {{"user",p.user},{"password",p.password}};
        if (p.driver == DatabaseKind::DatabricksSql && !p.password.isEmpty()) {
            spec.properties["UID"] = p.user.isEmpty() ? QString("token") : p.user;
            spec.properties["PWD"] = p.password;
        }
        if(p.driver==DatabaseKind::Derby && spec.url.startsWith("jdbc:derby://",Qt::CaseInsensitive) && !spec.url.contains("retrieveMessageText=",Qt::CaseInsensitive))
            spec.properties["retrieveMessageText"]="false";
        spec.scriptDialect = connectionScriptDialect(p);
        spec.connectTimeout = p.advanced.connectTimeout;
        spec.readTimeout = p.advanced.readTimeout;
        spec.supportsTransactions = p.driver==DatabaseKind::H2Legacy || p.driver==DatabaseKind::XuguDb || p.driver==DatabaseKind::SunDb || p.driver==DatabaseKind::Oscar || p.driver==DatabaseKind::SapHana || p.driver==DatabaseKind::Redshift || p.driver==DatabaseKind::MogDb ||
            p.driver==DatabaseKind::Informix || p.driver==DatabaseKind::GBase8s || p.driver==DatabaseKind::HsqlDb ||
            p.driver==DatabaseKind::Derby || p.driver==DatabaseKind::Snowflake || p.driver==DatabaseKind::DatabricksSql ||
            p.driver==DatabaseKind::Exasol || p.driver==DatabaseKind::Teradata || p.driver==DatabaseKind::Vertica ||
            p.driver==DatabaseKind::Phoenix;
        if (p.driver==DatabaseKind::GBase8a && !p.database.isEmpty()) {
            const QRegularExpression address(R"(^(jdbc:gbase://[^/?]+)(?:/[^?]*)?(\?.*)?$)",
                QRegularExpression::CaseInsensitiveOption);
            const auto match=address.match(spec.url);
            if (!match.hasMatch() || p.database.contains(QChar::Null) || p.database.size()>128)
                throw std::runtime_error("无法在 GBase 8a JDBC 地址中安全切换数据库。");
            spec.url=match.captured(1)+"/"+QString::fromLatin1(QUrl::toPercentEncoding(p.database))+match.captured(2);
            auto db=connectJdbc(spec);
            const auto actual=db->execute("SELECT DATABASE()",{2,8192,2048},cancellation());
            if (!actual.error.isEmpty()) throw std::runtime_error(actual.error.toStdString());
            if (actual.rows.size()!=1 || actual.rows.front().value(0).toString()!=p.database)
                throw std::runtime_error("GBase 8a JDBC 会话未进入所选数据库。");
            return db;
        }
        if (p.driver==DatabaseKind::Teradata && !p.database.isEmpty()) {
            if (p.database.size()>128 || p.database.contains(QChar::Null))
                throw std::runtime_error("数据库名称无效。");
            auto db=connectJdbc(spec);
            const auto selected=db->execute("DATABASE "+quoteIdentifier(p.database,p.driver),{},cancellation());
            if (!selected.error.isEmpty()) throw std::runtime_error(selected.error.toStdString());
            return db;
        }
        if ((p.driver==DatabaseKind::Snowflake || p.driver==DatabaseKind::DatabricksSql) && !p.database.isEmpty()) {
            const bool databricks=p.driver==DatabaseKind::DatabricksSql;
            if (p.database.size()>255 || p.database.contains(QChar(0)))
                throw std::runtime_error("数据库或 Catalog 名称无效。");
            auto db=connectJdbc(spec);
            const auto token=cancellation();
            const auto selected=db->execute(QString(databricks ? "USE CATALOG " : "USE DATABASE ")+quoteIdentifier(p.database,p.driver),{},token);
            if (!selected.error.isEmpty()) throw std::runtime_error(selected.error.toStdString());
            const auto actual=db->execute(databricks ? "SELECT current_catalog()" : "SELECT CURRENT_DATABASE()",{2,8192,2048},token);
            if (!actual.error.isEmpty()) throw std::runtime_error(actual.error.toStdString());
            if (actual.rows.size()!=1 || actual.rows.value(0).value(0).toString().compare(
                    p.database,databricks ? Qt::CaseInsensitive : Qt::CaseSensitive)!=0)
                throw std::runtime_error("当前会话连接到了不同的数据库或 Catalog。");
            return db;
        }
        return connectJdbc(spec);
    }
    const VendorDriver* vendor = nullptr;
    for (const auto& candidate : vendors)
        if (candidate.kind == p.driver)
            vendor = &candidate;
    if (!vendor)
        throw std::runtime_error("此数据库未配置 JDBC 驱动");
    JdbcConnectionSpec spec;
    spec.isolatedProcess=isolatedProcess || isTrinoFamily(p.driver);
    spec.driverJar = QFileInfo(jdbcJarPath(p.driver,p.jdbcDriverJar)).absoluteFilePath();
    const bool gaussOpenDriver = p.driver == DatabaseKind::GaussDb &&
        QFileInfo(jdbcJarPath(p.driver,p.jdbcDriverJar)).fileName().startsWith("opengaussjdbc", Qt::CaseInsensitive);
    spec.driverClass = QString::fromLatin1(gaussOpenDriver ? "com.huawei.opengauss.jdbc.Driver" : vendor->name);
    spec.properties = {{"user", p.user}, {"password", p.password}};
    spec.scriptDialect = scriptDialect(p.driver);
    spec.connectTimeout = p.advanced.connectTimeout;
    spec.readTimeout = p.advanced.readTimeout;
    // UXDB's extended-query JDBC parser splits package members at semicolons.
    // Let its server parse complete PL/SQL definitions as the vendor CLI does.
    if (p.driver == DatabaseKind::UxDb)
        spec.properties.insert("preferQueryMode", "simple");

    if (isSpanner(p.driver)) {
        spec.isolatedProcess = true;
        spec.url = "jdbc:cloudspanner://" + serverEndpoint(p) + '/' + p.database;
        spec.properties = {{"usePlainText",p.tls ? "false" : "true"},{"autoConfigEmulator","false"}};
        spec.verification = p.driver == DatabaseKind::SpannerPostgres
            ? JdbcTransportVerification::SpannerPostgres : JdbcTransportVerification::SpannerGoogleSql;
    } else if (isInterSystems(p.driver)) {
        spec.isolatedProcess = true;
        spec.url = QString("jdbc:%1://%2/%3").arg(QString::fromLatin1(vendor->protocol),serverEndpoint(p),p.database);
        spec.expectedProduct = p.driver == DatabaseKind::Iris ? "InterSystems IRIS" : "Caché";
        spec.javaExecutable = p.driver == DatabaseKind::Cache ? p.cacheJava : QString{};
    } else if (p.driver == DatabaseKind::Neo4j) {
        spec.isolatedProcess = true;
        spec.supportsTransactions = false;
        spec.url = (p.tls ? "jdbc:neo4j+s://" : "jdbc:neo4j://") + serverEndpoint(p);
        if (!p.database.isEmpty()) spec.url += '/' + QString::fromLatin1(QUrl::toPercentEncoding(p.database));
        if (p.user.isEmpty()) spec.properties = {{"authScheme","none"}};
        spec.properties.insert("enableSQLTranslation","false");
        if (p.readOnly) spec.verification = JdbcTransportVerification::Neo4jReadOnly;
    } else if (isHiveThrift(p.driver)) {
        spec.isolatedProcess = true;
        spec.supportsTransactions = false;
        // Hive JDBC dispatches cancellation after the active Thrift status poll returns.
        spec.cancelGraceMs = 8000;
        spec.expectedProduct = p.driver == DatabaseKind::Hive ? "Apache Hive" : "Spark SQL";
        const auto schema=p.driver==DatabaseKind::SparkSql && !p.sparkJdbcSchema.isNull() ? p.sparkJdbcSchema : p.database;
        spec.url = "jdbc:hive2://" + serverEndpoint(p) + '/' + (schema.isEmpty() ? QString("default") : schema);
        if (!p.hiveHttpPath.isEmpty()) spec.url += ";transportMode=http;httpPath=" + p.hiveHttpPath;
        if (!p.hivePrincipal.isEmpty()) {
            spec.url += ";principal=" + p.hivePrincipal;
            spec.javaExecutable = p.hiveJava;
            spec.vmOptions = {"-Djavax.security.auth.useSubjectCredsOnly=false"};
            if (!p.hiveKrb5Config.isEmpty())
                spec.vmOptions << "-Djava.security.krb5.conf=" + QFileInfo(p.hiveKrb5Config).absoluteFilePath();
        }
    } else if (p.driver == DatabaseKind::Ignite2) {
        spec.isolatedProcess = true;
        spec.url = "jdbc:ignite:thin://" + serverEndpoint(p);
        if (!p.database.isEmpty()) spec.url += '/' + QString::fromLatin1(QUrl::toPercentEncoding(p.database));
        if (p.user.isEmpty()) spec.properties.remove("user");
        if (p.password.isEmpty()) spec.properties.remove("password");
        spec.properties.insert("connectionTimeout",QString::number(1000*p.advanced.connectTimeout));
    } else if (p.driver == DatabaseKind::Access) {
        const auto path=QFileInfo(p.database).canonicalFilePath();
        if (path.isEmpty() || path.contains(';') || path.contains(QChar(0)) || path.startsWith("//"))
            throw std::runtime_error("需选择有效的本地 Access 文件路径。");
        spec.url = "jdbc:ucanaccess://" + path;
        spec.isolatedProcess = true;
        spec.verification = p.readOnly ? JdbcTransportVerification::AccessReadOnly : JdbcTransportVerification::AccessWritable;
        spec.properties = {{"immediatelyRelease","true"},{"allowRemoteLinks","false"}};
    } else if (isTrinoFamily(p.driver)) {
        spec.url = QString("jdbc:%1://%2").arg(QString::fromLatin1(vendor->protocol),serverEndpoint(p));
        if (!p.database.isEmpty()) spec.url += '/' + QString::fromLatin1(QUrl::toPercentEncoding(p.database));
        if (p.password.isEmpty()) spec.properties.remove("password");
        spec.properties.insert("SSL", p.tls ? "true" : "false");
        spec.properties.insert("source", "Navidog");
        if (p.tls) {
            spec.properties.insert("SSLVerification", "FULL");
            if (!p.ssl.caFile.isEmpty()) spec.properties.insert("SSLTrustStorePath", p.ssl.caFile);
        }
    } else if (p.driver == DatabaseKind::H2 && p.h2File) {
        const auto path = QFileInfo(p.database).absoluteFilePath();
        if (path.contains(QChar(0)) || path.contains(';') || path.contains('\\'))
            throw std::runtime_error("H2 文件路径不能包含 JDBC 选项分隔符");
        spec.url = "jdbc:h2:file:" + path.left(path.size() - 6) + ";IFEXISTS=TRUE;AUTO_SERVER=TRUE";
    } else {
        const auto endpoint = serverEndpoint(p);
        if (p.driver == DatabaseKind::H2) {
            const auto name = p.database;
            if (name.contains(QChar(0)) || name.contains(';') || name.contains('\\'))
                throw std::runtime_error("H2 数据库路径不能包含 JDBC 选项分隔符");
            spec.url = "jdbc:h2:tcp://" + endpoint + '/' + name + ";IFEXISTS=TRUE";
        } else {
            const auto encoded = QUrl::toPercentEncoding(p.database);
            if (p.driver == DatabaseKind::Db2 && encoded != p.database.toUtf8())
                throw std::runtime_error("Db2 数据库名称包含不支持的字符");
            spec.url = QString("jdbc:%1://%2/%3").arg(QString::fromLatin1(gaussOpenDriver ? "opengauss" : vendor->protocol), endpoint,
                                                       QString::fromLatin1(encoded));
            if (usesPostgresCompatibleSql(p.driver)) {
                spec.properties.insert("connectTimeout", QString::number(p.advanced.connectTimeout));
                spec.properties.insert("socketTimeout", QString::number(p.advanced.readTimeout));
                spec.properties.insert("sslmode", "disable");
            }
        }
    }
    return connectJdbc(spec);
}

}
