#include "navidog/tablespaces.hpp"
#include <algorithm>

#include <QRegularExpression>
#include <QVersionNumber>

namespace navidog {
namespace {
using Family = TablespaceFamily;
using Action = TablespaceAction;
[[noreturn]] void fail(const QString& message) { throw std::runtime_error(message.toStdString()); }

QString identifier(const QString& value, const ConnectionProfile& profile) {
    const auto family = tablespaceFamily(profile.driver);
    const int limit = family == Family::Oracle || family == Family::Dameng || family == Family::Db2 ? 128
        : family == Family::MySql ? 64 : 63;
    const auto utf8 = value.toUtf8();
    const auto length = family == Family::MySql ? value.size() : utf8.size();
    if (value.trimmed().isEmpty() || value.contains(QChar(0)) || length > limit)
        fail(QString("名称不能为空，且长度不能超过 %1 %2").arg(limit)
                 .arg(family == Family::MySql ? "字符" : "字节"));
    return quoteIdentifier(value, profile.driver);
}

QString literal(QString value, Family family) {
    if (value.contains(QChar(0)))
        fail("值不能包含空字符");
    if (family == Family::MySql && (value.contains('\\') || value.contains('\'')))
        fail("MySQL 数据文件路径请使用正斜线，且不能包含单引号");
    if (family == Family::PostgreSql)
        value.replace("\\", "\\\\");
    value.replace("'", "''");
    return (family == Family::PostgreSql ? "E'" : "'") + value + "'";
}

QVersionNumber mysqlVersion(const QString& version) {
    return QVersionNumber::fromString(version);
}

bool oracleSystemSpace(const QString& name) {
    const auto upper = name.toUpper();
    return upper == "SYSTEM" || upper == "SYSAUX";
}

bool reserved(const CatalogNode& node, Family family) {
    if (node.tableProperties["system"].toBool())
        return true;
    const auto name = node.object.toLower();
    if (family == Family::PostgreSql)
        return name.startsWith("pg_");
    if (family == Family::Oracle)
        return oracleSystemSpace(name) || node.detail == "UNDO";
    if (family == Family::MySql)
        return name == "mysql" || name.startsWith("innodb_");
    if (family == Family::Dameng)
        return QStringList{"system", "rlog", "roll", "temp", "main", "hmain"}.contains(name);
    if (family == Family::Db2)
        return name.startsWith("sys") || name == "tempspace1" || name == "userspace1";
    return true;
}

CatalogNode item(const QString& name, const QString& key, const QString& type, QVariantMap metadata) {
    CatalogNode node;
    node.kind = "tablespace";
    node.name = node.object = name;
    node.key = key;
    node.detail = type;
    node.expandable = false;
    node.tableProperties = std::move(metadata);
    return node;
}

QueryResult read(Database& db, const QString& sql, const Cancellation& cancel,
                 const QVector<QVariant>& bindings = {}, int maxRows = 1000) {
    QueryLimits limits{maxRows, 4 * 1024 * 1024, 16384};
    auto result = bindings.isEmpty() ? db.execute(sql, limits, cancel)
                                     : db.executeBound(sql, bindings, limits, cancel);
    if (result.cancelled || cancel->load())
        fail("操作已停止");
    if (!result.error.isEmpty())
        fail(result.error);
    return result;
}

struct SpaceRows {
    QVector<CatalogNode> nodes;
    bool truncated = false;
};

SpaceRows spaces(Database& db, const ConnectionProfile& profile, const Cancellation& cancel,
                 const QString& name = {}) {
    const auto family = tablespaceFamily(profile.driver);
    const bool one = !name.isEmpty();
    const int limit = one ? 2 : 1000;
    const QVector<QVariant> args = one ? QVector<QVariant>{name} : QVector<QVariant>{};
    QueryResult result;
    SpaceRows spaces;
    if (family == Family::PostgreSql) {
        const auto nameFilter = profile.driver == DatabaseKind::OpenGauss ? " WHERE spcname=?" : " WHERE spcname=$1";
        result = read(db, QString("SELECT spcname,oid::text,pg_get_userbyid(spcowner),"
            "pg_tablespace_location(oid),spcoptions::text,shobj_description(oid,'pg_tablespace') "
            "FROM pg_catalog.pg_tablespace") + (one ? nameFilter : "") + " ORDER BY spcname",
            cancel, args, limit);
        for (const auto& row : result.rows) {
            const auto name = row[0].toString();
            auto node = item(name, row[1].toString(), {}, {
                {"owner", row[2]}, {"location", row[3]}, {"options", row[4]},
                {"system", name.startsWith("pg_")}
            });
            node.comment = row[5].toString();
            spaces.nodes << node;
        }
    } else if (family == Family::Oracle) {
        const auto select = [&](const QString& view) {
            return read(db, "SELECT tablespace_name,contents,status,logging,bigfile,block_size,"
                            "extent_management,segment_space_management FROM " + view +
                (one ? " WHERE tablespace_name=:1" : "") + " ORDER BY tablespace_name", cancel, args, limit);
        };
        try {
            result = select("dba_tablespaces");
        } catch (const std::exception& exception) {
            const auto message = QString::fromUtf8(exception.what());
            if (!message.contains("ORA-00942") && !message.contains("ORA-01031"))
                throw;
            result = select("user_tablespaces");
        }
        for (const auto& row : result.rows) {
            const auto name = row[0].toString(), type = row[1].toString();
            spaces.nodes << item(name, {}, type, {
                {"status", row[2]}, {"logging", row[3]}, {"bigfile", row[4]},
                {"blockSize", row[5]}, {"extents", row[6]}, {"segments", row[7]},
                {"system", oracleSystemSpace(name) || type == "UNDO"}
            });
        }
    } else if (family == Family::MySql) {
        const auto version = mysqlVersion(db.serverVersion());
        const bool modern = version >= QVersionNumber(8, 0);
        const bool encryption = version >= QVersionNumber(8, 0, 13);
        const QString table = modern ? "INNODB_TABLESPACES" : "INNODB_SYS_TABLESPACES";
        result = read(db, "SELECT NAME,SPACE,SPACE_TYPE,FILE_SIZE,ALLOCATED_SIZE" +
            (encryption ? QString(",ENCRYPTION") : QString{}) + " FROM information_schema." + table +
            " WHERE SPACE_TYPE='General'" + (one ? " AND NAME=?1" : "") + " ORDER BY NAME",
            cancel, args, limit);
        for (const auto& row : result.rows) {
            spaces.nodes << item(row[0].toString(), row[1].toString(), row[2].toString(), {
                {"bytes", row[3]}, {"allocated", row[4]}, {"encryption", row.value(5)},
                {"canRename", modern}, {"canEncrypt", encryption}
            });
        }
    } else if (family == Family::Dameng) {
        result = read(db, QString("SELECT DISTINCT NAME, ID, TYPE$, STATUS$, TOTAL_SIZE, FILE_NUM "
            "FROM SYS.V$TABLESPACE") + (one ? " WHERE NAME=?" : "") + " ORDER BY NAME",
            cancel, args, limit);
        for (const auto& row : result.rows) {
            const auto name = row[0].toString();
            const QString type = row[2].toInt() == 2 ? "TEMPORARY" : "PERMANENT";
            const auto status = row[3].toInt();
            const auto states = QStringList{"ONLINE", "OFFLINE", "RES_OFFLINE", "CORRUPT"};
            spaces.nodes << item(name, row[1].toString(), type, {
                {"status", states.value(status)}, {"pages", row[4]}, {"files", row[5]}
            });
        }
    } else if (family == Family::Db2) {
        result = read(db, QString("SELECT TBSPACE, TBSPACEID, CHAR(CREATE_TIME), OWNER, OWNERTYPE, "
            "TBSPACETYPE, DATATYPE, PAGESIZE, EXTENTSIZE, BUFFERPOOLID FROM SYSCAT.TABLESPACES") +
            (one ? " WHERE TBSPACE=?" : "") + " ORDER BY TBSPACE", cancel, args, limit);
        for (const auto& row : result.rows) {
            const auto type = row[6].toString();
            const QString label = type == "U" ? "用户临时" : type == "T" ? "系统临时"
                : type == "L" ? "大型" : "常规";
            spaces.nodes << item(row[0].toString(), row[1].toString() + "/" + row[2].toString(),
                label, {{"owner", row[3]}, {"system", row[4].toString() == "S" || type == "T"},
                        {"storage", row[5].toString() == "D" ? "数据库管理" : "系统管理"},
                        {"pageSize", row[7]}, {"extentSize", row[8]}, {"bufferPoolId", row[9]}});
        }
    } else {
        fail("该数据库尚未接入独立表空间管理");
    }
    spaces.truncated = result.truncated || result.cellTruncated;
    return spaces;
}

QVariantMap postgresDatabaseStorage(Database& db, const CatalogNode& node, const Cancellation& cancel) {
    const auto result = read(db, "SELECT d.oid::text,t.spcname FROM pg_catalog.pg_database d "
        "JOIN pg_catalog.pg_tablespace t ON t.oid=d.dattablespace WHERE d.datname=$1 AND NOT d.datistemplate",
        cancel, {node.database}, 2);
    if (result.truncated || result.cellTruncated || result.rows.size() != 1)
        fail("未能确认目标数据库的身份和表空间。");
    const auto& row = result.rows.front();
    return {{"databaseIdentity", row.value(0)}, {"databaseDefault", row.value(1)}};
}

QStringList postgresDatabaseStorageTargets(Database& db, const Cancellation& cancel) {
    const auto rows = read(db, "SELECT spcname FROM pg_catalog.pg_tablespace WHERE spcname<>'pg_global' "
        "AND pg_catalog.has_tablespace_privilege(oid,'CREATE') ORDER BY spcname", cancel);
    if (rows.truncated || rows.cellTruncated) fail("未能完整读取目标表空间列表。");
    QStringList names;
    for (const auto& row : rows.rows) names << row.value(0).toString();
    return names;
}

QString oracleDefaultTablespace(Database& db, const Cancellation& cancel) {
    const auto result = read(db, "SELECT property_value FROM database_properties "
        "WHERE property_name='DEFAULT_PERMANENT_TABLESPACE'", cancel, {}, 2);
    if (result.truncated || result.cellTruncated || result.rows.size() != 1 || result.rows.front().value(0).toString().isEmpty())
        fail("未能确认当前数据库的默认表空间。");
    return result.rows.front().value(0).toString();
}

QueryResult storageFiles(Database& db, const ConnectionProfile& profile, const CatalogNode& node,
                         const Cancellation& cancel) {
    const auto family = tablespaceFamily(profile.driver);
    if (family == Family::Oracle) {
        const QString view = node.detail == "TEMPORARY" ? "dba_temp_files" : "dba_data_files";
        const auto blockSize = node.tableProperties["blockSize"].toInt();
        if (blockSize <= 0) fail("未能读取表空间的块大小");
        return read(db, "SELECT file_name,bytes,autoextensible,file_id,increment_by*" +
            QString::number(blockSize) + "/1024,maxbytes FROM " + view +
            " WHERE tablespace_name=:1 ORDER BY file_id", cancel, {node.object}, 250);
    }
    if (family == Family::Dameng) {
        return read(db, "SELECT DISTINCT PATH, TOTAL_SIZE * PAGE_SIZE, "
            "CASE AUTO_EXTEND WHEN 1 THEN 'YES' ELSE 'NO' END, ID, NEXT_SIZE*1024, "
            "CAST(MAX_SIZE AS BIGINT)*1048576, CREATE_TIME FROM SYS.V$DATAFILE "
            "WHERE GROUP_ID=CAST(? AS INTEGER) ORDER BY PATH", cancel, {node.key}, 250);
    }
    if (family == Family::MySql) {
        const QString view = mysqlVersion(db.serverVersion()) >= QVersionNumber(8,0) ?
            "INNODB_DATAFILES" : "INNODB_SYS_DATAFILES";
        return read(db, "SELECT PATH FROM information_schema." + view +
            " WHERE SPACE=?1 ORDER BY PATH", cancel, {node.key}, 250);
    }
    return {};
}

QString growthSnapshotKey(const QVector<QVariant>& file) {
    return (file.value(3).toString() + "/" + file.value(2).toString() + "/" +
        file.value(4).toString() + "/" + file.value(5).toString() + "/" + file.value(6).toString());
}

CatalogNode currentSpace(Database& db, const ConnectionProfile& profile, const CatalogNode& baseline,
                         const Cancellation& cancel) {
    const auto result = spaces(db, profile, cancel, baseline.object);
    if (result.truncated || result.nodes.size() != 1 || result.nodes[0].object != baseline.object ||
        (!baseline.key.isEmpty() && baseline.key != result.nodes[0].key))
        fail("表空间已变化，请刷新目录并核对所选对象");
    return result.nodes[0];
}
}

ConnectionProfile databaseTablespaceAdmin(ConnectionProfile profile, const CatalogNode& node) {
    if (profile.database.isEmpty() || profile.database == node.database)
        profile.database = node.database == "postgres" ? "template1" : "postgres";
    profile.advanced.initialSql.clear();
    return profile;
}

CatalogObjectDetails readDatabaseTablespaceSettings(Database& db, const ConnectionProfile& profile,
                                                    const CatalogNode& node, const Cancellation& cancel) {
    CatalogObjectDetails details;
    try {
        if (!supportsDatabaseTablespaceMove(profile.driver) || node.kind != "database" || node.database.isEmpty())
            fail("请选择 PostgreSQL 数据库。");
        details.settings = postgresDatabaseStorage(db, node, cancel);
        details.settings["databaseTablespaces"] = postgresDatabaseStorageTargets(db, cancel);
    } catch (const std::exception& error) {
        details.cancelled = cancel->load();
        if (!details.cancelled) details.error = QString::fromUtf8(error.what());
    }
    return details;
}

TablespaceFamily tablespaceFamily(DatabaseKind kind) {
    switch (kind) {
    case DatabaseKind::PostgreSQL:
    case DatabaseKind::TimescaleDb:
    case DatabaseKind::OpenGauss:
        return Family::PostgreSql;
    case DatabaseKind::Oracle:
        return Family::Oracle;
    case DatabaseKind::MySQL:
        return Family::MySql;
    case DatabaseKind::Dameng:
        return Family::Dameng;
    case DatabaseKind::Db2:
        return Family::Db2;
    default:
        return Family::Unsupported;
    }
}

QVector<TablespaceAction> tablespaceActions(const ConnectionProfile& profile, const CatalogNode& node) {
    const auto family = tablespaceFamily(profile.driver);
    if (family == Family::Unsupported || profile.readOnly || profile.http.enabled)
        return {};
    if (node.kind == "tablespaces")
        return {Action::Create};
    if (node.kind == "database" && supportsDatabaseTablespaceMove(profile.driver) && !node.database.isEmpty() &&
        node.database != "template0" && node.database != "template1") return {Action::SetDatabaseDefault};
    if (node.kind != "tablespace" || reserved(node, family))
        return {};
    if (family == Family::PostgreSql)
        return {Action::Rename, Action::SetOwner, Action::SetComment, Action::Drop};
    if (family == Family::Oracle) {
        QVector<Action> result{Action::Rename};
        if (node.detail == "PERMANENT") {
            result << Action::Online << Action::Offline << Action::ReadOnly << Action::ReadWrite;
            if (node.tableProperties["status"].toString() == "ONLINE")
                result << Action::ConfigureFileGrowth << Action::SetDatabaseDefault;
        }
        if ((node.detail == "PERMANENT" || node.detail == "TEMPORARY") &&
            node.tableProperties["bigfile"].toString() == "NO")
            result << Action::AddFile;
        return result << Action::Drop;
    }
    if (family == Family::Db2)
        return {Action::Rename, Action::DropWithContents};
    if (family == Family::Dameng) {
        QVector<Action> result{Action::Rename, Action::Drop};
        const auto status = node.tableProperties.value("status").toString();
        if (status == "ONLINE") {
            result << Action::Offline << Action::AddFile;
            if (node.detail == "PERMANENT") result << Action::ConfigureFileGrowth;
        } else if (status == "OFFLINE" || status == "RES_OFFLINE")
            result << Action::Online;
        return result;
    }
    QVector<Action> result;
    if (node.tableProperties["canRename"].toBool())
        result << Action::Rename;
    if (node.tableProperties["canEncrypt"].toBool())
        result << Action::Encrypt << Action::Decrypt;
    return result << Action::Drop;
}

QString tablespaceActionName(TablespaceAction action) {
    switch (action) {
    case Action::Create: return "新建表空间";
    case Action::Rename: return "重命名表空间";
    case Action::SetOwner: return "修改所有者";
    case Action::SetComment: return "修改注释";
    case Action::Drop: return "删除表空间";
    case Action::DropWithContents: return "删除表空间及其对象";
    case Action::Online: return "联机";
    case Action::Offline: return "脱机";
    case Action::ReadOnly: return "设为只读";
    case Action::ReadWrite: return "设为读写";
    case Action::AddFile: return "添加数据文件";
    case Action::ConfigureFileGrowth: return "设置数据文件自动扩展";
    case Action::SetDatabaseDefault: return "设为数据库默认表空间";
    case Action::Encrypt: return "启用加密";
    case Action::Decrypt: return "关闭加密";
    }
    return {};
}

QString tablespaceSql(const ConnectionProfile& profile, const CatalogNode& node, const TablespaceRequest& request) {
    const auto family = tablespaceFamily(profile.driver);
    if (!tablespaceActions(profile, node).contains(request.action))
        fail("当前表空间或连接不支持此操作");
    if (request.action == Action::SetDatabaseDefault && node.kind == "database") {
        if (request.expectedDefault.isEmpty() || request.expectedDatabase.isEmpty()) fail("未能确认当前默认表空间。");
        if (request.name == request.expectedDefault) fail("此表空间已是数据库默认表空间。");
        if (request.name == "pg_global") fail("系统表空间 pg_global 不能作为数据库默认表空间。");
        return "ALTER DATABASE " + identifier(node.database, profile) + " SET TABLESPACE " + identifier(request.name, profile);
    }
    const auto name = identifier(request.action == Action::Create ? request.name : node.object, profile);
    const auto alter = "ALTER TABLESPACE " + name;
    const auto fileSize = [&] {
        if (request.sizeMiB < 1 || request.sizeMiB > 1048576)
            fail("文件大小必须在 1 到 1048576 MiB 之间");
        return " SIZE " + QString::number(request.sizeMiB) + (family == Family::Dameng ? "" : "M");
    };
    const auto location = [&] {
        const auto value = request.location.trimmed();
        if (value.isEmpty() || value.size() > 2048)
            fail("请填写数据库服务器上的目录或文件路径");
        return literal(value, family);
    };
    switch (request.action) {
    case Action::Create:
        if (family == Family::PostgreSql) {
            const bool relative = profile.driver == DatabaseKind::OpenGauss && request.relative;
            if (relative) {
                const auto parts = request.location.trimmed().split('/');
                if (parts.size() > 2 || std::any_of(parts.cbegin(), parts.cend(), [](const auto& part) {
                        return part.trimmed().isEmpty() || part == "." || part == ".." || part.contains('\\');
                    }))
                    fail("相对目录最多两级，且不能包含上级目录");
            }
            return "CREATE TABLESPACE " + name + (request.owner.isEmpty() ? QString{} : " OWNER " +
                identifier(request.owner, profile)) + (relative ? " RELATIVE LOCATION " : " LOCATION ") + location();
        }
        if (family == Family::MySql)
            return "CREATE TABLESPACE " + name + " ADD DATAFILE " + location() + " ENGINE=InnoDB";
        if (family == Family::Dameng)
            return "CREATE TABLESPACE " + name + " DATAFILE " + location() + fileSize();
        if (family == Family::Db2) {
            if (request.name.startsWith("SYS", Qt::CaseInsensitive))
                fail("Db2 的表空间名称不能以 SYS 开头");
            QString type;
            switch (request.db2Type) {
            case Db2TablespaceType::Regular: type = "REGULAR "; break;
            case Db2TablespaceType::Large: type = "LARGE "; break;
            case Db2TablespaceType::UserTemporary: type = "USER TEMPORARY "; break;
            }
            return "CREATE " + type + "TABLESPACE " + name + " MANAGED BY AUTOMATIC STORAGE";
        }
        return QString(request.bigfile ? "CREATE BIGFILE " : "CREATE SMALLFILE ") +
            (request.temporary ? "TEMPORARY TABLESPACE " : "TABLESPACE ") + name +
            (request.temporary ? " TEMPFILE" : " DATAFILE") +
            (request.location.isEmpty() ? QString{} : " " + location()) + fileSize();
    case Action::Rename:
        if (family == Family::Db2) {
            if (request.name.startsWith("SYS", Qt::CaseInsensitive))
                fail("Db2 的表空间名称不能以 SYS 开头");
            return "RENAME TABLESPACE " + name + " TO " + identifier(request.name, profile);
        }
        return alter + " RENAME TO " + identifier(request.name, profile);
    case Action::SetOwner: return alter + " OWNER TO " + identifier(request.owner, profile);
    case Action::SetComment:
        if (request.comment.size() > 4096) fail("注释不能超过 4096 字符");
        return "COMMENT ON TABLESPACE " + name + " IS " +
            (request.comment.isEmpty() ? QString("NULL") : literal(request.comment, family));
    case Action::Drop:
    case Action::DropWithContents: return "DROP TABLESPACE " + name;
    case Action::Online: return alter + " ONLINE";
    case Action::Offline: return alter + (family == Family::Dameng ? " OFFLINE" : " OFFLINE NORMAL");
    case Action::ReadOnly: return alter + " READ ONLY";
    case Action::ReadWrite: return alter + " READ WRITE";
    case Action::AddFile:
        return alter + (node.detail == "TEMPORARY" ? " ADD TEMPFILE " : " ADD DATAFILE ") + location() + fileSize();
    case Action::ConfigureFileGrowth: {
        if (request.fileIdentity.isEmpty() || request.location.isEmpty() || request.location.size() > 2048)
            fail("请从目录选择要设置的数据文件");
        const auto path = literal(request.location, family);
        const QString storage = family == Family::Dameng ? alter + " DATAFILE " + path :
            node.tableProperties["bigfile"].toString() == "YES" ? alter :
            "ALTER DATABASE DATAFILE " + path;
        if (!request.autoExtend) return storage + " AUTOEXTEND OFF";
        const bool dm = family == Family::Dameng;
        const int step = request.growthStepKiB;
        const int limit = request.growthLimitMiB;
        if (step <= 0 || step > 2048 * 1024 || limit <= 0 || limit > 67108864 ||
            (dm && step % 1024 != 0) || qint64(limit) * 1024 < step)
            fail("请填写有效的扩展步长及文件上限");
        return storage + " AUTOEXTEND ON NEXT " + QString::number(dm ? step / 1024 : step) +
            (dm ? "" : "K") + " MAXSIZE " + QString::number(limit) + (dm ? "" : "M");
    }
    case Action::SetDatabaseDefault:
        if (request.expectedDefault.isEmpty()) fail("未能确认当前默认表空间。");
        if (request.expectedDefault == node.object) fail("此表空间已是数据库默认表空间。");
        return "ALTER DATABASE DEFAULT TABLESPACE " + name;
    case Action::Encrypt: return alter + " ENCRYPTION='Y'";
    case Action::Decrypt: return alter + " ENCRYPTION='N'";
    }
    fail("无效的表空间操作");
}

CatalogResult loadTablespaces(Database& db, const ConnectionProfile& profile, const Cancellation& cancel) {
    CatalogResult result;
    try {
        const auto entries = spaces(db, profile, cancel);
        result.nodes = entries.nodes;
        result.truncated = entries.truncated;
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(error.what());
    }
    return result;
}

CatalogObjectDetails readTablespaceDetails(Database& db, const ConnectionProfile& profile, const CatalogNode& baseline,
                                           const Cancellation& cancel) {
    CatalogObjectDetails result;
    try {
        const auto family = tablespaceFamily(profile.driver);
        const auto node = currentSpace(db, profile, baseline, cancel);
        const auto& fields = node.tableProperties;
        auto& properties = result.properties;
        const auto add = [&](const QString& label, const QVariant& value) {
            if (!value.toString().isEmpty()) properties << qMakePair(label, value.toString());
        };
        add("名称", node.object);
        add("对象类型", "表空间");
        add("连接", profile.name);
        add("用途", node.detail);
        if (reserved(node, family)) add("系统表空间", "是");
        if (family == Family::PostgreSql) {
            add("所有者", fields["owner"]);
            add("服务器目录", fields["location"]);
            add("存储参数", fields["options"]);
            add("注释", node.comment);
        } else if (family == Family::Oracle) {
            add("状态", fields["status"]);
            add("日志模式", fields["logging"]);
            add("大文件表空间", fields["bigfile"]);
            add("块大小（字节）", fields["blockSize"]);
            add("区管理", fields["extents"]);
            add("段空间管理", fields["segments"]);
            if (node.detail == "PERMANENT") {
                try {
                    const auto currentDefault = oracleDefaultTablespace(db, cancel);
                    result.settings["databaseDefault"] = currentDefault;
                    add("数据库默认表空间", currentDefault == node.object ? "是" : "否");
                } catch (const std::exception& error) {
                    if (cancel->load()) throw;
                    result.warning = "无法读取数据库默认表空间。\n" + QString::fromUtf8(error.what());
                }
            }
        } else if (family == Family::Db2) {
            add("所有者", fields["owner"]);
            add("存储管理", fields["storage"]);
            add("页大小（字节）", fields["pageSize"]);
            add("区大小（页数）", fields["extentSize"]);
            add("缓冲池 ID", fields["bufferPoolId"]);
        } else if (family == Family::Dameng) {
            add("状态", fields["status"]);
            add("总页数", fields["pages"]);
            add("文件数", fields["files"]);
        } else {
            add("文件大小（字节）", fields["bytes"]);
            add("已分配（字节）", fields["allocated"]);
            add("加密", fields["encryption"]);
        }
        QueryResult files;
        try {
            files = storageFiles(db, profile, node, cancel);
        } catch (const std::exception& error) {
            if (cancel->load()) throw;
            result.warning = "无法读取数据文件信息。\n" + QString::fromUtf8(error.what());
        }
        int fileNumber = 0;
        QVariantList selectable;
        for (const auto& row : files.rows) {
            const auto suffix = QString::number(++fileNumber);
            add("数据文件 " + suffix, row.value(0));
            add("文件大小（字节） " + suffix, row.value(1));
            add("自动扩展 " + suffix, row.value(2));
            if (row.size() >= 6) {
                if (row.value(2).toString() == "YES") {
                    add("扩展步长（KiB） " + suffix, row.value(4));
                    add("扩展上限（字节） " + suffix, row.value(5));
                }
                if (!files.cellTruncated && !row.value(0).toString().isEmpty() && !row.value(3).isNull())
                    selectable << QVariantMap{{"path", row.value(0)}, {"sizeBytes", row.value(1)},
                        {"autoExtend", row.value(2).toString() == "YES"},
                        {"identity", growthSnapshotKey(row)}, {"stepKiB", row.value(4)},
                        {"limitBytes", row.value(5)}};
            }
        }
        result.settings["files"] = selectable;
        if (files.truncated || files.cellTruncated) result.warning = "数据文件信息过多，已截断部分结果。";
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(error.what());
    }
    return result;
}

CatalogObjectChangeResult applyTablespace(const ConnectionProfile& profile, const CatalogNode& node,
                                          const TablespaceRequest& request, const Cancellation& cancel) {
    CatalogObjectChangeResult result;
    try {
        tablespaceSql(profile, node, request);
        if (cancel->load()) { result.cancelled = true; return result; }
        const bool moveDatabase = request.action == Action::SetDatabaseDefault && node.kind == "database";
        auto target = moveDatabase ? databaseTablespaceAdmin(profile, node) : profile;
        // All tablespace DDL runs on an isolated connection in autocommit mode.
        target.advanced.initialSql.clear();
        const auto db = connectDatabase(target);
        const auto actionTarget = moveDatabase || request.action == Action::Create ? node : currentSpace(*db, target, node, cancel);
        const auto sql = tablespaceSql(target, actionTarget, request);
        if (moveDatabase) {
            const auto current = postgresDatabaseStorage(*db, node, cancel);
            if (current.value("databaseIdentity").toString() != request.expectedDatabase ||
                current.value("databaseDefault").toString() != request.expectedDefault)
                fail("数据库或默认表空间已变化，请重新读取后再迁移。");
            if (!postgresDatabaseStorageTargets(*db, cancel).contains(request.name))
                fail("目标表空间不可用，请重新选择。");
        } else if (request.action == Action::SetDatabaseDefault && oracleDefaultTablespace(*db, cancel) != request.expectedDefault) {
            fail("数据库默认表空间已变化，请重新打开设置核对。");
        }
        if (request.action == Action::ConfigureFileGrowth) {
            const auto files = storageFiles(*db, target, actionTarget, cancel);
            const auto file = std::find_if(files.rows.cbegin(), files.rows.cend(), [&](const auto& entry) {
                return entry.value(0).toString() == request.location && growthSnapshotKey(entry) == request.fileIdentity;
            });
            if (files.cellTruncated || file == files.rows.cend())
                fail("数据文件已变化，请刷新后重新选择");
            if (request.autoExtend && qint64(request.growthLimitMiB) * 1024 * 1024 < file->value(1).toLongLong())
                fail("扩展上限不能小于数据文件的当前大小");
        }
        const auto outcome = db->executeDefinition(sql, {}, cancel);
        result.cancelled = outcome.cancelled || cancel->load();
        result.error = outcome.error;
        result.applied = !outcome.cancelled && outcome.error.isEmpty();
    } catch (const std::exception& error) {
        result.cancelled = cancel->load();
        if (!result.cancelled) result.error = QString::fromUtf8(error.what());
    }
    return result;
}
}
