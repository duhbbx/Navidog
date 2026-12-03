#pragma once

#include "navidog/database_types.hpp"
#include "navidog/sql.hpp"
#include "navidog/sql/compiler/compiler.hpp"

namespace navidog {
void configureSqliteCompiler(sql::compiler::LanguageOptions &);

inline sql::Dialect scriptDialect(DatabaseKind kind) {
    if (isMySqlFamily(kind) || isAnalyticalMySql(kind) || kind == DatabaseKind::ClickHouse || kind == DatabaseKind::Databend || kind == DatabaseKind::Tdengine || kind == DatabaseKind::IoTDb || kind == DatabaseKind::Neo4j || kind == DatabaseKind::Spanner || kind == DatabaseKind::BigQuery || isHiveThrift(kind))
        return sql::Dialect::MySQL;
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::SpannerPostgres || isTrinoFamily(kind) || kind == DatabaseKind::Cassandra || kind == DatabaseKind::CnosDb || kind == DatabaseKind::Ignite2 || kind == DatabaseKind::Ignite3 || kind == DatabaseKind::H2 || kind == DatabaseKind::DuckDb)
        return sql::Dialect::PostgreSQL;
    if (usesOracleSql(kind) || kind == DatabaseKind::Dameng || kind == DatabaseKind::Db2)
        return sql::Dialect::Oracle;
    if (kind == DatabaseKind::SQLServer)
        return sql::Dialect::SQLServer;
    return sql::Dialect::SQLite;
}
inline sql::compiler::SqlExtension compilerExtensionFor(DatabaseKind kind) {
    using E = sql::compiler::SqlExtension;
    if (kind == DatabaseKind::DuckDb) return E::DuckDb;
    if (kind == DatabaseKind::ClickHouse) return E::ClickHouse;
    if (kind == DatabaseKind::CockroachDb) return E::CockroachDb;
    if (kind == DatabaseKind::Doris) return E::Doris;
    if (kind == DatabaseKind::StarRocks) return E::StarRocks;
    if (kind == DatabaseKind::YugabyteDb) return E::YugabyteDb;
    if (kind == DatabaseKind::OceanBaseOracle) return E::OceanBaseOracle;
    return E::None;
}
inline std::optional<int> compilerPostgresMajor(DatabaseKind kind, DatabaseVersion selected, DatabaseVersion detected) {
    if (kind != DatabaseKind::PostgreSQL) return {};
    using V = DatabaseVersion;
    switch (selected == V::Auto || selected == V::Unknown ? detected : selected) {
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
inline std::optional<sql::compiler::MySqlVersion> compilerMySqlVersion(
        DatabaseKind kind, DatabaseVersion selected, DatabaseVersion detected, const QString &raw) {
    if (kind != DatabaseKind::MySQL) return {};
    using V = DatabaseVersion;
    using Version = sql::compiler::MySqlVersion;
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
    if (kind != DatabaseKind::MySQL) return false;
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
inline sql::compiler::ServerVersionOptions compilerServerVersions(
    DatabaseKind kind, DatabaseVersion selected, DatabaseVersion detected, const QString &raw) {
    sql::compiler::ServerVersionOptions result;
    result.postgresMajor = compilerPostgresMajor(kind, selected, detected);
    result.mysqlLegacyLockPriority = compilerMysqlLegacyLockPriority(kind, selected, detected);
    result.oracleMajor = compilerOracleMajor(kind, selected, detected);
    result.sqlServerMajor = compilerSqlServerMajor(kind, selected, detected);
    result.mariaDbVersion = compilerMariaDbVersion(kind, selected, detected, raw);
    result.mySqlVersion = compilerMySqlVersion(kind, selected, detected, raw);
    if (kind == DatabaseKind::TiDB)
        result.tiDbVersion = compilerDistributedMySqlVersion(kind, selected, detected, raw);
    else if (isOceanBase(kind))
        result.oceanBaseVersion = compilerDistributedMySqlVersion(kind, selected, detected, raw);
    if (result.oracleMajor == 19 && raw.startsWith(QStringLiteral("19."))) {
        bool valid = false;
        const auto update = raw.section('.', 1, 1).toInt(&valid);
        if (valid && update >= 0) result.oracleReleaseUpdate = update;
    }
    return result;
}
inline std::optional<sql::compiler::Dialect> compilerDialectFor(DatabaseKind kind) {
    using D = sql::compiler::Dialect;
    if (usesPostgresCompatibleSql(kind) || kind == DatabaseKind::DuckDb)
        return D::PostgreSQL;
    if (kind == DatabaseKind::PolarDbMySql || isAnalyticalMySql(kind) || kind == DatabaseKind::ClickHouse)
        return D::MySQL;
    if (usesOracleSql(kind))
        return D::Oracle;
    return sql::compiler::parseDialect(databaseKindKey(kind).toStdString());
}
}
