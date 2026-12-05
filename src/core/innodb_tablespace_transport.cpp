#include "navidog/innodb_tablespace_transport.hpp"
#include "navidog/database_tools.hpp"
#include "navidog/table_design.hpp"
#include "mysql_server_error.hpp"
#include <QVersionNumber>

namespace navidog {
namespace {
[[noreturn]] void fail(const QString& reason) { throw std::runtime_error(reason.toStdString()); }

ConnectionProfile scopedProfile(const ConnectionProfile& profile, const CatalogNode& node) {
    if (!supportsInnoDbTablespaceTransport(profile.driver,node) || profile.readOnly || profile.http.enabled)
        fail("独立表空间操作需要可写的 InnoDB 用户表。");
    auto scoped = scopeDatabase(profile,node);
    scoped.advanced.initialSql.clear();
    return scoped;
}

QueryResult read(Database& db, const QString& sql, const QVector<QVariant>& values, const Cancellation& cancel) {
    if (cancel->load()) fail("操作已停止。");
    const auto result = values.isEmpty()
        ? db.execute(sql,{3,16384,4096},cancel) : db.executeBound(sql,values,{3,16384,4096},cancel);
    if (result.cancelled || cancel->load()) fail("操作已停止。");
    if (!result.error.isEmpty()) fail(result.error);
    if (result.truncated || result.cellTruncated) fail("无法确认完整的 InnoDB 目录信息。");
    return result;
}

InnoDbTransportState state(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                            const Cancellation& cancel) {
    const bool maria = profile.driver == DatabaseKind::MariaDB;
    const auto version = QVersionNumber::fromString(db.serverVersion());
    const auto mariaVersion = maria ? mariaDbVersionNumbers(db.serverVersion()) : std::nullopt;
    const bool legacy = !maria && version < QVersionNumber(8, 0);
    if (legacy && version < QVersionNumber(5, 7))
        fail("独立表空间管理需要 MySQL 5.7 或更高版本。");
    const auto table = tableQualifiedName(profile,node);
    const QVector<QVariant> target{node.database,node.object};
    InnoDbTransportState result;
    const auto mode = read(db,"SELECT @@innodb_file_per_table",{},cancel).rows.value(0).value(0);
    if (mode.toInt() != 1) {
        result.unavailable = "服务器需要启用 innodb_file_per_table。";
        return result;
    }
    const auto metadata = read(db,
        "SELECT ENGINE,TABLE_TYPE FROM INFORMATION_SCHEMA.TABLES WHERE BINARY TABLE_SCHEMA=? AND BINARY TABLE_NAME=?",
        target,cancel).rows;
    if (metadata.size() != 1 || metadata.front().value(0).toString().compare("InnoDB",Qt::CaseInsensitive) != 0 ||
        metadata.front().value(1).toString() != "BASE TABLE") {
        result.unavailable = "请选择普通 InnoDB 表。";
        return result;
    }
    const auto partitions = read(db,
        "SELECT COUNT(*) FROM INFORMATION_SCHEMA.PARTITIONS WHERE BINARY TABLE_SCHEMA=? AND BINARY TABLE_NAME=? "
        "AND PARTITION_NAME IS NOT NULL",target,cancel).rows.value(0).value(0);
    if (partitions.toInt() != 0) {
        result.unavailable = "请通过查询页分别操作各个分区的表空间。";
        return result;
    }
    const bool mariaInlinePath = maria && mariaVersion.value_or(std::make_pair(10,6)) >= std::make_pair(10,6);
    const auto innodb = read(db,mariaInlinePath
        ? "SELECT t.TABLE_ID,t.SPACE,t.NAME,s.NAME,s.FILENAME FROM INFORMATION_SCHEMA.INNODB_SYS_TABLES t "
          "LEFT JOIN INFORMATION_SCHEMA.INNODB_SYS_TABLESPACES s ON s.SPACE=t.SPACE "
          "WHERE t.SPACE>0 AND BINARY t.NAME=CONCAT(CAST(CONVERT(? USING filename) AS BINARY),"
          "'/',CAST(CONVERT(? USING filename) AS BINARY))"
        : legacy || maria
        ? "SELECT t.TABLE_ID,t.SPACE,t.NAME,s.NAME,f.PATH FROM INFORMATION_SCHEMA.INNODB_SYS_TABLES t "
          "LEFT JOIN INFORMATION_SCHEMA.INNODB_SYS_TABLESPACES s ON s.SPACE=t.SPACE "
          "LEFT JOIN INFORMATION_SCHEMA.INNODB_SYS_DATAFILES f ON f.SPACE=t.SPACE "
          "WHERE t.SPACE>0 " + QString(maria ? "" : "AND t.SPACE_TYPE='Single' ") +
          "AND BINARY t.NAME=CONCAT("
          "CAST(CONVERT(? USING filename) AS BINARY),'/',CAST(CONVERT(? USING filename) AS BINARY))"
        : "SELECT t.TABLE_ID,t.SPACE,t.NAME,s.STATE,f.PATH FROM INFORMATION_SCHEMA.INNODB_TABLES t "
          "JOIN INFORMATION_SCHEMA.INNODB_TABLESPACES s ON s.SPACE=t.SPACE "
          "LEFT JOIN INFORMATION_SCHEMA.INNODB_DATAFILES f ON f.SPACE=t.SPACE "
          "WHERE t.SPACE_TYPE='Single' AND BINARY t.NAME=CONCAT("
          "CAST(CONVERT(? USING filename) AS BINARY),'/',CAST(CONVERT(? USING filename) AS BINARY))",
        target,cancel).rows;
    if (innodb.size() != 1 || innodb.front().value(0).isNull() || innodb.front().value(1).isNull()) {
        result.unavailable = "未能确认该表使用独立的 InnoDB 表空间。";
        return result;
    }
    const auto& row = innodb.front();
    const auto storageName = row.value(2);
    const QString foreign = maria || legacy ? "INFORMATION_SCHEMA.INNODB_SYS_FOREIGN" : "INFORMATION_SCHEMA.INNODB_FOREIGN";
    const auto referenceName = storageName;
    const auto references = read(db,"SELECT COUNT(*) FROM " + foreign + " WHERE BINARY FOR_NAME=? OR BINARY REF_NAME=?",
                                 {referenceName,referenceName},cancel).rows.value(0).value(0);
    if (references.toInt() != 0) {
        result.unavailable = "表具有外键或被外键引用，请通过查询页按服务端要求迁移相关表。";
        return result;
    }
    const auto fulltext = read(db,
        "SELECT COUNT(*) FROM INFORMATION_SCHEMA.STATISTICS WHERE BINARY TABLE_SCHEMA=? AND BINARY TABLE_NAME=? "
        "AND INDEX_TYPE='FULLTEXT'",target,cancel).rows.value(0).value(0);
    if (fulltext.toInt() != 0) {
        result.unavailable = "此入口适用于没有全文索引的表。";
        return result;
    }
    if (maria || legacy) {
        if (row[3].isNull() || (maria && !mariaInlinePath && row[4].isNull())) {
            try {
                // Older dictionaries omit the discarded file and have no STATE column.
                read(db,"SELECT 1 FROM " + table + " WHERE ? LIMIT 1",{1},cancel);
            } catch (const MySqlServerError& error) {
                if (error.code != 1814) throw; // ER_TABLESPACE_DISCARDED
                result.discarded = true;
            }
            if (!result.discarded) {
                result.unavailable = "服务器未确认表空间已丢弃。";
                return result;
            }
        } else if (row[3] != storageName) {
            result.unavailable = "此表未使用独立表空间。";
            return result;
        }
    } else {
        const auto status = row[3].toString().toLower();
        result.discarded = status == "discarded";
        if (!result.discarded && status != "normal") {
            result.unavailable = "当前 MySQL 表空间状态无法执行丢弃或导入。";
            return result;
        }
    }
    result.tableId = row[0].toString();
    result.spaceId = row[1].toString();
    result.file = row[4].toString();
    return result;
}
}

bool supportsInnoDbTablespaceTransport(DatabaseKind kind, const CatalogNode& node) {
    return (usesStandardMySqlDialect(kind) || kind == DatabaseKind::MariaDB || kind == DatabaseKind::PolarDbMySql ||
            kind == DatabaseKind::GreatSql) &&
        node.kind == "table" &&
        !node.database.isEmpty() && !node.object.isEmpty() && !isSystemCatalogNode(kind,node);
}

InnoDbTransportState readInnoDbTransportState(const ConnectionProfile& profile, const CatalogNode& node,
                                             const Cancellation& cancel) {
    try {
        const auto target = scopedProfile(profile,node);
        return state(*connectDatabase(target),target,node,cancel);
    } catch (const std::exception& error) {
        InnoDbTransportState result;
        result.error = QString::fromUtf8(error.what());
        return result;
    }
}

QString innoDbTransportSql(const ConnectionProfile& profile, const CatalogNode& node, InnoDbTransportAction action) {
    scopedProfile(profile,node);
    return "ALTER TABLE " + tableQualifiedName(profile,node) +
        (action == InnoDbTransportAction::Discard ? " DISCARD TABLESPACE" : " IMPORT TABLESPACE");
}

InnoDbTransportResult applyInnoDbTransport(const ConnectionProfile& profile, const CatalogNode& node,
    InnoDbTransportAction action, const InnoDbTransportState& expected, const Cancellation& cancel) {
    InnoDbTransportResult result;
    try {
        const bool discard = action == InnoDbTransportAction::Discard;
        if (expected.tableId.isEmpty() || expected.spaceId.isEmpty() || !expected.unavailable.isEmpty())
            fail("请先读取目标表的独立表空间状态。");
        const auto target = scopedProfile(profile,node);
        auto db = connectDatabase(target);
        read(*db,"SET SESSION lock_wait_timeout=8",{},cancel);
        read(*db,"SET SESSION foreign_key_checks=1",{},cancel);
        // Retain a metadata lock through validation and DDL so the name cannot be reused during confirmation.
        const auto table = tableQualifiedName(target,node);
        read(*db,"LOCK TABLES " + table + " WRITE",{},cancel);
        const auto current = state(*db,target,node,cancel);
        if (!current.unavailable.isEmpty()) fail(current.unavailable);
        if (current.tableId != expected.tableId || current.spaceId != expected.spaceId ||
            current.discarded != expected.discarded)
            fail("表或表空间状态已变化，请重新读取。");
        if (discard == current.discarded)
            fail(discard ? "此表空间已丢弃。" : "请先丢弃目标表的独立表空间。");
        if (cancel->load()) fail("操作已停止。");
        const auto sql = innoDbTransportSql(target,node,action);
        result.submitted = true;
        read(*db,sql,{},cancel);
        const auto after = state(*db,target,node,cancel);
        if (!after.unavailable.isEmpty() || after.spaceId != current.spaceId || after.discarded != discard)
            fail("服务器返回成功，但未能确认表空间已转换到预期状态。");
        if (!discard) read(*db,"SELECT 1 FROM " + tableQualifiedName(target,node) + " LIMIT 1",{},cancel);
        result.applied = true;
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        result.error = QString::fromUtf8(error.what());
        if (result.submitted) result.error += "\n请重新读取表空间状态后再决定是否重试。";
    }
    return result;
}
}
