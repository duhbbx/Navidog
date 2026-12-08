#pragma once

#include "quesail/database_types.hpp"
#include "quesail/sql.hpp"
#include "quesail/sql/compiler/compiler.hpp"

namespace quesail {
struct ConnectionProfile;
void configureSqliteCompiler(sql::compiler::LanguageOptions &);

inline sql::Dialect scriptDialect(DatabaseKind kind, bool iotdbTable = false) {
    if (kind == DatabaseKind::Impala) return sql::Dialect::Impala;
    if (kind == DatabaseKind::Dremio) return sql::Dialect::Dremio;
    if (kind == DatabaseKind::Databend) return sql::Dialect::Databend;
    if (kind == DatabaseKind::Kylin) return sql::Dialect::Kylin;
    if (kind == DatabaseKind::SapHana) return sql::Dialect::SapHana;
    if (kind == DatabaseKind::Phoenix) return sql::Dialect::Phoenix;
    if (kind == DatabaseKind::Informix || kind == DatabaseKind::GBase8s) return sql::Dialect::Informix;
    if (kind == DatabaseKind::Vertica) return sql::Dialect::Vertica;
    if (kind == DatabaseKind::Teradata) return sql::Dialect::Teradata;
    if (kind == DatabaseKind::Exasol) return sql::Dialect::Exasol;
    if (kind == DatabaseKind::QuestDb) return sql::Dialect::QuestDb;
    if (kind == DatabaseKind::KwDb) return sql::Dialect::PostgreSQL;
    if (kind == DatabaseKind::InfluxDb3) return sql::Dialect::InfluxDb3;
    if (kind == DatabaseKind::CnosDb) return sql::Dialect::CnosDb;
    if (kind == DatabaseKind::Tdengine) return sql::Dialect::Tdengine;
    if (kind == DatabaseKind::Access) return sql::Dialect::Access;
    if (kind == DatabaseKind::H2 || kind == DatabaseKind::H2Legacy) return sql::Dialect::H2;
    if (kind == DatabaseKind::HsqlDb) return sql::Dialect::HsqlDb;
    if (isInterSystems(kind)) return sql::Dialect::InterSystems;
    if (kind == DatabaseKind::IoTDb) return iotdbTable ? sql::Dialect::IoTDbTable : sql::Dialect::IoTDbTree;
    if (kind == DatabaseKind::Inceptor || kind == DatabaseKind::ArgoDb) return sql::Dialect::SparkSql;
    if (kind == DatabaseKind::GreatSql || kind == DatabaseKind::GoldenDb || kind == DatabaseKind::ManticoreSearch || kind == DatabaseKind::PolarDbX || kind == DatabaseKind::PolarDbXStandard || kind == DatabaseKind::GBase8a)
        return sql::Dialect::MySQL;
    if (kind == DatabaseKind::Doltgres || kind == DatabaseKind::HighGo || kind == DatabaseKind::Vastbase || kind == DatabaseKind::GBase8c || kind == DatabaseKind::OpenTenBase || kind == DatabaseKind::IvorySql || kind == DatabaseKind::MogDb || kind == DatabaseKind::Derby)
        return sql::Dialect::PostgreSQL;
    if (isHiveThrift(kind) || usesSparkObjectDialect(kind) || kind == DatabaseKind::DatabricksSql)
        return sql::Dialect::SparkSql;
    if (kind == DatabaseKind::BigQuery || kind == DatabaseKind::Spanner)
        return sql::Dialect::GoogleSql;
    if (kind == DatabaseKind::Snowflake)
        return sql::Dialect::Snowflake;
    if (kind == DatabaseKind::Firebird)
        return sql::Dialect::Firebird;
    if (isTrinoFamily(kind))
        return sql::Dialect::Trino;
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind) || kind == DatabaseKind::Dolt ||
        kind == DatabaseKind::SelectDb || kind == DatabaseKind::CustomMySql || kind == DatabaseKind::SingleStore ||
        kind == DatabaseKind::ClickHouse || kind == DatabaseKind::Neo4j)
        return sql::Dialect::MySQL;
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::CustomPostgres || isStreamingSql(kind) ||
        kind == DatabaseKind::SpannerPostgres || kind == DatabaseKind::Hologres || isCqlFamily(kind) ||
        kind == DatabaseKind::Ignite2 || kind == DatabaseKind::Ignite3 ||
        kind == DatabaseKind::Redshift || kind == DatabaseKind::DuckDb)
        return sql::Dialect::PostgreSQL;
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng || kind == DatabaseKind::SunDb || kind == DatabaseKind::Oscar || kind == DatabaseKind::Db2 || kind == DatabaseKind::XuguDb || kind == DatabaseKind::YashanDb)
        return sql::Dialect::Oracle;
    if (kind == DatabaseKind::SQLServer || kind==DatabaseKind::Access)
        return sql::Dialect::SQLServer;
    return sql::Dialect::SQLite;
}
inline std::optional<sql::compiler::DialectProfile> compilerProfileFor(DatabaseKind kind, bool iotdbTable = false) {
    if (kind == DatabaseKind::IoTDb)
        return sql::compiler::DialectProfile{iotdbTable ? sql::compiler::Dialect::IoTDbTable
                                                       : sql::compiler::Dialect::IoTDbTree};
    if (kind == DatabaseKind::CustomMySql || kind == DatabaseKind::PolarDbXStandard)
        return sql::compiler::parseDialectProfile("mysql");
    if (kind == DatabaseKind::MogDb)
        return sql::compiler::parseDialectProfile("postgresql");
    if (kind == DatabaseKind::H2Legacy)
        return sql::compiler::parseDialectProfile("h2");
    return sql::compiler::parseDialectProfile(databaseKindKey(kind).toStdString());
}
// Kyuubi routes Hive JDBC sessions to multiple SQL engines.
std::optional<sql::compiler::DialectProfile> kyuubiQueryProfile(const QString &jdbcUrl);
inline std::optional<sql::compiler::DialectProfile> compilerProfileFor(
    DatabaseKind kind, const sql::compiler::ServerVersionOptions &versions) {
    if (kind == DatabaseKind::Kyuubi) return versions.queryEngine;
    if (kind == DatabaseKind::H2Legacy && versions.queryEngine) return versions.queryEngine;
    return compilerProfileFor(kind, versions.iotdbTable);
}
inline std::optional<sql::compiler::Dialect> compilerDialectFor(DatabaseKind kind) {
    if (const auto profile = compilerProfileFor(kind)) return profile->dialect;
    return {};
}
inline sql::compiler::SqlExtension compilerExtensionFor(DatabaseKind kind) {
    if (const auto profile = compilerProfileFor(kind)) return profile->extension;
    return sql::compiler::SqlExtension::None;
}
inline std::optional<int> compilerPostgresMajor(DatabaseKind kind, DatabaseVersion selected, DatabaseVersion detected) {
    using V = DatabaseVersion;
    const auto version = selected == V::Auto || selected == V::Unknown ? detected : selected;
    if (kind == DatabaseKind::PolarDbPostgres) {
        switch (version) {
        case V::PolarPostgres11: return 11;
        case V::PolarPostgres14: return 14;
        case V::PolarPostgres15: return 15;
        case V::PolarPostgres16: return 16;
        case V::PolarPostgres17: return 17;
        default: return {};
        }
    }
    if (kind != DatabaseKind::PostgreSQL) return {};
    switch (version) {
    case V::PostgreSQL12: return 12;
    case V::PostgreSQL13: return 13;
    case V::PostgreSQL14: return 14;
    case V::PostgreSQL15: return 15;
    case V::PostgreSQL16: return 16;
    case V::PostgreSQL17: return 17;
    case V::PostgreSQL18: return 18;
    case V::PostgreSQL19: return 19;
    default: return {};
    }
}
inline std::optional<std::pair<int, int>> compilerMariaDbVersion(
        DatabaseKind kind, DatabaseVersion selected, DatabaseVersion detected, const QString &raw) {
    if (kind != DatabaseKind::MariaDB) return {};
    using V = DatabaseVersion;
    if (selected == V::Auto || selected == V::Unknown) {
        if (auto exact = mariaDbVersionNumbers(raw)) return exact;
        selected = detected;
    }
    switch (selected) {
    case V::MariaDB10_6: return {{10, 6}};
    case V::MariaDB10_11: return {{10, 11}};
    case V::MariaDB11_4: return {{11, 4}};
    case V::MariaDB11_8: return {{11, 8}};
    case V::MariaDB12: return {{12, 0}};
    case V::MariaDB13: return {{13, 0}};
    default: return {};
    }
}
inline QString mySqlServerIdentityExpression(DatabaseKind kind) {
    return kind == DatabaseKind::MariaDB
        ? QString("CONCAT_WS('/',@@hostname,@@port,@@server_id)") : QString("@@server_uuid");
}
inline std::optional<sql::compiler::MySqlVersion> compilerMySqlVersion(
        DatabaseKind kind, DatabaseVersion selected, DatabaseVersion detected, const QString &raw) {
    using V = DatabaseVersion;
    using Version = sql::compiler::MySqlVersion;
    if (kind == DatabaseKind::PolarDbMySql) {
        const auto version = selected == V::Auto || selected == V::Unknown ? detected : selected;
        if (version == V::PolarMySql5) return Version{5, 7, {}};
        if (version == V::PolarMySql8) return Version{8, 0, {}};
        return {};
    }
    if (kind == DatabaseKind::GreatSql || kind == DatabaseKind::PolarDbXStandard)
        return sql::compiler::parseMySqlVersion(raw.trimmed().toStdString());
    if (!usesStandardMySqlDialect(kind)) return {};
    const bool otherProduct = raw.contains("MariaDB", Qt::CaseInsensitive) ||
                              raw.contains("TiDB", Qt::CaseInsensitive) ||
                              raw.contains("OceanBase", Qt::CaseInsensitive);
    const auto actual = otherProduct ? std::nullopt : sql::compiler::parseMySqlVersion(raw.trimmed().toStdString());
    if (selected == V::Auto || selected == V::Unknown) {
        if (actual) return actual;
        selected = detected;
    }
    std::optional<Version> family;
    switch (selected) {
    case V::MySQL5_7: family = Version{5, 7, {}}; break;
    case V::MySQL8_0: family = Version{8, 0, {}}; break;
    case V::MySQL8_4: family = Version{8, 4, {}}; break;
    case V::MySQL9: family = Version{9, 0, {}}; break;
    default: return {};
    }
    if (actual && actual->major == family->major && (actual->minor == family->minor || selected == V::MySQL9))
        return actual;
    return family;
}
inline bool compilerMysqlLegacyLockPriority(DatabaseKind kind, DatabaseVersion selected, DatabaseVersion detected) {
    if (!usesStandardMySqlDialect(kind)) return false;
    using V = DatabaseVersion;
    const auto version = selected == V::Auto || selected == V::Unknown ? detected : selected;
    return version == V::MySQL5_7 || version == V::MySQL8_0;
}
inline std::optional<int> compilerOracleMajor(DatabaseKind kind, DatabaseVersion selected, DatabaseVersion detected) {
    if (kind != DatabaseKind::Oracle) return {};
    using V = DatabaseVersion;
    switch (selected == V::Auto || selected == V::Unknown ? detected : selected) {
    case V::Oracle11: return 11;
    case V::Oracle12: return 12;
    case V::Oracle18: return 18;
    case V::Oracle19: return 19;
    case V::Oracle21: return 21;
    case V::Oracle23: return 23;
    case V::Oracle26: return 26;
    default: return {};
    }
}
inline std::optional<int> compilerSqlServerMajor(DatabaseKind kind, DatabaseVersion selected, DatabaseVersion detected) {
    if (kind != DatabaseKind::SQLServer) return {};
    using V = DatabaseVersion;
    switch (selected == V::Auto || selected == V::Unknown ? detected : selected) {
    case V::SQLServer2008: return 10;
    case V::SQLServer2012: return 11;
    case V::SQLServer2014: return 12;
    case V::SQLServer2016: return 13;
    case V::SQLServer2017: return 14;
    case V::SQLServer2019: return 15;
    case V::SQLServer2022: return 16;
    case V::SQLServer2025: return 17;
    default: return {};
    }
}
inline std::optional<sql::compiler::EngineVersion> compilerDistributedMySqlVersion(
        DatabaseKind kind, DatabaseVersion selected, DatabaseVersion detected, const QString &raw) {
    if (kind != DatabaseKind::TiDB && !isOceanBase(kind)) return {};
    using V = DatabaseVersion;
    const auto actual = sql::compiler::parseEngineVersion(distributedMySqlVersionNumber(kind, raw).toStdString());
    if (selected == V::Auto || selected == V::Unknown) {
        if (actual) return actual;
        if (!raw.trimmed().isEmpty()) return {};
        selected = detected;
    }
    if (!versionBelongsTo(selected, kind)) return {};
    int major;
    switch (selected) {
    case V::TiDB6: major = 6; break;
    case V::TiDB7: major = 7; break;
    case V::TiDB8: major = 8; break;
    case V::TiDB9: major = 9; break;
    case V::OceanBase3: major = 3; break;
    case V::OceanBase4: major = 4; break;
    case V::OceanBase5: major = 5; break;
    default: return {};
    }
    if (actual && actual->major == major) return actual;
    return sql::compiler::EngineVersion{major, {}, {}, {}};
}
inline std::optional<sql::compiler::EngineVersion> compilerProductVersion(DatabaseKind kind, const QString &raw) {
    if (kind == DatabaseKind::H2 || kind == DatabaseKind::Trino || kind == DatabaseKind::Firebird ||
        kind == DatabaseKind::HsqlDb || kind == DatabaseKind::Derby || kind == DatabaseKind::Exasol)
        return sql::compiler::parseEngineVersion(raw.trimmed().section(' ', 0, 0).toStdString());
    if (kind == DatabaseKind::OpenGauss)
        return sql::compiler::parseEngineVersion(openGaussVersionNumber(raw).toStdString());
    if (kind == DatabaseKind::CockroachDb)
        return sql::compiler::parseEngineVersion(cockroachVersionNumber(raw).toStdString());
    if (kind == DatabaseKind::YugabyteDb)
        return sql::compiler::parseEngineVersion(yugabyteVersionNumber(raw).toStdString());
    return {};
}
inline sql::compiler::ServerVersionOptions compilerServerVersions(
    DatabaseKind kind, DatabaseVersion selected, DatabaseVersion detected, const QString &raw) {
    sql::compiler::ServerVersionOptions result;
    result.postgresMajor = compilerPostgresMajor(kind, selected, detected);
    if (kind == DatabaseKind::HighGo) {
        // The wire version is independent of the HighGo product version.
        // 9.5 is the legacy compatibility line without typed sequences or identities.
        const auto wire = sql::compiler::parseEngineVersion(raw.trimmed().section(' ', 0, 0).toStdString());
        if (wire && wire->major == 9 && wire->minor == 5) result.postgresMajor = 9;
    }
    if (kind == DatabaseKind::TimescaleDb || kind == DatabaseKind::Phoenix || kind == DatabaseKind::IoTDb)
        result.nativeProductVersion = sql::compiler::parseEngineVersion(raw.trimmed().toStdString());
    result.mysqlLegacyLockPriority = compilerMysqlLegacyLockPriority(kind, selected, detected);
    result.oracleMajor = compilerOracleMajor(kind, selected, detected);
    result.sqlServerMajor = compilerSqlServerMajor(kind, selected, detected);
    result.mariaDbVersion = compilerMariaDbVersion(kind, selected, detected, raw);
    result.mySqlVersion = compilerMySqlVersion(kind, selected, detected, raw);
    if (kind == DatabaseKind::TiDB)
        result.tiDbVersion = compilerDistributedMySqlVersion(kind, selected, detected, raw);
    else if (isOceanBase(kind))
        result.oceanBaseVersion = compilerDistributedMySqlVersion(kind, selected, detected, raw);
    else if (kind == DatabaseKind::H2) {
        using V = DatabaseVersion;
        const auto exact = compilerProductVersion(kind, raw);
        const bool automatic = selected == V::Auto || selected == V::Unknown;
        if (exact && (automatic || exact->major == 2)) result.nativeProductVersion = exact;
        else if (selected == V::H2_2 || (automatic && detected == V::H2_2))
            result.nativeProductVersion = sql::compiler::EngineVersion{2, {}, {}, {}};
    }
    else if (kind == DatabaseKind::OpenGauss) {
        using V = DatabaseVersion;
        const auto exact = compilerProductVersion(kind, raw);
        const bool automatic = selected == V::Auto || selected == V::Unknown;
        const auto version = automatic ? detected : selected;
        const int family = version == V::OpenGauss5 ? 5 : version == V::OpenGauss6 ? 6 :
                           version == V::OpenGauss7 ? 7 : 0;
        if (exact && (automatic || exact->major == family)) result.openGaussVersion = exact;
        else if (family) result.openGaussVersion = sql::compiler::EngineVersion{family, {}, {}, {}};
    }
    if (kind == DatabaseKind::CockroachDb) {
        using V = DatabaseVersion;
        const auto exact = compilerProductVersion(kind, raw);
        const bool automatic = selected == V::Auto || selected == V::Unknown;
        const auto version = automatic ? detected : selected;
        const int family = version == V::Cockroach24 ? 24 : version == V::Cockroach25 ? 25 :
                           version == V::Cockroach26 ? 26 : 0;
        if (exact && (automatic || exact->major == family)) result.nativeProductVersion = exact;
        else if (family) result.nativeProductVersion = sql::compiler::EngineVersion{family, {}, {}, {}};
    }
    if (kind == DatabaseKind::Trino || kind == DatabaseKind::HsqlDb || kind == DatabaseKind::Derby || kind == DatabaseKind::Exasol)
        result.nativeProductVersion = compilerProductVersion(kind, raw);
    if (kind == DatabaseKind::Firebird) {
        const auto exact = compilerProductVersion(kind, raw);
        const bool automatic = selected == DatabaseVersion::Auto || selected == DatabaseVersion::Unknown;
        if (exact && (automatic || exact->major == 5)) result.nativeProductVersion = exact;
        else if (selected == DatabaseVersion::Firebird5 || (automatic && detected == DatabaseVersion::Firebird5))
            result.nativeProductVersion = sql::compiler::EngineVersion{5, {}, {}, {}};
    }
    if (kind == DatabaseKind::YugabyteDb) {
        using V = DatabaseVersion;
        const auto exact = compilerProductVersion(kind, raw);
        if (selected == V::Auto || selected == V::Unknown ||
            (selected == V::YugabyteCalendar && exact && exact->major >= 2024)) {
            result.nativeProductVersion = exact;
        } else if (selected == V::Yugabyte2) {
            if (exact && exact->major == 2) result.nativeProductVersion = exact;
            else result.nativeProductVersion = sql::compiler::EngineVersion{2, {}, {}, {}};
        }
    }
    if (result.oracleMajor == 19 && raw.startsWith(QStringLiteral("19."))) {
        bool valid = false;
        const auto update = raw.section('.', 1, 1).toInt(&valid);
        if (valid && update >= 0) result.oracleReleaseUpdate = update;
    }
    return result;
}

sql::compiler::ServerVersionOptions compilerServerVersions(const ConnectionProfile &profile);
inline sql::Dialect scriptDialect(DatabaseKind kind, const sql::compiler::ServerVersionOptions &versions) {
    if ((kind == DatabaseKind::H2 || kind == DatabaseKind::H2Legacy) && versions.queryEngine &&
        versions.queryEngine->extension == sql::compiler::SqlExtension::H2MsSqlServer)
        return sql::Dialect::H2MsSqlServer;
    return scriptDialect(kind, versions.iotdbTable);
}
sql::Dialect connectionScriptDialect(const ConnectionProfile &profile);
}
